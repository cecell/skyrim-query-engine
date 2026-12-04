# Skyrim Query Engine (`skqe`)

Reads Skyrim SE plugins (`.esm`, `.esp`, `.esl`) and gives you any field of any record as JSON or
CSV, or a whole load order and every asset file as SQLite databases. It's a command-line tool for
people and for AI assistants, so nobody has to parse plugin bytes by hand.

It only reads: `skqe` never changes a plugin. It decodes every subrecord with a catalog of 2,010
patterns across 134 record types, and it handles compressed records, master-relative FormIDs,
localized strings (loose or in BSAs) and fields whose layout depends on context.

## Download

Get `skqe-<version>.zip` from [Nexus Mods](https://www.nexusmods.com/skyrimspecialedition/mods/198184)
or the [releases page](https://github.com/cecell/skyrim-query-engine/releases), and unzip it
anywhere: its data files are built in. It needs 64-bit Windows 10 or 11 and nothing else.

`skqe.exe` runs in a terminal. Double-clicking it only flashes a window, so open Command Prompt or
PowerShell in its folder.

**Linux:** get `skqe-<version>-linux-x86_64.tar.gz` from the same places, unpack it
(`tar xzf skqe-<version>-linux-x86_64.tar.gz`) and run `./skqe` from its folder (or put the folder on
your PATH). It needs 64-bit Linux with glibc 2.38 or newer (Ubuntu 24.04 and later, current SteamOS and
Arch) and nothing else; to build it yourself, see [BUILDING-LINUX.md](BUILDING-LINUX.md). The commands are the
same; paths in this README written `%LOCALAPPDATA%\skqe\...` are `~/.config/skqe` (settings) and
`~/.local/share/skqe/...` (the dbq state, local databases, your own `search_filters.txt`) there, and
the game's `plugins.txt` is found in its Proton prefix. Plugin, master, strings and asset names are
matched ignoring case, as the game does. skqeedit is Windows-only for now.

## Quick start

Run `skqe help` for an overview and `skqe help <command>` for any command. Then:

```
skqe info Skyrim.esm
skqe fields Skyrim.esm WEAP
skqe export Skyrim.esm --type WEAP --fields EDID,FULL,DATA.damage --csv
```

```
form,type,in,EDID,FULL,DATA.damage
Skyrim.esm:012EB7,WEAP,,IronSword,Iron Sword,7
```

Point it at a plugin in your `Data` folder. Plugins and their strings need to be in the same folder
structure the game uses, so that localized text can be found.

## Accented text

Output is always UTF-8. A plugin's text that isn't valid UTF-8 is read as Windows-1252, what Skyrim's
English text uses. Text in another code page, such as a Russian mod's, reads as the wrong letters.

## How far to trust it

The decoder was checked value for value against an xEdit dump of the 80 Bethesda plugins: 1,251,209
records and 5,763,688 values, with 0 mismatches. That shows it agrees with xEdit, not that it's right.
Further research has since found errors in both, and those corrections are being
applied to the catalog in batches, so some fields called `unknown` or `unused` have a known meaning and
a few layouts are incomplete.

## The `skqe` tool

```
skqe info   <plugin> [--json]              TES4 header facts, masters, record counts by type
skqe fields <plugin> <TYPE> [--names]      which fields that type has, with sub-fields;
                                          --names adds xEdit's name for each
skqe export <plugin> [options]             chosen fields of chosen forms, as JSON or CSV;
                                          several plugins, or every copy across a load order with the winner and
                                          what conflicts: `skqe help export`
skqe diff   <copy> <copy>...               what differs between copies of a plugin, as JSON
skqe dump-strings <plugin>.. [options]     the text of every localized field, as JSON by form and by distinct text
skqe bash-tags <input> [--out tags.csv]    Wrye Bash tags of plugins as a BashTags.csv
skqe invalid-refs [plugin..] [--json]      every reference to a form that doesn't exist, whole load order or
                                          some plugins (from a plugin database)
skqe staging [--manager vortex|mo2]        where Vortex or MO2 keeps this game's mods
skqe search <text> [--all]                 files by name in Data and its BSAs; --all adds staging
skqe settings [set <key> <value>]       skqe's settings: output folder and size limit, diagnostic mode, default build
                                          flags; `--settings <file>` on any command uses another file
    --type WEAP[,ARMO...]                 only these record types
    --form 00012EB7[,Skyrim.esm:012EB7]   only these forms (as stored, or owner:objectID)
    --fields EDID,FULL,DATA.damage        only these fields; omitted or * = all
    --csv | --psv | --json                default json; --psv separates with | and suits long text
    --out <file>
```

A field is a subrecord signature, optionally followed by a dotted path into
its decoded value (`DATA.damage`, `SNAM.Faction`, `CTDA[0].func_idx`).
Subrecords that repeat in a record (factions, leveled list entries,
conditions) come out as a list of their occurrences; `[n]` picks one
(`CTDA[0]`), except where the subrecord's value is itself a list (`KWDA[0]`,
`CNTO[0]`), where it indexes inside the value. Sub-field names are as
`skqe fields` lists them; another case finds the same field.

In the output:
- FormIDs are `Plugin.esm:XXXXXX`: the plugin that owns the form and its
  object ID, not the raw master-relative number.
- Localized names and descriptions are their text, read from the plugin's
  `Strings\` folder, its `.bsa`, or `Skyrim - Interface.bsa` (English).
- Each record says which WRLD / CELL / DIAL it sits in (`in`), and whether it
  is deleted.

```
skqe export Skyrim.esm --type WEAP --fields EDID,FULL,DATA.damage --csv
form,type,in,EDID,FULL,DATA.damage
Skyrim.esm:012EB7,WEAP,,IronSword,Iron Sword,7
```

## `skqe build-db`: a whole load order as one SQLite database

```
skqe build-db --out skyrim.db --data "<Skyrim>\Data" [--load-order plugins.txt | --plugins a.esm,b.esp]
skqe build-db --out mo2.db --data "<Skyrim>\Data" --mo2 <MO2 instance> --profile <name>
```

With `--mo2` it builds what the game sees when Mod Organizer 2 starts it,
without MO2 running: each plugin is read from the highest of Overwrite, the
profile's enabled mods (`modlist.txt`, the first line wins) and the real Data
folder, and the load order is the profile's `plugins.txt`. `skqe_meta.data_source`
records it, and `mo2_instance` / `mo2_profile` let `db sync` and `db watch` resolve the
same virtual Data again. `build-assets --mo2` does the same for every asset file.

Plugins are decoded in parallel and one thread writes. The Bethesda plugins
build in about 20 seconds (640 MB); a 4,883-plugin load order (5.6 million
forms, 19 million field rows, 13 million references) in about 85 seconds
(3.6 GB).

- `plugins`: load order, light slot, header facts, size, mtime, CRC32.
  Masters missing from the load order still get a row, and so does
  `SkyrimSE.exe` for the forms the engine defines itself (PlayerRef...).
- `plugin_masters`
- `forms`: one row per occurrence of every form (the owner and each
  override), with type, EDID, flags, the WRLD / CELL / DIAL it sits in, and
  `is_winner`. `forms.id` (2^40 + plugin_no * 2^24 + the record's index in its
  plugin) identifies the occurrence, also when a plugin holds the same form twice.
- One view per record type (`weap`, `npc_`, `refr`, ...) with a column per
  field (`weap.data_damage`, `npc_.acbs_level`, `weap.full` as text), and
  child views for repeating subrecords and FormID lists (`npc__snam`,
  `lvli_lvlo`, `weap_kwda`); they show `form_key, plugin_no` (and `idx`) as ever.
  The rows are in the physical tables `t_<name>` (`st_tables.data_table`): a
  type table is keyed by `forms.id` (`id`), a child table by `(form_id, idx)`
  (WITHOUT ROWID), the TES4 header by `plugin_no`; nothing else is indexed. Table names keep all 4 characters of the
  record type (`NPC_` is `npc_`). Generated from the pattern catalog, so every
  record type has the same tables in every build. `winning_<type>` views.
  `st_record_types` lists every record type; `skqe_version` says who built
  the database and its `ddl_version` / `dml_version`.
- `strings`: every localized string of every plugin.
- `form_refs`: the xref, one row per FormID inside a record wherever it sits
  (columns, child tables, nested JSON), a view over `t_form_refs(form_id, n,
  ref_key, path_id)`, which is clustered by form (what a form references) and
  indexed by `ref_key` (what references a form). Views `winning_refs` (references the load
  order ends up with) and `dangling_refs` (references to forms nobody defines).
  A `COED` whose owner is an `NPC_` (in any plugin of the load order; the last copy in load order decides) adds a
  row for its +4, the Global (path `COED.global_variable_or_rank`), unless +4 is 0 or -1 ("none"); the column
  keeps the number as stored.
- `st_tables` / `st_columns`: the data dictionary (what each column is,
  which subrecord and path it comes from, what a key refers to, notes such
  as how to read a BLOB).
- `form_names` with full-text indexes `fts_names` (words, prefixes) and
  `fts_names_tri` (substrings): search every form occurrence by editor ID or
  name. An extra, on by default: `--skip fts_names` leaves it out,
  `skqe db add fts_names` adds it later.
- Plugin facts (extras, each on by default, `--skip` any): `plugin_facts`
  holds per plugin the master form count and ESLable verdict, deleted
  placed objects and navmeshes, missing masters (view `missing_masters`) and
  invalid references. `invalid_refs` lists every reference to a form no
  plugin defines; the plugin count keeps only those held by a form another
  form references, since most others sit in leftovers nothing uses.
- Every index is optional: each is an extra (`idx_forms_key`,
  `idx_refs_to`, ...), on by default, `--skip` to leave it
  out and `skqe db add` to build it later. On a 192-plugin load order the
  indexes are 29% of the file (about 320 MB of 1.16 GB) and about 10 s of
  build time; without them a lookup scans its table (about 100 ms instead of
  under 1 ms at 2.3M forms).
- `asset_refs`: every file a form names (models, textures, sounds, music,
  VMAD scripts as `scripts\<name>.pex`), normalized exactly like
  `assets.db` paths, so `ATTACH 'assets.db'` and join on `path` to find a
  form's files or a file's users. On a 192-plugin load order: 150,946
  references from 141 fields; 95-99.9% resolve to existing files (sound
  fields name `.wav`, the game also plays `.xwm` / `.fuz`).
- Lookup tables carried forward from the old database (`ut_*`, shipped as
  `data/ut_reference.sql`, regenerated by `tools/import_ut_tables.py` from
  `data/ut_kind_names.csv` and the list corrections in `data/ut_value_fixes.csv`):
  condition functions, enum and flag kinds with their values, data types,
  stored formats, display transforms, and `ut_field_links` (which field of
  which record type used which list). `st_columns.flag_kind` / `enum_kind`
  bind columns to them, by those links first and then by name (on the 5
  masters + USSEP: 119 flag columns, 85 value columns);
  `record_flags_v` / `form_flag_names_v` name record header flags. Flag and
  enum kinds (`ut_flag_kinds`, `ut_enum_kinds`, bound by `st_columns.flag_kind` /
  `enum_kind`) are named `{rt}_{fs}` (flag sets), `{rt}_{fs}_{field}` (enumerations)
  and `{rt}_head` (record header flags), with all 4 characters of each signature
  (`npc__acbs`, `spel_spit_cast_type`); generic sets keep generic names (`ctda_run_on`);
  `conditions_v` lists every condition with its function's name.
  `skqe export --labels` puts the same names beside the values in its JSON.
- `plugin_facts_v`: the shell extension's columns per plugin by name (master
  forms, ESLable, deleted, ITM, dirty, missing masters, invalid references).
- `skqe db drop <extra>` removes a built extra (drops an index, empties a fact
  table); `skqe db add` builds it again. Predesigned indexes ship off by
  default for queries that need them: `idx_ref_base` (references by their
  base object: 221 ms -> 5 ms on a 192-plugin load order) and
  `idx_persistent_type` (persistent forms by type).
- ITM records (`itm_forms`, `plugin_facts.itm`): an extra that is off by
  default (`--with itm`), since it reads every plugin and its masters.
  Compared the way xEdit's Quick Auto Clean does, without its known false
  positives (an added INFO PNAM or a DIAL subtype fix is a real change).
- Raw byte runs are stored as BLOBs (`kind` = `bytes`); `SELECT hex(col)`
  gives the hex text `skqe export` shows. Inside JSON values they stay hex text.
- `subrecord_overflow` / `subrecord_raw`: whatever did not fit, so nothing
  is lost silently.
- Views `forms_v` (readable `Skyrim.esm:012EB7` keys, in-game FormIDs) and
  `winning_forms`.

- `tes4`, `tes4_mast`, `tes4_onam`: each plugin's header record (HEDR,
  author, masters, the overridden-forms list ONAM). `tes4.form_version`, the
  last column, is the form version from the record header (44 = saved by an SE
  tool, 43 = LE).

Optional modules hold the bulky geometry. Their tables exist in every build
and stay empty until the module is built:

| Module | What | Bethesda plugins |
|---|---|---|
| `navmesh` | NAVM geometry (vertices, triangles, edge and door links), NAVI | ~0.5 GB |
| `landscape` | LAND terrain (heights, normals, colours, texture layers), CELL/WRLD height maps, occlusion, LOD offsets | ~1.5 GB |
| `wrld_large_refs` | WRLD.RNAM large-reference lists | small |

```
skqe build-db ... --with navmesh,landscape       build them with the core
skqe db add navmesh --db skyrim.db               or add one later
```

`db add` re-reads only that module's subrecords, fills only its tables (plus
xref rows), runs in one transaction, and refuses if a plugin changed since the
build. Building with `--with` and adding later give identical databases.

The tables were checked cell for cell against `skqe export` on 21 record
types of Skyrim.esm and Dawnguard.esm (12.8 million values, 0 mismatches).

Every form has one integer key, `form_key = owner plugin_no * 16777216 +
object ID`, computed from the bytes. It is the same whichever plugin a
reference is read from, so joins are plain integer joins. plugin_no is a stable id, not a position: after a `db sync` it no longer
follows load order (`plugins.load_order` does). `skqe build-db
--help` has the details.

### Keeping a plugin database up to date (`db sync`)

```
skqe db sync --db skyrim.db [--data D] [--load-order plugins.txt | --plugins a,b,..]
             [--dry-run] [--no-rebuild] [--max-share pct] [--analyze] [--json] [--threads n]
skqe db compare a.db b.db
```

Updates the database in place instead of building it again, in one
transaction (a failure leaves it as it was). By default it uses the Data
folder and load order the database was built from. It reads every plugin's
header and compares size and write time (and, for localized plugins, their
strings files, loose or in a BSA; a write time alone is settled by CRC). Then
only added and changed plugins are decoded, removed and changed plugins' rows
are deleted through the key indexes, and derived data is recomputed only where
it can change: winners of the touched forms and of plugins that moved,
`fts_names`, `asset_refs`, the plugin facts, `invalid_refs`, `itm` and the
rebuild data when built. A master whose light flag changed re-keys its
dependents, so they are decoded again too.

The result holds what a fresh build of the same inputs holds, apart from
plugin numbers, row ids, timestamps and ANALYZE statistics; `skqe db compare`
checks exactly that (every table; plugin numbers, form keys, field paths and
FormIDs inside JSON and union columns compared by what they name). A plugin
keeps its `plugin_no` for as long as the database has it, and a new plugin
gets the next free number, so after a sync `plugin_no` order is not load
order: use `plugins.load_order`.

It builds fresh instead, and says why, when that is faster or sync can't
compare: the change touches more than 35% of the load order's bytes, the
schema, catalog or Data folder differ, an index sync relies on was dropped, or
a form that a COED names as its owner changed record type (`--no-rebuild`
makes those an error, `--dry-run` only reports). An asset database given to
`db sync` is synced as `assets sync` does it.

On a 2,734-plugin load order (4.98 million forms, 3.4 GB; a fresh build takes
118 s): nothing changed 1.4 s, 20 plugins moved 1.2 s, 3 plugins added, 3
removed and 5 moved 3.6 s, two large plugins (62,000 forms) removed 7.6 s,
152 plugins (a quarter of the bytes, 940,000 forms) removed 45 s. Each synced
database compared equal to a fresh build (718 tables, 33 million rows).

### Keeping databases current while skqe runs (`db watch`)

```
skqe db watch --db skyrim.db [--db assets.db] [--auto | --ask] [--quiet-ms 3000]
skqe db watch --set-mode auto|ask
```

Watches the folders the databases were built from (read-only): Data, the
load-order file, `Skyrim.ccc`, and for an asset database every staging or MO2
folder. A burst of changes (a mod manager deploying thousands of files, the
game rewriting `plugins.txt` at launch) counts once: it waits until the
folders have been quiet for `--quiet-ms` and no changed file is still open for
writing, then prints what changed and syncs, or asks first (`--auto` /
`--ask`; without either it uses the saved choice in
`%LOCALAPPDATA%\skqe\settings.json`, asking for it the first time).
`plugins.txt` rewritten with the same lines is no change; a folder whose
change notices overflow is reported as "look again", and the sync finds what
changed. A plugin database ignores files it doesn't read (meshes, textures).

The engine is library code (`src/db_watch.h`: `DbWatcher` with a "changes
pending" callback and `Sync`) for the dbq console and other hosts. On a
scratch load order, an edited plugin is reported 0.41 s after the write with a
0.4 s quiet period and synced in 0.1 s; 3,000 files written over 2.3 s give one
report 0.9 s after the last.

## Snapshots, settings and the stats file

`build-db` (a *plugin* database) and `build-assets` (an *assets* database) can name their files, share one timestamp
and keep the folder they write to within a size limit.

### Standard file names

With no `--out` (the file goes to the `output.dir` setting) or an `--out` that is an existing folder, the file is
named `<stamp>_<kind>[_<desc>].db`:

```
2026-11-23_141500_plugin.db
2026-11-23_141500_assets.db
2026-11-23_141500_plugin_before-patch.db
```

The stamp is `YYYY-MM-DD_HHMMSS`, local time when the build started; the kind is `plugin` or `assets`; the
description comes from `--desc <text>` (lowercased, spaces become `-`, only `a-z 0-9 -` kept, at most 40 characters)
and is left out of a normal build. An `--out` that is a file path works as it always did.

**One stamp for a pair.** `--stamp <YYYY-MM-DD_HHMMSS>` (or the environment variable `SKQE_BUILD_STAMP`; the flag
wins) uses that stamp instead of the current time. A script that builds the plugin and the assets database gives both
the same stamp, so the two databases and their stats files sort together. A malformed stamp is refused.

### Diagnostic mode and the stats file

With `diagnostic` on (the setting, or `--diagnostic` for one run; `--no-diagnostic` turns it off for one run) each
build writes a short text file beside the database, with its name and `.txt`: the file name, kind and stamp; skqe's
version and git commit; the command line; the settings file used; the Data folder and load order file with the
plugin count (plugin database) or the roots, archives and files counts (assets database); the threads; the total build
time and the time of each phase; the file size; `# tables` (every table with its row count, sorted by name, then the
total); `# indexes`; what was moved to the Recycle Bin; and the comments given with `--comment "<text>"` (repeatable).
The counts are read from the finished database with one read connection. The plugin and the assets database each get
their own file. Progress lines still print to stderr as always; there is no other profiling output in the builders.

