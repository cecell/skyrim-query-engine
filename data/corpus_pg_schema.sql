-- Skyrim plugin and asset data inside the NAS `corpus` database (PostgreSQL 18), schema `skyrim`.
-- Draft 3, 2026-12-09; core version 9, 2026-12-12. Design and reasons: DESIGN.md next to this file. Upgrades: SCHEMA_UPGRADE.md.
--
-- The `corpus` database already holds the archives and their files (schema `public`, owned by role `corpus`,
-- kept by the nas-corpus tool): public.paths, public.archives, public.arch_out, public.nexus_dl, public.runs.
-- This schema does NOT copy any of that. It adds what is decoded from the files, and REFERENCES
-- public.arch_out (a file extracted from an archive) and public.archives (the archive) by their ids.
--
-- Rules that keep it expandable:
--   * Facts about BYTES hang on skyrim.content (decoded once per distinct content, however many archives hold it).
--     Where a content was found is skyrim.file_content (an arch_out row) or skyrim.bsa_file (a file in a BSA).
--   * A new kind of asset metadata is a new table keyed by content_id (or rows in skyrim.asset_fact first),
--     registered in skyrim.extractor and documented in skyrim.st_tables / skyrim.st_columns.
--   * Every derived row's maker is in skyrim.extraction (content, extractor version), so a better extractor
--     redoes exactly what it changed.
--
-- Setup (as an admin, once): role `skyrim` needs, in database corpus,
--   GRANT CONNECT ON DATABASE corpus TO skyrim, skyrim_ro;  GRANT CREATE ON DATABASE corpus TO skyrim;
--   GRANT USAGE ON SCHEMA public TO skyrim, skyrim_ro;
--   GRANT SELECT, REFERENCES ON public.archives, public.arch_out, public.paths, public.nexus_dl TO skyrim;
--   GRANT SELECT ON public.archives, public.arch_out, public.paths, public.nexus_dl TO skyrim_ro;
-- then this file runs as role `skyrim`, which owns schema `skyrim`.

CREATE SCHEMA IF NOT EXISTS skyrim;
SET search_path = skyrim, public;

------------------------------------------------------------------------------------------------------------------
-- Bookkeeping
------------------------------------------------------------------------------------------------------------------

