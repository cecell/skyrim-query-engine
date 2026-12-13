// Schema core 8 of the NAS corpus (corpus-v2) against a real PostgreSQL ($SKQE_TEST_PG, as tests/test_corpus_pg.inc):
//   A. the upgrade of a core-7 database built by main's skqe (8faa9dd): $SKQE_TEST_PG_V7 names it (a database on the same
//      server, used as a template and never changed; without it this part is skipped, counted): no table rewritten, the
//      flags there, plugins not current, the extractions "assets 2" keeps carried over, nif / hkx / pex not, a rerun changes
//      nothing; status and declare-current on it;
//   B. a core 7 made from a fresh core 8 (every new object dropped): the upgrade ends where schema.sql does, in place;
//   C. corpus add: plugin.is_current, stat_mnam and vmad_scripts equal build-db's t_stat_mnam / t_vmad_scripts;
//   D. add-files: nif_ref, hkx_ref, pex_form_ref, pex_lookup, the sky shader / NiSourceTexture texture rows; 1 -> 2 marks
//      exactly the nif / hkx / pex contents stale; --kinds nif,hkx,pex reads exactly those again (loose and in a BSA, the
//      listing kept);
//   E. status, declare-current (refusal with stale feeders, another build's versions, a table that does not exist), the
//      'current' -> 'upgrading' move, db_version's one row.
// Included by tests/test_skqe.cpp after the asset fixtures (assetrefs, assetloaded) and the other corpus tests.
#include "corpus_assets_pg.h"
#include "corpus_pg.h"