### Size limit of the output folder

`output.max_gb` limits the size of the `output.dir` folder. After a build, when the folder (all its files) is over the
limit, the oldest snapshot *sets* are moved to the Recycle Bin until it fits. A set is every file sharing a stamp:
the plugin database, the assets database and their `.txt` files. The set just written and the newest set in the
folder are never removed, and only files with a standard name are ever candidates (plus the `<stamp>_*.db.building` /
`.early` temp files an interrupted build left, once they are over an hour old and not in use: they go with their
set, and are listed on stderr and in the stats file, which also says how many bytes of the folder skqe never removes:
other names, subfolders, young temp files). Removal is the shell's undoable delete, never a permanent one: a file
the Recycle Bin cannot take (no bin on that drive, the bin set to delete at once, or a file bigger than the bin's
size limit, which Windows would delete for good; also the `NoRecycleFiles` policy, and a path over about 250
characters) is left alone, a warning is printed and the pruning stops. What was
moved is reported on stderr and in the stats file.

### Settings: `skqe settings` and `--settings`

```
skqe settings                       every key, its value and what it means
skqe settings get <key>
skqe settings set <key> <value>     a bad value is refused
skqe settings unset <key>
skqe <any command> --settings <file>   use that settings file instead of the default
```

The default file is `%LOCALAPPDATA%\skqe\settings.json` (`SKQE_SETTINGS_DIR`: another folder). A number or
`true` / `false` written by hand is read as its text (`20` as `"20"`, `true` as `on`).
`--settings` and `SKQE_SETTINGS_DIR` move the settings file only: the dbq state (question history, the databases
`skqe db use` remembers, `build.log`) is in `%LOCALAPPDATA%\skqe\dbq` or in the folder `SKQE_DBQ_STATE` names, and
`skqe db build --in local` writes to `%LOCALAPPDATA%\skqe\db`. A flag on the command
line always beats a key; a key beats the built-in default.

| key | meaning |
| --- | --- |
| `output.dir` | the folder builds go to when `--out` is not given |
| `output.max_gb` | the size limit of that folder, in GB (fractions ok; 0 or unset: no limit) |
| `diagnostic` | `on` or `off` (default off): the stats file |
| `build.data` | `--data` of `build-db` and `build-assets` |
| `build.load_order` | `--load-order` of both (`--plugins` on the command line leaves it unused) |
| `build.threads` | `--threads` of both |
| `build.mo2`, `build.profile` | `--mo2`, `--profile` of both. `build-db` leaves them unused when `--mo2`, `--profile`, `--load-order` or `--plugins` is on the command line, `build-assets` when `--staging` or `--mo2` is; with `--mo2` on the command line the profile's `plugins.txt` beats `build.load_order` in both |
| `build.staging`, `build.manager` | `--staging`, `--manager` of `build-assets` |
| `watch.mode` | `db watch`: `auto` or `ask` |

## `skqe bash-tags`: Wrye Bash tags as a CSV

```
skqe bash-tags <plugin | list.txt | a.esp;b.esp> [--data <Data>] [--load-order plugins.txt] [--out tags.csv]
               [--tags-compat analyzer] [--all-plugins] [--threads N]
```

Writes the Wrye Bash tags of plugins (`Names`, `Stats`, `Delev`, `C.Water` ...), worked out from their
records, as a `BashTags.csv`: the columns `"Plugin","Bash Tags"`, one row per plugin that has tags, the
tags in one quoted cell. It only reads. It is a thin wrapper over the tag engine of `skqeedit profile`
(same code, same tag table `data/bash_tags.csv`, same writer), so `skqeedit profile --no-itm
--bash-tags-csv` and this command write the same bytes.

The input is a plugin, a `.txt` anywhere in plugins.txt layout (`*` = active, `#` comments; its active
plugins are tagged, all of them with `--all-plugins`; its lines are plugin names found in the Data folder,
or paths; it is also the load order unless `--load-order` is given), or a `;`-separated list of plugins
(paths or names). The copy of a record a plugin overrides is the last one in the load order among its
masters: `--load-order`, else the input `.txt`, else the game's own plugins.txt (5 vanilla masters,
`Skyrim.ccc`, plugins.txt, as `build-db` reads it). Plugins of one name in different folders are fine by
path; a name that the same input also lists by path as another file is refused as ambiguous. Data
folders are never written (`--out` is refused in a game folder). `--tags-compat analyzer` uses the rules
of the earlier analyzer (`data/bash_tags_analyzer.csv`) instead. `skqe bash-tags --help` has the details;
`skqe --bash-tags ...` is the same command.

## `skqe dump-strings`: the text of a plugin, to translate or normalize

```
skqe dump-strings <plugin> [<plugin>...] [--out-dir <folder>] [--similarity 0.95] [--language english]
                  [--no-by-form] [--no-by-string] [--no-forms] [--no-similar] [--name <base>] [--threads N]
```

Writes the text of every localized field (names, descriptions, dialogue lines, messages, quest log entries...) of
the plugins you name. The fields are `data/localized_fields.csv`: 83 `RECORD.SIGNATURE` paths on 53 record types,
each with the string table it reads. Every string of the 80 Bethesda plugins' tables (all 9 languages) is reached
by one of them, except a few orphans the Creation Kit left in the tables (`lstring_audit` checks this). A localized plugin's text is read from its
`.STRINGS` / `.DLSTRINGS` / `.ILSTRINGS` tables (loose or in its archive); a plugin with the text written into it is
read as it is. Two files go to `--out-dir` (default: next to the first plugin), named after the first plugin:

- `<name>.strings_by_form.json`: `{"Skyrim.esm:0136C0": {"type": "INFO", "edid": "", "fields": {"INFO.NAM1[0]": "..."}}}`,
  one entry per form that has a text, one key per field (`[N]` when the record has the field more than once);
  empty texts are left out.
- `<name>.strings.json`: each distinct text once, `{"1": {"text": "...", "forms": [{"form": "...", "field": "..."}],
  "similar": [7, 40]}}`. Numbers run 1, 2, 3... in first-seen order (plugins in the order given, records in file order);
  0 is never used. `similar` lists the other texts that are at least `--similarity` like it (1 - Levenshtein distance /
  the longer length, in characters, capitals count; default 0.95). The search only compares texts whose lengths allow
  the ratio and passes them through a cheap character-count filter first, on up to 16 threads: Skyrim.esm's 56,000
  distinct texts take a fraction of a second.

`--no-by-form` leaves out the first file, `--no-by-string` the second, `--no-forms` and `--no-similar` their parts of it.
Leaving out both files is refused; with both parts left out the second file is the plain numbered list of texts.
`skqe dump-strings --help` has the details.

## `skqe invalid-refs`: references to forms that don't exist

```
skqe invalid-refs [plugin..] [--plugin a.esp;b.esp] [--db <plugins.db>] [--json | --csv] [--summary]
                  [--used-only] [--include-engine-ids] [--out <file>]
```

Lists every reference to a form that doesn't exist: a FormID in a record that names no form of the load
order. Each one has the plugin and record holding it (`Owner.esm:XXXXXX`, type, editor ID), the field, the
FormID it names, and why it is invalid: `missing_master` (that FormID's plugin is a master that isn't
loaded) or `undefined` (the plugin is loaded but has no record with that ID, and no other plugin adds
one). With no plugins named it covers the whole load order; plugins given as arguments or with
`--plugin` (`;` separates several) keep only the references their records hold.

It reads a plugin database (the `invalid_refs` module of `build-db`, built by default): `--db`, else the
one `skqe dbq` remembers (`skqe db use`), else the newest plugin snapshot in the output folder. It says
which one, and notes when the load order changed after that build (`skqe db sync` brings it up to
date). `--json` writes one object (`database`, `built_at`, `stale`, `plugin_filter`, `total`, `plugins`
with a count each, `refs`); `--csv` one row per reference; `--summary` only the counts per plugin.
`--used-only` keeps the references held by records something else references (the number
`plugin_facts.invalid_refs` keeps; the rest are leftovers nothing uses). References to Skyrim.esm object
IDs below `000800`, the engine's own forms, are left out unless `--include-engine-ids`. It only reads.

## `skqe corpus`: which mods touch a cell or a form

A mod collection (one subfolder per mod, the same plugin name in many copies, no load order) can't go into
`build-db`, which models one load order and holds one plugin per name. `skqe corpus build` indexes every
.esp/.esm/.esl under a folder, every copy keyed by its path, and only what the "who touches X" questions need:
every record's header (type, FormID as owner + object ID, flags, the WRLD / CELL / DIAL it sits in, new or
override), each CELL's EditorID, world and grid, each WRLD's EditorID, and the position of placed refs in a
world's persistent cell. It reads only, uses all cores (at most 16) with one writer, and a plugin it can't read
gets a row with its error.

```
skqe corpus build --in D:\mods\plugins --out corpus.db --reference "C:\...\Skyrim Special Edition\Data"
skqe corpus cell WhiterunExterior01 --db corpus.db                 # REFRs, by default
skqe corpus cell Skyrim.esm:00961B --db corpus.db --type NAVM --summary
skqe corpus cell 0000961B --db corpus.db --type placed --csv
skqe corpus who Skyrim.esm:01A26F --db corpus.db
```

- `mod_id` is the first folder under `--in`. Owners are resolved per plugin by its own master list, so the same
  form has the same key in every copy.
- Persistent refs in an exterior world sit in the world's persistent CELL, not the grid cell they stand in.
  Each one is mapped by its position to grid (floor(x/4096), floor(y/4096)) of its world, then to that grid's
  CELL (by XCLC), and a cell query includes it, marked "by position".
- `--reference <Data>` also indexes the five Bethesda masters and the Creation Club plugins `Skyrim.ccc` lists,
  as reference rows: they place the vanilla grid cells. Queries leave them out unless `--with-reference`.