CREATE TABLE skyrim.schema_version (
    component   text PRIMARY KEY,                 -- 'core', 'rec' (skqe's catalog the t_ tables match), ...
    version     integer NOT NULL,
    applied_at  timestamptz NOT NULL DEFAULT now(),
    note        text
);

-- Data dictionary, the same idea as skqe's st_tables / st_columns, so tools can discover tables.
CREATE TABLE skyrim.st_tables (
    table_name  text PRIMARY KEY,
    kind        text NOT NULL,                    -- 'content', 'asset', 'plugin', 'record', 'nexus', 'derived', ...
    description text,
    added_in    integer
);

CREATE TABLE skyrim.st_columns (
    table_name  text NOT NULL REFERENCES skyrim.st_tables,
    column_name text NOT NULL,
    position    integer NOT NULL,
    description text,
    unit        text,                             -- 'bytes', 'seconds', 'Hz', 'pixels', ...
    refers_to   text,                             -- 'skyrim.content', 'public.arch_out', ...
    PRIMARY KEY (table_name, column_name)
);

-- A program that derives facts from content: skqe (plugins), an asset reader, a hasher...
CREATE TABLE skyrim.extractor (
    extractor_id smallint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    name        text NOT NULL,                    -- 'skqe-plugin', 'asset-dds', 'asset-nif', 'bsa-list', ...
    version     text NOT NULL,                    -- the tool's version + commit; a new version is a new row
    applies_to  text[] NOT NULL,                  -- skyrim.content.kind values it reads
    writes      text[] NOT NULL,                  -- tables it fills
    description text,
    note        text,                             -- information only, never compared: the asset readers' library
                                                  -- commits ('readers <beth-asset-metadata>, <bsa-reader>') at first use
    UNIQUE (name, version)
);

-- What "current" means for the data (rule 1 of SCHEMA_UPGRADE.md): one row per data component, written by
-- `skqe corpus pg-schema` from the build that runs it. 'decoder': the plugin decoder ('decoder N; catalog <hash>',
-- skyrim.plugin.decoder_version); 'assets': the asset extractor ('assets N', skyrim.extractor.version of every asset
-- extractor); 'strings': the string file reader ('strings N'). corpus add / add-files refuse to write when their own
-- version differs. When a version changes, pg-schema marks every row of another version is_current = false.
CREATE TABLE skyrim.data_version (
    component   text PRIMARY KEY,
    version     text NOT NULL,
    number      integer NOT NULL,                 -- the N of the version
    applied_at  timestamptz NOT NULL DEFAULT now(),
    note        text                              -- information only (the asset readers' library commits)
);

-- One line per table of schema skyrim (partitions not counted): which component's version decides its rows and when
-- it was last verified to hold only rows of that version (SCHEMA_UPGRADE.md steps 8, 10, 11). pg-schema adds a
-- missing line as 'unknown' and moves a 'current' line to 'upgrading' when it marks the table's rows stale; only
-- `skqe corpus declare-current` makes a line 'current', after it finds zero stale feeders.
CREATE TABLE skyrim.table_status (
    table_name        text PRIMARY KEY,
    component         text,                       -- 'decoder', 'assets', 'strings' (data), 'core', 'rec', 'vector', 'docs'
    component_version integer,                    -- the version it was verified at
    verified_release  text,                       -- the skqe commit that verified it
    verified_at       timestamptz,
    row_count         bigint,                     -- at verification (exact, or the planner's estimate: see declare-current)
    state             text CHECK (state IN ('current', 'upgrading', 'unknown'))
);

-- What was removed and why (user, 2026-12-12: "Orphaned rows should be removed", with a record of the reason): one row
-- per content `skqe corpus prune-orphans --apply` removed (a content no file of the corpus holds any more, with its plugins
-- and every row they had), written in the transaction that removes it. what: its plugin names and the paths it had inside
-- BSAs (its own public.arch_out paths were gone before it was found). source_*: from nas-corpus's log of deleted archives
-- when it has one (else NULL).
CREATE TABLE IF NOT EXISTS skyrim.removed (
    removed_id    bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    content_id    bigint NOT NULL,                  -- the id it had (no content row any more)
    sha256        bytea NOT NULL,
    kind          text NOT NULL,
    size_bytes    bigint,
    what          text,
    rows_removed  bigint NOT NULL,
    texts_removed integer NOT NULL,
    removed_at    timestamptz NOT NULL DEFAULT now(),
    reason        text NOT NULL,
    source_archive text,                            -- public.archive_deleted (matched through file_content_gone.arch_id):
    source_mod_id integer,                          --   path / file_name, mod_id, file_id, version, deleted_at, reason
    source_file_id bigint,
    source_version text,
    source_deleted_at timestamptz,
    source_reason text
);
CREATE INDEX IF NOT EXISTS removed_sha256 ON skyrim.removed (sha256);

-- Task -> doc index (made by hand first, component 'docs' version 1; here so a fresh schema has it, the same definition).
CREATE TABLE IF NOT EXISTS skyrim.docs (
    task        text PRIMARY KEY,
    path        text NOT NULL,
    description text NOT NULL,
    updated_at  timestamptz NOT NULL DEFAULT now()
);
COMMENT ON TABLE skyrim.docs IS 'Where the instructions for a task are: look up the task here, then read that one doc. Start here instead of long memory notes.';

-- One run of a loader (a batch, or one `skqe corpus add` call). public.runs belongs to nas-corpus.
CREATE TABLE skyrim.run (
    run_id      bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    started_at  timestamptz NOT NULL DEFAULT now(),
    finished_at timestamptz,
    command     text NOT NULL,
    status      text NOT NULL DEFAULT 'running' CHECK (status IN ('running', 'ok', 'failed', 'aborted')),
    stats       jsonb,
    note        text
);

------------------------------------------------------------------------------------------------------------------
-- Contents and where they are
------------------------------------------------------------------------------------------------------------------

-- One row per distinct content (file bytes). Everything that depends only on the bytes is keyed by content_id.
CREATE TABLE skyrim.content (
    content_id  bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    sha256      bytea NOT NULL UNIQUE CHECK (octet_length(sha256) = 32),
    size_bytes  bigint NOT NULL,
    kind        text NOT NULL,                    -- from its bytes: 'plugin', 'dds', 'nif', 'hkx', 'bsa', 'ba2', 'fuz',
                                                  -- 'wav', 'xwm', 'lip', 'pex', 'psc', 'strings', 'tri', 'tga', 'other'
    magic       bytea,                            -- the first bytes, for kind 'other'
    first_run   bigint REFERENCES skyrim.run
);
CREATE INDEX ON skyrim.content (kind);

-- Interned paths as the game sees them (Data-relative), used for data paths, asset references, BSA files and
-- mesh texture slots. The paths of files on disk stay in public.arch_out (rel_path, filename).
CREATE TABLE skyrim.path (
    path_id     bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    path        text NOT NULL,                    -- as found, '\' separated as the game writes them; unique by md5
    key         text NOT NULL,                    -- lower case, '\' separated: what the game compares
    dir         text NOT NULL,
    name        text NOT NULL,
    ext         text NOT NULL                     -- without the dot, '' when none
);
-- Uniqueness and equality lookups go through md5 / hash indexes: a btree entry holds at most about 2,700 bytes, and
-- a damaged plugin can name a longer path. Look a path up with md5(path) = md5($1) AND path = $1.
CREATE UNIQUE INDEX path_path_md5 ON skyrim.path (md5(path));
CREATE INDEX path_key_hash ON skyrim.path USING hash (key);
CREATE INDEX path_name_hash ON skyrim.path USING hash (name);
CREATE INDEX path_ext_hash ON skyrim.path USING hash (ext);
CREATE INDEX path_key_trgm ON skyrim.path USING gin (key gin_trgm_ops);

-- The content of a file extracted from an archive (public.arch_out), and where the game would see it.
CREATE TABLE skyrim.file_content (
    arch_out_id bigint PRIMARY KEY REFERENCES public.arch_out (id) ON DELETE CASCADE,
    content_id  bigint NOT NULL REFERENCES skyrim.content,
    data_path_id bigint REFERENCES skyrim.path,   -- Data-relative path ('Data/' and installer folders like
                                                  -- '00 Core/' removed); NULL when it is not game data (docs, fomod)
    option      text,                             -- the installer folder it sits under, if any
    hashed_at   timestamptz NOT NULL DEFAULT now(),
    size_bytes  bigint NOT NULL,                  -- the size hashed; differs from arch_out.size if the file changed
    mtime       timestamptz,                      -- arch_out.mtime when hashed (a later change means re-hash)
    crc         integer,                          -- arch_out.crc when hashed: nas-corpus keeps an arch_out id when an
                                                  -- archive is replaced under its name, so a changed crc or size
                                                  -- means the bytes changed (corpus add hashes and links it again)
    arch_id     bigint                            -- arch_out.fk_arch when linked (public.archives.id): kept so a link that
                                                  -- goes (file_content_gone) still names its archive (public.archive_deleted)
);
CREATE INDEX ON skyrim.file_content (content_id);
CREATE INDEX ON skyrim.file_content (data_path_id);

-- Links that went: a file_content row deleted (its public.arch_out row removed by nas-corpus: the cascade) or moved to
-- other bytes, logged by a trigger, so `prune-orphans` can say which files a removed content had and match its archive in
-- nas-corpus's log of deleted archives (public.archive_deleted, by arch_id).
CREATE TABLE IF NOT EXISTS skyrim.file_content_gone (
    arch_out_id  bigint NOT NULL,
    content_id   bigint NOT NULL,
    arch_id      bigint,
    data_path_id bigint,
    option       text,
    size_bytes   bigint,                            -- the size and CRC-32 the link had: prune-orphans matches unlinked arch_out
    crc          integer,                           -- rows against them (the same bytes re-listed under a new id)
    gone_at      timestamptz NOT NULL DEFAULT now()
);
CREATE INDEX IF NOT EXISTS file_content_gone_content ON skyrim.file_content_gone (content_id);
CREATE OR REPLACE FUNCTION skyrim.file_content_gone_log() RETURNS trigger LANGUAGE plpgsql SECURITY DEFINER SET search_path = skyrim, pg_temp AS $f$
BEGIN
  IF TG_OP = 'DELETE' OR OLD.content_id IS DISTINCT FROM NEW.content_id THEN
    INSERT INTO skyrim.file_content_gone (arch_out_id, content_id, arch_id, data_path_id, option, size_bytes, crc)
    VALUES (OLD.arch_out_id, OLD.content_id, OLD.arch_id, OLD.data_path_id, OLD.option, OLD.size_bytes, OLD.crc);
  END IF;
  RETURN NULL;
END $f$;
REVOKE EXECUTE ON FUNCTION skyrim.file_content_gone_log() FROM PUBLIC;
CREATE OR REPLACE TRIGGER file_content_gone_log AFTER DELETE OR UPDATE OF content_id ON skyrim.file_content
    FOR EACH ROW EXECUTE FUNCTION skyrim.file_content_gone_log();
-- A SECURITY DEFINER function runs as its owner: never a superuser when role skyrim (the schema's owner) exists.
DO $o$
BEGIN
  IF (SELECT rolsuper FROM pg_roles WHERE rolname = current_user) AND EXISTS (SELECT 1 FROM pg_roles WHERE rolname = 'skyrim') THEN
    ALTER FUNCTION skyrim.file_content_gone_log() OWNER TO skyrim;
  END IF;
END $o$;

-- A BSA or BA2 (a content of kind 'bsa' / 'ba2') and its own facts.
CREATE TABLE skyrim.bsa (
    content_id  bigint PRIMARY KEY REFERENCES skyrim.content,
    version     integer, archive_flags bigint, file_flags bigint,
    file_count  integer, unpacked_bytes bigint,
    status      text NOT NULL DEFAULT 'ok' CHECK (status IN ('ok', 'partial', 'corrupt', 'unsupported')),
    message     text
);

-- A file inside a BSA. Keyed by the BSA's content, so a BSA shipped in 40 archives is listed once.
CREATE TABLE skyrim.bsa_file (
    bsa_id      bigint NOT NULL REFERENCES skyrim.bsa,
    path_id     bigint NOT NULL REFERENCES skyrim.path,
    content_id  bigint REFERENCES skyrim.content, -- NULL when it could not be read
    size_bytes  bigint,
    packed_bytes bigint,
    PRIMARY KEY (bsa_id, path_id)
);
CREATE INDEX ON skyrim.bsa_file (content_id);
CREATE INDEX ON skyrim.bsa_file (path_id);

------------------------------------------------------------------------------------------------------------------
-- Asset metadata: one typed table per kind, keyed by content_id (the first ones mirror skqe build-assets).
------------------------------------------------------------------------------------------------------------------

CREATE TABLE skyrim.asset_dds (
    content_id bigint PRIMARY KEY REFERENCES skyrim.content,
    width integer, height integer, depth integer, format text, dxgi integer, mips integer, array_size integer,
    is_cubemap boolean, is_srgb boolean, has_alpha boolean, is_dx10 boolean
);

CREATE TABLE skyrim.asset_nif (
    content_id bigint PRIMARY KEY REFERENCES skyrim.content,
    version text, user_version integer, bs_version integer, game text,
    block_count integer, shape_count integer, vertex_count bigint, triangle_count bigint,
    skin_strips integer, unread_shapes integer
);

CREATE TABLE skyrim.asset_nif_texture (
    content_id bigint NOT NULL REFERENCES skyrim.asset_nif,
    idx integer NOT NULL, block text, slot integer,
    texture_path_id bigint REFERENCES skyrim.path,
    PRIMARY KEY (content_id, idx)
);
CREATE INDEX ON skyrim.asset_nif_texture (texture_path_id);

CREATE TABLE skyrim.asset_hkx (
    content_id bigint PRIMARY KEY REFERENCES skyrim.content,
    havok_version text, pointer_size integer, game text, is_valid boolean, content text,
    duration real, frame_count integer, annotation_count integer, variable_count integer,
    transform_tracks integer, float_tracks integer, event_count integer, clip_count integer, animation_count integer
);

CREATE TABLE skyrim.asset_hkx_name (
    content_id bigint NOT NULL REFERENCES skyrim.asset_hkx,
    idx integer NOT NULL, kind text NOT NULL, name text NOT NULL, time real, type text, track integer,
    PRIMARY KEY (content_id, idx)
);

CREATE TABLE skyrim.asset_audio (                  -- wav, xwm, the sound inside a fuz, ...
    content_id bigint PRIMARY KEY REFERENCES skyrim.content,
    container text, codec text, sample_rate integer, channels integer, bits_per_sample integer,
    avg_bit_rate integer, duration real, lip_size integer, lip_units integer
);

CREATE TABLE skyrim.asset_lip (
    content_id bigint PRIMARY KEY REFERENCES skyrim.content,
    version integer, units integer
);

CREATE TABLE skyrim.asset_tri (
    content_id bigint PRIMARY KEY REFERENCES skyrim.content,
    version text, vertex_count integer, triangle_count integer, uv_count integer, morph_count integer, modifier_count integer
);

CREATE TABLE skyrim.asset_tri_morph (
    content_id bigint NOT NULL REFERENCES skyrim.asset_tri,
    idx integer NOT NULL, kind text NOT NULL, name text NOT NULL,
    PRIMARY KEY (content_id, idx)
);

CREATE TABLE skyrim.asset_tga (
    content_id bigint PRIMARY KEY REFERENCES skyrim.content,
    width integer, height integer, bits integer, image_type integer, has_alpha boolean, rle boolean
);

CREATE TABLE skyrim.asset_pex (
    content_id bigint PRIMARY KEY REFERENCES skyrim.content,
    script_name text, parent_script text, game text, compiled_at timestamptz, source_file text, user_name text, machine_name text
);

-- References inside assets (build-assets schema 7's nif_refs, hkx_refs, pex_form_refs, pex_lookups; extractor "assets 2"):
-- every name as plain text, one row per name, searchable by an indexed equality (no JSON, no LIKE).
-- The other files a mesh names: its behaviour graph (BSBehaviorGraphExtraData) and the string extra data that hold a file
-- name (BODYTRI's .tri, a physics engine's .xml, ...). (The sky shader and NiSourceTexture textures are rows of
-- asset_nif_texture, as in build-assets' nif_textures.)
CREATE TABLE skyrim.nif_ref (
    content_id  bigint NOT NULL REFERENCES skyrim.asset_nif,
    idx         integer NOT NULL,                 -- position within the mesh
    block       text NOT NULL,                    -- 'BSBehaviorGraphExtraData' | 'NiStringExtraData'
    field       text,                             -- the extra data's name (BODYTRI, ...)
    kind        text NOT NULL,                    -- 'nif' | 'texture' | 'animation' | 'other'
    raw         text NOT NULL,                    -- the name as the mesh stores it
    name        text NOT NULL,                    -- the file name alone, lower case
    path_id     bigint NOT NULL REFERENCES skyrim.path,  -- the normalized Data path (meshes\..., textures\..., Data-relative xml)
    PRIMARY KEY (content_id, idx)
);
CREATE INDEX nif_ref_path_id ON skyrim.nif_ref (path_id);
CREATE INDEX nif_ref_name ON skyrim.nif_ref USING hash (name);

-- The names that link Havok files, as the file stores them (relative to the project's folder, so no Data path here):
-- a project's characters, a character's behaviour graph, rig, ragdoll and animations, a graph's clips, called graphs and
-- .kf sequences.
CREATE TABLE skyrim.hkx_ref (
    content_id  bigint NOT NULL REFERENCES skyrim.asset_hkx,
    idx         integer NOT NULL,                 -- order within the file
    kind        text NOT NULL,                    -- character | behavior | rig | ragdoll | animation | clip | behavior_ref | sequence
    raw         text NOT NULL,                    -- as stored: case and ..\ as written
    name        text NOT NULL,                    -- the file name alone, lower case
    PRIMARY KEY (content_id, idx)
);
CREATE INDEX hkx_ref_name ON skyrim.hkx_ref USING hash (name);

-- Where a script fetches a form by a number and a plugin name (Game.GetFormFromFile, Game.GetForm / GetFormEx, and
-- wrappers that pass an integer, then a plugin name): one row per call.
CREATE TABLE skyrim.pex_form_ref (
    content_id  bigint NOT NULL REFERENCES skyrim.asset_pex,
    idx         integer NOT NULL,                 -- order within the script
    object      text, state text, function text,  -- where the call is ('' state = the default one)
    ip          integer,                          -- instruction number of the call
    callee      text,                             -- Game.GetFormFromFile, ... or the wrapper called
    kind        text,                             -- literal | propagated | property_default | dynamic
    raw_id      bigint,                           -- the integer as the script holds it; NULL when dynamic
    form_id     bigint,                           -- raw_id & 0xFFFFFF; NULL when dynamic
    plugin      text,                             -- the plugin file name, lower case, when a literal
    plugin_kind text,                             -- literal | variable | none
    variable    text,                             -- the variable that holds the number
    plugin_variable text,                         -- the variable that holds the plugin name
    PRIMARY KEY (content_id, idx)
);
CREATE INDEX pex_form_ref_plugin ON skyrim.pex_form_ref USING hash (plugin);
CREATE INDEX pex_form_ref_form_id ON skyrim.pex_form_ref (form_id);

-- Where a script fetches a form by an EditorID (Quest.GetQuest, Keyword.GetKeyword, GetFormFromEditorID) or a plugin by
-- name (Game.GetModByName, GetLightModByName).
CREATE TABLE skyrim.pex_lookup (
    content_id  bigint NOT NULL REFERENCES skyrim.asset_pex,
    idx         integer NOT NULL,
    object      text, state text, function text,
    ip          integer,
    callee      text,
    kind        text,                             -- editor_id | mod_name
    arg         text,                             -- the literal the script passes; NULL when computed
    PRIMARY KEY (content_id, idx)
);
CREATE INDEX pex_lookup_arg ON skyrim.pex_lookup USING hash (lower(arg));

-- Facts no typed table holds yet: a new extractor writes here first; promote to a typed table once stable.
CREATE TABLE skyrim.asset_fact (
    content_id   bigint NOT NULL REFERENCES skyrim.content,
    extractor_id smallint NOT NULL REFERENCES skyrim.extractor,
    data         jsonb NOT NULL,
    PRIMARY KEY (content_id, extractor_id)
);
CREATE INDEX asset_fact_data ON skyrim.asset_fact USING gin (data jsonb_path_ops);

-- Which extractor has read which content, and how it went. "Needs redoing" = no row for the current version.
CREATE TABLE skyrim.extraction (
    content_id   bigint NOT NULL REFERENCES skyrim.content,
    extractor_id smallint NOT NULL REFERENCES skyrim.extractor,
    run_id       bigint REFERENCES skyrim.run,
    status       text NOT NULL CHECK (status IN ('ok', 'partial', 'unreadable', 'unsupported', 'error')),
    message      text,
    at           timestamptz NOT NULL DEFAULT now(),
    -- Written by the current version of its extractor (skyrim.data_version): covers every row that extractor wrote for
    -- this content. Readers that must see only current data check this; writers redo a content whose row is not.
    is_current   boolean NOT NULL DEFAULT false,
    PRIMARY KEY (content_id, extractor_id)
);

------------------------------------------------------------------------------------------------------------------
-- Plugins. A plugin is (content, file name): the same bytes under another name own different FormIDs.
------------------------------------------------------------------------------------------------------------------

-- Plugin and master names, interned; compared case-insensitively as the game does.
CREATE TABLE skyrim.plugin_name (
    name_id     integer GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    name        text NOT NULL                     -- as first seen: 'Skyrim.esm'
);
-- By md5 for the same reason as skyrim.path: look a name up with md5(lower(name)) = md5(lower($1)).
CREATE UNIQUE INDEX plugin_name_lower_md5 ON skyrim.plugin_name (md5(lower(name)));

CREATE TABLE skyrim.plugin (
    plugin_id   bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    content_id  bigint NOT NULL REFERENCES skyrim.content,
    name_id     integer NOT NULL REFERENCES skyrim.plugin_name,
    is_reference boolean NOT NULL DEFAULT false,  -- Bethesda or Creation Club
    hedr_version real,                            -- 0.94, 1.70, 1.71...
    form_version smallint,                        -- the TES4 record's form version: 43, 44...
    header_flags bigint,
    is_master boolean, is_light boolean, is_localized boolean,
    record_count integer,                         -- HEDR
    next_object_id bigint,
    author text, description text,
    intv integer, incc integer, onam_count integer,
    decode_status text,                           -- 'ok', 'damaged', 'unreadable'; findings in skyrim.plugin_problem
    decoder_version text,                         -- what decoded it: skyrim.extractor.version of 'skqe-plugin'
                                                  -- ('decoder 1; catalog ...'); another version decodes it again
    rec_tables  text[],                           -- the per-type tables (t_...) it has rows in: what a re-decode deletes
    -- Decoded by the current decoder (skyrim.data_version 'decoder'): covers every row of this plugin in every plugin
    -- table (form, form_ref, asset_ref, text_use, stat_mnam, vmad_scripts, t_...). Set in the transaction that writes them.
    is_current  boolean NOT NULL DEFAULT false,
    UNIQUE (content_id, name_id)
);
CREATE INDEX ON skyrim.plugin (name_id);
CREATE INDEX ON skyrim.plugin (hedr_version, form_version);

CREATE TABLE skyrim.plugin_master (
    plugin_id   bigint NOT NULL REFERENCES skyrim.plugin ON DELETE CASCADE,
    idx         smallint NOT NULL,
    name_id     integer NOT NULL REFERENCES skyrim.plugin_name,
    size_bytes  bigint,                           -- DATA after MAST
    PRIMARY KEY (plugin_id, idx)
);
CREATE INDEX ON skyrim.plugin_master (name_id);

CREATE TABLE skyrim.plugin_problem (               -- what skqe found wrong in the file itself
    plugin_id   bigint NOT NULL REFERENCES skyrim.plugin ON DELETE CASCADE,
    code        text NOT NULL,
    detail      text,
    form_key    bigint
);
CREATE INDEX ON skyrim.plugin_problem (plugin_id);
CREATE INDEX ON skyrim.plugin_problem (code);

-- (The text of localized plugins is in skyrim.string_table / string_entry, after skyrim.text: string files are
-- contents of their own, since translations ship new string files beside the same plugin bytes.)

------------------------------------------------------------------------------------------------------------------
-- Records. A form is named without a load order: form_key = owner name_id * 2^24 + object id
-- (owner = the master the FormID points at, or the plugin itself), as skqe's corpus does.
-- skqe's per-type tables (skyrim.t_<type>..., about 690) are generated from its catalog by the loader, keyed
-- (plugin_id, form_key, copy_no) like skyrim.form, and registered in st_tables.
------------------------------------------------------------------------------------------------------------------

CREATE TABLE skyrim.form (
    plugin_id   bigint NOT NULL,
    form_key    bigint NOT NULL,
    copy_no     integer NOT NULL DEFAULT 0,       -- 1, 2... for further records of the same FormID in one file
    stored_formid bigint NOT NULL,                -- as in the file (master index + object id)
    type        char(4) NOT NULL,
    flags       bigint NOT NULL,
    form_version smallint,
    edid        text,
    parent_key  bigint,                           -- the cell or world it sits in
    is_new      boolean NOT NULL,                 -- the plugin owns it (not an override)
    PRIMARY KEY (plugin_id, form_key, copy_no)
) PARTITION BY HASH (plugin_id);

CREATE TABLE skyrim.ref_field (
    field_id    integer GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    type        char(4) NOT NULL,
    path        text NOT NULL,                    -- 'NPC_.RNAM', 'REFR.NAME', ...
    UNIQUE (type, path)
);

-- Every FormID one record holds, by field.
CREATE TABLE skyrim.form_ref (
    plugin_id   bigint NOT NULL,
    form_key    bigint NOT NULL,
    ref_key     bigint NOT NULL,
    field_id    integer NOT NULL
) PARTITION BY HASH (plugin_id);

-- Every asset path a record names: the link from plugins to assets (skyrim.file_content.data_path_id,
-- skyrim.bsa_file.path_id).
CREATE TABLE skyrim.asset_ref (
    plugin_id   bigint NOT NULL,
    form_key    bigint NOT NULL,
    path_id     bigint NOT NULL,
    field_id    integer NOT NULL
) PARTITION BY HASH (plugin_id);

DO $$
DECLARE t text; i int;
BEGIN
  FOREACH t IN ARRAY ARRAY['form', 'form_ref', 'asset_ref'] LOOP
    FOR i IN 0..15 LOOP
      EXECUTE format('CREATE TABLE skyrim.%I PARTITION OF skyrim.%I FOR VALUES WITH (MODULUS 16, REMAINDER %s)',
                     t || '_p' || lpad(i::text, 2, '0'), t, i);
    END LOOP;
  END LOOP;
END $$;

CREATE INDEX ON skyrim.form (form_key);
CREATE INDEX ON skyrim.form (parent_key, type);
CREATE INDEX ON skyrim.form (type);
CREATE INDEX form_edid_trgm ON skyrim.form USING gin (edid gin_trgm_ops);
CREATE INDEX ON skyrim.form_ref (ref_key);
CREATE INDEX ON skyrim.form_ref (plugin_id, form_key);
CREATE INDEX ON skyrim.asset_ref (path_id);
CREATE INDEX ON skyrim.asset_ref (plugin_id, form_key);

-- The two asset fields the per-type tables hold only as JSON, one plain name per row (build-db schema 20's t_stat_mnam
-- and t_vmad_scripts): STAT.MNAM, the LOD mesh of each level of a static (idx = the level; an empty level has no row),
-- and the Papyrus script names of every record type's VMAD (source = the per-type column the name is in:
-- 't_acti.vmad_scripts' an attached script, 't_qust.vmad_fragments' a fragment script; idx = the position in it).
-- The name as the plugin stores it, and its normalized Data path (meshes\..., scripts\<name>.pex) as path_id. The JSON
-- columns stay. Find a script: WHERE lower(name) = lower('defaultActivateSelf'); a mesh: WHERE path_id = ...
CREATE TABLE skyrim.stat_mnam (
    plugin_id   bigint NOT NULL,
    form_key    bigint NOT NULL,
    copy_no     integer NOT NULL,
    idx         bigint NOT NULL,
    mnam        text NOT NULL,
    path_id     bigint NOT NULL
) PARTITION BY HASH (plugin_id);
CREATE TABLE skyrim.vmad_scripts (
    plugin_id   bigint NOT NULL,
    form_key    bigint NOT NULL,
    copy_no     integer NOT NULL,
    source      text NOT NULL,
    idx         bigint NOT NULL,
    name        text NOT NULL,
    path_id     bigint NOT NULL
) PARTITION BY HASH (plugin_id);
DO $$
DECLARE t text; i int;
BEGIN
  FOREACH t IN ARRAY ARRAY['stat_mnam', 'vmad_scripts'] LOOP
    FOR i IN 0..15 LOOP
      EXECUTE format('CREATE TABLE IF NOT EXISTS skyrim.%I PARTITION OF skyrim.%I FOR VALUES WITH (MODULUS 16, REMAINDER %s)',
                     t || '_p' || lpad(i::text, 2, '0'), t, i);
    END LOOP;
  END LOOP;
END $$;
CREATE INDEX IF NOT EXISTS stat_mnam_form ON skyrim.stat_mnam (plugin_id, form_key);
CREATE INDEX IF NOT EXISTS stat_mnam_path ON skyrim.stat_mnam (path_id);
CREATE INDEX IF NOT EXISTS stat_mnam_mnam ON skyrim.stat_mnam USING hash (lower(mnam));
CREATE INDEX IF NOT EXISTS vmad_scripts_form ON skyrim.vmad_scripts (plugin_id, form_key);
CREATE INDEX IF NOT EXISTS vmad_scripts_path ON skyrim.vmad_scripts (path_id);
CREATE INDEX IF NOT EXISTS vmad_scripts_name ON skyrim.vmad_scripts USING hash (lower(name));
-- Their plugin, like the other big tables' (a re-decode deletes them before the plugin row).
ALTER TABLE skyrim.stat_mnam ADD CONSTRAINT stat_mnam_plugin_fk FOREIGN KEY (plugin_id) REFERENCES skyrim.plugin;
ALTER TABLE skyrim.vmad_scripts ADD CONSTRAINT vmad_scripts_plugin_fk FOREIGN KEY (plugin_id) REFERENCES skyrim.plugin;

-- What build-db keeps of a record besides its type and child tables (skqe's subrecord_overflow / subrecord_raw):
-- further occurrences of a subrecord the catalog says occurs once (as JSON), and subrecords with no pattern or whose
-- bytes did not fit it. Keyed by form_key only (build-db keys them so too). skqe's per-type tables
-- (skyrim.t_<type>..., about 690) are not in this file: skqe corpus pg-schema generates them from its catalog
-- (schema_version component 'rec', its note the catalog fingerprint) and registers them in st_tables / st_columns.
CREATE TABLE skyrim.t_subrecord_overflow (
    plugin_id   bigint NOT NULL,
    form_key    bigint NOT NULL,
    type        text NOT NULL,
    sig         text NOT NULL,
    value       jsonb
) PARTITION BY HASH (plugin_id);
CREATE TABLE skyrim.t_subrecord_raw (
    plugin_id   bigint NOT NULL,
    form_key    bigint NOT NULL,
    type        text NOT NULL,
    sig         text NOT NULL,
    idx         integer NOT NULL,                 -- the subrecord's position in the record
    bytes       bytea NOT NULL,
    reason      text NOT NULL                     -- 'no pattern' or 'did not decode'
) PARTITION BY HASH (plugin_id);

DO $$
DECLARE t text; i int;
BEGIN
  FOREACH t IN ARRAY ARRAY['t_subrecord_overflow', 't_subrecord_raw'] LOOP
    FOR i IN 0..15 LOOP
      EXECUTE format('CREATE TABLE skyrim.%I PARTITION OF skyrim.%I FOR VALUES WITH (MODULUS 16, REMAINDER %s)',
                     t || '_p' || lpad(i::text, 2, '0'), t, i);
    END LOOP;
  END LOOP;
END $$;
CREATE INDEX ON skyrim.t_subrecord_overflow (plugin_id, form_key);
CREATE INDEX ON skyrim.t_subrecord_raw (plugin_id, form_key);

------------------------------------------------------------------------------------------------------------------
-- Player-visible text, for full-text search, translation memory and embeddings (search_vector.sql adds those).
-- Each distinct text is stored once per language; text_use says where it appears (a record field of a plain
-- plugin, which is where most mod translations write their text, or a string-table entry of a localized one).
------------------------------------------------------------------------------------------------------------------

-- PostgreSQL text search configuration per language. Languages without a built-in one (polish, czech,
-- ukrainian, chinese, japanese, korean, thai, vietnamese...) use 'simple' plus the trigram index below.
CREATE TABLE skyrim.text_language (
    language    text PRIMARY KEY,                 -- 'english', 'polish', ... as the corpus names them
    ts_config   regconfig NOT NULL DEFAULT 'simple'
);
INSERT INTO skyrim.text_language (language, ts_config) VALUES
    ('english','english'), ('french','french'), ('german','german'), ('italian','italian'), ('spanish','spanish'),
    ('portuguese','portuguese'), ('russian','russian'), ('dutch','dutch'), ('swedish','swedish'),
    ('danish','danish'), ('norwegian','norwegian'), ('finnish','finnish'), ('hungarian','hungarian'),
    ('turkish','turkish'), ('greek','greek'), ('arabic','arabic'), ('indonesian','indonesian'),
    ('romanian','romanian'), ('polish','simple'), ('czech','simple'), ('ukrainian','simple'),
    ('chinese','simple'), ('japanese','simple'), ('korean','simple'), ('thai','simple'), ('vietnamese','simple'),
    ('unknown','simple');

CREATE TABLE skyrim.text (
    text_id     bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    language    text NOT NULL REFERENCES skyrim.text_language,
    ts_config   regconfig NOT NULL,               -- copied from text_language when the row is made
    body        text NOT NULL,
    body_md5    uuid NOT NULL,                    -- md5(body)::uuid: a compact unique key for long texts
    -- full text for bodies up to 200,000 bytes (a tsvector holds at most 1 MB); longer ones only by body / md5
    tsv         tsvector GENERATED ALWAYS AS (CASE WHEN octet_length(body) <= 200000 THEN to_tsvector(ts_config, body) END) STORED,
    UNIQUE (language, body_md5)
);
CREATE INDEX text_tsv ON skyrim.text USING gin (tsv);
CREATE INDEX text_body_trgm ON skyrim.text USING gin (body gin_trgm_ops) WHERE octet_length(body) <= 200000;

-- Where a text appears: a field of a record (field_id, index within the field), or a string-table entry.
CREATE TABLE skyrim.text_use (
    text_id     bigint NOT NULL REFERENCES skyrim.text,
    plugin_id   bigint NOT NULL,
    form_key    bigint NOT NULL,                  -- the record (for a string-table entry: the record that uses it)
    field_id    integer NOT NULL REFERENCES skyrim.ref_field,  -- 'WEAP.FULL', 'BOOK.DESC', 'INFO.NAM1', ...
    idx         integer NOT NULL DEFAULT 0,       -- the n-th occurrence of that field in the record
    from_strings char(1),                         -- 'S'/'D'/'I' when it came from a string table, NULL when inline
    strings_content_id bigint                     -- that string file (skyrim.string_table.content_id)
) PARTITION BY HASH (plugin_id);

DO $$
DECLARE i int;
BEGIN
  FOR i IN 0..15 LOOP
    EXECUTE format('CREATE TABLE skyrim.%I PARTITION OF skyrim.text_use FOR VALUES WITH (MODULUS 16, REMAINDER %s)',
                   'text_use_p' || lpad(i::text, 2, '0'), i);
  END LOOP;
END $$;
CREATE INDEX ON skyrim.text_use (text_id);
CREATE INDEX ON skyrim.text_use (plugin_id, form_key);
CREATE INDEX ON skyrim.text_use (form_key, field_id);

-- A localized plugin's string file (STRINGS / DLSTRINGS / ILSTRINGS): a content of kind 'strings' of its own, found
-- beside a plugin (loose in Strings\, or in its BSAs) and named <plugin>_<language>.<kind>. Its entries are stored
-- once per content however many plugins and archives use it; text_use.strings_content_id says which file a
-- localized plugin's text came from.
CREATE TABLE skyrim.string_table (
    content_id  bigint NOT NULL REFERENCES skyrim.content,
    name_id     integer NOT NULL REFERENCES skyrim.plugin_name,  -- the plugin it was found for
    language    text NOT NULL,                    -- from the file name: 'english', 'polish', ...
    kind        char(1) NOT NULL CHECK (kind IN ('S', 'D', 'I')),
    PRIMARY KEY (content_id, name_id, language)
);
CREATE INDEX ON skyrim.string_table (name_id);

CREATE TABLE skyrim.string_entry (
    content_id  bigint NOT NULL REFERENCES skyrim.content,
    id          bigint NOT NULL,                  -- the string ID
    text_id     bigint NOT NULL REFERENCES skyrim.text,
    PRIMARY KEY (content_id, id)
);
CREATE INDEX ON skyrim.string_entry (text_id);

-- The string files a localized plugin's texts are read from: one row per file, whether or not it gave the plugin a
-- text (an empty ILSTRINGS gives none), so a repeated add knows what it has linked. language / kind: as the file was
-- linked (a file registered under several languages counts once, under its preferred language).
CREATE TABLE skyrim.plugin_strings (
    plugin_id   bigint NOT NULL REFERENCES skyrim.plugin ON DELETE CASCADE,
    content_id  bigint NOT NULL REFERENCES skyrim.content,
    language    text NOT NULL,
    kind        char(1) NOT NULL CHECK (kind IN ('S', 'D', 'I')),
    PRIMARY KEY (plugin_id, content_id)
);
CREATE INDEX ON skyrim.plugin_strings (content_id);

------------------------------------------------------------------------------------------------------------------
-- Nexus facts that public.nexus_dl does not hold (it maps an archive name to mod id, file id, version).
------------------------------------------------------------------------------------------------------------------

CREATE TABLE skyrim.nexus_mod (
    game        text NOT NULL,                    -- as public.nexus_dl.game: 'se', 'le'
    mod_id      integer NOT NULL,
    name text, author text, uploader text, category_id integer, adult boolean,
    language    text,                             -- for translation mods
    translation_of_mod integer,                   -- the original a translation mod names on its page
    created_at timestamptz, updated_at timestamptz,
    status      text,                             -- 'published', 'hidden', 'removed', ...
    fetched_at  timestamptz,
    PRIMARY KEY (game, mod_id)
);

CREATE TABLE skyrim.nexus_file (
    game        text NOT NULL,
    file_id     bigint NOT NULL,
    mod_id      integer NOT NULL,
    name text, version text,
    category    text,                             -- 'main', 'update', 'optional', 'old_version', 'misc', 'archived'
    file_name text, size_bytes bigint, uploaded_at timestamptz, description text, fetched_at timestamptz,
    PRIMARY KEY (game, file_id)
);
CREATE INDEX ON skyrim.nexus_file (game, mod_id);

CREATE TABLE skyrim.nexus_requirement (
    game text NOT NULL, mod_id integer NOT NULL,
    req_game text, req_mod_id integer, req_url text, note text
);
CREATE INDEX ON skyrim.nexus_requirement (game, mod_id);
CREATE INDEX ON skyrim.nexus_requirement (req_game, req_mod_id);

------------------------------------------------------------------------------------------------------------------
-- Views over both: where a content is, as a file on the NAS.
------------------------------------------------------------------------------------------------------------------

-- Every extracted file with its content, archive, mod and path on the share.
CREATE VIEW skyrim.file_location AS
    SELECT fc.content_id, fc.arch_out_id, a.id AS archive_id, a.mod_id, a.file_id, a.version, a.lang,
           p.path || '/' || a.name || '/' || CASE WHEN coalesce(o.rel_path, '') = '' THEN '' ELSE o.rel_path || '/' END
             || o.filename AS share_path,
           fc.data_path_id
    FROM skyrim.file_content fc
    JOIN public.arch_out o ON o.id = fc.arch_out_id
    JOIN public.archives a ON a.id = o.fk_arch
    JOIN public.paths p ON p.id = a.fk_out_path;

-- Every place a content can be found: as an extracted file, or inside a BSA that is an extracted file.
CREATE VIEW skyrim.content_holder AS
    SELECT content_id, arch_out_id, NULL::bigint AS bsa_id, NULL::bigint AS bsa_path_id FROM skyrim.file_content
    UNION ALL
    SELECT bf.content_id, fc.arch_out_id, bf.bsa_id, bf.path_id
    FROM skyrim.bsa_file bf JOIN skyrim.file_content fc ON fc.content_id = bf.bsa_id
    WHERE bf.content_id IS NOT NULL;

-- The versions, in one row whatever the tables hold (SCHEMA_UPGRADE.md rule 1): the structure (schema_version: every
-- component as a JSON object, and core alone), the data (data_version: the current plugin decoder, asset extractor and
-- string file reader), and when the structure last changed.
CREATE OR REPLACE VIEW skyrim.db_version AS
    SELECT (SELECT jsonb_object_agg(component, version) FROM skyrim.schema_version) AS schema,
           (SELECT version FROM skyrim.schema_version WHERE component = 'core') AS core,
           (SELECT version FROM skyrim.data_version WHERE component = 'decoder') AS plugin_decoder,
           (SELECT version FROM skyrim.data_version WHERE component = 'assets') AS asset_extractor,
           (SELECT version FROM skyrim.data_version WHERE component = 'strings') AS strings_reader,
           (SELECT max(applied_at) FROM skyrim.schema_version) AS schema_changed_at;

INSERT INTO skyrim.schema_version (component, version, note) VALUES ('docs', 1, 'skyrim.docs: task -> doc index') ON CONFLICT (component) DO NOTHING;
INSERT INTO skyrim.schema_version (component, version, note) VALUES ('core', 9, 'draft 3, 2026-12-09: schema skyrim in database corpus; 4: file_content.crc; 5: plugin.decoder_version, string_table and string_entry, md5 keys, integer copy_no, tsv up to 200,000 bytes; 6: plugin_strings, t_subrecord_overflow / t_subrecord_raw (the per-type tables come from skqe: component rec); 7: plugin.rec_tables; 8: plugin.is_current, extraction.is_current, extractor.note, data_version, table_status, docs, db_version, stat_mnam, vmad_scripts, nif_ref, hkx_ref, pex_form_ref, pex_lookup; 9: removed, file_content.arch_id, file_content_gone and its trigger (prune-orphans)');