namespace corpusv2test {

namespace fs = std::filesystem;
using Rows = std::vector<std::vector<std::string>>;
using corpuspgtest::Db;

// Every table of schema skyrim with its storage file: a rewrite (ALTER ... TYPE, a column with a volatile default, VACUUM
// FULL) gives a table a new relfilenode.
inline std::map<std::string, std::string> Files(const Db& db) {
    std::map<std::string, std::string> out;
    for (const auto& r : db.Q("SELECT c.relname, c.relfilenode::text FROM pg_class c JOIN pg_namespace n ON n.oid = c.relnamespace AND "
                              "n.nspname = 'skyrim' WHERE c.relkind = 'r'"))
        out[r[0]] = r[1];
    return out;
}

// (`force`: --set-data-versions, these tests also go back; `strings`: the string reader version)
inline CorpusPgSchemaResult Schema(const Db& db, const std::wstring& patterns, int decoder = 0, int assets = 0, bool force = true,
                                   int strings = 0) {
    CorpusPgSchemaOptions o;
    o.decoderVersionForTest = decoder;
    o.assetVersionForTest = assets;
    o.stringsVersionForTest = strings;
    o.setDataVersions = force;
    CorpusPgSchemaResult r = CorpusPgSchema(db.conninfo, patterns, o);
    if (r.exitCode) fprintf(stderr, "pg-schema: %s\n", r.error.c_str());
    return r;
}

inline CorpusDeclareResult Declare(const Db& db, const std::wstring& patterns, std::vector<std::string> tables, bool exact = false,
                                   int decoder = 0, int assets = 0, int strings = 0) {
    CorpusDeclareOptions o;
    o.conninfo = db.conninfo;
    o.release = "testrelease";
    o.tables = std::move(tables);
    o.exactCounts = exact;
    o.patterns = patterns;
    o.decoderVersionForTest = decoder;
    o.assetVersionForTest = assets;
    o.stringsVersionForTest = strings;
    return CorpusPgDeclareCurrent(o);
}

// The JSON of skqe corpus status.
inline Value Status(const Db& db) {
    const CorpusStatusResult r = CorpusPgStatus(db.conninfo);
    CHECK(r.exitCode == 0);
    if (r.exitCode) fprintf(stderr, "status: %s\n", r.error.c_str());
    Value v;
    std::string e;
    if (!ParseJson(r.json, &v, &e)) v = Value();
    return v;
}

inline int64_t StaleOf(const Value& status, const std::string& table) {
    const Value* t = status.Find("tables");
    if (!t) return -1;
    for (const auto& e : t->Items())
        if (e.Find("table") && e.Find("table")->AsString() == table) return e.Find("stale_feeders")->AsInt();
    return -1;
}

// A. The live layout: a core-7 database written by main's skqe.
inline void RunTemplate(const std::string& server, const std::wstring& patterns) {
    std::string tmpl, err;
    if (!skqe::platform::GetEnvUtf8("SKQE_TEST_PG_V7", &tmpl) || tmpl.empty()) {
        SKIP_TEST("corpus v2: SKQE_TEST_PG_V7 does not name a core-7 database built by main's skqe (the upgrade of real data is not tested)");
        return;
    }
    const std::string name = "skqe_test_v7up_" + std::to_string(skqe::platform::ProcessId()) + "_" +
                              std::to_string(static_cast<long long>(time(nullptr)));
    if (!CorpusPgQuery(server, "CREATE DATABASE " + name + " TEMPLATE " + tmpl, nullptr, &err)) {
        CHECK(false);
        fprintf(stderr, "corpus v2: cannot copy %s: %s\n", tmpl.c_str(), err.c_str());
        return;
    }
    Db db{server + " dbname=" + name};
    CHECK(db.One("SELECT version FROM skyrim.schema_version WHERE component = 'core'") == "7");
    CHECK(db.One("SELECT string_agg(DISTINCT version, ',') FROM skyrim.extractor WHERE name LIKE 'asset-%'").rfind("assets 1; readers ", 0) == 0);
    const auto filesBefore = Files(db);
    const int64_t plugins = db.N("SELECT count(*) FROM skyrim.plugin"), forms = db.N("SELECT count(*) FROM skyrim.form");
    const int64_t extractions = db.N("SELECT count(*) FROM skyrim.extraction");
    // The rows "assets 2" changes (nif, hkx, pex) and those it keeps.
    const std::string changedSql =
        "SELECT count(*) FROM skyrim.extraction x JOIN skyrim.extractor e USING (extractor_id) WHERE e.name IN ('asset-nif', 'asset-hkx', 'asset-pex')";
    const int64_t changed = db.N(changedSql);
    CHECK(plugins > 0 && extractions > changed && changed > 0);
    // Pre-flight on the live layout: nothing stops it; it names the extractor versions the carry will trust.
    {
        const CorpusStatusResult pf = CorpusPgPreflight(db.conninfo);
        // (the test role is a superuser: the one STOP; nothing else stops it)
        const bool super = db.One("SELECT rolsuper FROM pg_roles WHERE rolname = current_user") == "t";
        CHECK(pf.exitCode == (super ? 1 : 0) && pf.text.find(super ? "1 thing(s) to deal with" : "nothing stops the upgrade") != std::string::npos &&
              (!super || pf.text.find("is a superuser: run pg-schema as the owner of schema skyrim") != std::string::npos) &&
              pf.text.find("extraction rows of asset-dds 'assets 1; readers ") != std::string::npos &&
              pf.text.find("schema skyrim is core version 7, this skqe's is 9") != std::string::npos);
        if (pf.exitCode != (super ? 1 : 0)) fprintf(stderr, "%s", pf.text.c_str());
    }

    const CorpusPgSchemaResult up = Schema(db, patterns);
    CHECK(up.exitCode == 0 && up.message.find("upgraded schema skyrim from core version 7 to 9") == 0);
    CHECK(up.message.find("plugin decoder none -> 'decoder 3; catalog ") != std::string::npos);
    CHECK(up.message.find(std::to_string(plugins) + " of " + std::to_string(plugins) + " plugins not current") != std::string::npos);
    CHECK(up.message.find(std::to_string(extractions - changed) + " extractions kept") != std::string::npos);
    CHECK(db.One("SELECT version FROM skyrim.schema_version WHERE component = 'core'") == "9");
    // Nothing rewritten: every table that was there keeps its file (the flags are columns with a constant default).
    const auto filesAfter = Files(db);
    int64_t same = 0, moved = 0;
    for (const auto& [t, f] : filesBefore) {
        auto it = filesAfter.find(t);
        if (it != filesAfter.end() && it->second == f) ++same;
        else ++moved;
    }
    CHECK(moved == 0 && same == static_cast<int64_t>(filesBefore.size()) && same > 500);
    if (moved) fprintf(stderr, "  %lld tables were rewritten by the upgrade\n", static_cast<long long>(moved));
    // The flags: no plugin is current (decoder 3 is new); the extractions of dds, audio, lip, tri, tga and the BSA listings are
    // now "assets 2" and current, those of nif, hkx and pex are not (they stay at "assets 1; readers ...").
    CHECK(db.N("SELECT count(*) FROM skyrim.plugin WHERE is_current") == 0 && db.N("SELECT count(*) FROM skyrim.form") == forms);
    CHECK(db.N("SELECT count(*) FROM skyrim.extraction") == extractions);
    CHECK(db.N("SELECT count(*) FROM skyrim.extraction x JOIN skyrim.extractor e USING (extractor_id) WHERE x.is_current AND "
               "e.version = 'assets 2' AND e.name NOT IN ('asset-nif', 'asset-hkx', 'asset-pex')") == extractions - changed);
    CHECK(db.N("SELECT count(*) FROM skyrim.extraction x JOIN skyrim.extractor e USING (extractor_id) WHERE NOT x.is_current AND "
               "e.version LIKE 'assets 1; readers %' AND e.name IN ('asset-nif', 'asset-hkx', 'asset-pex')") == changed);
    CHECK(db.One("SELECT plugin_decoder || '|' || asset_extractor || '|' || strings_reader || '|' || core || '|' || (schema->>'core') || '|' || "
                 "(schema->>'rec') FROM skyrim.db_version") ==
          "decoder " + std::to_string(kCorpusDecoderVersion) + db.One("SELECT substr(note, position(';' IN note)) FROM skyrim.schema_version "
                                                                         "WHERE component = 'rec'") +
              "|assets 2|strings 1|9|9|1");
    CHECK(db.One("SELECT note FROM skyrim.data_version WHERE component = 'assets'") == CorpusAssetReadersNote());
    CHECK(db.One("SELECT version FROM skyrim.schema_version WHERE component = 'docs'") == "1" &&
          db.N("SELECT count(*) FROM pg_constraint WHERE conname IN ('stat_mnam_plugin_fk', 'vmad_scripts_plugin_fk') AND convalidated") >= 2);
    CHECK(db.N("SELECT count(*) FROM skyrim.table_status") == db.N("SELECT count(*) FROM pg_class c JOIN pg_namespace n ON n.oid = "
                                                                    "c.relnamespace AND n.nspname = 'skyrim' WHERE c.relkind IN ('r', 'p') AND NOT c.relispartition") &&
          db.N("SELECT count(*) FROM skyrim.table_status WHERE state <> 'unknown'") == 0);
    // Again: nothing to do, nothing changed.
    const std::string flags = db.One("SELECT (SELECT count(*) FILTER (WHERE is_current) FROM skyrim.plugin) || '/' || (SELECT count(*) FILTER "
                                     "(WHERE is_current) FROM skyrim.extraction) || '/' || (SELECT max(applied_at) FROM skyrim.data_version)");
    const CorpusPgSchemaResult again = Schema(db, patterns);
    CHECK(again.exitCode == 0 && again.message.find("up to date (core version 9)") != std::string::npos &&
          again.message.find("data versions up to date") != std::string::npos);
    CHECK(Files(db) == filesAfter);
    CHECK(db.One("SELECT (SELECT count(*) FILTER (WHERE is_current) FROM skyrim.plugin) || '/' || (SELECT count(*) FILTER (WHERE is_current) "
                 "FROM skyrim.extraction) || '/' || (SELECT max(applied_at) FROM skyrim.data_version)") == flags);
    // status: every plugin and the nif / hkx / pex extractions are stale; declare-current refuses the tables they feed and
    // takes the others.
    const Value st = Status(db);
    CHECK(st.Find("stale_total") && st.Find("stale_total")->AsInt() == plugins + changed);
    CHECK(st.Find("orphans") && st.Find("orphans")->Find("plugins")->AsInt() == plugins);  // its plugins were added from outside the share
    CHECK(StaleOf(st, "form") == plugins && StaleOf(st, "t_weap") == plugins && StaleOf(st, "asset_dds") == 0 &&
          StaleOf(st, "asset_nif") + StaleOf(st, "asset_hkx") + StaleOf(st, "asset_pex") == changed && StaleOf(st, "nif_ref") == StaleOf(st, "asset_nif"));
    const CorpusDeclareResult all = Declare(db, patterns, {});
    CHECK(all.exitCode == 1 && all.error.find("refused") == 0 && db.N("SELECT count(*) FROM skyrim.table_status WHERE state = 'current'") == 0);
    // Its plugins came from outside the share (no file_content): orphans, which block every declaration until removed.
    const CorpusDeclareResult blocked = Declare(db, patterns, {"asset_dds"});
    CHECK(blocked.exitCode == 1 && blocked.error.find(std::to_string(plugins) + " plugins and ") != std::string::npos &&
          blocked.error.find("prune-orphans") != std::string::npos);
    CorpusPruneOptions po;
    po.conninfo = db.conninfo;
    po.includeUnlogged = true;  // (no link of theirs was ever logged)
    po.includeUnlinked = true;  // (this arch_out has no added_at: the backlog is unknown)
    po.feedPaths = "%";
    const CorpusPruneResult dry = CorpusPgPruneOrphans(po);
    CHECK(dry.exitCode == 0 && dry.plugins == plugins && dry.contents >= plugins && dry.message.find("dry run") == 0);
    CHECK(db.N("SELECT count(*) FROM skyrim.plugin") == plugins && db.N("SELECT count(*) FROM skyrim.removed") == 0);
    po.apply = true;
    po.reason = "test: plugins added from outside the share";
    const CorpusPruneResult pr = CorpusPgPruneOrphans(po);
    CHECK(pr.exitCode == 0 && pr.plugins == plugins && pr.contents == dry.contents && pr.rows > forms);
    if (pr.exitCode) fprintf(stderr, "prune: %s\n", pr.error.c_str());
    CHECK(db.N("SELECT count(*) FROM skyrim.plugin") == 0 && db.N("SELECT count(*) FROM skyrim.form") == 0 &&
          db.N("SELECT count(*) FROM skyrim.t_refr") == 0 && db.N("SELECT count(*) FROM skyrim.text_use") == 0);
    CHECK(db.N("SELECT count(*) FROM skyrim.removed WHERE reason = 'test: plugins added from outside the share'") == dry.contents &&
          db.N("SELECT count(*) FROM skyrim.removed WHERE kind = 'plugin' AND what LIKE 'plugin %'") == plugins);
    CHECK(db.N("SELECT count(*) FROM skyrim.extraction") == extractions);  // the assets are held: untouched
    CHECK(CorpusPgPruneOrphans(po).contents == 0);  // again: nothing left
    const CorpusDeclareResult some = Declare(db, patterns, {"asset_dds", "bsa", "bsa_file", "content", "path"}, true);
    CHECK(some.exitCode == 0 && some.declared == 5);
    CHECK(db.One("SELECT component || ' ' || component_version || ' ' || verified_release || ' ' || (row_count = (SELECT count(*) FROM "
                 "skyrim.asset_dds)) FROM skyrim.table_status WHERE table_name = 'asset_dds'") == "assets 2 testrelease true");
    CHECK(db.One("SELECT component || ' ' || component_version FROM skyrim.table_status WHERE table_name = 'path'") == "core 9");
    std::string ignored;
    CorpusPgQuery(server, "DROP DATABASE IF EXISTS " + name + " WITH (FORCE)", nullptr, &ignored);
}

inline void Run(const std::wstring& patterns) {
    if (!CorpusPgBuilt()) {
        SKIP_TEST("corpus v2: this build has no PostgreSQL support (SKQE_PG)");
        return;
    }
    std::string server;
    if (!skqe::platform::GetEnvUtf8("SKQE_TEST_PG", &server) || server.empty()) {
        SKIP_TEST("corpus v2: SKQE_TEST_PG is not set to a test PostgreSQL server");
        return;
    }
    std::string err;
    Rows rows;
    if (!CorpusPgQuery(server, "SELECT 1", &rows, &err)) {
        SKIP_TEST("corpus v2: no test PostgreSQL at SKQE_TEST_PG (%s)", err.c_str());
        return;
    }
    RunTemplate(server, patterns);
    const std::string dbName = "skqe_test_v2_" + std::to_string(skqe::platform::ProcessId()) + "_" +
                               std::to_string(static_cast<long long>(time(nullptr)));
    if (!CorpusPgQuery(server, "CREATE DATABASE " + dbName, nullptr, &err)) {
        SKIP_TEST("corpus v2: the SKQE_TEST_PG role cannot create a database (%s)", err.c_str());
        return;
    }
    Db db{server + " dbname=" + dbName};
    CHECK(CorpusPgQuery(db.conninfo, corpuspgtest::kPublicTables, nullptr, &err));
    CHECK(Schema(db, patterns, 0, 1).exitCode == 0);  // assets 1 first, as the live database
    // A second role, as nas-corpus's: rights on public.arch_out only, none on schema skyrim.
    CHECK(CorpusPgQuery(db.conninfo,
                        "DO $$ BEGIN IF NOT EXISTS (SELECT 1 FROM pg_roles WHERE rolname = 'skqe_test_nas') THEN CREATE ROLE skqe_test_nas NOLOGIN; "
                        "END IF; END $$; GRANT SELECT, DELETE ON arch_out TO skqe_test_nas",
                        nullptr, &err));
    CHECK(db.One("SELECT has_schema_privilege('skqe_test_nas', 'skyrim', 'USAGE')") == "f");
    // R3-M1: pg-schema runs only as the owner of the schema and of everything in it.
    {
        CHECK(CorpusPgQuery(db.conninfo, "CREATE TABLE skyrim.alien (x int); ALTER TABLE skyrim.alien OWNER TO skqe_test_nas", nullptr, &err));
        const CorpusPgSchemaResult other = CorpusPgSchema(db.conninfo, patterns);
        CHECK(other.exitCode == 1 && other.error.find("belong to another role than its owner") != std::string::npos &&
              other.error.find("alien (skqe_test_nas)") != std::string::npos);
        const CorpusStatusResult pf = CorpusPgPreflight(db.conninfo);  // R4-S3: preflight says it first
        CHECK(pf.exitCode == 1 && pf.text.find("STOP  skyrim.alien (table) belongs to skqe_test_nas, not the schema's owner") != std::string::npos);
        CHECK(CorpusPgQuery(db.conninfo, "DROP TABLE skyrim.alien", nullptr, &err));
    }

    // B. A core 7 made from this core 8: the new objects dropped, the version set back. The upgrade ends where schema.sql
    // does, keeps every table's file, and a second run changes nothing.
    {
        const std::string shape =
            "SELECT (SELECT string_agg(table_name || '.' || column_name || ' ' || data_type || ' ' || is_nullable || ' ' || "
            "coalesce(column_default, ''), '; ' ORDER BY table_name, column_name) FROM information_schema.columns WHERE table_schema = "
            "'skyrim') || ' | ' || (SELECT string_agg(indexdef, '; ' ORDER BY indexname) FROM pg_indexes WHERE schemaname = 'skyrim') || "
            "' | ' || (SELECT string_agg(viewname || ':' || definition, '; ' ORDER BY viewname) FROM pg_views WHERE schemaname = 'skyrim') || "
            "' | ' || (SELECT string_agg(conrelid::regclass::text || '.' || conname || ':' || pg_get_constraintdef(oid), '; ' ORDER BY conrelid::regclass::text, conname) FROM "
            "pg_constraint WHERE connamespace = 'skyrim'::regnamespace AND conrelid IN (SELECT oid FROM pg_class WHERE NOT relispartition))";
        // The fresh schema: docs as made by hand on the live database, its component row, the plugin FKs of the name tables.
        CHECK(db.One("SELECT obj_description('skyrim.docs'::regclass, 'pg_class')").rfind("Where the instructions for a task are:", 0) == 0);
        CHECK(db.One("SELECT is_nullable FROM information_schema.columns WHERE table_schema = 'skyrim' AND table_name = 'docs' AND "
                     "column_name = 'description'") == "NO");
        CHECK(db.One("SELECT version FROM skyrim.schema_version WHERE component = 'docs'") == "1");
        CHECK(db.N("SELECT count(*) FROM pg_constraint WHERE conname IN ('stat_mnam_plugin_fk', 'vmad_scripts_plugin_fk') AND "
                   "conrelid IN ('skyrim.stat_mnam'::regclass, 'skyrim.vmad_scripts'::regclass) AND convalidated") == 2);
        const std::string fresh = db.One(shape);
        CHECK(CorpusPgQuery(db.conninfo,
                            "DROP VIEW skyrim.db_version; DROP TABLE skyrim.data_version, skyrim.table_status, skyrim.docs, skyrim.nif_ref, "
                            "skyrim.hkx_ref, skyrim.pex_form_ref, skyrim.pex_lookup, skyrim.stat_mnam, skyrim.vmad_scripts, skyrim.removed, skyrim.file_content_gone; "
                            "DROP TRIGGER file_content_gone_log ON skyrim.file_content; DROP FUNCTION skyrim.file_content_gone_log(); "
                            "ALTER TABLE skyrim.file_content DROP COLUMN arch_id; "
                            "ALTER TABLE skyrim.plugin DROP COLUMN is_current; ALTER TABLE skyrim.extraction DROP COLUMN is_current; "
                            "ALTER TABLE skyrim.extractor DROP COLUMN note; UPDATE skyrim.schema_version SET version = 7 WHERE component = 'core'; "
                            // as on the live database: docs made by hand (its comment, its own 'docs' component row) before the upgrade
                            "CREATE TABLE skyrim.docs (task text PRIMARY KEY, path text NOT NULL, description text NOT NULL, updated_at "
                            "timestamptz NOT NULL DEFAULT now()); COMMENT ON TABLE skyrim.docs IS 'by hand'; INSERT INTO skyrim.docs (task, path, "
                            "description) VALUES ('t', 'p', 'd'); UPDATE skyrim.schema_version SET note = 'by hand' WHERE component = 'docs'",
                            nullptr, &err));
        const auto before = Files(db);
        // M1: a session holding skyrim.plugin (a long reader): pg-schema waits at most lock_timeout, rolls the step back whole,
        // names the session, exits 1; nothing of 8 is there; the next run, once it is gone, upgrades.
        {
            std::thread holder([&] {
                std::string e;
                CorpusPgQuery(db.conninfo, "BEGIN; LOCK TABLE skyrim.plugin IN ACCESS SHARE MODE; SELECT pg_sleep(4); COMMIT", nullptr, &e);
            });
            std::this_thread::sleep_for(std::chrono::milliseconds(1500));
            CorpusPgSchemaOptions lo;
            lo.assetVersionForTest = 1;
            lo.lockTimeoutMs = 500;
            const CorpusPgSchemaResult blocked = CorpusPgSchema(db.conninfo, patterns, lo);
            holder.join();
            CHECK(blocked.exitCode == 1 && blocked.error.find("lock_timeout") != std::string::npos &&
                  blocked.error.find("plugin AccessShareLock") != std::string::npos && blocked.error.find("held by:") != std::string::npos);
            if (blocked.exitCode == 0 || blocked.error.find("held by:") == std::string::npos) fprintf(stderr, "  lock: %s\n", blocked.error.c_str());
            CHECK(db.One("SELECT version FROM skyrim.schema_version WHERE component = 'core'") == "7" &&
                  db.One("SELECT to_regclass('skyrim.data_version') IS NULL") == "t");
        }
        const CorpusPgSchemaResult up = Schema(db, patterns, 0, 1);
        CHECK(up.exitCode == 0 && up.message.find("upgraded schema skyrim from core version 7 to 9") == 0);
        CHECK(db.One(shape) == fresh);
        if (db.One(shape) != fresh) fprintf(stderr, "  fresh:    %s\n  upgraded: %s\n", fresh.c_str(), db.One(shape).c_str());
        CHECK(db.One("SELECT obj_description('skyrim.docs'::regclass, 'pg_class') || '|' || (SELECT note FROM skyrim.schema_version WHERE "
                     "component = 'docs') || '|' || (SELECT count(*) FROM skyrim.docs)") == "by hand|by hand|1");  // left as they were
        const auto after = Files(db);
        for (const auto& [t, f] : before) CHECK(after.count(t) && after.at(t) == f);
        const CorpusPgSchemaResult again = Schema(db, patterns, 0, 1);
        CHECK(again.exitCode == 0 && again.message.find("up to date") != std::string::npos && Files(db) == after && db.One(shape) == fresh);
        // db_version: one row, whatever the tables hold.
        CHECK(db.N("SELECT count(*) FROM skyrim.db_version") == 1 && db.One("SELECT asset_extractor FROM skyrim.db_version") == "assets 1");
        // A database at core 8 (af18b93: no removed, arch_id, file_content_gone, trigger) gets them: 8 -> 9.
        CHECK(CorpusPgQuery(db.conninfo,
                            "DROP TABLE skyrim.removed, skyrim.file_content_gone; DROP TRIGGER file_content_gone_log ON skyrim.file_content; "
                            "DROP FUNCTION skyrim.file_content_gone_log(); ALTER TABLE skyrim.file_content DROP COLUMN arch_id; "
                            "UPDATE skyrim.schema_version SET version = 8 WHERE component = 'core'",
                            nullptr, &err));
        const CorpusPgSchemaResult up9 = Schema(db, patterns, 0, 1);
        CHECK(up9.exitCode == 0 && up9.message.find("upgraded schema skyrim from core version 8 to 9") == 0 && db.One(shape) == fresh);
        CHECK(db.N("SELECT count(*) FROM pg_trigger WHERE tgname = 'file_content_gone_log'") == 1 &&
              db.One("SELECT has_function_privilege('public', 'skyrim.file_content_gone_log()', 'EXECUTE')") == "f");
    }

    const fs::path dir = tfs::temp_directory_path() / ("skqe_tests_corpusv2_" + std::to_string(skqe::platform::ProcessId()));
    std::error_code ec;
    tfs::remove_all(dir, ec);

    // C. corpus add: stat_mnam and vmad_scripts, as build-db's t_stat_mnam / t_vmad_scripts for the same plugin.
    {
        Bytes plugin = Header({});
        plugin.b[8] = 1;  // ESM
        plugin.add(Group("STAT", 0,
                         Rec("STAT", 0x800, Sub("EDID", Zstring("RefStat")).add(Sub("MNAM", assetrefs::Mnam({"Ref\\Lod0.nif", "", "ref\\lod2.nif", "Ref\\Lod3.nif"}))))
                             .add(Rec("STAT", 0x804, Sub("EDID", Zstring("RefStat2")).add(Sub("MNAM", assetrefs::Mnam({"REF\\LOD0.NIF"})))))));
        plugin.add(Group("ACTI", 0,
                         Rec("ACTI", 0x805, Sub("EDID", Zstring("RefActi")).add(Sub("VMAD", assetrefs::Vmad({"RefScriptA", "refscriptB"}))))
                             .add(Rec("ACTI", 0x806, Sub("EDID", Zstring("RefActi2")).add(Sub("VMAD", assetrefs::Vmad({"REFSCRIPTA"})))))));
        {
            Bytes frag;
            frag.u8(2).add(assetrefs::Str16("PRKF_RefPerk_000807")).u16(1).u32(0).u8(0).add(assetrefs::Str16("PRKF_RefPerk_000807")).add(assetrefs::Str16("Fragment_0"));
            plugin.add(Group("PERK", 0, Rec("PERK", 0x807, Sub("EDID", Zstring("RefPerk")).add(Sub("VMAD", assetrefs::Vmad({"RefPerkScript"}, frag))))));
        }
        const fs::path data = dir / "Data";
        tfs::create_directories(data);
        corpuspgtest::Put(data / "Refs.esm", plugin.b);
        WriteFile((dir / "plugins.txt").wstring(), "*Refs.esm\r\n");
        // Its file in an archive (public.arch_out 900), so it is held (not an orphan).
        CHECK(CorpusPgQuery(db.conninfo,
                            "INSERT INTO paths (id, path, kind) VALUES (1, 'mods', 'out') ON CONFLICT DO NOTHING;"
                            "INSERT INTO archives (id, fk_path, name, type, file_name, mtime, size, fk_out_path, lang) VALUES (1, 1, 'ModV', '7z', "
                            "'ModV.7z', now(), 1, 1, 'english') ON CONFLICT DO NOTHING;"
                            "INSERT INTO arch_out (id, fk_arch, rel_path, filename, size) VALUES (900, 1, 'Data', 'Refs.esm', " +
                                std::to_string(plugin.b.size()) + ")",
                            nullptr, &err));
        CorpusAddOptions ao;
        ao.plugin = (data / "Refs.esm").wstring();
        ao.conninfo = db.conninfo;
        ao.patterns = patterns;
        ao.hasArchOut = true;
        ao.archOutId = 900;
        const CorpusAddResult r = CorpusAdd(ao);
        CHECK(r.exitCode == 0 && r.decoded);
        if (r.exitCode) fprintf(stderr, "corpus add: %s\n", r.error.c_str());
        const std::string pid = std::to_string(r.pluginId);
        CHECK(db.One("SELECT is_current FROM skyrim.plugin WHERE plugin_id = " + pid) == "t");
        // build-db of the same plugin.
        BuildOptions bo;
        bo.out = (dir / "p.db").wstring();
        bo.data = data.wstring() + L"/";
        bo.loadOrderFile = (dir / "plugins.txt").wstring();
        bo.quiet = true;
        std::string berr;
        CHECK(BuildDb(bo, &berr) == 0);
        sqlite3* h = nullptr;
        std::set<std::string> liteM, liteV, pgM, pgV;
        if (skqe::SqliteOpen16(bo.out, &h) == SQLITE_OK) {
            for (const auto& x : assetrefs::Q(h, "SELECT f.edid || '|' || t.idx || '|' || t.mnam FROM t_stat_mnam t JOIN forms f ON f.id = t.form_id"))
                liteM.insert(x[0]);
            for (const auto& x : assetrefs::Q(h, "SELECT f.edid || '|' || t.source || '|' || t.idx || '|' || t.name FROM t_vmad_scripts t JOIN forms f ON f.id = t.form_id"))
                liteV.insert(x[0]);
        }
        sqlite3_close(h);
        for (const auto& x : db.Q("SELECT f.edid || '|' || s.idx || '|' || s.mnam FROM skyrim.stat_mnam s JOIN skyrim.form f USING (plugin_id, form_key, "
                                  "copy_no) WHERE s.plugin_id = " + pid))
            pgM.insert(x[0]);
        for (const auto& x : db.Q("SELECT f.edid || '|' || s.source || '|' || s.idx || '|' || s.name FROM skyrim.vmad_scripts s JOIN skyrim.form f "
                                  "USING (plugin_id, form_key, copy_no) WHERE s.plugin_id = " + pid))
            pgV.insert(x[0]);
        CHECK(liteM.size() == 4 && pgM == liteM);
        CHECK(liteV.size() >= 5 && pgV == liteV);
        if (pgV != liteV)
            for (const auto& x : pgV) fprintf(stderr, "  pg vmad %s %s\n", x.c_str(), liteV.count(x) ? "" : "(not in build-db)");
        // Searchable by the name alone (an indexed equality on lower(name)) and by path.
        CHECK(db.N("SELECT count(*) FROM skyrim.vmad_scripts WHERE lower(name) = lower('refscripta')") == 2);
        CHECK(db.One("SELECT string_agg(DISTINCT p.path, ',') FROM skyrim.stat_mnam s JOIN skyrim.path p USING (path_id) WHERE lower(s.mnam) = "
                     "'ref\\lod0.nif'") == "meshes\\ref\\lod0.nif");
        CHECK(db.One("SELECT p.path FROM skyrim.vmad_scripts s JOIN skyrim.path p USING (path_id) WHERE s.name = 'RefScriptA'") ==
              "scripts\\refscripta.pex");
        CHECK(db.One("SELECT (SELECT count(*) FROM skyrim.stat_mnam) || '/' || (SELECT count(*) FROM skyrim.vmad_scripts)") ==
              std::to_string(liteM.size()) + "/" + std::to_string(liteV.size()));
        // A re-decode (another decoder version) replaces them, once.
        CHECK(Schema(db, patterns, kCorpusDecoderVersion + 1, 1).exitCode == 0);
        CHECK(db.One("SELECT is_current FROM skyrim.plugin WHERE plugin_id = " + pid) == "f");
        ao.decoderVersionForTest = kCorpusDecoderVersion + 1;
        const CorpusAddResult r2 = CorpusAdd(ao);
        CHECK(r2.exitCode == 0 && r2.decoded && db.N("SELECT count(*) FROM skyrim.stat_mnam") == static_cast<int64_t>(liteM.size()) &&
              db.N("SELECT count(*) FROM skyrim.vmad_scripts WHERE plugin_id = " + std::to_string(r2.pluginId)) == static_cast<int64_t>(liteV.size()));
        CHECK(db.N("SELECT count(*) FROM skyrim.vmad_scripts WHERE plugin_id = " + pid) == 0);
        CHECK(Schema(db, patterns, 0, 1).exitCode == 0);
        ao.decoderVersionForTest = 0;
        CHECK(CorpusAdd(ao).decoded && db.N("SELECT count(*) FROM skyrim.plugin WHERE NOT is_current") == 0);
    }

    // D. add-files: the reference tables, the version change, --kinds.
    const fs::path share = dir / "share";
    const std::string nif = assetrefs::NamedFilesNif(), pex = assetrefs::FetchingScript("FixScript", "Quest"), dds = Dds(4, 4);
    std::string hkx;
    {
        assetrefs::HkxPack project;
        project.objects = {{0, "hkbProjectData"}, {64, "hkbProjectStringData"}};
        project.strings(64 + 48, 400, 440, {"Characters\\XCharacter.hkx"});
        hkx = project.Build();
    }
    const std::string memberNif = corpusassetstest::TexturedNif();
    const std::string bsa = Bsa("meshes\\inbsa", {{"inner.nif", memberNif}, {"inner.dds", Dds(8, 8)}});
    struct F {
        const char* rel;
        const char* name;
        std::string bytes;
    };
    const std::vector<F> files = {{"Data/meshes", "named.nif", nif},       {"Data/meshes/actors/x", "XProject.hkx", hkx},
                                  {"Data/scripts", "FixScript.pex", pex},  {"Data/textures", "plain.dds", dds},
                                  {"Data", "Inner.bsa", bsa},
                                  // a LOD mesh: a nif by its bytes, not by its name (--kinds nif must still find it)
                                  {"Data/meshes/terrain/tamriel/objects", "tamriel.4.0.0.bto", assetloaded::LoadedNif({"textures\\lod\\a.dds"}, false, true)}};
    std::string inserts =
        "INSERT INTO paths (id, path, kind) VALUES (1, 'mods', 'out') ON CONFLICT DO NOTHING;"
        "INSERT INTO archives (id, fk_path, name, type, file_name, mtime, size, fk_out_path, lang) VALUES (1, 1, 'ModV', '7z', 'ModV.7z', now(), 1, 1, "
        "'english') ON CONFLICT DO NOTHING;";
    std::vector<std::string> input;
    for (size_t i = 0; i < files.size(); ++i) {
        corpusassetstest::PutBytes(share / "mods" / "ModV" / files[i].rel / files[i].name, files[i].bytes);
        const uint32_t crc = CorpusCrc32(0, reinterpret_cast<const uint8_t*>(files[i].bytes.data()), files[i].bytes.size());
        inserts += "INSERT INTO arch_out (id, fk_arch, rel_path, filename, mtime, size, crc) VALUES (" + std::to_string(i + 1) + ", 1, '" +
                   files[i].rel + "', '" + files[i].name + "', '2025-01-02 03:04:05+00', " + std::to_string(files[i].bytes.size()) + ", " +
                   std::to_string(static_cast<int32_t>(crc)) + ");";
        input.push_back(std::to_string(i + 1) + "\tmods/ModV/" + files[i].rel + "/" + files[i].name);
    }
    CHECK(CorpusPgQuery(db.conninfo, inserts, nullptr, &err));
    const std::string root = share.string();
    auto run = [&](int version, std::set<std::string> kinds, corpusassetstest::Out* out) {
        CorpusAddFilesOptions o;
        o.conninfo = db.conninfo;
        o.shareRoot = root;
        o.threads = 2;
        o.assetVersionForTest = version;
        o.kinds = std::move(kinds);
        size_t at = 0;
        o.nextLine = [&](std::string* line) {
            if (at >= input.size()) return false;
            *line = input[at++];
            return true;
        };
        std::mutex m;
        o.out = [&](const std::string& s) {
            std::lock_guard<std::mutex> lk(m);
            out->lines.push_back(s);
        };
        o.err = [&](const std::string& s) {
            std::lock_guard<std::mutex> lk(m);
            out->errors.push_back(s);
        };
        return CorpusAddFiles(o);
    };
    auto content = [&](int64_t archOut) { return db.One("SELECT content_id FROM skyrim.file_content WHERE arch_out_id = " + std::to_string(archOut)); };
    corpusassetstest::Out o1;
    const CorpusAddFilesResult r1 = run(1, {}, &o1);
    CHECK(r1.exitCode == 0 && o1.errors.empty() && r1.bsasListed == 1);
    for (const auto& e : o1.errors) fprintf(stderr, "  add-files: %s\n", e.c_str());
    // nif_ref: the behaviour graph and BODYTRI's .tri (the node name "Prn" names no file); the sky shader and the NiSourceTexture
    // that reads a file are asset_nif_texture rows after the texture set's.
    CHECK(db.One("SELECT string_agg(r.block || ':' || r.field || ':' || r.kind || ':' || r.raw || ':' || r.name || ':' || p.path, ',' ORDER BY r.idx) "
                 "FROM skyrim.nif_ref r JOIN skyrim.path p USING (path_id) WHERE r.content_id = " + content(1)) ==
          "BSBehaviorGraphExtraData:BehaviorData:animation:Behaviors\\Door.hkx:door.hkx:meshes\\behaviors\\door.hkx,"
          "NiStringExtraData:BODYTRI:other:actors\\ref\\body.tri:body.tri:meshes\\actors\\ref\\body.tri");
    CHECK(db.One("SELECT string_agg(t.block || ':' || p.path, ',' ORDER BY t.idx) FROM skyrim.asset_nif_texture t JOIN skyrim.path p ON "
                 "p.path_id = t.texture_path_id WHERE t.content_id = " + content(1)) ==
          "BSShaderTextureSet:textures\\ref\\armor_d.dds,BSSkyShaderProperty:textures\\sky\\stars.dds,NiSourceTexture:textures\\sky\\clouds.dds");
    CHECK(db.N("SELECT count(*) FROM skyrim.nif_ref WHERE name = 'body.tri'") == 1);  // the name alone, through its index
    CHECK(db.One("SELECT string_agg(kind || ':' || raw || ':' || name, ',' ORDER BY idx) FROM skyrim.hkx_ref WHERE content_id = " + content(2)) ==
          "character:Characters\\XCharacter.hkx:xcharacter.hkx");
    // pex_form_ref / pex_lookup: as build-assets' pex_form_refs / pex_lookups (tests/test_asset_refs.inc RunPex).
    CHECK(db.One("SELECT string_agg(idx || ':' || function || ':' || callee || ':' || kind || ':' || coalesce(raw_id::text, 'N') || ':' || "
                 "coalesce(form_id::text, 'N') || ':' || coalesce(plugin, 'N') || ':' || plugin_kind || ':' || coalesce(plugin_variable, 'N'), ',' "
                 "ORDER BY idx) FROM skyrim.pex_form_ref WHERE content_id = " + content(3)) ==
          "0:OnInit:Game.GetFormFromFile:literal:2048:2048:fix.esp:literal:N,1:OnInit:Game.GetForm:literal:74565:74565:N:none:N,"
          "2:OnInit:Game.GetFormFromFile:dynamic:N:N:N:variable:pluginVar,3:OnInit:MyWrapper.Fetch:literal:4660:4660:other.esm:literal:N");
    CHECK(db.One("SELECT string_agg(idx || ':' || callee || ':' || kind || ':' || coalesce(arg, 'N'), ',' ORDER BY idx) FROM skyrim.pex_lookup "
                 "WHERE content_id = " + content(3)) ==
          "0:Quest.GetQuest:editor_id:MyQuest,1:Keyword.GetKeyword:editor_id:N,2:Game.GetModByName:mod_name:Dep.esp");
    CHECK(db.N("SELECT count(*) FROM skyrim.pex_lookup WHERE lower(arg) = 'myquest'") == 1 && db.N("SELECT count(*) FROM skyrim.pex_form_ref WHERE plugin = 'fix.esp'") == 1);
    // The member nif inside the BSA got its facts too.
    const std::string innerNif = db.One("SELECT b.content_id FROM skyrim.bsa_file b JOIN skyrim.path p USING (path_id) WHERE p.path = 'meshes\\inbsa\\inner.nif'");
    const std::string innerDds = db.One("SELECT b.content_id FROM skyrim.bsa_file b JOIN skyrim.path p USING (path_id) WHERE p.path = 'meshes\\inbsa\\inner.dds'");
    CHECK(db.N("SELECT count(*) FROM skyrim.asset_nif WHERE content_id = " + innerNif) == 1);
    CHECK(db.N("SELECT count(*) FROM skyrim.extraction WHERE NOT is_current") == 0);

    // 1 -> 2: the nif, hkx and pex contents (loose and in the BSA) become stale, nothing else.
    const std::string keptAt = db.One("SELECT string_agg(x.content_id || '@' || x.at, ',' ORDER BY x.content_id, x.extractor_id) FROM skyrim.extraction x "
                                      "JOIN skyrim.extractor e USING (extractor_id) WHERE e.name IN ('asset-dds', 'bsa-list')");
    const std::string listing = db.One("SELECT string_agg(path_id || ':' || coalesce(content_id::text, '-'), ',' ORDER BY path_id) FROM skyrim.bsa_file");
    CHECK(Schema(db, patterns, 0, 2).exitCode == 0);
    CHECK(db.One("SELECT string_agg(x.content_id::text, ',' ORDER BY x.content_id) FROM skyrim.extraction x WHERE NOT x.is_current") ==
          db.One("SELECT string_agg(c::text, ',' ORDER BY c) FROM unnest(ARRAY[" + content(1) + ", " + content(2) + ", " + content(3) + ", " + innerNif +
                 ", " + content(6) + "]::bigint[]) c"));
    CHECK(db.One("SELECT kind FROM skyrim.content WHERE content_id = " + content(6)) == "nif");
    {
        const Value st = Status(db);
        CHECK(StaleOf(st, "nif_ref") == 3 && StaleOf(st, "asset_nif") == 3 && StaleOf(st, "hkx_ref") == 1 && StaleOf(st, "pex_lookup") == 1 &&
              StaleOf(st, "asset_dds") == 0 && StaleOf(st, "bsa_file") == 0);
    }
    // A run of another version than the recorded one is refused.
    corpusassetstest::Out bad;
    CHECK(run(1, {}, &bad).exitCode == 1);
    // --kinds nif,hkx,pex: exactly those read again (the BSA opened only for its nif, its listing kept); the dds untouched.
    corpusassetstest::Out o2;
    const CorpusAddFilesResult r2 = run(2, {"nif", "hkx", "pex"}, &o2);
    CHECK(r2.exitCode == 0 && o2.errors.empty() && r2.factsWritten == 5 && r2.bsasListed == 0 && r2.skipped == 1);  // plain.dds skipped
    CHECK(!o2.lines.empty() && o2.lines.back().find("\"bsa_member_reads\":1,\"bsa_members_read\":1") != std::string::npos);
    if (!o2.lines.empty()) fprintf(stderr, "%s", getenv("SKQE_TEST_DUMP") ? (o2.lines.back() + "\n").c_str() : "");
    CHECK(db.N("SELECT count(*) FROM skyrim.extraction WHERE NOT is_current") == 0);
    CHECK(db.One("SELECT string_agg(x.content_id || '@' || x.at, ',' ORDER BY x.content_id, x.extractor_id) FROM skyrim.extraction x JOIN "
                 "skyrim.extractor e USING (extractor_id) WHERE e.name IN ('asset-dds', 'bsa-list')") == keptAt);
    CHECK(db.One("SELECT string_agg(path_id || ':' || coalesce(content_id::text, '-'), ',' ORDER BY path_id) FROM skyrim.bsa_file") == listing);
    CHECK(db.N("SELECT count(*) FROM skyrim.extraction x JOIN skyrim.extractor e USING (extractor_id) WHERE e.version <> 'assets 2'") == 0);
    CHECK(db.N("SELECT count(*) FROM skyrim.nif_ref WHERE content_id = " + content(1)) == 2 && db.N("SELECT count(*) FROM skyrim.pex_form_ref") == 4);
    CHECK(db.N("SELECT count(*) FROM skyrim.asset_nif WHERE content_id = " + innerNif) == 1 && innerDds != "<none>");
    // Again: nothing to read.
    corpusassetstest::Out o3;
    const CorpusAddFilesResult r3 = run(2, {"nif", "hkx", "pex"}, &o3);
    CHECK(r3.exitCode == 0 && r3.bytesRead == 0 && r3.factsWritten == 0);
    corpusassetstest::Out o4;
    CHECK(run(2, {}, &o4).alreadyThere == static_cast<int64_t>(files.size()));

    // E. status and declare-current.
    {
        const Value st = Status(db);
        CHECK(st.Find("stale_total") && st.Find("stale_total")->AsInt() == 0);
        CHECK(st.Find("versions") && st.Find("versions")->Find("asset_extractor")->AsString() == "assets 2");
        // Another build's versions: refused.
        const CorpusDeclareResult other = Declare(db, patterns, {"asset_dds"}, false, 0, 3);
        CHECK(other.exitCode == 1 && other.error.find("the database's current assets version is 'assets 2'") != std::string::npos);
        CHECK(Declare(db, patterns, {"no_such_table"}).exitCode == 1);
        CHECK(Declare(db, patterns, {"asset_dds"}).exitCode == 0);
        // Everything: zero stale anywhere, so every table.
        const CorpusDeclareResult all = Declare(db, patterns, {}, true);
        CHECK(all.exitCode == 0 && all.declared == db.N("SELECT count(*) FROM skyrim.table_status"));
        CHECK(db.N("SELECT count(*) FROM skyrim.table_status WHERE state <> 'current' OR verified_release <> 'testrelease' OR row_count IS NULL") == 0);
        CHECK(db.One("SELECT row_count FROM skyrim.table_status WHERE table_name = 'nif_ref'") == db.One("SELECT count(*) FROM skyrim.nif_ref"));
        CHECK(db.One("SELECT component || ' ' || component_version FROM skyrim.table_status WHERE table_name = 'form'") ==
              "decoder " + std::to_string(kCorpusDecoderVersion));
        CHECK(db.One("SELECT component || ' ' || component_version FROM skyrim.table_status WHERE table_name = 'string_entry'") == "strings 1");
        // A version change moves the tables it makes stale from 'current' to 'upgrading', and only those.
        CHECK(Schema(db, patterns, kCorpusDecoderVersion + 1, 2).exitCode == 0);
        CHECK(db.One("SELECT state FROM skyrim.table_status WHERE table_name = 'form'") == "upgrading" &&
              db.One("SELECT state FROM skyrim.table_status WHERE table_name = 't_stat'") == "upgrading" &&
              db.One("SELECT state FROM skyrim.table_status WHERE table_name = 'asset_nif'") == "current" &&
              db.One("SELECT state FROM skyrim.table_status WHERE table_name = 'path'") == "current");
        const CorpusDeclareResult refused = Declare(db, patterns, {"form", "path"}, false, kCorpusDecoderVersion + 1, 2);
        CHECK(refused.exitCode == 1 && refused.error.find("form: 1 stale feeders") != std::string::npos);
        CHECK(db.One("SELECT state FROM skyrim.table_status WHERE table_name = 'form'") == "upgrading");  // nothing changed
        // status says what is stale; the text names the plugin count; no orphans.
        const CorpusStatusResult txt = CorpusPgStatus(db.conninfo);
        CHECK(txt.exitCode == 0 && txt.text.find("plugins not current: 1 of 1") != std::string::npos && txt.staleTotal == 1 &&
              txt.orphanPlugins == 0 && txt.orphanContents == 0);
        // S2: back to a lower decoder without --set-data-versions: refused, nothing recorded or marked.
        const CorpusPgSchemaResult down = Schema(db, patterns, 0, 2, false);
        CHECK(down.exitCode == 1 && down.error.find("(lower)") != std::string::npos && down.error.find("--set-data-versions") != std::string::npos);
        CHECK(db.One("SELECT version FROM skyrim.data_version WHERE component = 'decoder'").rfind("decoder " + std::to_string(kCorpusDecoderVersion + 1), 0) == 0);
        // ... and another catalog (--patterns of a development build) the same.
        {
            std::string pt, e;
            CorpusExtractorVersion(patterns, 0, &pt, &e);
            const fs::path otherCatalog = dir / "other_patterns.json";
            std::ofstream(otherCatalog, std::ios::binary) << pt << "\n";  // a byte more: another catalog hash
            CorpusPgSchemaOptions co;
            co.decoderVersionForTest = kCorpusDecoderVersion + 2;
            co.assetVersionForTest = 2;
            const CorpusPgSchemaResult cat = CorpusPgSchema(db.conninfo, otherCatalog.wstring(), co);
            CHECK(cat.exitCode == 1 && cat.error.find("(another catalog)") != std::string::npos);
        }
        CHECK(Schema(db, patterns, 0, 2).exitCode == 0);  // back, on purpose (forced)
        // S5: a row is current only when a writer wrote it at that version: the plugin stays stale until it is added again.
        CHECK(db.One("SELECT is_current FROM skyrim.plugin") == "f");
        CorpusAddOptions ao;
        ao.plugin = (dir / "Data" / "Refs.esm").wstring();
        ao.conninfo = db.conninfo;
        ao.patterns = patterns;
        ao.hasArchOut = true;
        ao.archOutId = 900;
        CHECK(CorpusAdd(ao).decoded);
        CHECK(Declare(db, patterns, {"form"}).exitCode == 0 && db.One("SELECT state FROM skyrim.table_status WHERE table_name = 'form'") == "current");
        // A hand-marked stale row survives another component's version change.
        CHECK(CorpusPgQuery(db.conninfo, "UPDATE skyrim.plugin SET is_current = false", nullptr, &err));
        CHECK(Schema(db, patterns, 0, 3).exitCode == 0 && db.One("SELECT is_current FROM skyrim.plugin") == "f");
        CHECK(Schema(db, patterns, 0, 2).exitCode == 0 && CorpusAdd(ao).decoded);
        // S1: pg-schema records another decoder while an add holds its content lock (before it writes): the add refuses, stores
        // nothing; the version row it reads FOR SHARE makes a later pg-schema wait for an add that is writing.
        {
            const int64_t forms = db.N("SELECT count(*) FROM skyrim.form");
            CHECK(CorpusPgQuery(db.conninfo, "UPDATE skyrim.plugin SET is_current = false", nullptr, &err));  // so the add decodes
            CorpusAddOptions race = ao;
            race.afterLockForTest = [&] { CHECK(Schema(db, patterns, kCorpusDecoderVersion + 1, 2).exitCode == 0); };
            const CorpusAddResult raced = CorpusAdd(race);
            CHECK(raced.exitCode == 1 && raced.error.find("is no longer decoder " + std::to_string(kCorpusDecoderVersion)) != std::string::npos);
            CHECK(db.N("SELECT count(*) FROM skyrim.form") == forms && db.N("SELECT count(*) FROM skyrim.plugin WHERE is_current") == 0);
            CHECK(Schema(db, patterns, 0, 2).exitCode == 0 && CorpusAdd(ao).decoded);
        }
    }

    // R2-M1: a writer that already holds its version row FOR SHARE and has written its rows (is_current) when pg-schema starts
    // recording another version: pg-schema waits for it before it marks anything, so its rows end stale.
    {
        CorpusAddOptions w;
        w.plugin = (dir / "Data" / "Refs.esm").wstring();
        w.conninfo = db.conninfo;
        w.patterns = patterns;
        w.hasArchOut = true;
        w.archOutId = 900;
        CHECK(CorpusPgQuery(db.conninfo, "UPDATE skyrim.plugin SET is_current = false", nullptr, &err));  // so it decodes
        std::thread registrar;
        CorpusPgSchemaResult rec;
        w.beforeCommitForTest = [&] {
            registrar = std::thread([&] { rec = Schema(db, patterns, kCorpusDecoderVersion + 1, 2); });
            // Until pg-schema waits on the version row (a lock wait of another session), at most 10 s.
            Db watch{db.conninfo};
            for (int i = 0; i < 100; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                if (watch.N("SELECT count(*) FROM pg_stat_activity WHERE datname = current_database() AND wait_event_type = 'Lock' AND pid <> "
                            "pg_backend_pid()") > 0)
                    break;
            }
        };
        const CorpusAddResult wr = CorpusAdd(w);
        if (registrar.joinable()) registrar.join();
        CHECK(wr.exitCode == 0 && wr.decoded && rec.exitCode == 0);
        CHECK(db.One("SELECT is_current FROM skyrim.plugin WHERE plugin_id = " + std::to_string(wr.pluginId)) == "f");
        CHECK(Schema(db, patterns, 0, 2).exitCode == 0);
        w.beforeCommitForTest = nullptr;
        CHECK(CorpusAdd(w).decoded && db.N("SELECT count(*) FROM skyrim.plugin WHERE NOT is_current") == 0);
    }

    // G (S4). A string reader version change: the string files read again replace their entries and their old extraction
    // rows, so string_entry becomes current.
    {
        Bytes hedr;
        hedr.f32(1.71f).u32(1).u32(0x801);
        Bytes loc = Rec("TES4", 0, Sub("HEDR", hedr), 0x80);
        loc.add(Group("WEAP", 0, Rec("WEAP", 0x800, Sub("EDID", Zstring("LocSword2")).add(Sub("FULL", Bytes().u32(1))))));
        corpuspgtest::Put(dir / "loc2" / "Loc2.esp", loc.b);
        corpuspgtest::Put(dir / "loc2" / "Strings" / "Loc2_english.STRINGS", WriteStringFile(0, {{1, "Second Sword"}}));
        CorpusAddOptions lo;
        lo.plugin = (dir / "loc2" / "Loc2.esp").wstring();
        lo.conninfo = db.conninfo;
        lo.patterns = patterns;
        CHECK(CorpusAdd(lo).exitCode == 0);
        const std::string sx = "SELECT string_agg(e.version || ':' || x.is_current, ',' ORDER BY e.version) FROM skyrim.extraction x JOIN "
                               "skyrim.extractor e USING (extractor_id) WHERE e.name = 'skqe-strings'";
        CHECK(db.One(sx) == "strings 1:true");
        CHECK(Schema(db, patterns, 0, 2, false, 2).exitCode == 0);  // forward: no flag needed
        CHECK(db.One(sx) == "strings 1:false" && StaleOf(Status(db), "string_entry") == 1);
        lo.stringsVersionForTest = 2;
        const CorpusAddResult r = CorpusAdd(lo);
        CHECK(r.exitCode == 0);
        CHECK(db.One(sx) == "strings 2:true" && StaleOf(Status(db), "string_entry") == 0);
        CHECK(db.One("SELECT t.body FROM skyrim.string_entry s JOIN skyrim.text t USING (text_id)") == "Second Sword");
    }

    // H. prune-orphans: an orphan plugin (no file left) sharing a text with a held one; Loc2 and its string file (added from
    // outside the share above) are orphans too. Embeddings (as search_vector.sql: ON DELETE CASCADE from skyrim.text; a real[]
    // here, pgvector is not on the test servers) go only with the texts removed.
    {
        CHECK(CorpusPgQuery(db.conninfo,
                            "CREATE TABLE skyrim.text_embedding (text_id bigint NOT NULL REFERENCES skyrim.text ON DELETE CASCADE, model_id "
                            "smallint NOT NULL, embedding real[] NOT NULL, PRIMARY KEY (text_id, model_id))",
                            nullptr, &err));
        Bytes live = Header({});
        live.add(Group("WEAP", 0, Rec("WEAP", 0x800, Sub("EDID", Zstring("LiveSword")).add(Sub("FULL", Zstring("Shared Name"))))));
        Bytes orph = Header({});
        orph.add(Group("WEAP", 0, Rec("WEAP", 0x800, Sub("EDID", Zstring("OrphSword")).add(Sub("FULL", Zstring("Shared Name"))))
                                     .add(Rec("WEAP", 0x801, Sub("EDID", Zstring("OrphAxe")).add(Sub("FULL", Zstring("Only Orphan Text")))))));
        // Gone.esp: held when added, then nas-corpus removes its file (the arch_out row; the link goes by the cascade and is
        // logged in file_content_gone) and logs the archive in its own public.archive_deleted.
        Bytes gone = Header({});
        gone.add(Group("WEAP", 0, Rec("WEAP", 0x800, Sub("EDID", Zstring("GoneSword")).add(Sub("FULL", Zstring("Gone Text"))))));
        corpuspgtest::Put(dir / "prune" / "Live.esp", live.b);
        corpuspgtest::Put(dir / "prune" / "Orph.esp", orph.b);
        corpuspgtest::Put(dir / "prune" / "Gone.esp", gone.b);
        CHECK(CorpusPgQuery(db.conninfo,
                            "INSERT INTO arch_out (id, fk_arch, rel_path, filename, size) VALUES (901, 1, 'Data', 'Live.esp', " +
                                std::to_string(live.b.size()) + "), (902, 1, 'Data', 'Gone.esp', " + std::to_string(gone.b.size()) + ")",
                            nullptr, &err));
        CorpusAddOptions a;
        a.conninfo = db.conninfo;
        a.patterns = patterns;
        a.stringsVersionForTest = 2;  // (G recorded strings 2)
        a.plugin = (dir / "prune" / "Gone.esp").wstring();
        a.hasArchOut = true;
        a.archOutId = 902;
        CHECK(CorpusAdd(a).exitCode == 0 && db.One("SELECT arch_id FROM skyrim.file_content WHERE arch_out_id = 902") == "1");
        CHECK(CorpusPgQuery(db.conninfo,
                            "SET ROLE skqe_test_nas; DELETE FROM arch_out WHERE id = 902; RESET ROLE;"
                            "CREATE TABLE archive_deleted (id bigserial PRIMARY KEY, kind text, arch_id bigint, path text, file_name text, sha256 bytea, "
                            "size bigint, game text, mod_id int, file_id bigint, version text, files int, deleted_at timestamptz, reason text NOT NULL, "
                            "deleted_by text, host text);"
                            "INSERT INTO archive_deleted (kind, arch_id, path, file_name, mod_id, file_id, version, files, deleted_at, reason) VALUES "
                            "('files', 1, 'mods', 'ModV.7z', 77, 88, '1.0', 1, '2026-12-12 10:00:00+00', 'test removal')",
                            nullptr, &err));
        CHECK(db.One("SELECT arch_out_id || ':' || arch_id FROM skyrim.file_content_gone") == "902:1");
        a.plugin = (dir / "prune" / "Live.esp").wstring();
        a.hasArchOut = true;
        a.archOutId = 901;
        const CorpusAddResult lr = CorpusAdd(a);
        a.plugin = (dir / "prune" / "Orph.esp").wstring();
        a.hasArchOut = false;
        const CorpusAddResult orr = CorpusAdd(a);
        CHECK(lr.exitCode == 0 && orr.exitCode == 0);
        CHECK(CorpusPgQuery(db.conninfo, "INSERT INTO skyrim.text_embedding SELECT text_id, 1, ARRAY[1.0]::real[] FROM skyrim.text", nullptr, &err));
        // The BSA of D goes too (its arch_out row 5 removed): its two files are held only through it.
        CHECK(CorpusPgQuery(db.conninfo, "SET ROLE skqe_test_nas; DELETE FROM arch_out WHERE id = 5; RESET ROLE", nullptr, &err));
        CHECK(db.N("SELECT count(*) FROM skyrim.file_content_gone WHERE arch_out_id IN (5, 902)") == 2);  // the cascade, as that role: logged
        const Value st = Status(db);
        CHECK(st.Find("orphans")->Find("plugins")->AsInt() == 3 && st.Find("orphans")->Find("contents")->AsInt() == 7);  // Orph, Gone, Loc2 + its strings, the BSA + 2 files
        const CorpusDeclareResult blocked = Declare(db, patterns, {"path"}, false, 0, 2, 2);
        CHECK(blocked.exitCode == 1 && blocked.error.find("3 plugins and 7 contents are orphans") != std::string::npos &&
              blocked.error.find("prune-orphans --apply") != std::string::npos);
        const std::string counts = "SELECT (SELECT count(*) FROM skyrim.plugin) || '/' || (SELECT count(*) FROM skyrim.content) || '/' || (SELECT "
                                   "count(*) FROM skyrim.text) || '/' || (SELECT count(*) FROM skyrim.text_embedding) || '/' || (SELECT count(*) FROM "
                                   "skyrim.form) || '/' || (SELECT count(*) FROM skyrim.removed)";
        const std::string before = db.One(counts);
        auto prune = [&](bool apply, int64_t grace, int64_t max, bool unlinked, bool unlogged, bool dryRun = false) {
            CorpusPruneOptions po;
            po.conninfo = db.conninfo;
            po.apply = apply;
            po.dryRun = dryRun;
            po.reason = "test prune";
            po.graceSeconds = grace;
            po.maxContents = max;
            po.includeUnlinked = unlinked;
            po.includeUnlogged = unlogged;
            po.feedPaths = "%";
            const CorpusPruneResult r = CorpusPgPruneOrphans(po);
            if (r.exitCode && !apply) fprintf(stderr, "prune: %s\n", r.error.c_str());
            return r;
        };
        // R3-S1: this arch_out has no added_at (an insertion time): the backlog cannot be known, --apply refuses and says so.
        const CorpusPruneResult unknown = prune(true, 7 * 86400, 1000, false, false);
        CHECK(unknown.exitCode == 1 && unknown.error.find("has no added_at column") != std::string::npos && db.One(counts) == before);
        CHECK(CorpusPgQuery(db.conninfo, "ALTER TABLE arch_out ADD COLUMN added_at timestamptz NOT NULL DEFAULT now()", nullptr, &err));
        // (a) Evidence: the BSA and Gone.esp lost their links just now (too recent for the 7-day grace); Orph, Loc2 and its
        // strings have no logged link (kept unless --include-unlogged). A dry run changes nothing.
        CorpusPruneResult d = prune(false, 7 * 86400, 1000, false, false);
        CHECK(d.exitCode == 0 && d.contents == 0 && d.tooRecent == 2 && d.unlogged == 3 && db.One(counts) == before);
        CHECK(prune(true, 7 * 86400, 1000, false, false).contents == 0 && db.One(counts) == before);
        CHECK(CorpusPgQuery(db.conninfo, "UPDATE skyrim.file_content_gone SET gone_at = now() - interval '8 days'", nullptr, &err));
        d = prune(false, 7 * 86400, 1000, false, false);
        CHECK(d.contents == 2 && d.tooRecent == 0 && d.unlogged == 3 && d.plugins == 1);
        // (b) An arch_out row with no link and Gone.esp's size: probably the same file re-listed under a new id: kept.
        // (c) It is also the watcher's backlog (newer than the grace period): --apply refuses the whole run.
        CHECK(CorpusPgQuery(db.conninfo, "INSERT INTO arch_out (id, fk_arch, rel_path, filename, size) VALUES (903, 1, 'Data', 'GoneAgain.esp', " +
                                             std::to_string(gone.b.size()) + ")",
                            nullptr, &err));
        d = prune(false, 7 * 86400, 1000, false, false);
        CHECK(d.matched == 1 && d.contents == 1 && d.unlinkedRecent == 1 && d.message.find("--apply would refuse") != std::string::npos);
        const CorpusPruneResult refused = prune(true, 7 * 86400, 1000, false, false);
        CHECK(refused.exitCode == 1 && refused.error.find("1 arch_out rows of the files skqe is fed are pending") != std::string::npos &&
              db.One(counts) == before);
        // (e) --dry-run wins over --apply.
        CHECK(prune(true, 7 * 86400, 1000, true, true, true).exitCode == 0 && db.One(counts) == before);
        // R3-S2: a loose file, not linked yet, of the size of the BSA's inner.dds: that file of the BSA is kept.
        CHECK(CorpusPgQuery(db.conninfo, "INSERT INTO arch_out (id, fk_arch, rel_path, filename, size, added_at) VALUES (904, 1, 'Data/meshes/inbsa', "
                                         "'inner.dds', " + std::to_string(Dds(8, 8).size()) + ", '2000-01-01 00:00:00+00')",
                            nullptr, &err));
        // (d) --max: at most 1 content (the BSA, with its nif) with --include-unlinked: Gone.esp stays (matched).
        CorpusPruneResult one = prune(true, 7 * 86400, 1, true, false);
        CHECK(one.exitCode == 0 && one.contents == 1 && one.members == 1 && one.plugins == 0 && one.leftOver == 0 && one.matched == 2);
        if (one.exitCode) fprintf(stderr, "prune: %s\n", one.error.c_str());
        CHECK(db.N("SELECT count(*) FROM skyrim.removed WHERE what LIKE 'a file of removed BSA content %'") == 1 &&
              db.N("SELECT count(*) FROM skyrim.bsa") == 0);
        CHECK(CorpusPgQuery(db.conninfo, "DELETE FROM arch_out WHERE id IN (903, 904)", nullptr, &err));
        // Pending also: an old row (added_at 2000-01-01, as nas-corpus's rows from before the column) that is not extracted, and a
        // linked row whose size changed in place since skqe hashed it. An old, extracted, unlinked row is not.
        CHECK(CorpusPgQuery(db.conninfo, "INSERT INTO arch_out (id, fk_arch, rel_path, filename, size, added_at, out) VALUES (905, 1, 'Data', "
                                         "'Old.esp', 1, '2000-01-01 00:00:00+00', now())",
                            nullptr, &err));
        CHECK(prune(false, 7 * 86400, 1000, false, true).unlinkedRecent == 0);
        CHECK(CorpusPgQuery(db.conninfo, "UPDATE arch_out SET out = NULL WHERE id = 905", nullptr, &err));
        {
            // R4-S2: an old row never extracted is not the backlog (nas-corpus leaves such files so for ever): reported, not blocking.
            const CorpusPruneResult ux = prune(false, 7 * 86400, 1000, false, true);
            CHECK(ux.unlinkedRecent == 0 && ux.unextracted == 1 && ux.message.find("1 fed files never extracted") != std::string::npos);
        }
        // R4-S4: a --feed-paths that names no archive: --apply refuses (the backlog check would count nothing).
        {
            CorpusPruneOptions nf;
            nf.conninfo = db.conninfo;
            nf.apply = true;
            nf.feedPaths = "no/such/folder/%";
            const CorpusPruneResult r = CorpusPgPruneOrphans(nf);
            CHECK(r.exitCode == 1 && r.error.find("matches no archive") != std::string::npos);
            nf.apply = false;
            const CorpusPruneResult dr = CorpusPgPruneOrphans(nf);
            CHECK(dr.exitCode == 0 && dr.fedArchives == 0 && dr.message.find("0 archives under --feed-paths") != std::string::npos);
        }
        CHECK(CorpusPgQuery(db.conninfo, "DELETE FROM arch_out WHERE id = 905; UPDATE arch_out SET size = size + 1, out = now() WHERE id = 1", nullptr,
                            &err));
        CHECK(prune(false, 7 * 86400, 1000, false, true).unlinkedRecent == 1 && prune(true, 7 * 86400, 1000, false, true).exitCode == 1);
        CHECK(CorpusPgQuery(db.conninfo, "UPDATE arch_out SET size = size - 1 WHERE id = 1", nullptr, &err));
        // R4-S1: an unlinked, old, extracted Orph.esm of Orph.esp's size (a re-release renamed): Orph.esp, which has no logged
        // link, is kept even with --include-unlogged.
        CHECK(CorpusPgQuery(db.conninfo, "INSERT INTO arch_out (id, fk_arch, rel_path, filename, size, added_at, out) VALUES (906, 1, 'Data', "
                                         "'Orph.esm', " + std::to_string(orph.b.size()) + ", '2000-01-01 00:00:00+00', now())",
                            nullptr, &err));
        // Then the rest, unlogged ones included, one at a time (--max 1): inner.dds (no logged link of its own), Loc2.esp, its
        // string file, Gone.esp; Orph.esp once its look-alike is gone.
        int64_t texts = 0, plugins = 0, contents = 0;
        for (int i = 0; i < 6; ++i) {
            const CorpusPruneResult r = prune(true, 7 * 86400, 1, false, true);
            CHECK(r.exitCode == 0);
            texts += r.texts;
            plugins += r.plugins;
            contents += r.contents;
            if (r.contents == 0) break;
            CHECK(r.contents == 1 && (r.leftOver == 3 - i || i >= 3));
        }
        CHECK(contents == 4 && plugins == 2 && texts == 2 && db.N("SELECT count(*) FROM skyrim.plugin WHERE plugin_id = " + std::to_string(orr.pluginId)) == 1);
        CHECK(CorpusPgQuery(db.conninfo, "DELETE FROM arch_out WHERE id = 906", nullptr, &err));
        {
            const CorpusPruneResult r = prune(true, 7 * 86400, 1, false, true);
            CHECK(r.exitCode == 0 && r.contents == 1 && r.plugins == 1);
            texts += r.texts;
            plugins += r.plugins;
            contents += r.contents;
        }
        CHECK(contents == 5 && plugins == 3 && texts == 3);  // "Only Orphan Text", "Second Sword", "Gone Text"
        // The shared text and its embedding stay (the held plugin uses it); the orphan-only texts and their embeddings go.
        CHECK(db.N("SELECT count(*) FROM skyrim.text t JOIN skyrim.text_embedding e USING (text_id) WHERE t.body = 'Shared Name'") == 1);
        CHECK(db.N("SELECT count(*) FROM skyrim.text WHERE body IN ('Only Orphan Text', 'Second Sword', 'Gone Text')") == 0);
        CHECK(db.N("SELECT count(*) FROM skyrim.text_embedding") == db.N("SELECT count(*) FROM skyrim.text"));
        CHECK(db.N("SELECT count(*) FROM skyrim.form WHERE plugin_id = " + std::to_string(lr.pluginId)) == 1 &&
              db.N("SELECT count(*) FROM skyrim.plugin WHERE plugin_id = " + std::to_string(orr.pluginId)) == 0 &&
              db.N("SELECT count(*) FROM skyrim.t_weap WHERE plugin_id = " + std::to_string(orr.pluginId)) == 0 &&
              db.N("SELECT count(*) FROM skyrim.text_use WHERE plugin_id = " + std::to_string(orr.pluginId)) == 0);
        CHECK(db.N("SELECT count(*) FROM skyrim.string_entry") == 0 && db.N("SELECT count(*) FROM skyrim.string_table") == 0);
        CHECK(db.One("SELECT string_agg(what, ' | ' ORDER BY removed_id) FROM skyrim.removed WHERE kind = 'plugin'") ==
              "plugin Loc2.esp | plugin Gone.esp; files Gone.esp (arch_out 902) | plugin Orph.esp");
        CHECK(db.N("SELECT count(*) FROM skyrim.removed WHERE reason = 'test prune' AND sha256 IS NOT NULL AND rows_removed > 0") == 7);
        // Gone.esp's archive from nas-corpus's log (the BSA's and its files' too: the same archive); the unlogged ones none.
        CHECK(db.One("SELECT source_archive || '|' || source_mod_id || '|' || source_file_id || '|' || source_version || '|' || source_reason || '|' || "
                     "(source_deleted_at = '2026-12-12 10:00:00+00') FROM skyrim.removed WHERE what LIKE 'plugin Gone.esp%'") ==
              "mods/ModV.7z|77|88|1.0|test removal|true");
        CHECK(db.N("SELECT count(*) FROM skyrim.removed WHERE source_reason IS NULL") == 4);
        const std::string after = db.One(counts);
        CHECK(prune(true, 7 * 86400, 0, false, true).contents == 0 && db.One(counts) == after);  // again: nothing left, nothing changed
        CHECK(Status(db).Find("orphans")->Find("contents")->AsInt() == 0 &&
              Declare(db, patterns, {"path", "form"}, false, 0, 2, 2).exitCode == 0);
    }

    tfs::remove_all(dir, ec);
    CHECK(CorpusPgQuery(server, "DROP DATABASE " + dbName + " WITH (FORCE)", nullptr, &err));
    std::string ignoredRole;
    CorpusPgQuery(server, "DROP ROLE IF EXISTS skqe_test_nas", nullptr, &ignoredRole);  // (other test databases may still name it)
}

}  // namespace corpusv2test