- `--type`: REFR by default; `placed` is REFR, ACHR, PGRE, PHZD, PMIS, PARW, PBAR, PBEA, PCON, PFLA; any type
  works. A cell is `Plugin.esm:XXXXXX`, an 8-digit FormID read by the vanilla order (00 Skyrim to 04
  Dragonborn), or an EditorID. Text, `--json` and `--csv`; `--summary` gives one row per plugin copy.
- The tables (`plugins`, `owners`, `records`, `cells`, `worlds`, `ref_pos`, `grid_cells`, and the
  `records_named` / `cells_named` views) are plain SQLite with integer keys, so they load into another
  database as they are. `skqe help corpus` lists their columns.

`skqe corpus build --full` is the complete dump: every field of every record of every copy, decoded by
build-db's own engine into build-db's tables (forms, the per-type and child tables with every optional module,
form_refs, strings, subrecord_raw, form_names and full-text search, asset_refs, the data dictionary). What a
corpus changes: every copy is its own `plugins` row (`mod_id`, `rel_path`, `is_reference`); form owners are
names (`owner_names`; form_key = name_no * 2^24 + object ID, always 24 bits), so every copy that edits a form
shares its key; no winners and none of the load-order extras; persistent refs go through `ref_cells`. `cell` and
`who` read either kind of database (`--explain` shows the query plan); `--sample N` builds N copies spread over
the corpus, to estimate a full run.

## `skqe staging`: where the mods are

Finds the folder Vortex or Mod Organizer 2 keeps this game's mods in, and only reads. For Vortex it uses
the `stagingPath` in `Data\vortex.deployment.json`, so a moved staging folder is found. For MO2 it checks
global instances and portable ones named in `nxmhandler.ini`, and follows custom folders in
`ModOrganizer.ini`. If both manage the game, Vortex wins when it has files deployed. `skqe build-assets
--staging auto` uses the same search.

To set the folders yourself, `skqe staging --set-data <folder>` and `--set-staging <folder>` save them for
every later command, and they beat detection. `--show` lists them and `--clear` forgets them.

## `skqe search`: find a file, including inside BSAs

```
skqe search "iron*.dds"
skqe search barenziah --all
skqe search "armor\iron*.dds" --json
skqe search "armor/iron.*_[nm]\.dds$" --regex
```

Case never matters. Plain text matches anywhere in the path, folders included. A wildcard matches the file name,
or if it has a folder in it, the path from any folder down. `--regex` searches the whole path and takes `/`
between folders.

It searches `Data` and the BSAs in it by default. `--all` adds the staging folder. Each path is listed once
with its distinct copies, so a file hardlinked between `Data` and a mod shows as one copy found in both.
Separate files with the same contents stay separate.

`--winner` looks only in `Data` and returns the one copy of each path the game uses: the loose file, else the
copy in the last-loaded archive. A path found only in archives the game doesn't load isn't listed.

Each kind of file is looked for only in its usual folders: `.dds` in `textures`, `.pex` in `scripts`, plugins
directly in `Data`. A search for one kind of file, like `*.dds`, then walks only those folders. A kind with no
rule is searched for everywhere. `--anywhere` ignores the rules, and `--bsa-only` searches only inside BSAs,
also ignoring them. The rules are in `search_filters.txt` next to `skqe.exe`. To change them, copy it to
`%LOCALAPPDATA%\skqe\search_filters.txt` and edit the copy.

## `skqe build-assets`: every asset file as one SQLite database

```
skqe build-assets --out assets.db --data "<Skyrim>\Data"
                 [--staging <root> | --mo2 <instance> --profile <name>]
                 [--load-order plugins.txt] [--hash] [--skip e,..] [--threads n] [--quiet]
```

Catalogues every file under the Data folder and every mod staging folder,
and every file packed in their BSAs, in its own database (ATTACH it to a
build-db database; join on `paths.path` and plugin names). Folders are walked
from directory listings with their NTFS file IDs (no file is opened for
that), headers are read by a thread pool, largest work first, and one thread
writes. Data and staging folders are only read.

- `roots`: the Data folder, each staging subfolder (Vortex recognised), MO2
  mod folders (enabled, priority from modlist.txt) and overwrite, with a
  file count / total size / newest mtime fingerprint.
- `paths`: every normalized relative path once (lower case, backslashes,
  relative to Data), with dir, name, ext and kind.
- `files`: every copy of every file, loose or packed (`archive_id`), with
  size, packed size, mtime, `in_data`, `is_winner`, optional SHA-256,
  `error` (why the file or its header could not be read) and, for loose
  files, `file_ref` (NTFS file ID) and `write_time` (100 ns), which `assets
  sync` compares.
- `archives`: per BSA, its header facts and whether, why (`ini` / `plugin`)
  and in which order (`load_rank`) the game loads it.
- Header facts, loose and packed alike: `dds`, `tga`, `nif` (with vertex and
  triangle counts, skin-partition strips), `audio` (with a FUZ's lip units),
  `lip`, `hkx` (Havok version, pointer size = LE / SE, content kind,
  animation duration / frames / tracks, and counts of annotations,
  behaviour events and variables, clip animations and a character's
  animations) and `hkx_names` (each of those names: annotations with their
  times, variables with their types, object classes) (all from
  [beth-asset-metadata](https://github.com/cecell/beth-asset-metadata)),
  `pex` (script and parent), `tri` / `tri_morphs` (FaceGen and BodySlide
  morph names); `voice` and `facegen` from their path conventions (plugin +
  object id). `nif.game` follows Cathedral Assets Optimizer's rule, never
  the BS version. assets.db schema version 6.
- Extras, on by default (`--skip` leaves them out): `nif_textures` (every
  texture path a mesh expects, `path_id` NULL when no such file exists) and
  the indexes `files_path`, `files_root`, `files_archive`, `paths_kind`,
  `paths_name` (a file by its name alone) and `nif_textures_path` (which
  meshes use a texture).
- Views `winning_files` and `conflicts`; `st_tables` / `st_columns`.

Winners: a staging file that is the same physical file as the Data file at
its path (a hardlink) is stored once, with its staging root, `in_data = 1`;
Data-only files keep the Data root. A loose `in_data` copy wins; otherwise
the copy in the loaded archive with the highest `load_rank` (archives in
the Skyrim.ini / SkyrimCustom.ini archive lists first, then
`<Plugin>.bsa` / `<Plugin> - Textures.bsa` of active plugins in load order).
With MO2 and nothing deployed, the virtual Data (enabled mods by priority,
overwrite highest, real Data lowest) decides `in_data`.

The real Data folder (870,401 loose files, 892 BSAs, 1.53 million rows)
builds in about 100 seconds (1.3 GB).

### Keeping an asset database up to date (`assets sync`)

```
skqe assets sync --db assets.db [--data D] [--staging <root>|auto | --mo2 I --profile P]
                 [--load-order plugins.txt] [--threads n] [--dry-run] [--no-rebuild] [--quiet]
skqe assets compare a.db b.db
```

Updates the database in place instead of building it again. By default it
uses the inputs the database was built from (Data, staging or MO2, the
load-order file, `--hash`, skipped extras: all recorded in `skqe_meta`).
It walks every root as the build does and compares each loose file with its
row by path, size, mtime, NTFS file ID and write time. Only new and changed
files are read (a changed BSA: all its packed files); gone files are
deleted with their detail rows. `in_data` (hardlinks: a Vortex deploy or
purge), the archive load plan (plugins.txt, Skyrim.ccc, the ini archive
lists), `is_winner`, `nif_textures.path_id`, `roots` and the counts are
recomputed. One transaction: a failure leaves the database as it was.
The result equals a fresh build of the same inputs apart from row ids,
timestamps and ANALYZE statistics; `skqe assets compare` checks exactly that
(every table, ids mapped to paths and roots).

It builds fresh into the same file instead, and says why, when more than
half the reads would have to be redone, when the schema version differs, or
when the database was built by an older skqe without file stamps
(`--no-rebuild` makes those an error; `--dry-run` only reports the plan).

On the real Data folder above (874k loose files, 831 BSAs, 1.53 million rows;
a fresh build takes 143 s): a sync with nothing changed takes 2.4 s (the
walk is 0.8 s), a plugins.txt reorder that re-ranks 409 archives 7.6 s, and
adding a 1,926-file mod with a BSA to a staging folder 5.6 s. Each compared
equal to a fresh build.

## `skqe dbq`: ask a database in plain English

```
skqe db use plugins.db assets.db        remember the database(s), once
skqe dbq                                the interactive console
skqe dbq "which meshes use femalehead.dds"
skqe dbq --next                         the next 10
skqe dbq "only the ones in bsas"        narrow the last question
skqe dbq "how many"
skqe dbq "same for malehead.dds"
skqe dbq --list                         every question it knows
```

You don't need to know the tables. `dbq` reads the question, finds the names
in it (files, paths, plugins, `Plugin.esm:XXXXXX`, 8-digit load-order FormIDs,
editor IDs, display names), picks the question it matches and runs that
question's tested SQL template, read-only. It never writes SQL of its own.
Each answer starts with how it read the question
(`● meshes using texture "femalehead.dds"`), so a misreading shows at once.
When a name matches several things it asks (or, for a record name like
"Lydia", uses the NPC and lists the hair part and others to pick by number).

The questions cover every column and details pane of the
[WHAM](https://github.com/cecell/wham-asset-manager) shell extension
(plugins, BSAs, meshes, textures, sounds, animations, scripts) and what the
other skqe commands return: a plugin's header, masters, dependents and record
counts; every copy of a record with the winner, the fields that differ
between copies, one field across copies; references to and from a record;
the files a record names and which of them the game can't find; textures a
mesh needs and which are missing; loose files that override archives, and more.
`skqe dbq --list` shows them all with an example each.

The console keeps follow-ups and paging (Enter for the next page, a number
to pick a choice, `/sql` to see the SQL, `/csv` and `/json` for the whole
answer, `/good` and `/bad` to mark an answer). Scripts use
`skqe dbq "..." --db x.db --json` (no state).

Teach it your own words at the prompt, in plain English or exactly with keys:

```
teach women = female                          a word for a word or value it knows
draw a connection between "person", "actor" -> NPC_
teach greatsword = type:WEAP kywd:WeapTypeGreatsword
teach shieldmaidens = race:nord sex:female    (race: and sex: alone mean NPC_)
teach iron gear = type:WEAP,ARMO material:iron
teach pack = word:archive
```

Keys: `type:` (record codes or a type word), `kywd:` (`kywd:A,B` = A or B;
`kywd:A kywd:B` = both), `name:` (name or editor ID contains; quote text with
spaces), `sex:`, `race:`, `material:`, and `word:` on its own. Taught words are
saved in `%LOCALAPPDATA%\skqe\dbq\taught.json` (edit or delete entries there
to forget them). `/what <word>` (or `skqe dbq --what <word>`) shows what a
word means to it, in the same `key:value` form, and whether it is built in or
taught.

Every question is saved, with how it was read, in
`%LOCALAPPDATA%\skqe\dbq\history.jsonl`, so the wording can be tuned from
real questions. Nothing leaves your PC. `skqe dbq --selftest` runs every
question family's tests against the databases. The families are
`dbq_families.json` next to skqe.exe (built into releases).

## `skqeedit`: writing and editing plugins

`skqeedit` isn't in the release zip yet; build it from source.

`skqe` only reads. `skqeedit` is a separate exe and library (`skqe_edit`, not linked
by anything that links `skqe`) that writes `.esm`, `.esp` and `.esl`.

**Bytes are the truth.** A plugin is a tree over its original bytes. Nothing is
rebuilt from decoded values: an unedited group or record is copied from the input,
compressed ones included, and an edit changes the smallest run of bytes. So what a
Creation Kit save loses (`REFR.XLOC` lock counts, `WRLD.OFST`, `RNAM`, `NAM0`/`NAM9`,
`TES4.ONAM`, `XCLW` fractions) can't be lost here: there is no code path that rewrites them.

```
skqeedit set X.esp --form X.esp:000800 --field DATA.damage --value 9 --out Y.esp
skqeedit apply X.esp --ops ops.json --out Y.esp        a list of ops; the first failure saves nothing
skqeedit apply X.esp --ops ops.json --dry-run
skqeedit show X.esp --form X.esp:000800                every value: path, byte offset, size
skqeedit describe X.esp --form X.esp:000800 [--field DATA.damage]   what each value is, holds and takes
skqeedit describe --type NPC_ --field ACBS.flags      the same from the catalogue alone
skqeedit why X.esp --form X.esp:000801 [--data D] [--load-order P | --db x.db] [--json]   why a reference must be persistent
skqeedit edit X.esp --form X.esp:000800 [--data D]     a terminal menu over one record (below)
skqeedit ops                                           the ops and their arguments
skqeedit tree X.esp                                    groups and record headers, one line each
```

A compact reference for scripts and assistants (ops, the one input syntax of each value kind, error codes,
`describe`): [SKQEEDIT_REFERENCE.md](SKQEEDIT_REFERENCE.md).

**Persistence.** `skqeedit why X.esp --form F` lists every reason the Creation Kit has to keep a placed reference
persistent (its base object, its own data, and every form that points at it, searched in the plugin and its masters,
or the load order with `--load-order`, or a `skqe build-db` database with `--db`), each with a short reason,
numbered steps that explain it and the fix; or "no reason found" and what was searched. `--json` gives the shape
documented in [SKQEEDIT_REFERENCE.md](SKQEEDIT_REFERENCE.md). Ops ask two questions through `confirm`:
`persistence_needed` (clearing Persistent on a reference that has a reason; `force` does not pass it) and `make_persistent` (a field now points
at a temporary reference: confirmed, it is made persistent); both carry the reasons in the result. `check` reports a
temporary reference with a reason (one rule per reason id, P-001 to P-062), a persistent exterior reference where no
cell has land in a world that has land (P-090) and, at `--validation info`, a persistent reference with no reason (P-091). The reasons' texts
are `persistence_reasons.csv` next to the exe.

**The edit menu.** `skqeedit edit X.esp --form F` shows one record's values numbered 1..N, grouped by subrecord. Type
a number and Enter: an enum lists its options (the current one marked), flags a `[x]` / `[ ]` list to toggle, any
other value a prompt with its valid range; a bad value is refused with the reason and asked again. Every change is
a `set` op, as `apply` runs it. A question such as `cell_crossing` offers Yes / No, each also as "don't show this
again" (`/prompts` lists and resets those). `/save <file>` (never into a game Data folder; onto the input only with
`--overwrite`), `/undo`, `/diff`, `/check`, `/ops [file]` (the session as an op list for `apply`), `/find <question>`
(asks `skqe dbq`, opens a row), `/help`, `/exit`. `--ascii` and `--no-color` as in `skqe dbq`; redirected, it reads
a script of inputs and prints plain text; a script stops at the first refusal unless `--keep-going`. Details: the
reference's last section.

Ops: `set`, `add-sub`, `remove-sub`, `add-item`, `remove-item`, `add-record`,
`copy-as-override`, `copy-as-new`, `duplicate`, `change-formid`, `delete-record`, `remove-override`, `add-master`,
`remove-master`, `clean-masters`, `sort-masters`, `set-flags`, `move-ref`, `set-header`, `refresh-header`, `regenerate`, `rebuild-onam`,
`apply-map`, `compact-light`, `renumber`, `upgrade-le`, `localize`, `delocalize`, `add-condition`, `move-condition`, `move-sub`,
`move-vertex`, `move-edge`, `snap-edge-to-cell-border`, `finalize-navmesh`,
`undelete-refs`, `clean-itm`, `clean`, and the script ops
`vmad-add-script`, `vmad-set-script`, `vmad-remove-script`, `vmad-move-script`, `vmad-add-property`, `vmad-remove-property`,
`vmad-move-property`, `vmad-set-property`, `vmad-array-add`, `vmad-array-remove`, `vmad-array-set`, `vmad-array-move`,
`vmad-add-fragment`, `vmad-remove-fragment`, `vmad-set-fragment-file`, `vmad-add-alias`, `vmad-remove-alias`. They
are JSON objects, so a script, the CLI and a later UI share one path (`Editor::Apply`
in `src/edit/ops.h`, with undo, redo and structured results).

- **Every `set` checks itself:** bytes outside the value unchanged, every other
  subrecord decodes as before, the value reads back. A failure refuses the edit.
- **Several values at once:** `{"op":"set","field":"QNAM","value":{"Red":198,"Green":176,"Blue":168}}`
  (or a list by position, `"field":"OBND","value":[-1,-2,-3,1,2,3]`) is one set per value, each with every check; one
  failure refuses the whole op, and it is one undo step. `add-sub` takes the same object for a structured subrecord:
  the smallest layout that has every named value (BODT is 8 bytes without `armor_type`, 12 with it), the rest left
  at zero and named in a warning; with no value at all, the smallest layout, all zero (a text field: the empty
  text, one NUL, as the Creation Kit writes it). One component of a colour is
  `CNAM[2]`. Enum names are taken in any case; an unknown name lists the names.
- **Flag bits by name:** `{"add":[..],"remove":[..]}` on an integer value sets and clears bits given by name, where
  the data dictionary links the field to a flag list (in any case, spelled as the dictionary labels them), by bit
  number (0 = lowest) or as a `"0x.."` mask. A field with no flag list takes numbers and masks only. Every other bit,
  named or not, stays; an unknown name is `bad_value` and lists the names; removing a bit that is already clear
  changes nothing.
- **Every record of a type:** `set` with `"type"` in place of `"form"` (CLI `--type`) makes the same set on every
  record of that type in the plugin, overrides of a master's forms included. The result lists only the records whose
  value changed, with counts. Clearing "Is CharGen Face Preset" (bit 2 of `NPC_` `ACBS.flags`) on every NPC of a
  plugin:

  ```
  skqeedit set X.esp --type NPC_ --field ACBS.flags --value '{"remove":["Is CharGen Face Preset"]}' --out Y.esp
  ```
- **FormIDs are checked:** a `set` or `add-sub` FormID must name a record that exists (this plugin's, or a master's
  read from `--data`; without it, a warning), of the kind the field holds where that is known (`ETYP`: `EQUP`).
- **Fields the Creation Kit reads but never writes** (`INFO.QSTI`, `NPC_` `ENAM` / `HEAD`, `RACE` `INAM` / `JNAM` /
  `XNAM`): `add-sub` and `add-record` refuse them (`load_only`); `force` adds one with a warning.
- **Refused rather than guessed:** a change of a value later data depends on (a union's key, a
  count) that gives that data another layout, a field whose catalog layout is an open question (`data/catalog_open.csv`),
  object IDs a light plugin or a `HEDR` below 1.71 can't hold. `force` accepts the ones that can be accepted. `"raw":"<hex>"` replaces a whole
  subrecord with no catalog involved.
- **A new plugin from nothing (`new-plugin`):** `skqeedit new-plugin X.esp [--version 1.70] [--master Skyrim.esm]..
  [--esm] [--esl] [--localized] [--author T] [--description T] [--data <folder>] [--load-order plugins.txt]` writes
  the header the Creation Kit writes for an empty plugin: `TES4` at form version 44, `HEDR` 1.71 (or 1.70) with record
  count 0 and next object ID 0x800 (0x001 for a light plugin with `HEDR` 1.71 and a master), `CNAM` (the author, else `DEFAULT` as the CK writes) / `SNAM` when
  given (UTF-8), the masters, `INTV` 1. Masters go through `add-master`: with `--data` placed by the load order rules
  and each `DATA` holding the master's file size, else in the order given with `DATA` 0. An existing file is kept
  unless `--overwrite` (or `--force`).
- **One layout per write:** some fields have two layouts by form version under the same names (a perk's quest stage
  is one byte below form version 43 and two from 43 on; an effect's magnitude a whole number below 22 and a float from
  22 on). Reading, either serves. Writing (`set` by name, `add-sub` with values, every op that encodes a named value),
  an existing record takes the layout its own form version selects, and a new record is form version 44 and takes
  that layout; a value the layout can't hold is refused, never written in the other layout's bytes. Only
  `set-form-version` changes the version, and with it the layout later writes use (the bytes stay as they are).
- **A damaged header refuses every op** (`bad_header`, force or not): `HEDR` missing, twice, not first or not 12
  bytes; a `MAST` empty, without its NUL, listed twice (case does not count), naming the plugin itself, or without an
  8-byte `DATA` after it; a `DATA` not after a `MAST`; two `CNAM` or `SNAM`, or one without its NUL. `upgrade-le`
  still repairs what the Creation Kit's conversion repairs in a 2011-game header (a missing or odd master `DATA`, a
  second `DATA`, `CNAM` / `SNAM` without NUL). `check` reports it (`HEADER_DAMAGED`).
- **New subrecords** go where the Creation Kit writes them (`data/field_order.csv`, from
  the CK's machine code), a new list item after the last one of its run; nothing already there moves. A list's
  count and followers come along (`KSIZ`, `COCT`, `SPCT`, `LLCT`, `PRKZ`, `IDLC`, an MGEF's `ESCE` in
  `DATA.counter_effect_count`, `CNTO`+`COED`, `CTDA`+`CIS1`,
  an effect's `EFIT` and conditions, a furniture marker's parts, a faction rank, a quest stage, log entry, objective or
  alias, a dialogue response, a perk entry, a scene's phases, actions and actors, a package's data inputs, procedure
  branches and event blocks, a race's body and head parts, tints, tint presets and morphs...); a count that would
  overflow is refused. A scene's phases and actions are marker pairs (`HNAM` .. `HNAM`, `ANAM` .. `ANAM`): the closing
  marker is no item of its own. A field written at several places (a package's `PDTO` / `CNAM`, a quest's
  conditions) is placed by the copy each existing field is, read in file order; a field of a group goes into its group
  at its rank (`NAM1` of an INFO response before `NAM2`, `MODT` before `MODS`); the members of a placed reference's
  map marker, patrol data, room marker and water currents stay with their leader (the game reads them by place); a
  cell's `FULL` is its name, after `EDID`. A follower (`CIS1`, `COED`, an effect's `CTDA`) goes into the last item of
  its leader; `"after":"<leader>","occurrence":n` names another. A leveled list's `COED` names its entry: with
  `"entry":"<its item's FormID>"` (the `LVLO` that references it; refused `ambiguous_position` when several do), or
  with `after` / `occurrence`; without either (or with `after` / `before` but no `occurrence`) it is refused when the
  list has more than one entry. `entry` anywhere else (another signature, a container's `COED`) or together with
  `after` / `before` / `occurrence` is refused (`bad_op`). A member an item
  holds once (an effect's `EFIT`, a tint layer's `TINC`, an `LVLO`'s `COED`, ...) is not added to an item that has it
  (`duplicate_member`, with or without `after`; `force` writes it, with a warning). A new item's first subrecord (a
  new alias `ALST` / `ALLS`) goes after the last item's end marker, never inside an item; it is written alone, with a
  warning that its end marker (`ALED`) is still to come: add the item's fields, then the end marker with `after`
  naming its last field. `remove-sub` of a group's first subrecord takes the
  group, by the same table; a follower alone can still be removed.
- **`move-sub`** moves the n-th item of a run of repeated subrecords (with its followers, or its whole item) to
  another place in the same run. Lists the game reads as a set (inventory `CNTO`, `SPLO`, `XLKR`, an NPC's factions, perks
  and head parts, `ARMA` models, `LTEX` grass) move freely; leveled `LVLO` entries move within their level (every
  Bethesda leveled list is sorted by level; across levels needs `force`; `add-sub` puts a new `LVLO` after the entries
  of its level, and an `after` / `before` or a `set` of a level that would unsort the list is refused the same way);
  for any other list the order may mean something the catalog can't tell, so it needs `force` (`order_semantic`).
  Quest log entries, scene phases and package data inputs are never moved (other data names them by their place),
  and conditions move with `move-condition`.
- **No edit makes a cycle**, or is refused (`cycle`; `force` writes it with a warning that names it): an entry that leads a leveled list
  back to itself (`set` or `add-sub` of an `LVLO`, `add-record`, `duplicate`, `copy-as-new` and `copy-as-override` of a list), an
  `NPC_` template (`TPLT`) that returns to the actor, a world's `PNAM` use-parent bits that close a loop of parents (a `WNAM` that
  makes a loop is `circular_parent`, whatever the bits), a location's `PNAM`, a perk's `NNAM`. Judged on the entries the op added, in
  the graph of the plugin and its masters' files (`--data`; a note says when a master's file can't be read), linear in the graph. `remove-override` is judged on the master's copy it uncovers.
- **Removing a list item keeps what names it true**, or is refused (`linked_subrecord`; `force` removes the item and
  leaves the rest): a quest stage's `VMAD` fragments go with it (fragments name a stage by number), a log entry's
  fragment too and the stage's later log entries move up; an alias's `VMAD` alias entry goes (script properties that
  still name the alias are a warning); an alias an objective target (`QSTA`), another alias (`ALCA`, `ALFA`, `ALNA`)
  or a condition of the quest names is refused. A perk entry's fragment goes and the higher fragment indexes move down, in the
  fragments and in the other entries' `EPF3`. A scene phase's fragments go and later phases move down, in the actions'
  start / end phases and in the fragments; a phase an action starts or ends in is refused; an action's `Action`
  fragments go; an actor an action names is refused. A package data input takes its ID (`UNAM`), its name entry and
  one off `PKCU`'s count; refused while a procedure (`PKC2`) or a condition (run on package data, or the package data
  flag 0x08) uses it, or when the package fills a template's inputs. A
  procedure branch takes its subtree and one off its parent's `PRCB` count; the root is refused. A `VMAD` that does
  not read refuses these removals (`vmad_opaque`).
- **Cells, worlds and references stay where the game looks for them.** A world has one cell per grid and one
  persistent cell (no grid, no `XCLC`), written before its blocks; blocks and sub-blocks are made in the order
  Bethesda's worlds have them (ascending unsigned label: x in the high word, y in the low word). `add-record` refuses a second cell at a
  grid or a second persistent cell (`cell_exists`, `persistent_cell_exists`),
  looking in the masters' files too with `--data`. A persistent reference in a world lives in the world's persistent
  cell, a temporary one in the grid cell its position lies in: `set-flags` Persistent moves it there (the persistent
  cell is this plugin's, the masters' copied, or a new one; a grid cell this plugin's or the masters' copied, else
  `no_cell`), `add-record` places it there, and a reference added to the persistent cell is persistent. `LAND` and
  `NAVM` are never persistent. A cell's interior bit and a grid cell's `XCLC` grid say where it sits, so `set`,
  `add-sub` and `remove-sub` don't change them (`cell_placement`), and `set-flags` doesn't flip a `CELL`'s Persistent
  bit. A reference's base (`NAME`), a world's parent (`WNAM`, never a loop) and `XEZN` take only their kinds.
- **Navmesh geometry.** A NAVM's NVNM decodes with `{x, y, z}` vertices. `move-vertex` (`index`, `x`, `y`, `z`),
  `move-edge` (`triangle`, `edge`, `a`, `b`: both end points of a triangle's edge) and `snap-edge-to-cell-border`
  (an open edge of an exterior navmesh onto the nearest cell line) change only the vertices' floats; a vertex moves
  for every triangle that uses it; `set` of `NVNM.vertices[i]` (or `.x` / `.y` / `.z`), of `NVNM.triangles[i].v0..v2` and of the whole `NVNM` by `--raw` is the same op. They refuse
  indices out of range and non-finite values, and ask a question where a move would leave a triangle degenerate
  (also seen from above) or turn it over, take a vertex out of an exterior navmesh's cell, or carry the end of a portal
  edge past its 16-unit tolerance (`confirm` names the question, or `force` names it: `"force":"too_far"`; a bare
  `force` passes none). `snap-edge-to-cell-border` only takes an open edge that faces the border. The result's
  `stale` lists the derived data now out of date (triangle grid, edge links and door links on the moved vertices,
  portals other navmeshes hold into those triangles, the neighbour cells of a border, the NAVI entry); nothing is
  rebuilt. `check` has rules for broken geometry (C-NAVM-002..006, 012..017) and for the links, portals, info map, doors and overlap of navmeshes (C-NAVM-018..047; `navmesh-world`, `navmesh-report`).
- **`finalize-navmesh`** does what the Creation Kit's Finalize Cell does to a cell's navmeshes, from plugin data alone
  (`--cell Owner.esm:XXXXXX --data <Data> --load-order <plugins.txt> [--plugin out.esp]`): the stale portals and door
  links are stripped, the portals along an exterior cell's four borders are made again (a neighbour's vertex that lies
  along a border edge splits that edge first, after the `split_tjunction` question), the triangle grids are rebuilt
  (`--grid ck|safe`), the doors whose teleport marker lies in the cell are linked (door link, triangle flag, `XNDP`),
  a changed navmesh gets the cover list and the door `XNDP` saving gives it, and the cell's `NAVI` entries and island
  bounds are rebuilt (`NVPP` is copied, no `NVSI` is written; overlapping navmeshes' simplified bounds are not computed and a
  warning names them). The load order is the game's (`--load-order` plugins.txt: starred lines, Skyrim.ccc, masters first). It writes only the records whose bytes change, as overrides of what the load
  order has, and reports disconnected parts (with what the Creation Kit would split off) and one-way portals instead of acting on them; a
  navmesh with no triangles is the `empty_navmesh` question (`--empty-navmeshes ask|delete|keep`; only an override the plugin holds is deleted; a new empty navmesh is dropped, as the Creation Kit does not save it); clockwise triangles are listed (`--clockwise rewind` turns over the observed cases). `plan` reports without writing.
  `add-sub` and `remove-sub` of a whole navmesh `NVNM` are refused (`navmesh_geometry`) unless `force`.
- **`move-ref`** moves a placed reference to another cell: one named (`"cell"`), or the one holding a new position
  (`"position":[x,y,z]`, in the reference's world or `"world"`). FormID and fields stay, block and sub-block groups
  are made, emptied ones go; a master's cell is copied first. A persistent reference in a world stays in the
  persistent cell. Any other op that moves a temporary exterior reference into another cell (`floor(v / 4096)`, the
  rule `move-ref` places by: a `set` of `DATA.pos_x` / `pos_y`, several values, raw bytes, `add-sub` DATA,
  `add-record`) puts it into the cell its new position lies in, as the Creation Kit does, with a note; 2 or more
  cells away it first asks `cell_crossing`, naming the destination cell, its grid and its world, or saying no cell
  exists there. A position in no cell with land asks `unknown_area` (a city world's parent's land counts), for
  persistent references too. The op passes with `"confirm":["cell_crossing","unknown_area"]` (`--confirm
  cell_crossing,unknown_area`), or `force`. Interior references are exempt.
- **Conditions:** `add-condition` builds a condition with its `CIS1` / `CIS2` in one op, in the list it names (the
  conditions after a stage's `QSDT`, an objective target's `QSTA`, a perk entry's `PRKC`, a package branch's `CITC`,
  after or before `NEXT`...), at any place in it; `move-condition` reorders a list. FormID parameters take the record
  types of the function's parameter (`src/edit/ctda_param_types.inc`, from UESP's function data; checked against
  every condition of the five base masters), a run-on reference a placed reference, a global comparison a `GLOB`.
  A change of the Use Global bit or of run on carries the value it changes with it, or is refused; a reference goes with
  run on 2 (Reference) only. `CITC` follows as
  in Bethesda's records: `FACT` and `MUST` have it only while they have conditions, `SMBN`, `SMEN` and `SMQN` always.
- **Scripts:** the `vmad-*` ops add, remove and move scripts and properties (every type, arrays included), set a
  property's value, type, name or status, edit array elements, add and remove fragments of `INFO`, `PACK`, `PERK`,
  `QUST` and `SCEN` with their flags and counts in step, and a quest's alias entries. The VMAD is read into a
  structure that writes back to its own bytes (checked on the 233,651 VMADs of 23,000 plugins), so what an op
  doesn't touch stays byte for byte, unknown bytes included. Nothing is sorted.
- **`add-item`** takes only real FormID lists, and only a record that exists (this plugin's, or a master's
  read from `--data`) and, where the list's kind is known, of that kind (`KWDA`: `KYWD`).
- **`copy-as-override`** brings the group chain and parent records, keeps the stored
  bytes where the two plugins' master lists agree, remaps FormIDs where they don't, adds
  masters as needed, and turns a localized source's text into inline text for a plugin
  that isn't localized (from its strings, loose or in a BSA). Into a localized plugin, each
  text field gets a new string ID in that plugin's own tables, holding the source's text.
- **New forms from existing records:** `copy-as-new` copies a record from another plugin as a new form of the target,
  at its next free object ID (the light and `HEDR` rules of `add-record`), remapped and with masters added as
  `copy-as-override` does; a placed reference or an INFO goes into an override of its cell or topic, an interior cell
  into the block of its new ID. `duplicate` does the same inside one plugin, into the record's own group. The bytes,
  flags, form version and record header are the source's. `copy-as-new` keeps the editor ID unless `edid` gives one,
  and refuses one a record of the plugin already has; a source that is the plugin's own file is a duplicate (named
  as below), and another file with the plugin's name is refused (`same_name_source`). `duplicate` without `edid` names the copy as the Creation Kit
  names a duplicate: trailing digits come off and their number counts on, the stem gets `DUPLICATE` (unless the name
  already holds that word, in any case) and the first free number of at least 3 digits (`IronDagger` ->
  `IronDaggerDUPLICATE001`, `IronDaggerDUPLICATE001` -> `IronDaggerDUPLICATE002`, `Sword01` -> `SwordDUPLICATE002`).
  Free means no record of the plugin (copies made earlier in the run included) or of its masters and theirs (read
  from `--data`; a warning says when they can't be read) has it, ASCII case ignored. The name is built from the
  EDID's bytes as stored, then every byte outside `A-Z a-z 0-9 _ & %` is removed as the Creation Kit does
  (`My-Sword` -> `MySwordDUPLICATE001`); when that name is taken, the name holding it is counted on instead. Names
  over 259 bytes are refused;
  a record without an editor ID gives a copy without one; a game setting still needs `edid`. The result's
  `newEditorId` says the name. Not for LAND, NAVM,
  NAVI, exterior cells or deleted records. Into a localized plugin, both give each text field a new string ID holding
  the source's text, as `copy-as-override` does.
- **`change-formid`** gives one of the plugin's own records a new object ID: every FormID and group label pointing at
  it follows, an interior cell moves to the block of its new ID, `HEDR`'s next object ID stays past it. Like
  `apply-map` it writes a FormID map document (below), so plugins that depend on it can follow with `apply-map`;
  several renumberings in one run make one map, and an earlier map of the plugin in that folder is kept (the new one
  is named `<plugin>.change-formid-2`, `-3`...).
- **`remove-override`** takes a record out of the plugin entirely (no deleted stub: the master's record shows through
  again), with the groups it leaves empty; ONAM and INCC follow. An own record goes the same way only when nothing in
  the plugin points at it; otherwise it is refused with the list of records that do. With `withChildren`, the same
  holds for every own record in the child group: references from inside the removed group don't count, any other
  refuses it, listed as `referencer -> target`.
- **Cleaning** (`undelete-refs`, `clean-itm`, `clean`) reads the masters' records, so it needs `--data` (or `data` in
  the op) and every master of the plugin there; without them it is refused (`needs_data`, `master_missing`).
  `undelete-refs` brings back every deleted placed reference (REFR, ACHR and the projectile types) that overrides a
  master's: its body becomes the latest master version that is not deleted (FormIDs as the plugin stores them, the
  form version of that version), it is flagged initially disabled with the player as its enable parent (opposite),
  `XTEL` and any other enable parent go, and a reference that is not persistent sinks to z -30000; `ONAM` follows.
  Injected references, references whose base form does not exist, the plugin's own references and what it does not
  write (a master version without `DATA`, a text field such as a map marker's name, a FormID of a plugin that is not
  a master) are left as they are and listed in `skipped`; deleted `NAVM`, `LAND` and other records are counted, never
  touched. `clean-itm` removes exactly the records `skqe`'s ITM detection lists for the plugin with its masters
  (overrides identical to the master that no master in between changes; a parent only once no record is left under
  it): children first, empty groups with them, `HEDR`'s count, `INCC` and `ONAM` following; the master list stays.
  It runs again on its result until nothing is listed. `clean` is `undelete-refs` then `clean-itm`, in that order, so
  a cell that holds an undeleted reference stays. With `--dry-run` the result lists every change (`remove-itm`,
  `undelete-ref`, the header facts), the records left and why (`skipped`), and `counts`.
- **Localized text** (TES4 flag 0x80): `set` and `add-sub` take text for a text field and
  write it to the plugin's string tables, in the table the catalog names for the field
  (`STRINGS`, `DLSTRINGS` or `ILSTRINGS`). An entry no other field shares is changed in
  place; otherwise the field gets a new ID, one above the highest ID in the three tables of
  every language found. The same text again is "unchanged" (compared as text).
  Save writes that language's three tables beside the output, in its
  `Strings` folder and named after it, every other entry kept byte for byte; other
  languages, the input's tables and archives are never written. A number (or
  `[LSTRING:0x..]`) sets the ID itself, and must have text in the field's own table.
  Refused rather than guessed: empty text, no tables while the plugin holds string IDs,
  a damaged table, an ID listed twice with different text. `localize` and `delocalize`
  turn a plain plugin's inline text into tables and back, all or nothing.
- **Text is written the way xEdit writes it.** Translatable text and the String values of a `VMAD` are UTF-8: the catalog's
  `lstring` fields (`FULL`, `DESC`, ... left inline in a plain plugin, and the string tables of a localized one), the
  zstring fields xEdit marks translatable (the header's author and description, QUST's `FLTR`) and a VMAD String property
  value (and the elements of a String array). Every other text is Windows-1252 (xEdit writes a string that is not
  translatable in the general code page, 1252 by default): file paths (`MODL`, `MOD2`..`MOD5`, `ICON`, `MICO`,
  `TX00`..`TX07`, `DMDL`, ...), editor IDs, a `VMAD`'s script, fragment file and property names, the 3D names of `MODS` /
  `DMDS` and their kin, condition strings (`CIS1`, `CIS2`), and PERK's `EPFD` of case 6 (an animation variable name, an
  identifier). A character with no Windows-1252 code is refused there (`bad_value`), never written as UTF-8 or `?`. Text
  that is not UTF-8 (an ops file saved in an ANSI code page) or holds a NUL is refused everywhere (`bad_value`; `raw`
  writes exact bytes). Text a field already holds keeps its bytes: asking for the text it shows changes nothing (its
  Windows-1252 or UTF-8 bytes stay), a copy carries its source's bytes, and no op re-encodes a field it does not change. A
  `set` to a new text writes it by the rule of its kind, so a path that held UTF-8 bytes becomes Windows-1252 (it may then
  name another file than the mod shipped; `raw` keeps such bytes). Reading takes both: a text that is not valid UTF-8 is
  read as Windows-1252. A table that holds entries that are not UTF-8 (the Creation Kit's and other editors' saves hold
  Windows-1252) takes new UTF-8 text with a warning that counts them. `convert-text-utf8` converts what is there, to the
  same bytes a new text gets: a plain plugin's inline translatable text, or a localized plugin's string tables (every
  language found, or `language`), each language read in its own code page (1252 western, 1250 polish / czech / hungarian,
  1251 russian, 1253 greek, 1254 turkish, 932 japanese; a language with none known, chinese, refused unless named), inline
  text as Windows-1252, unless `codepage` (or `codepages` per language, e.g. `{"polish":1250}`) names another; ASCII and
  UTF-8 are left alone, IDs stay, each converted text is listed with its bytes before and after, and a byte the code page
  leaves undefined refuses it. Editor IDs are printable ASCII. The split is the catalog's string kinds (`lstring` leaves
  are translatable, `zstring` and counted-string leaves are not) with the three zstring fields above as the exceptions.
- **Damaged localized plugins:** text written inline under the localized flag (a text
  subrecord that is not a 4-byte ID, or four bytes of text that are no ID of its table)
  is what a Creation Kit save of a localized plugin leaves. `skqeedit selfcheck` reports
  it, and the editor refuses ops on such a plugin (`force` lets ops that touch no text
  through).
- **Masters follow the load order rules:** every `.esm`, `.esl` or ESM-flagged plugin before every `.esp` without the
  ESM flag (the ESL flag alone doesn't count), and every master before the plugins that depend on it. `add-master`,
  `copy-as-override` and `sort-masters` read the masters' own files from `--data` to place them, and refuse when
  no position keeps the rules; `--load-order <plugins.txt>` orders the masters that don't depend on one another.
  `clean-masters` drops masters nothing points at; with `HEDR` below 1.71 every object ID below 0x800 reads as
  Skyrim.esm's whatever index it is stored under, so such a FormID keeps Skyrim.esm too. A plugin of the masters
  group can't take an `.esp` without the ESM flag as a master (`not_a_master`), and a HEDR 0.94 plugin takes no
  masters (`le_format`). Masters in a circle (a master that has this plugin, or another master of the chain, among
  its own masters, followed through the files in `--data`) fit no load order: `add-master`, `sort-masters` and a
  redirect refuse them (`master_order`).
- **`remove-master`** removes one master and moves the indexes above it down; it is refused while anything points
  at it (`master_in_use`, with the records and groups in `uses`). With `"redirect":"Other.esm"` every FormID of
  it first points at the same object ID in that master (already listed, or added by the rules above); with
  `--data` each form must exist there as the same record type, unless forced. A base master (Skyrim.esm,
  Update.esm and the three DLCs) is not redirected unless forced (`base_master`): their forms are their own.
- **FormID maps (`apply-map`):** a map document (old ID to new ID for every record of a renumbered plugin, as JSON
  or CSV) applied to the plugin itself renumbers its records and sets `HEDR`'s next object ID after the last new ID
  (at least 0x800, past any ID a record already holds); applied to a plugin that has it as a master, it points every
  reference and override at the new IDs. With `--dependents --load-order <plugins.txt> --data <folder>` it does both
  in one go: the plugin (the one given must be the map's plugin), then every plugin of the load order that has it as
  a master. All are checked first, the ops and every file that would be written (an existing output without
  `--overwrite`, an output over an input, a game Data folder, a folder that can't be made); if any is refused,
  nothing is written. Plugins the load order lists that are missing from `--data` or don't read refuse it too (their
  dependents would stay on the old IDs) unless `--allow-missing`; the result lists them either way. A copy of the
  map's plugin that already holds the map's records at their new IDs (with the map's types and editor IDs) is taken
  as renumbered and left alone; partly renumbered, a new ID holding another record, or a map without types to
  confirm it: refused (`map_mismatch`), never renumbered a second time.
- **Map rows are checked:** a renumbered record's new ID is never 0, never past 0xFFF, and not below 0x800 when the
  plugin's `HEDR` is 1.70 or it has no masters (1.71 with a master allows 0x001 up). A map that renumbers rather than compacts says so (`renumber` in
  its map source or in the row's `how`): its new IDs may go past 0xFFF, unless the plugin is light (ESL flag or
  `.esl`). After a renumbering `HEDR`'s next object ID is past every own ID a broken reference names (no record
  holds it), so no new record takes one. IDs are hex, 1 to 6 digits (7-8 only with the top byte 00), no sign, no spaces.
- **Interior cells follow their new ID:** an interior `CELL` lives in the block (object ID mod 10) and sub-block
  ((object ID / 10) mod 10) of its object ID. A renumbered cell moves to the block and sub-block of its new ID, its
  child group (references, navmeshes) with it, in the renumbered plugin and in every dependent that overrides it.
  Blocks and sub-blocks are made in ascending order and removed when left empty; `HEDR`'s count follows.
- **What a dependent may hold of the renumbered plugin** (its index on a record or in a field): an old ID of the map
  (one of the plugin's records) is rewritten. Anything else did not exist in the copy the map was made from:
  - A record at an ID the map doesn't list as an old ID is injected. That includes an ID that is only a *new* ID of
    the map, with one exception, which is the rule: when the record has the type and editor ID the map gives the
    record at that new ID, the dependent was made for a compacted copy of the plugin (it overrides that record at its
    new place) and is reported as `made_for_compacted_copy`, not as an injection. A copy the map lists as already
    updated (by CRC32) holds new IDs by right and is left alone.
  - A reference to an ID that is only a new ID (`new_id_references`), or to an ID the map doesn't list inside the
    range of its new IDs (`dangling_references`), is refused: once renumbered it would name whatever record the map
    puts there. Outside that range it is a warning (a record this version of the plugin doesn't have).
  An injected record on an ID the map gives one of the plugin's records is listed with that record (the two would
  collide). These plugins are anomalous patches, almost always made for another version: left as they were and
  reported, in the result and in the map document, as patches to replace; with `--dependents` the other plugins are still
  updated. If you review an injecting patch and decide the injections are valid, `--accept-injections <patch>` (once
  per patch) gives the injected records IDs counting down from 0xFFF, lowest old ID first, provided every one of those
  IDs is free in the renumbered plugin (else nothing is written). They join the map as rows marked `injected by
  <patch>; accepted by the user`, so the patch and everything that points at those records follow the same map; they
  don't count for the plugin's next object ID, and the result and the map document say how many IDs the next object
  ID has left before it reaches them. With `compact-light`, the patch's injections are found against the plugin as
  it is (what the run without the flag reports), not against the new map.
- **Which copy:** the plugin itself must be the copy the map was made from (CRC32), else it is refused unless
  `force-identity`; the renumbered copy is left alone. A dependent is checked against your copy of the renumbered
  plugin (`--target-file <file>`, or the one in `--data`): it must be the compacted copy the map names (CRC32), or hold
  every renumbered record at its new ID with the map's type and editor ID (then a warning says it is not the file the
  map names, and lists the records the map doesn't know: an edited compacted copy). Compactions of one plugin differ (which
  plugins were loaded changes which IDs are free), so a map fits only the compacted file it was made with; a
  mismatch (`target_mismatch`) is refused unless `force-identity`. Values holding a renumbered record's ID where the
  catalog marks no FormID (a field that doesn't belong in that record, or a gap in the catalog: report it) are refused
  unless `force-possible`. `force` alone means `force-identity` only. With `--dependents` the force flags given
  apply to the plugin and to every dependent alike, so what was checked is what is written.
- **Duplicate FormIDs are refused:** a plugin with two records of one FormID (`duplicate_formids`) is not renumbered
  by `apply-map` or `compact-light`: both would take one new ID.
- **Files named by FormIDs are not renamed:** renumbered NPC_ (FaceGen `.nif`/`.dds` under `facegendata`), INFO (voice
  files under `sound\voice\<plugin>`) and QUST (`seq\<plugin without extension>.seq`) records leave those files on the old IDs. The
  result (`files_to_rename`, a warning) and the map document list them, old and new path; renaming them, and
  regenerating the seq file, is up to you. A dependent that overrides a renumbered NPC_ or INFO is told the same.
- **Compacting into the light range (`compact-light`):** skqeedit renumbers the plugin's own records itself and
  applies the result as `apply-map` does (same map document, same `--dependents`, `--accept-injections`). The range
  follows the number of own records: 2,048 or fewer always take 0x800-0xFFF, even when the header would allow 0x001, so
  no dependent needs `HEDR` 1.71; 2,049-4,095 take 0x001-0xFFF, only with `HEDR` 1.71 and at least one master (an older
  header is refused with "resave in the Creation Kit first (header 1.71)", no master with "does not fit"); more than
  4,095 are refused. Own records: records injected under a master's index are not own, and with `HEDR` below 1.71 (or
  with no master) records below 0x800 are not either (Skyrim.esm forms, or the engine's own), so they are neither
  counted nor moved. Own IDs that references name but no record holds (broken references) are never given out; if they
  leave too little room in 0x800-0xFFF, the range falls back to 0x001-0xFFF when `HEDR` 1.71 and a master allow it
  (0x800-0xFFF is filled first and only the overflow goes below 0x800), else the run is refused. Records already in the range keep their IDs; the rest, lowest old ID first, take the lowest
  free IDs upward. A plugin that already has the ESL flag is refused (`already_light`; `force` passes that refusal and nothing else: `--force-identity` and `--force-possible` are separate).
  With `--dependents`, IDs that patches of the load order inject into the plugin are not kept free (such a patch is
  anomalous: reported, never honoured); and a dependent with
  `HEDR` below 1.71 that would receive a new ID below 0x800 (only possible in the 0x001 range) refuses the whole run,
  naming it: resave it in the Creation Kit now, before compacting. `--esl` sets the ESL flag on the output after a
  successful compact (never on a file named `.esl`, which needs none: a note); without it no flag is set. The next
  object ID of a light plugin (HEDR 1.71, a master) is always set, also when nothing moved: the lowest free ID from
  0x800 (from 0x001 when the plugin holds IDs below 0x800), past IDs that broken references name, so a new record stays
  in 0x800-0xFFF (0x1000 and a warning when the range is full). `refresh-header` and `check` use the same rule. `NAVI` navmesh info entries keep their order.
- **Renumbering from a start ID (`renumber --start <hex>`):** the plugin's own records take IDs from the start
  up, for a full (not light) plugin too: N is the number of records it renumbers plus the IDs patches inject into it
  (with `--dependents`). With `HEDR` 1.70 or no masters, records below 0x800 are left alone and not counted, and
  the start must be 0x800 or more. Records already at start through start + N keep their IDs; the rest, lowest old
  ID first, take the free IDs from the start upward. Refused when start + N - 1 would pass 0xFFFFFF (0xFFF for a
  light plugin). Everything else is as `compact-light`: the same map document (map source `skqeedit renumber`),
  `--dependents`, cells moved to their new block. The next object ID follows the last new ID (from 0x800 again
  past 0xFFFFFF) and is past every own record the map keeps. An own object ID that references point at but no record
  holds is never given out (renumbered, they would name the record that takes it).
- **Who depends on a plugin (`list-dependents`):** `skqeedit list-dependents X.esp --load-order plugins.txt
  [--data <folder>]` lists the plugins of the load order that have it as a master, with how many of their records
  carry its index (overrides of its records, and injected ones). The load order is the game's: the five base masters,
  the Creation Club plugins of `Skyrim.ccc` (beside the Data folder), then `plugins.txt`. A renumbering run with `--load-order` and `--data`
  but without `--dependents` lists them too, as not updated.
- **ESLification plan and verify (`eslify`):** `skqeedit eslify plan --data <Data> --plugin X.esp --out-plan <dir>
  [--load-order plugins.txt]` (read only) says whether a plugin can be compacted (not light already, the records fit a
  light range, no dependent that needs a Creation Kit resave first) and what that touches in every dependent of Data,
  active or not: records to visit, overrides, expected changes, injected records (anomalous patches) and CRITICAL
  references no record answers (told apart from patches made for the compacted copy when the catalog holds the
  map). It writes `plan.json` (with a size, CRC32 and SHA-256 stamp of every plugin read, and of what the plan stands
  on) and the map as JSON, CSV and `X.esp_FormIDMap.txt`; exit 2 with the STOP reasons. `skqeedit eslify plan-check
  <dir>` says whether the plan still describes Data; `skqeedit eslify verify <dir> --compacted <folder>` runs it, then
  checks plugins compacted into a folder (`compact-light --esl --dependents --out`) against the plan's originals:
  unlisted records byte-identical, listed ones as planned (header, subrecord order, no old FormID left), the groups
  around records, all of TES4, every plugin of the plan accounted for, nothing added, lost or twice, the ESL flag
  and next object ID. `apply-map --map` also reads the catalog's own `X.esp_FormIDMap.txt`.
- **The map document is always written** (`--no-map-doc` skips it, which is not recommended: without the map
  document later runs - apply-map on dependents, `--dependents` updates, undo - can't follow the renumbering; the
  result carries a note saying so): `skqe-ESLification\<plugin>.json` and `.csv`
  beside the output plugin (`--map-doc <file>` puts it elsewhere), and the result says where. The map document, the
  string tables and the plugin move into place together: when any of them can't, none is replaced (an earlier map
  document, tables and plugin stay as they were) and no output is left behind. It holds the map with
  the size, time and CRC32 of the file before and after, and for each dependent updated its own before and after and
  the part of the map it uses, and the anomalous patches with what they hold. Keep it and publish it with the plugin:
  it is what updates plugins made against the old IDs later. An existing document is added to only when it
  renumbers the same records to the same IDs; one of another map is refused (move it away, or `--map-doc`). Editor
  IDs are written as UTF-8 (the plugin's Windows-1252 converted); an older document with the raw bytes reads the same.
- **Skyrim LE plugins to SE (`upgrade-le`):** `skqeedit upgrade-le X.esp --data "<Skyrim>\Data" --out Y.esp`
  converts a plugin saved by the LE Creation Kit (HEDR 0.94, records at form 43 or 40) to form 44 the way the SE
  Creation Kit converts it when it saves, without the Creation Kit. Each record is converted by its own form version.
  Anything else is refused (`not_le`): a plugin whose `HEDR` is not 0.94, or one with no record below form 44.
  Every converted record goes to form 44 and `HEDR` to 1.71; a record whose layout is not converted keeps its form
  version and is listed (a body that can't be read, a record below form 40, a `BODT` that is not 12 bytes). Layouts change to SE's: `BODT` becomes `BOD2` (the non-playable
  bit becomes record flag 0x4), and `WEAP.CRDT` goes to 24 bytes. `STAT.DNAM`, `WRLD.MNAM`, `AMMO.DATA` and
  `WATR.DNAM` get their SE sizes and defaults. The fields an SE save always has are added (`MGEF.SNDD`,
  `WTHR.HNAM`, `LTEX.INAM`, `WATR.NAM5`, `ENCH.ENIT`). Values SE reads another way are rewritten: the `DIAL`
  subtype, `BOOK` type 255, the `QUST` version byte (an override's only when its master is loaded; otherwise it is
  left and listed), negative Z rotations, `LAND` opacity (1/255 steps), flat
  portal boxes. Script and property names lose a trailing NUL. Unused bytes become zero. FormIDs whose index is past
  the master list become the plugin's own, in every record, group label and `ONAM`; when that would give two records
  one FormID, the op is refused (`duplicate_form`). The lists a Creation Kit save reverses are reversed (`keep_order` keeps
  them). With `--data`, it also reads the masters: master names get their file's case, masters of masters are
  added (`Update.esm` before `HearthFires.esm`), and overrides are checked against the masters. It never writes
  there. Where a Creation Kit save writes leftover memory or a hash-table order, the op writes zero or keeps the
  input's order. What a Creation Kit save drops is kept and listed unless `ck_drops` is given: deleted records the
  plugin owns, references to a missing or deleted base, list entries pointing at nothing, overrides of another
  record type, `LAND` in a world that uses its parent's land, a sixth landscape layer's alpha, and `REFR.XPTL`
  (LE portal data an SE save never writes). What it
  refreshes from the loaded masters or the whole load order is listed and never done: templated records, `NAVI`,
  navmesh grids, `LCTN` lists. The result lists each rule with its count and examples.
- **`add-master`** rewrites every FormID the plugin holds of its own. Values that look
  like FormIDs the catalog doesn't mark are listed in `possibleMisses` (in file order, at most 200: the same list on
  every run) and refuse the
  op unless forced. A value the lookup tables (`ut_reference.sql`) bind to a flag set or an enumeration, such as
  `ARMA` `BOD2`'s slot flags, is no candidate; raw and unknown bytes still are.
- **`COED` +4** is a Global's FormID when the owner (+0) is an `NPC_`, and a faction rank otherwise; 0 and -1 are
  "none" and never touched. Every op that rewrites FormIDs (the copy ops and `clean` included) looks the owner up
  (this plugin's record, a copy's source, or the last master in `--data` that holds it) and moves +4 with the Global
  for an `NPC_` owner; a copy adds the Global's plugin as a master. `apply-map` on a dependent finds an owner the map
  renumbers through the map: the row's type, else an identified copy of the target (the map's compacted or original
  CRC32, or `--target-file`); a map without types or CRC32s and the data folder's copy leave the type unknown. When
  the owner's type can't be found, +4 stays a number and a warning names each such value the op would have changed
  (for `remove-master`, also each one pointing into the removed master), with the reason; removing a record counts
  such a value equal to its ID as a reference.
- **The header stays as it was** except what the op is about: `HEDR` version is never
  raised unasked, the count and next object ID change only on structural ops, `ONAM` and
  `INCC` follow only where the plugin keeps them (`ONAM` also in any `.esm` or `.esl`). `ONAM` lists the overrides of
  temporary placed references (`REFR` and `ACHR` alike), `LAND` and `NAVM` that aren't deleted; deleted ones and
  dialogue overrides (`DIAL`, `INFO`, `SCEN`, `DLBR`) may stay listed but are never added. One rule for every op,
  `rebuild-onam`, `refresh-header` and `check`. An entry is found wherever it is and the
  list keeps its order (a new one is sorted in when the list is sorted, else appended); `rebuild-onam` makes it again
  from the records, sorted. A new record's object ID comes from the low 24 bits of `HEDR`'s next object ID, whose
  high byte is kept (the Bethesda masters store FF there); every op that moves it (add-record, the record ops,
  apply-map, compact-light, renumber, upgrade-le, refresh-header) keeps that byte and stops at FFFFFF. `set-header`
  takes `author`, `description` (no NUL inside), `version` (1.71, 1.70 or 0.94; 1.70 refused while an own object ID
  or a reference into a master other than Skyrim.esm is below 0x800, and no conversion to or from 0.94), `esm`,
  `esl` and `nextObjectId` (not at or below an object ID in use unless forced; not below 0x800 with `HEDR` 1.70,
  `low_id_needs_171`, or with no masters, `low_id_needs_master`); any other key is refused.
- **Saving** goes to a temp file, re-reads it, then renames. It refuses the input itself
  (by file ID, so a hard link counts), any `Skyrim Special Edition\Data` folder, and an
  existing file without `--overwrite`.

### `skqeedit check`: scan and advise

```
skqeedit check X.esp --data <masters folder>             what is wrong with it, and what the game does with it
skqeedit check <folder> --data <folder> --summary --csv findings.csv   many plugins: counts per code, every finding in the CSV
skqeedit check X.esp --fix --out Y.esp                   runs the fixes of the errors that have one, checks the result
skqeedit check X.esp --fix MASTER_ORDER,HEDR_170 --out Y.esp   only those codes (any severity)
```

Checking never changes the file. Every finding has a stable code, a severity, the form and field, one line on what
was found, what the game or the Creation Kit does with it, and its fix if there is one. `--json` gives one object
per plugin with the same fields. Fixes run only when asked; each is an ordinary op, listed with its before and after.
`--fix` without codes fixes errors only; warnings and notes are fixed only when their codes are named. What was asked
for and not done is listed as `not fixed`, with the reason: a count whose field is too narrow for its list (`COUNT_MISMATCH`), Skyrim.esm is never removed as an unused master, and a
plugin with `HEDR` 0.94 (made for the 2011 game) never gets a 1.71 header stamp, since its records need converting to
the SE layout first. When nothing can be fixed safely, nothing is saved and the exit code is 1; when the saved result
still has errors, the exit code is 1 too. A code no check has is refused before anything is read (exit code 2).
Data a tool other than the Creation Kit wrote is reported, never adopted and never "restored".

Severity: **error**, the game or the Creation Kit crashes, or data is lost; **warning**, it reads something other
than what was written; **note**, harmless (or nothing known to read it).

| Code | Severity | What | Fix |
|---|---|---|---|
| `NOT_A_PLUGIN` | error | no TES4 header: zero-filled, a web page, an archive, ... | |
| `DAMAGED_STRUCTURE` | error | a group or record size that runs past its group or the file | |
| `DAMAGED_RECORD` | error (warning for trailing bytes) | a record whose fields don't add up to its size | |
| `COMPRESSED_WONT_INFLATE` | error | a compressed record that will not inflate | |
| `MASTER_MISSING` | error | a master not in the `--data` folder (default: the plugin's own) | |
| `MASTER_ORDER` | warning | a master listed after masters that depend on it (one finding per misplaced master; not the CK's order, but no crash from it is established: such plugins are found active in real load orders) | `sort-masters` |
| `MASTER_GROUP_ORDER` | warning | a plugin of the masters group (`.esm`, `.esl`, the ESM flag) listed after ones that aren't (masters whose files are missing are not judged) | `sort-masters` |
| `MASTER_UNUSED` | note | no FormID points at it | `clean-masters` (never removes Skyrim.esm) |
| `MASTER_DUPLICATE` | note | the same master listed twice | |
| `HEADER_DAMAGED` | error | a damaged header (see `bad_header` above: `HEDR` missing, twice, not first or not 12 bytes; a `MAST` empty, without NUL, twice or naming the plugin; a master without its 8-byte `DATA`; two `CNAM` / `SNAM` or one without NUL), one finding with the list; every op refuses the plugin | |
| `LOCALIZED_DAMAGE` | error | a localized plugin with text fields that hold no 4-byte string ID (another size, or four bytes of text that are no ID of its table): a Creation Kit save of a localized plugin leaves it so; one finding with the count and the first fields | |
| `LOW_ID_WITHOUT_171` | error | an own record with an object ID below 0x800 while `HEDR` is below 1.71: read as Skyrim.esm's | `set-header` 1.71 (none for `HEDR` 0.94) |
| `LOW_ID_REF_WITHOUT_171` | error | a reference to such an ID of a master other than Skyrim.esm (index 00 below 0x800 is the engine's own) | `set-header` 1.71 (none for `HEDR` 0.94) |
| `LOW_ID_NO_MASTER` | error (a record), warning (a reference) | a plugin with no masters (other than Skyrim.esm) holds a record, or a reference to an object ID, below 0x800: the game reads it as the engine's own form, whatever the version | |
| `HEDR_170` | note | `HEDR` 1.70: a CK save writes 1.71 and changes nothing else | `set-header` 1.71 |
| `HEDR_094` | note | a 2011-game header | |
| `HEDR_VERSION_UNKNOWN` | error | a version other than 0.94, 1.70 and 1.71 (the CK refuses one newer than 1.71) | |
| `HEDR_COUNT` | note | the record count is not the number of records and groups | `refresh-header` |
| `NEXT_OBJECT_ID` | note | the next object ID is not past the highest own object ID | `refresh-header` |
| `NEXT_OBJECT_ID_LIGHT` | note | a light plugin (ESL flag or `.esl`) whose next object ID (low 24 bits) is past 0xFFF: the next new form would not fit (every Creation Club light plugin has one) | |
| `TOP_GROUP_LABEL` | error | a top group whose label is not the type of the records directly in it | |
| `ONAM_MISSING`, `ONAM_EXTRA` | warning, note | master-group plugins: `ONAM` lists every override of a non-persistent placed reference (actors included), `LAND` and `NAVM` that isn't deleted, as Bethesda's masters do; deleted ones and `DIAL`/`INFO`/`SCEN`/`DLBR` overrides may be listed too | `refresh-header` |
| `PARTIAL_FORM` | warning | record flag 0x4000 on a `CELL`, `WRLD` or `DIAL` (the types it is Partial Form on): the CK reads none of the override's fields | |
| `UNNAMED_RECORD_FLAG` | note | record flag 0x4000 on any other type, where it has no name | |
| `INVALID_REF` | warning | a FormID that names no record: in this plugin, or (with the masters' files) in its owner or a later master; Skyrim.esm's object IDs below 0x800 (the engine's own forms) are not looked for | |
| `WRONG_TYPE` | warning | a FormID naming a record of a type its field doesn't hold, where that is known (the table `set` and `add-item` check against; a condition's parameters by its function, its run-on reference a placed reference, a global comparison value a GLOB, as `set` and `add-condition` check them) | |
| `LEVELED_CYCLE` | error | leveled lists that reach themselves through their entries (`LVLO` entries of count 1 or more naming a leveled list of any type: `LVLI`, `LVLN`, `LVSP`; the game's evaluator recurses into an entry of any of them, so LVLI -> LVLN -> LVLI is a cycle too), a list that holds itself included, within the plugin or, with the masters' files, through the masters' lists (each form's winning copy); one finding per strongly connected group, with a shortest cycle and the members (shortened past 100). A group the game can't leave (chance none 0, from `LVLD` or a readable `LVLG` global; and every list uses all its entries, `LVLF` exactly 0x04, or has only entries that lead back into the group) is described as a crash, any other as not a certain crash; a spell list (`LVSP`) says no crash was found in the game code and the list can never resolve. Rules `X-LVLI-CYCLE`, `X-LVLN-CYCLE`, `X-LVSP-CYCLE` | |
| `TEMPLATE_CYCLE` | error | an `NPC_` whose template chain (`TPLT`, through `NPC_` records only; a leveled actor list ends it) returns to a member (one finding per group), itself included: the game copies every template at startup and crashes. Rule `X-NPC_-TPLT-CYCLE` | |
| `WORLD_PARENT_CYCLE` | error | a world whose parent chain (`WNAM`) returns to a member while every world in the loop takes its parent's land, LOD or climate (`PNAM` bits 0x01, 0x02, 0x10): the game freezes or crashes when it asks a world of the loop for it. Rule `X-WRLD-WNAM-CYCLE` | |
| `LOCATION_PARENT_CYCLE` | error | a location whose parent chain (`PNAM`) returns to a member: the game freezes on a location test or a cell's music lookup. Rule `X-LCTN-PNAM-CYCLE` | |
| `PERK_CHAIN_CYCLE` | error | a perk whose next-perk chain (`NNAM`) returns to a member: the game freezes when the skills menu shows it. Rule `X-PERK-NNAM-CYCLE` | |
| `CK_CRASH_FIELD` | error | a field signature the Creation Kit crashes on when it loads it there (`XPPA` on cells and placed projectiles, `XAPR` on cells, `PACK` `PKDD`, `PKPT`, `PKE2` with `PKFD`) | |
| `COUNT_MISMATCH` | error or warning | a structural count that disagrees with its list, in every record, changed or not: one finding per record and count field, naming both numbers (`KSIZ is 2, the record holds 3 KWDA`). The severity is the matching validation rule's (so editing its row changes it), or for a count no rule covers, an **error** where the game reads the list through the count or crashes on a wrong one, a **warning** where the game repairs or ignores it or no game read was found (the reference lists each family and its evidence): errors are `KSIZ`, `COCT` above its entries (the game uses every counted slot: a crash), `PRKZ`, `CITC`, `XRMR`, `XWCN` / `XWCS`, `QNAM` and IMAD's key array counts; warnings are `LLCT` (the game keeps its own counter and repairs it), `COCT` below its entries, `SPCT`, `DEST.count`, `PKCU`, `PRCB`, `IDLC` and MGEF's counter effects. A quest alias that holds `CNTO` with no `COCT` is by design, not a finding. The validation rules that say the same of the same count are left out, so a count is reported once. | `set` of the count to the list's length (`--fix`: the errors with no code named, the warnings when `COUNT_MISMATCH` is; no `force` needed), each as its own fix: one that is refused is listed as not fixed and the others are saved. Listed as not fixed, with the reason: a list longer than its count's field holds (a one-byte `LLCT` with more than 255 entries), a missing count (add it), a count the catalog has no field for, the procedure tree |
| `SUBRECORD_UNDECODABLE` | warning | a subrecord that does not decode with the catalog, or has bytes left past its layout; names the subrecord and how many bytes are left over (or the reason it does not read). Navmeshes (`NVNM`) are judged by `C-NAVM-017`, and text stored where a localized plugin keeps a string ID by `LOCALIZED_DAMAGE`. It can mean damage or a layout the catalog does not know | |
| `SUBRECORD_UNKNOWN_LAYOUT` | warning | a subrecord that only decodes through a catalog raw fallback: a size or value union with explicit cases (SNDR `FNAM`: 1 and 4 bytes) whose default is raw bytes under the reserved id `unexpected_size`; names the subrecord, its size and the cases the catalog knows. A field named `unknown` (an undocumented field) is never reported | |
| `ITEM_NOT_CLOSED` | warning | an item that runs to an end marker (a quest alias `ALST` / `ALLS` .. `ALED`, a perk entry `PRKE` .. `PRKF`) whose end marker never comes: another such item opens first, or the record ends | |
| `MEMBER_OUTSIDE_ITEM` | warning | a field written only inside an item that runs to an end marker (a quest alias's `ALRT`, `ALFL`, ...; a perk entry point's `EPFT`, `PRKC`, ...) standing outside every such item | |
| `PERSISTENT_GROUP_NOT_FLAGGED` | warning | a reference in a cell's persistent group without the Persistent flag | |
| `FLAGGED_IN_TEMPORARY_GROUP` | note | the Persistent flag on a reference in a temporary group | |

**Cycles across a load order.** `check X.esp --data <Data> --load-order <plugins.txt>` judges the cycles with every active plugin of the order, the last copy of each form winning, so a loop that closes through plugins that are not masters of one another is found. The order is the game's and `skqe build-db`'s, from one shared function (`skqe::LoadOrder`): the five base masters, `Skyrim.ccc` beside the Data folder, then the starred (`*`) lines of `plugins.txt` (an unstarred line is inactive, so a list with no star has no active plugin), with every master (ESM flag, `.esm`, `.esl`) before the other plugins whatever the file says. `why --load-order`, `list-dependents` and the dependents options use the same function. A finding is reported for a plugin when its copy is the winner of one of the group's members, shows an example cycle through one of them, and names every plugin whose copies make the group. Without `--load-order` a plugin is judged with its own masters only (a plugin missing from the order says so in `skipped`). **`--cycles-only`** (with `--load-order`) builds the graph once for the whole order and reports only the cycles, skipping the per-plugin checks (seconds for the order; with no plugin named, every plugin of the order is reported). A check run that names several plugins reads each base master once.

**The validation layer.** Besides the structure, `check` judges each value: is it one the Creation Kit and the game
can use? The rules are data, `validation_rules.csv` next to `skqeedit.exe` (`data/` in the repository): one row per
rule, with its id, severity (`error`, `warning`, `info`), the fields it applies to, where the value sits in the
field (a path through the catalog's pattern), the condition as a small expression in `v` (`0 <= v <= 100`,
`v in {0, 1, 2}`, `v & ~0x3F == 0`, `v is None or target_type(v) in {'KYWD'}`, `v == count('LVLO')`, ...) and what a
valid value is in plain English. A severity is changed by editing its row. Rules an expression can't say are
checked in code, each tied to its rule id (`status` `code`); rows with `status` `off` are not checked and say why.
Each value a rule rejects is a finding whose code is the rule id, with the form, the field, the value, what a valid
one is and why it matters in the Creation Kit or the game. A rule on a FormID's target reads the masters' files
(`--data`); a value that can't be judged (a FormID naming no record, a target in a master that can't be read) is
counted per cause in the report. A bad row of the rule file (a severity other than the three, an expression that does
not parse or is nested too deep) is skipped and named; every other rule still runs.

Exit codes: `check` exits 1 when a plugin has a structural error (the codes in the table above); validation findings
never change the exit code unless `--strict` is given, so Bethesda's own masters check with exit code 0. `--fix`
fixes structural findings only (rule findings have no automatic fix; naming a rule id says so) and exits 1 on what
it could not fix structurally.

```
skqeedit check X.esp --data <folder>                      structure checks plus the rules' errors and warnings
skqeedit check X.esp --validation info                    every severity (error, warning, info; off)
skqeedit check X.esp --rule F-WEAP-001,C-NAVI-*           only those rules (a trailing * matches a prefix)
skqeedit check X.esp --no-validation                      the structure checks only
skqeedit check X.esp --strict                             an error-severity rule finding also gives exit code 1
skqeedit rules [--all] [--json]                           the rules: how each is checked, and where it is placed
```

**Rebuilding from a database.** `skqe build-db --with rebuild` also stores what the
decoded tables can't say about a file (the `rb_` tables: group layout, header words,
field order, and each field's residuals such as string IDs, non-zero padding or text
encoding). `skqeedit rebuild` then writes a plugin back from the database alone and
compares it with the original at three levels: decoded data, field order, bytes.

```
skqe build-db --out x.db --data "<Skyrim>\Data" --with rebuild
skqeedit rebuild --db x.db --out-dir out --smallest 500 --csv results.csv
python -I tools\rebuild_check.py results.csv out "<Skyrim>\Data" out.csv
```

Checks, all read-only:

```
skqeedit roundtrip <plugin|folder>... [--csv out.csv] [--recompress]   writes each plugin back in memory, compares
skqeedit selfcheck <plugin|folder>...     tracer vs decoder, every value encoded back, group placement rules
skqeedit mastercheck <plugin|folder>...   add-master, then every record compared by values and FormID targets
python -I tools\check_edits.py build <work dir>      real edits, each checked with skqe diff --include-unknown
```

`data/field_order.csv` and `data/catalog_open.csv` are generated by `tools/gen_edit_data.py`.

## The pattern catalog

`data/patterns.json` maps each `TYPE.SIG` to a pattern: a primitive name (`uint32`, `float32`, `formid`,
`zstring`, `lstring`, `bool`, `bytes`, ...), a list of nodes read in order, or an object with `"t"`.
Objects with an `"id"` give named members; `"as"` keeps a value under a name later nodes read as `$name`.
Structural nodes: `seq`, `repeat` (`n`, `n_pfx`, or to the end), `union` (`on` a value, `cases`,
`default`), `opt`, `skip`, `window`, `bitfield`. Besides those:

- `packed`: named bit ranges of one integer.
  `{"t":"packed","size":"uint8","do":[{"id":"phase_length","bits":"0-5"},{"id":"secunda","bits":6,"t":"bool"},{"id":"masser","bits":7,"t":"bool"}]}`.
  Members are `uint` (default), `int` (two's complement in its bits) or `bool` (one bit). Without an
  `id` of its own the members join the enclosing structure, so `CLMT.TNAM.masser` is a field like any
  other. Bits no member names show as `_unnamed_bits` (the integer with only those bits) whenever one
  is set, so two values that differ in any bit never compare equal; `skqeedit set` on a member changes
  only that member's bits, and `set X._unnamed_bits` sets those bits (0 clears them). `_unnamed_bits`
  is reserved: no catalogue member may use it.
- `bool` (1 byte) and `bool32` (4 bytes): 0 is false, 1 true, any other value shows as the number it is.
  `skqeedit set` writes true / false (or 1 / 0); another number only with force.
  `uint64`: an 8-byte unsigned integer, always as decimal text (`"0"`): one type, all 64 bits. build-db
  stores it as 20-digit text with leading zeros (column kind `uint64`), so ORDER BY, MIN, MAX and
  comparisons with a 20-digit text (`data = printf('%020d', 0)`, `data > printf('%020d', n)`) work as
  numbers; a bare number (`data = 0`) matches nothing. Inside a JSON column it is plain decimal text. dbq
  builds no query on a uint64 column. Input: decimal digits or `0x`
  and hex digits; a JSON number only up to 2^53.
- An `enum_*` can list `"aliases"` (`{"Local":0}`): earlier names it still takes as input, never shows.
- Union selectors from where the subrecord sits in its record: `$@PREV` is the signature just before
  it, `$@LAST:ANAM,ENAM` the one of those signatures that came last before it (`""` when none did).
  `SCEN.SNAM` is a start phase after an action's `ANAM` and a timer's seconds after its `ENAM`. Also
  `$@FormVersion`, `$@RT`, `$_remaining`, `$_peek_u8/u16/u32`.
- Case ranges: a `cases` key `"lo..hi"` matches every integer from lo to hi, after the exact keys.
  Ranges may not overlap; `$@LAST:` lists are checked when the catalog loads.
- `"disp"` on a number: how the Creation Kit shows it, as steps applied left to right (`x255`, `/24`,
  `+46`, `-1`, `1/x`), optionally ending in `if:<field>=v,v` (only when that member of the same structure
  holds one of those values: its stored value; conditions are for direct members of a structure). The
  value stays as stored; `skqe export --display` shows it transformed (rounded to 9 significant
  digits; copies are still compared by their stored values) and `build-db` records it in
  `st_columns.disp_transform`.

## Damaged and hostile files

Every size and count skqe reads from a file is checked before it is used:
group and record sizes against their parent group and the file, a
compressed record's claimed size against what deflate can produce (and 256
MB), list counts against the bytes left, strings files and plugin headers
against sane limits. BSAs are read with
[bsa-reader](https://github.com/cecell/bsa-reader), which validates every
table.

- A plugin that cannot be read is refused with a reason ("damaged plugin: a
  group at offset 1234 has an impossible size"). `build-db` reports it,
  records the reason in `plugins.load_error`, leaves its rows out entirely,
  and builds the rest.
- A subrecord whose bytes do not fit its pattern is kept raw
  (`subrecord_raw.bytes` BLOB in the database, `"#0A1B..."` in exports); the rest of the
  record still decodes.

### `skqeedit nif`: facts from a mesh

```
skqeedit nif inspect <mesh> [--what header,bounds,textures,strings,skin,extra,collision|all] [--data <Data>]
skqeedit nif version                   which NIF library this build has (also: skqeedit --version)
```

Read-only. Prints, as JSON, what the NIF library finds in one Skyrim LE or SE mesh. `<mesh>` is a file, a
path under the Data folder (the loose file, else the first archive in the folder that holds it) or
`<archive>.bsa:<path in the archive>`. The sections: `header` (versions, engine, block types, string table),
`bounds` (the box of the renderable geometry in raw floats, with the variants that include the root node's
own transform or leave hidden shapes out, and the shapes it skipped with the reason), `textures` (per shape,
in file order, every slot of its texture set, its material file, an effect shader's texture), `strings`
(every string with where it lives), `skin` (bones and body-part slots), `extra` (addon nodes, furniture
markers, BSXFlags, BSBound, ...) and `collision` (Havok collision objects, their shapes and box). A mesh the
library cannot read (damaged, another game's format) exits 1 with the reason. The library also has a
byte-exact whole-string replacement, meant for the FaceGen files of an ESLified plugin; no command
uses it yet.

The library is a Rust static library (`nif-ffi`) built from a pinned source checkout; a build without it
still works and says "NIF support not built". See Building.

### `skqeedit strings`: string tables as editable JSON

```
skqeedit strings decompile <plugin | table file> --out <file.json> [--language english] [--overwrite]
skqeedit strings compile <file.json> --out-dir <folder> [--name <base>] [--overwrite]
```

`decompile` finds a localized plugin's `.STRINGS`, `.DLSTRINGS` and `.ILSTRINGS` the way the game does (loose
`Strings\<name>_<language>.<EXT>` beside the plugin, then `<name>.bsa`, then `Skyrim - Interface.bsa`), or reads one
table file, and writes a JSON file: `plugin`, `language`, `tables` (each table maps the decimal ID, in numeric order,
to its text), `sources` and `notes` (damage, repeated IDs, IDs whose entries disagree). Text that is valid UTF-8 is a
JSON string; any other bytes are `{"hex":"..."}`. `compile` writes `<folder>\Strings\<name>_<language>.<EXT>` for each
table present, so tables written by skqe come back byte for byte. It refuses a non-numeric ID, ID 0 and text with a NUL,
keeps existing files unless `--overwrite`, and never writes into a game Data folder.

## Releases

A version tag runs `.github/workflows/release.yml`, which builds, tests, packages, hashes and scans on
GitHub's runners, publishes the release, and uploads the same zip to Nexus Mods. To release:

1. Set the version in `CMakeLists.txt`.
2. Add `release_notes/<version>.md`. Its first line and `## ` sections become the Nexus changelog.
3. Push the commit, then the tag: `git tag v<version>` and `git push origin v<version>`.

Running the workflow by hand from the Actions page does everything except publish.

To check a download, compare it with `SHA256SUMS.txt` on the release: `sha256sum -c SHA256SUMS.txt`,
or `Get-FileHash <file>` in PowerShell. The release notes link each file's VirusTotal report.

## Credits

`skqe` wouldn't exist in this form without these:

- **xEdit**, by ElminsterAU with Hlp, Zilav and Sharlikran: `skqe` uses its names, condition function
  table and comparison rules, and was checked against its output. MPL 2.0.
- **puff**, by Mark Adler: the inflate code is altered from it.
- **SQLite**, by D. Richard Hipp and the SQLite developers: public domain.
- **zlib**, by Jean-loup Gailly and Mark Adler: `skqeedit`'s compression.
- **mimalloc**, by Microsoft Corporation and Daan Leijen: the allocator of `skqe.exe` and `skqeedit.exe`. MIT.

[`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) has the full notices and says which files each one
covers. The Elder Scrolls and Skyrim are trademarks of ZeniMax Media Inc. or its affiliates; this
project isn't affiliated with or endorsed by Bethesda Softworks or ZeniMax Media.

## Licence

GNU General Public License v3.0: see [`LICENSE`](LICENSE). Parts that came from other projects keep
their own terms, listed in [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md).

## Building

Visual Studio 2026 with the MSVC 14.44 toolset, CMake and Ninja: run
`build.cmd`. Output: `build\skqe.exe` with its data files next to it. The
first configure downloads bsa-reader, beth-asset-metadata and mimalloc from GitHub
(pinned to commits in `CMakeLists.txt`). `SKQE_MIMALLOC=AUTO|ON|OFF` (default AUTO) decides what a
missing mimalloc means: AUTO builds without it and says so (`mimalloc: OFF (...)`), ON stops the configure,
OFF uses the system allocator.

Data files: a local build reads `patterns.json`, `ut_reference.sql` and
`search_filters.txt` from disk, so editing one needs no build. Set `SKQE_DATA`
to the repository's `data` folder and an edit takes effect on the next run;
otherwise the copies next to the exe are used (the build refreshes them).
Releases are built with `-DSKQE_EMBED_DATA=ON`, which compiles the three
files into the exe; a copy on disk still wins over the built-in one.
`skqe --version` lists where each file came from.

Optional Rust step: skqeedit's NIF features (`skqeedit nif`, the mesh checks to come) use `nif-ffi`, a Rust
static library with a C ABI, built from a source checkout pinned by one commit (`SKQE_NIF_FFI_COMMIT` in
`CMakeLists.txt`; the checkout is made with `git -C <repo> worktree add --detach <dir> <commit>`). The cache
variable `SKQE_NIF_FFI_DIR` (default `C:/projects/nif-ffi-<first 7 of the commit>`) names it, and
`SKQE_NIF=AUTO|ON|OFF` decides what a problem means: AUTO (the default) builds NIF support when everything
works and otherwise warns at configure time and builds without it; ON stops the configure with the reason; OFF
skips it (an empty `SKQE_NIF_FFI_DIR` does too). At configure time CMake checks that the checkout is at the
pinned commit with no changed tracked file, and builds the crate once as a probe: `cargo build --release
--locked --offline -p nif-ffi --target x86_64-pc-windows-msvc` with `RUSTFLAGS="-C target-feature=+crt-static"`
(the static runtime, like the rest of the project) into the build folder's `nif-ffi-target`; Rust 1.92.0 is
selected by the checkout's `rust-toolchain.toml`. The library is linked with kernel32, ntdll, userenv, ws2_32 and
dbghelp. A build without it works: the NIF features report "NIF support not built" and the tests that need it
print that they are skipped, unless NIF was required (`-DSKQE_NIF=ON`, or `SKQE_REQUIRE_NIF=1` when running the
tests), when that is a failure. `skqeedit --version` names the library or says it is missing. The release
workflow builds without it.

## Testing

- `ctest --test-dir build` (or `build\skqe_tests.exe`): the snapshot tests (names, stamps, settings
  precedence, stats files, pruning through a fake recycle function) run on temp folders and the built `skqe.exe`;
  unit tests with
  hand-built valid and damaged plugins, strings files and zlib streams, the
  asset readers on synthetic bytes, and build-assets' winners on a fixture
  tree (hardlinks, BSAs, an MO2 instance) written to `%TEMP%\skqe_tests_assets`.
  CI runs them on every push.
- `tools/verify_tables.py <db> build/skqe.exe <data dir> <plugin> <TYPE>...`:
  checks a database cell for cell against `skqe export`.
- Fuzzing, with MSVC's libFuzzer and AddressSanitizer:

  ```
  cmake -S . -B build-fuzz -G Ninja -DCMAKE_BUILD_TYPE=Release -DSKQE_FUZZ=ON
  cmake --build build-fuzz --target skqe_fuzz
  build-fuzz\skqe_fuzz.exe <corpus dir> -max_total_time=600 -max_len=262144
  ```

  Every input is tried as a plugin (every field of every record decoded), a
  strings file and a zlib stream. Seed the corpus with small plugins (or
  `skqe_tests --seeds <dir>` from a normal build); run it from a vcvars prompt
  so the ASan runtime DLL is found. A fuzz build only builds `skqe_fuzz`. CI
  fuzzes for 5 minutes on every push.

## Layout

- `src/plugin.*`: the Plugin / Record / Field objects and path selection
- `src/pattern_engine.*`, `src/pattern_value.*`: the pattern decoder and its value type
- `src/inflate.*`: zlib for compressed records, altered from Mark Adler's puff
- `src/strings.*`: localized strings, from loose files or BSAs
- `src/db_build.*`: `skqe build-db`
- `src/dump_strings.*`: `skqe dump-strings`; `tools/lstring_audit.cpp`: checks the localized-field list against the string tables
- `src/corpus.*`, `tools/corpus_cli.cpp`: `skqe corpus` (a mod collection's record headers, cell / form queries)
- `src/snapshot.*`: standard names, stamps, the stats file and the output folder limit; `src/settings.*`: the settings file
- `src/db_schema.*`: build-db's per-record-type tables, generated from the catalog
- `src/db_util.h`: SQLite / queue helpers shared by the builders
- `src/asset_build.*`: `skqe build-assets`
- `src/asset_readers.*`: PEX, HKX, TRI and NIF-texture readers; asset path rules
- `tools/export_catalog_meta.py`: adds `_multi` (repeating subrecords) and
  `_display` (xEdit names) to the catalog
- `tools/verify_tables.py`: checks a built database against `skqe export`
- `tests/test_skqe.cpp`: unit tests; `tests/fuzz_plugin.cpp`: the libFuzzer target
- `third_party/sqlite`: the SQLite amalgamation (3.54.1, public domain)
- `tools/skqe.cpp`: the command-line tool
- `src/edit/`, `tools/skqeedit.cpp`, `tests/test_edit.cpp`: the plugin writer
- `src/nif/`: the NIF library's C++ wrapper (`nif_lib`) and mesh bytes from files and BSAs (`nif_source`);
  `tools/skqeedit_nif.inc`: `skqeedit nif`; `tests/test_nif.inc`: its tests; `tools/nif_obnd_study.py`: fits
  the OBND rule from the table the tests write
- `data/patterns.json`: the pattern catalog, with the strings file each localized field uses
