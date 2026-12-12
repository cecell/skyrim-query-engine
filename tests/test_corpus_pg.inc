// skqe corpus add / pg-schema (src/corpus_pg.h) against a real PostgreSQL: $SKQE_TEST_PG names a server (a libpq
// "key=value" connection string whose role may CREATE DATABASE, e.g. "host=127.0.0.1 port=55432 user=skqe
// dbname=postgres"). The test makes a database of its own (skqe_test_<pid>_<time>), with minimal copies of nas-corpus's
// public tables and schema skyrim from pg-schema, and drops it at the end; it never touches another database. Without
// SKQE_PG support, without $SKQE_TEST_PG or without a server, the cases are skipped (counted).
// Cases: a small plain plugin, a localized plugin with string tables in two languages, a damaged and an unreadable
// plugin, the same bytes twice (decoded once), the same bytes under two names, two parallel adds of one file, an
// arch_out match by path (and by --arch-out), no arch_out match; forms and keys equal the SQLite corpus engine's.
// Included by tests/test_skqe.cpp after the Bytes builders.
#include <functional>
#include <thread>

#include "corpus.h"
#include "corpus_decode.h"
#include "corpus_pg.h"
#include "string_tables.h"

namespace corpuspgtest {

namespace fs = std::filesystem;
using Rows = std::vector<std::vector<std::string>>;

inline void Put(const fs::path& p, const std::vector<uint8_t>& b) {
    tfs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary);
    f.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
}

struct Db {
    std::string conninfo;
    Rows Q(const std::string& sql) const {
        Rows r;
        std::string err;
        if (!CorpusPgQuery(conninfo, sql, &r, &err)) {
            fprintf(stderr, "query failed: %s\n  %s\n", sql.c_str(), err.c_str());
            ++g_failed;
        }
        return r;
    }
    std::string One(const std::string& sql) const {
        const Rows r = Q(sql);
        return r.empty() || r[0].empty() ? std::string("<none>") : r[0][0];
    }
    int64_t N(const std::string& sql) const { return strtoll(One(sql).c_str(), nullptr, 10); }
};

// Every table of schema skyrim with its row count, and the run table: what "changes nothing" compares.
inline std::string Snapshot(const Db& db) {
    std::string out;
    for (const char* t : {"content", "file_content", "path", "plugin_name", "plugin", "plugin_master", "plugin_problem",
                          "string_table", "string_entry", "plugin_strings", "t_weap", "t_tes4", "t_subrecord_raw", "st_tables", "form", "form_ref", "asset_ref", "ref_field", "text", "text_use", "extractor",
                          "extraction", "run", "text_language"})
        out += std::string(t) + "=" + db.One(std::string("SELECT count(*) FROM skyrim.") + t) + " ";
    out += "maxrun=" + db.One("SELECT coalesce(max(run_id), 0) FROM skyrim.run") +
           " hashed=" + db.One("SELECT coalesce(max(hashed_at)::text, '-') FROM skyrim.file_content");
    return out;
}

inline const char kPublicTables[] = R"SQL(
CREATE EXTENSION IF NOT EXISTS pg_trgm WITH SCHEMA public;
CREATE TABLE paths (id bigserial PRIMARY KEY, path text NOT NULL UNIQUE, kind text NOT NULL, lang text, fk_out bigint REFERENCES paths);
CREATE TABLE archives (id bigserial PRIMARY KEY, fk_path bigint NOT NULL REFERENCES paths, name text NOT NULL, type text NOT NULL,
  file_name text NOT NULL, mtime timestamptz NOT NULL, size bigint NOT NULL, sha256 bytea, fk_out_path bigint REFERENCES paths,
  lang text NOT NULL DEFAULT 'english', mod_id int, version text, file_id bigint, UNIQUE (fk_path, name, type));
CREATE TABLE arch_out (id bigserial PRIMARY KEY, fk_arch bigint NOT NULL REFERENCES archives ON DELETE CASCADE,
  rel_path text NOT NULL, filename text NOT NULL, mtime timestamptz, size bigint NOT NULL, crc integer, out timestamptz,
  pass timestamptz, pass_ok boolean, UNIQUE (fk_arch, rel_path, filename));
)SQL";

inline void Run(const std::wstring& patterns) {
    if (!CorpusPgBuilt()) {
        SKIP_TEST("corpus add: this build has no PostgreSQL support (SKQE_PG)");
        return;
    }
    std::string server;
    if (!skqe::platform::GetEnvUtf8("SKQE_TEST_PG", &server) || server.empty()) {
        SKIP_TEST("corpus add: SKQE_TEST_PG is not set to a test PostgreSQL server");
        return;
    }
    std::string err;
    Rows rows;
    if (!CorpusPgQuery(server, "SELECT 1", &rows, &err)) {
        SKIP_TEST("corpus add: no test PostgreSQL at SKQE_TEST_PG (%s)", err.c_str());
        return;
    }
    const std::string dbName = "skqe_test_" + std::to_string(skqe::platform::ProcessId()) + "_" +
                               std::to_string(static_cast<long long>(time(nullptr)));
    if (!CorpusPgQuery(server, "CREATE DATABASE " + dbName, nullptr, &err)) {
        SKIP_TEST("corpus add: the SKQE_TEST_PG role cannot create a database (%s)", err.c_str());
        return;
    }
    Db db{server + " dbname=" + dbName};
    CHECK(CorpusPgQuery(db.conninfo, kPublicTables, nullptr, &err));

    // pg-schema: creates, then finds it up to date; the built-in schema is the docs' schema.sql.
    {
        const CorpusPgSchemaResult a = CorpusPgSchema(db.conninfo, patterns);
        CHECK(a.exitCode == 0 && a.message.find("created") != std::string::npos);
        const CorpusPgSchemaResult b = CorpusPgSchema(db.conninfo, patterns);
        CHECK(b.exitCode == 0 && b.message.find("up to date") != std::string::npos);
        int version = 0;
        const std::string text = CorpusPgSchemaText(&version);
        CHECK(version == 9 && db.One("SELECT version FROM skyrim.schema_version WHERE component = 'core'") == "9");
        // The per-type tables come from the catalog (component rec), registered in the data dictionary.
        CHECK(a.message.find("per-type tables: ") != std::string::npos && b.message.find("per-type tables up to date") != std::string::npos);
        CHECK(db.One("SELECT note FROM skyrim.schema_version WHERE component = 'rec'").rfind("layout 1; catalog ", 0) == 0);
        CHECK(db.N("SELECT count(*) FROM skyrim.st_tables WHERE kind IN ('type', 'child', 'header', 'header child')") > 600);
        CHECK(db.N("SELECT count(*) FROM pg_tables WHERE schemaname = 'skyrim' AND tablename LIKE 't\\_%' AND tablename NOT LIKE '%\\_p__'") > 600);
        CHECK(db.One("SELECT refers_to FROM skyrim.st_columns WHERE table_name = 't_weap_kwda' AND position = 4") == "skyrim.form.form_key");
        CHECK(db.One("SELECT count(*) FROM pg_inherits i JOIN pg_class c ON c.oid = i.inhparent WHERE c.relname = 't_refr'") == "16");
        // A catalog change: a table and a column gone (as if new in the catalog) come back; nothing else is touched.
        CHECK(CorpusPgQuery(db.conninfo, "DROP TABLE skyrim.t_kywd; ALTER TABLE skyrim.t_weap DROP COLUMN \"full\"; "
                                         "UPDATE skyrim.schema_version SET note = 'layout 1; catalog old' WHERE component = 'rec'",
                            nullptr, &err));
        const CorpusPgSchemaResult c = CorpusPgSchema(db.conninfo, patterns);
        CHECK(c.exitCode == 0 && c.message.find("per-type tables: 1 created, 1 columns added (rec version 2") != std::string::npos);
        // What a fresh schema is: every column (with its type and generation) and every index of schema skyrim.
        const std::string shape =
            "SELECT (SELECT string_agg(table_name || '.' || column_name || ' ' || data_type || ' ' || coalesce(generation_expression, ''), "
            "'; ' ORDER BY table_name, column_name) FROM information_schema.columns WHERE table_schema = 'skyrim') || ' | ' || "
            "(SELECT string_agg(indexdef, '; ' ORDER BY indexname) FROM pg_indexes WHERE schemaname = 'skyrim')";
        const std::string fresh = db.One(shape);
        // A core 3 database (no file_content.crc) is upgraded to 4; a newer one is refused.
        CHECK(CorpusPgQuery(db.conninfo, "ALTER TABLE skyrim.file_content DROP COLUMN crc; UPDATE skyrim.schema_version SET version = 3 "
                                         "WHERE component = 'core'",
                            nullptr, &err));
        const CorpusPgSchemaResult up = CorpusPgSchema(db.conninfo, patterns);
        CHECK(up.exitCode == 0 && up.message.find("upgraded schema skyrim from core version 3 to 9") == 0);
        CHECK(up.message.find("stop the workers") != std::string::npos || up.message.find("Stop the workers") != std::string::npos);
        CHECK(db.One("SELECT version FROM skyrim.schema_version WHERE component = 'core'") == "9");
        CHECK(db.One(shape) == fresh);  // the upgrade steps end where schema.sql does
        CHECK(db.One("SELECT count(*) FROM information_schema.columns WHERE table_schema = 'skyrim' AND table_name = 'file_content' "
                     "AND column_name = 'crc'") == "1");
        CHECK(CorpusPgQuery(db.conninfo, "UPDATE skyrim.schema_version SET version = 10 WHERE component = 'core'", nullptr, &err));
        const CorpusPgSchemaResult newer = CorpusPgSchema(db.conninfo, patterns);
        CHECK(newer.exitCode != 0 && newer.error.find("newer than this skqe's 9") != std::string::npos);
        CHECK(CorpusPgQuery(db.conninfo, "UPDATE skyrim.schema_version SET version = 9 WHERE component = 'core'", nullptr, &err));
        // Stopped half way (REVIEW-3): a partitioned table left with 1 of its 16 partitions is completed by the next run,
        // whether the per-type tables are recorded as up to date or not.
        const auto parts = [&](const char* t) {
            return db.N(std::string("SELECT count(*) FROM pg_inherits i JOIN pg_class c ON c.oid = i.inhparent JOIN pg_namespace n ON "
                                    "n.oid = c.relnamespace AND n.nspname = 'skyrim' WHERE c.relname = '") + t + "'");
        };
        std::string drop;
        for (int i = 1; i < 16; ++i) {
            char part[64];
            snprintf(part, sizeof(part), "DROP TABLE skyrim.t_refr_p%02d; DROP TABLE skyrim.t_achr_p%02d; ", i, i);
            drop += part;
        }
        CHECK(CorpusPgQuery(db.conninfo, drop, nullptr, &err) && parts("t_refr") == 1 && parts("t_achr") == 1);
        const CorpusPgSchemaResult fix1 = CorpusPgSchema(db.conninfo, patterns);
        CHECK(fix1.exitCode == 0 && fix1.message.find("2 partitioned tables completed") != std::string::npos);
        CHECK(parts("t_refr") == 16 && parts("t_achr") == 16);
        CHECK(CorpusPgQuery(db.conninfo, std::string("DROP TABLE skyrim.t_navm_p03; DROP TABLE skyrim.t_navm_p09; ") +
                                             "UPDATE skyrim.schema_version SET note = 'layout 1; catalog older' WHERE component = 'rec'",
                            nullptr, &err));
        const CorpusPgSchemaResult fix2 = CorpusPgSchema(db.conninfo, patterns);
        CHECK(fix2.exitCode == 0 && fix2.message.find("1 partitioned tables completed") != std::string::npos && parts("t_navm") == 16);
        CHECK(db.N("SELECT count(*) FROM (SELECT c.relname FROM pg_class c JOIN pg_namespace n ON n.oid = c.relnamespace AND "
                   "n.nspname = 'skyrim' LEFT JOIN pg_inherits i ON i.inhparent = c.oid WHERE c.relkind = 'p' GROUP BY 1 "
                   "HAVING count(i.inhrelid) <> 16) x") == 0);
        const fs::path docs = "C:/projects/shared-skyrim-assets/docs/corpus-pg/schema.sql";
        std::error_code ec;
        if (tfs::exists(docs, ec)) {
            std::ifstream f(docs, std::ios::binary);
            std::stringstream ss;
            ss << f.rdbuf();
            std::string a1 = ss.str(), b1 = text;
            a1.erase(std::remove(a1.begin(), a1.end(), '\r'), a1.end());
            b1.erase(std::remove(b1.begin(), b1.end(), '\r'), b1.end());
            CHECK(a1 == b1);
        }
    }
    std::string conn;
    CHECK(CorpusPgConninfo("host=x password=secret", &conn, &err) == false && err.find("pgpass") != std::string::npos);
    CHECK(CorpusPgConninfo("postgresql://u:secret@x/db", &conn, &err) == false);
    CHECK(CorpusPgConninfo("host=x dbname=corpus", &conn, &err) && conn == "host=x dbname=corpus");

    const fs::path dir = tfs::temp_directory_path() / ("skqe_tests_corpuspg_" + std::to_string(skqe::platform::ProcessId()));
    std::error_code ec;
    tfs::remove_all(dir, ec);
    const fs::path loose = dir / "loose", share = dir / "share";

    // A small plain plugin: a new weapon with a name, a model and a keyword, the keyword, an override of Skyrim.esm's.
    Bytes small = Header({"Skyrim.esm"})
                      .add(Group("KYWD", 0, Rec("KYWD", 0x01000801, Sub("EDID", Zstring("TestKeyword")))))
                      .add(Group("WEAP", 0,
                                 Rec("WEAP", 0x01000800,
                                     Sub("EDID", Zstring("TestDagger"))
                                         .add(Sub("FULL", Zstring("Test Dagger")))
                                         .add(Sub("MODL", Zstring("Weapons\\Iron\\Dagger.nif")))
                                         .add(Sub("KSIZ", Bytes().u32(1)))
                                         .add(Sub("KWDA", Bytes().u32(0x01000801))))
                                     .add(Weapon(0x00012EB7, "IronSword", 7))));
    Put(loose / "Small.esp", small.b);
    // The same bytes under another name.
    Put(loose / "other" / "Renamed.esp", small.b);

    // A localized plugin with English and German tables.
    std::vector<uint8_t> locBytes;
    {
        Bytes hedr;
        hedr.f32(1.71f).u32(1).u32(0x801);
        Bytes loc = Rec("TES4", 0, Sub("HEDR", hedr), 0x80);
        loc.add(Group("WEAP", 0, Rec("WEAP", 0x800, Sub("EDID", Zstring("LocSword")).add(Sub("FULL", Bytes().u32(1))).add(Sub("DESC", Bytes().u32(2))))));
        Put(loose / "loc" / "Loc.esp", loc.b);
        locBytes = loc.b;
        Put(loose / "loc" / "Strings" / "Loc_english.STRINGS", WriteStringFile(0, {{1, "Iron Sword"}}));
        Put(loose / "loc" / "Strings" / "Loc_english.DLSTRINGS", WriteStringFile(1, {{2, "A sword."}}));
        Put(loose / "loc" / "Strings" / "Loc_german.STRINGS", WriteStringFile(0, {{1, "Eisenschwert"}}));
    }
    // A damaged plugin: a compressed record that does not inflate, a duplicate FormID, bytes past the last record.
    {
        Bytes bad = Header({});
        Bytes comp;
        comp.u32(100).u32(0xDEADBEEF).u32(0x12345678);
        bad.add(Group("WEAP", 0, Weapon(0x800, "First", 1).add(Rec("WEAP", 0x801, comp, 0x40000)).add(Weapon(0x800, "Again", 2))));
        bad.u32(0x11111111).u32(0x22222222);  // 8 bytes: no record fits
        Put(loose / "bad" / "Damaged.esp", bad.b);
        // Unreadable: a group whose size runs past the file.
        Bytes worse = Header({});
        worse.add(Group("WEAP", 0, Weapon(0x800, "X", 1), 5000));
        Put(loose / "bad" / "Broken.esp", worse.b);
    }

    auto add = [&](const fs::path& p, const std::string& root = "/volume1/Games", int64_t archOut = 0) {
        CorpusAddOptions o;
        o.plugin = p.wstring();
        o.conninfo = db.conninfo;
        o.patterns = patterns;
        o.shareRoot = root;
        o.skqeBuild = "test";
        if (archOut) {
            o.hasArchOut = true;
            o.archOutId = archOut;
        }
        return CorpusAdd(o);
    };
    // Records a plugin decoder version as the database's current one (pg-schema with the test hook; 0 = this build's).
    auto reg = [&](int decoder) {
        CorpusPgSchemaOptions so;
        so.decoderVersionForTest = decoder;
        so.setDataVersions = true;  // (back to the first version too)
        const CorpusPgSchemaResult r = CorpusPgSchema(db.conninfo, patterns, so);
        CHECK(r.exitCode == 0);
        if (r.exitCode) fprintf(stderr, "pg-schema: %s\n", r.error.c_str());
    };
    // Per-type rows whose plugin is gone, over every t_ table.
    auto orphans = [&]() -> int64_t {
        const std::string sql = db.One("SELECT string_agg(format('SELECT count(*) AS n FROM skyrim.%I t WHERE NOT EXISTS (SELECT 1 FROM "
                                       "skyrim.plugin p WHERE p.plugin_id = t.plugin_id)', table_name), ' UNION ALL ') FROM "
                                       "skyrim.st_tables WHERE table_name LIKE 't\\_%'");
        return db.N("SELECT coalesce(sum(n), 0) FROM (" + sql + ") x");
    };
    auto json = [](const CorpusAddResult& r) {
        Value v;
        std::string e;
        if (!ParseJson(r.json, &v, &e)) v = Value();
        return v;
    };
    auto count = [&](const Value& v, const char* table) -> int64_t {
        const Value* c = v.Find("counts");
        const Value* n = c ? c->Find(table) : nullptr;
        return n ? n->AsInt() : -1;
    };

    // 1. The small plugin, then the same bytes again (decoded once, nothing changes).
    const CorpusAddResult s1 = add(loose / "Small.esp");
    CHECK(s1.exitCode == 0 && s1.decoded && s1.archOutId == 0 && s1.decodeStatus == "ok");
    if (s1.exitCode) fprintf(stderr, "corpus add: %s\n", s1.error.c_str());
    const Value j1 = json(s1);
    CHECK(j1.Find("decoded") && j1.Find("decoded")->AsBool() && j1.Find("arch_out_id") && j1.Find("arch_out_id")->IsNull());
    CHECK(j1.Find("note") != nullptr && s1.warnings.size() == 1);
    CHECK(count(j1, "form") == 3 && count(j1, "plugin_master") == 1 && count(j1, "asset_ref") == 1 && count(j1, "text_use") == 1);
    const std::string pid1 = std::to_string(s1.pluginId);
    CHECK(db.One("SELECT n.name FROM skyrim.plugin p JOIN skyrim.plugin_name n USING (name_id) WHERE plugin_id = " + pid1) == "Small.esp");
    CHECK(db.One("SELECT n.name || ':' || m.idx FROM skyrim.plugin_master m JOIN skyrim.plugin_name n USING (name_id) WHERE plugin_id = " + pid1) ==
          "Skyrim.esm:0");
    CHECK(db.One("SELECT is_master::text || is_light::text || is_localized::text || form_version || ' ' || hedr_version FROM skyrim.plugin "
                 "WHERE plugin_id = " + pid1) == "falsefalsefalse44 1.71");
    // Keys: owner name * 2^24 + object ID; the override is Skyrim.esm's, the others the plugin's own.
    CHECK(db.One("SELECT string_agg(n.name || ':' || to_hex(f.form_key & 16777215) || ':' || f.type || ':' || f.is_new || ':' || "
                 "coalesce(f.edid, '-'), ',' ORDER BY f.form_key) FROM skyrim.form f JOIN skyrim.plugin_name n ON n.name_id = f.form_key >> 24 "
                 "WHERE f.plugin_id = " + pid1) == "Skyrim.esm:12eb7:WEAP:false:IronSword,Small.esp:800:WEAP:true:TestDagger,"
                                                   "Small.esp:801:KYWD:true:TestKeyword");
    CHECK(db.One("SELECT r.path || '>' || to_hex(x.ref_key & 16777215) FROM skyrim.form_ref x JOIN skyrim.ref_field r USING (field_id) "
                 "WHERE x.plugin_id = " + pid1 + " AND r.path LIKE 'WEAP.KWDA%'") == "WEAP.KWDA>801");
    CHECK(db.One("SELECT p.path || ' ' || p.ext || ' ' || r.path FROM skyrim.asset_ref a JOIN skyrim.path p USING (path_id) "
                 "JOIN skyrim.ref_field r USING (field_id) WHERE a.plugin_id = " + pid1) == "meshes\\weapons\\iron\\dagger.nif nif WEAP.MODL");
    CHECK(db.One("SELECT t.language || ':' || t.body || ':' || r.path || ':' || u.idx || ':' || coalesce(u.from_strings, '-') FROM skyrim.text_use u "
                 "JOIN skyrim.text t USING (text_id) JOIN skyrim.ref_field r USING (field_id) WHERE u.plugin_id = " + pid1) ==
          "english:Test Dagger:WEAP.FULL:0:-");
    CHECK(db.One("SELECT count(*) FROM skyrim.text WHERE tsv @@ to_tsquery('english', 'dagger')") == "1");
    CHECK(db.One("SELECT decoder_version FROM skyrim.plugin WHERE plugin_id = " + pid1).rfind("decoder " + std::to_string(kCorpusDecoderVersion) + "; catalog ", 0) == 0);
    CHECK(db.N("SELECT count(*) FROM skyrim.plugin_problem") == 0 && db.N("SELECT count(*) FROM skyrim.extraction") == 0);
    CHECK(db.One("SELECT is_current FROM skyrim.plugin WHERE plugin_id = " + pid1) == "t");  // written current, in the same transaction
    // The per-type tables: two WEAP, one KYWD, the keyword list's key, the header and its master.
    CHECK(db.N("SELECT count(*) FROM skyrim.t_weap WHERE plugin_id = " + pid1) == 2 && db.N("SELECT count(*) FROM skyrim.t_kywd WHERE plugin_id = " + pid1) == 1);
    CHECK(db.One("SELECT n.name || ':' || to_hex(k.kwda & 16777215) || ':' || k.idx || ':' || k.copy_no FROM skyrim.t_weap_kwda k "
                 "JOIN skyrim.plugin_name n ON n.name_id = k.kwda >> 24 WHERE k.plugin_id = " + pid1) == "Small.esp:801:0:0");
    CHECK(db.One("SELECT w.\"full\" FROM skyrim.t_weap w WHERE w.plugin_id = " + pid1 + " AND w.form_key & 16777215 = 2048") == "Test Dagger");
    CHECK(db.One("SELECT data_damage FROM skyrim.t_weap w WHERE w.plugin_id = " + pid1 + " AND w.form_key & 16777215 = 77495") == "7");
    CHECK(db.N("SELECT count(*) FROM skyrim.t_tes4 WHERE plugin_id = " + pid1) == 1 && db.N("SELECT count(*) FROM skyrim.t_tes4_mast WHERE plugin_id = " + pid1) == 1);
    CHECK(count(j1, "t_rows") >= 6 && count(j1, "t_tables") >= 5);
    CHECK(db.One("SELECT status FROM skyrim.run WHERE run_id = (SELECT max(run_id) FROM skyrim.run)") == "ok");
    {
        const std::string before = Snapshot(db);
        const CorpusAddResult s2 = add(loose / "Small.esp");
        CHECK(s2.exitCode == 0 && !s2.decoded && s2.pluginId == s1.pluginId && s2.contentId == s1.contentId);
        CHECK(count(json(s2), "form") == -1);
        CHECK(Snapshot(db) == before);
    }

    // 2. The same bytes under another name: one content, a second plugin, its own keys.
    {
        const CorpusAddResult r = add(loose / "other" / "Renamed.esp");
        CHECK(r.exitCode == 0 && r.decoded && r.contentId == s1.contentId && r.pluginId != s1.pluginId);
        CHECK(db.N("SELECT count(*) FROM skyrim.content") == 1 && db.N("SELECT count(*) FROM skyrim.plugin") == 2);
        CHECK(db.One("SELECT string_agg(n.name, ',' ORDER BY n.name) FROM skyrim.form f JOIN skyrim.plugin_name n ON n.name_id = f.form_key >> 24 "
                     "WHERE f.plugin_id = " + std::to_string(r.pluginId) + " AND f.is_new") == "Renamed.esp,Renamed.esp");
        const std::string before = Snapshot(db);
        CHECK(!add(loose / "other" / "Renamed.esp").decoded && Snapshot(db) == before);
        CHECK(!add(loose / "Small.esp").decoded && Snapshot(db) == before);
    }

    // 3. Localized: every language's tables, texts by language, from_strings.
    {
        const CorpusAddResult r = add(loose / "loc" / "Loc.esp");
        CHECK(r.exitCode == 0 && r.decoded && r.decodeStatus == "ok");
        const std::string p = std::to_string(r.pluginId);
        CHECK(db.One("SELECT string_agg(s.language || s.kind || e.id || '=' || t.body, ',' ORDER BY s.language, s.kind, e.id) "
                     "FROM skyrim.string_table s JOIN skyrim.string_entry e USING (content_id) JOIN skyrim.text t USING (text_id) "
                     "JOIN skyrim.plugin_name n USING (name_id) WHERE n.name = 'Loc.esp'") == "englishD2=A sword.,englishS1=Iron Sword,germanS1=Eisenschwert");
        CHECK(db.N("SELECT count(*) FROM skyrim.content WHERE kind = 'strings'") == 3);
        CHECK(db.N("SELECT count(DISTINCT strings_content_id) FROM skyrim.text_use WHERE plugin_id = " + p) == 3);
        CHECK(json(r).Find("strings") && json(r).Find("strings")->Find("files")->AsInt() == 3 &&
              json(r).Find("strings")->Find("unresolved")->AsInt() == 1);  // german has no DLSTRINGS for ID 2
        CHECK(db.One("SELECT string_agg(t.language || ':' || r.path || ':' || u.from_strings || ':' || t.body, ',' ORDER BY t.language, r.path) "
                     "FROM skyrim.text_use u JOIN skyrim.text t USING (text_id) JOIN skyrim.ref_field r USING (field_id) WHERE u.plugin_id = " + p) ==
              "english:WEAP.DESC:D:A sword.,english:WEAP.FULL:S:Iron Sword,german:WEAP.FULL:S:Eisenschwert");
        CHECK(db.One("SELECT ts_config::text FROM skyrim.text WHERE body = 'Eisenschwert'") == "german");
        CHECK(db.N("SELECT count(*) FROM skyrim.plugin_problem WHERE plugin_id = " + p) == 0);  // missing IDs are not damage
        // A translation: the same plugin bytes beside a Polish table only. Not decoded again; its table is added and
        // linked to the plugin; adding it again changes nothing.
        Put(dir / "translation" / "loc_pl" / "Loc.esp", std::vector<uint8_t>(locBytes.begin(), locBytes.end()));
        Put(dir / "translation" / "loc_pl" / "Strings" / "Loc_polish.STRINGS", WriteStringFile(0, {{1, "Zelazny miecz"}}));
        const CorpusAddResult pl = add(dir / "translation" / "loc_pl" / "Loc.esp");
        CHECK(pl.exitCode == 0 && !pl.decoded && pl.pluginId == r.pluginId);
        CHECK(json(pl).Find("strings") && json(pl).Find("strings")->Find("linked")->AsInt() == 1 && count(json(pl), "text_use") == 1);
        CHECK(db.One("SELECT t.body || ':' || u.from_strings FROM skyrim.text_use u JOIN skyrim.text t USING (text_id) WHERE u.plugin_id = " + p +
                     " AND t.language = 'polish'") == "Zelazny miecz:S");
        const std::string before = Snapshot(db);
        CHECK(!add(dir / "translation" / "loc_pl" / "Loc.esp").decoded && !add(loose / "loc" / "Loc.esp").decoded && Snapshot(db) == before);
    }

    // 4. Damaged and unreadable.
    {
        const CorpusAddResult r = add(loose / "bad" / "Damaged.esp");
        CHECK(r.exitCode == 0 && r.decoded && r.decodeStatus == "damaged");
        const std::string p = std::to_string(r.pluginId);
        CHECK(db.One("SELECT string_agg(code, ',' ORDER BY code) FROM skyrim.plugin_problem WHERE plugin_id = " + p) ==
              "duplicate_formid,record_inflate_failed,trailing_bytes");
        CHECK(db.One("SELECT to_hex(form_key & 16777215) FROM skyrim.plugin_problem WHERE code = 'record_inflate_failed' AND plugin_id = " + p) == "801");
        CHECK(db.One("SELECT string_agg(copy_no::text || coalesce(edid, '-'), ',' ORDER BY copy_no) FROM skyrim.form WHERE plugin_id = " + p +
                     " AND form_key & 16777215 = 2048") == "0First,1Again");
        const CorpusAddResult u = add(loose / "bad" / "Broken.esp");
        CHECK(u.exitCode == 0 && u.decoded && u.decodeStatus == "unreadable");
        const std::string q = std::to_string(u.pluginId);
        CHECK(db.One("SELECT code FROM skyrim.plugin_problem WHERE plugin_id = " + q) == "unreadable");
        CHECK(db.N("SELECT count(*) FROM skyrim.form WHERE plugin_id = " + q) == 0);
        const std::string before = Snapshot(db);
        CHECK(!add(loose / "bad" / "Broken.esp").decoded && Snapshot(db) == before);
    }

    // 5. Two parallel adds of one new file: one decodes, the other waits for the lock and finds it done.
    {
        Bytes par = Header({"Skyrim.esm"}).add(Group("WEAP", 0, Weapon(0x01000800, "Parallel", 3)));
        Put(loose / "par" / "Par.esp", par.b);
        CorpusAddResult a, b;
        std::atomic<int> locked{0};
        auto run = [&](CorpusAddResult* out) {
            CorpusAddOptions o;
            o.plugin = (loose / "par" / "Par.esp").wstring();
            o.conninfo = db.conninfo;
            o.patterns = patterns;
            o.skqeBuild = "test";
            o.afterLockForTest = [&] {
                ++locked;
                skqe::platform::SleepMs(400);  // hold the lock while the other call reaches it
            };
            *out = CorpusAdd(o);
        };
        std::thread t1(run, &a), t2(run, &b);
        t1.join();
        t2.join();
        CHECK(a.exitCode == 0 && b.exitCode == 0);
        CHECK(a.decoded != b.decoded && a.pluginId == b.pluginId && a.contentId == b.contentId);
        CHECK(locked == 2);  // both reached the lock: the second found the first's work there
        CHECK(db.N("SELECT count(*) FROM skyrim.plugin WHERE plugin_id = " + std::to_string(a.pluginId)) == 1);
        CHECK(db.N("SELECT count(*) FROM skyrim.form WHERE plugin_id = " + std::to_string(a.pluginId)) == 1);
    }

    // 6. An arch_out row found by its path under the share root (and its archive's language), then by --arch-out.
    {
        Bytes ar = Header({}).add(Group("WEAP", 0, Rec("WEAP", 0x800, Sub("EDID", Zstring("ArchSword")).add(Sub("FULL", Zstring("Schwert"))))));
        const fs::path file = share / "mods" / "extracted" / "123" / "ArchA" / "00 Core" / "Data" / "Arch.esp";
        Put(file, ar.b);
        Put(share / "mods" / "extracted" / "124" / "ArchB" / "Other.esp", ar.b);  // the same bytes, rel_path empty
        CHECK(CorpusPgQuery(db.conninfo, R"SQL(
INSERT INTO public.paths (path, kind) VALUES ('mods/extracted/123', 'extracted'), ('mods/extracted/124', 'extracted'), ('mods/archives', 'archives');
INSERT INTO public.archives (fk_path, name, type, file_name, mtime, size, fk_out_path, lang)
  SELECT (SELECT id FROM public.paths WHERE path = 'mods/archives'), 'ArchA', '7z', 'ArchA.7z', now(), 1, id, 'german' FROM public.paths WHERE path = 'mods/extracted/123';
INSERT INTO public.archives (fk_path, name, type, file_name, mtime, size, fk_out_path)
  SELECT (SELECT id FROM public.paths WHERE path = 'mods/archives'), 'ArchB', 'zip', 'ArchB.zip', now(), 1, id FROM public.paths WHERE path = 'mods/extracted/124';
INSERT INTO public.arch_out (fk_arch, rel_path, filename, size, mtime, crc)
  SELECT id, '00 Core/Data', 'Arch.esp', 1, '2026-01-02 03:04:05+00', 12345 FROM public.archives WHERE name = 'ArchA';
INSERT INTO public.arch_out (fk_arch, rel_path, filename, size) SELECT id, '00 Core/Data', 'Unrelated.esp', 1 FROM public.archives WHERE name = 'ArchA';
INSERT INTO public.arch_out (fk_arch, rel_path, filename, size) SELECT id, '', 'Other.esp', 1 FROM public.archives WHERE name = 'ArchB';
)SQL", nullptr, &err));
        const std::string root = skqe::platform::ToUtf8(share.generic_wstring());
        const int64_t want = db.N("SELECT id FROM public.arch_out WHERE filename = 'Arch.esp'");
        const CorpusAddResult r = add(file, root);
        // arch_out says crc 12345 and size 1: the bytes differ, which is said (and the row records the bytes' CRC-32).
        CHECK(r.exitCode == 0 && r.decoded && r.archOutId == want && r.warnings.size() == 1);
        CHECK(json(r).Find("crc_mismatch") && json(r).Find("crc_mismatch")->Find("arch_out_crc")->AsInt() == 12345);
        const std::string crc1 = std::to_string(static_cast<int32_t>(CorpusCrc32(0, ar.b.data(), ar.b.size())));
        const std::string a = std::to_string(r.archOutId);
        CHECK(db.One("SELECT p.path || '|' || coalesce(fc.option, '-') || '|' || fc.size_bytes || '|' || (fc.mtime = '2026-01-02 03:04:05+00') "
                     "|| '|' || fc.crc FROM skyrim.file_content fc JOIN skyrim.path p ON p.path_id = fc.data_path_id WHERE fc.arch_out_id = " + a) ==
              "Arch.esp|00 Core|" + std::to_string(ar.size()) + "|true|" + crc1);
        // Matching crc and size: nothing said.
        CHECK(CorpusPgQuery(db.conninfo, "UPDATE public.arch_out SET crc = " + crc1 + ", size = " + std::to_string(ar.size()) +
                                             " WHERE id = " + a, nullptr, &err));
        CHECK(json(add(file, root)).Find("crc_mismatch") == nullptr);
        CHECK(db.One("SELECT share_path FROM skyrim.file_location WHERE arch_out_id = " + a) == "mods/extracted/123/ArchA/00 Core/Data/Arch.esp");
        CHECK(db.One("SELECT t.language FROM skyrim.text_use u JOIN skyrim.text t USING (text_id) WHERE u.plugin_id = " +
                     std::to_string(r.pluginId)) == "german");
        const std::string before = Snapshot(db);
        const CorpusAddResult again = add(file, root);
        CHECK(again.exitCode == 0 && !again.decoded && again.archOutId == want && json(again).Find("file_content") &&
              json(again).Find("file_content")->AsString() == "unchanged");
        CHECK(Snapshot(db) == before);
        // rel_path empty; given by id: the same content, a second file_content row.
        const int64_t other = db.N("SELECT id FROM public.arch_out WHERE filename = 'Other.esp'");
        const CorpusAddResult byPath = add(share / "mods" / "extracted" / "124" / "ArchB" / "Other.esp", root);
        CHECK(byPath.exitCode == 0 && byPath.archOutId == other && byPath.contentId == r.contentId && byPath.decoded);
        CHECK(db.One("SELECT coalesce(option, '-') FROM skyrim.file_content WHERE arch_out_id = " + std::to_string(other)) == "-");
        const CorpusAddResult byId = add(file, "/nowhere", want);
        CHECK(byId.exitCode == 0 && byId.archOutId == want && !byId.decoded);
        // A localized plugin with a loose string file in the archive: the string file gets its own file_content row.
        {
            Bytes hedr;
            hedr.f32(1.71f).u32(1).u32(0x801);
            Bytes al = Rec("TES4", 0, Sub("HEDR", hedr), 0x80);
            al.add(Group("WEAP", 0, Rec("WEAP", 0x800, Sub("EDID", Zstring("ArchLocSword")).add(Sub("FULL", Bytes().u32(7))))));
            const fs::path dataDir = share / "mods" / "extracted" / "123" / "ArchA" / "00 Core" / "Data";
            Put(dataDir / "ArchLoc.esp", al.b);
            Put(dataDir / "Strings" / "ArchLoc_english.STRINGS", WriteStringFile(0, {{7, "Archive sword"}}));
            CHECK(CorpusPgQuery(db.conninfo, R"SQL(
INSERT INTO public.arch_out (fk_arch, rel_path, filename, size) SELECT id, '00 Core/Data', 'ArchLoc.esp', 1 FROM public.archives WHERE name = 'ArchA';
INSERT INTO public.arch_out (fk_arch, rel_path, filename, size) SELECT id, '00 Core/Data/Strings', 'ArchLoc_english.STRINGS', 1 FROM public.archives WHERE name = 'ArchA';
)SQL", nullptr, &err));
            const CorpusAddResult al1 = add(dataDir / "ArchLoc.esp", root);
            CHECK(al1.exitCode == 0 && al1.decoded && al1.archOutId > 0);
            CHECK(db.One("SELECT p.path || '|' || coalesce(fc.option, '-') || '|' || c.kind FROM skyrim.file_content fc JOIN skyrim.path p ON "
                         "p.path_id = fc.data_path_id JOIN skyrim.content c USING (content_id) JOIN public.arch_out o ON o.id = fc.arch_out_id "
                         "WHERE o.filename = 'ArchLoc_english.STRINGS'") == "Strings\\ArchLoc_english.STRINGS|00 Core|strings");
            CHECK(db.One("SELECT t.body FROM skyrim.text_use u JOIN skyrim.text t USING (text_id) WHERE u.plugin_id = " +
                         std::to_string(al1.pluginId)) == "Archive sword");
        }
        // A wrong --arch-out: stored anyway, said so.
        const CorpusAddResult wrong = add(file, "/nowhere", 999999);
        CHECK(wrong.exitCode == 0 && wrong.archOutId == 0 && !wrong.warnings.empty());
        // The archive is replaced under its name: nas-corpus keeps the arch_out id, with a new crc and size. The file
        // is hashed and its file_content row linked to the new content; the old content stays.
        Bytes ar2 = Header({}).add(Group("WEAP", 0, Rec("WEAP", 0x800, Sub("EDID", Zstring("ArchSword2")))));
        Put(file, ar2.b);
        const std::string crc2 = std::to_string(static_cast<int32_t>(CorpusCrc32(0, ar2.b.data(), ar2.b.size())));
        CHECK(CorpusPgQuery(db.conninfo, "UPDATE public.arch_out SET crc = " + crc2 + ", size = " + std::to_string(ar2.size()) + " WHERE id = " + a,
                            nullptr, &err));
        const CorpusAddResult replaced = add(file, root);
        CHECK(replaced.exitCode == 0 && replaced.decoded && replaced.archOutId == want && replaced.contentId != r.contentId);
        CHECK(json(replaced).Find("file_content") && json(replaced).Find("file_content")->AsString() == "updated");
        CHECK(db.One("SELECT content_id || '|' || crc || '|' || size_bytes FROM skyrim.file_content WHERE arch_out_id = " + a) ==
              std::to_string(replaced.contentId) + "|" + crc2 + "|" + std::to_string(ar2.size()));
        CHECK(json(replaced).Find("crc_mismatch") == nullptr);
        CHECK(db.N("SELECT count(*) FROM skyrim.content WHERE content_id = " + std::to_string(r.contentId)) == 1);
        CHECK(db.One("SELECT edid FROM skyrim.form WHERE plugin_id = " + std::to_string(replaced.pluginId)) == "ArchSword2");
    }

    // 6b. macOS junk: "._" files are skipped, nothing written.
    {
        Put(loose / "mac" / "._Small.esp", small.b);
        const std::string before = Snapshot(db);
        const CorpusAddResult r = add(loose / "mac" / "._Small.esp");
        CHECK(r.exitCode == 0 && r.skipped == "macos_resource_fork" && !r.decoded && r.contentId == 0);
        CHECK(json(r).Find("skipped") && json(r).Find("skipped")->AsString() == "macos_resource_fork");
        CHECK(Snapshot(db) == before);
    }

    // 6c. The extractor version: "decoder N; catalog <hex>". The same version redoes nothing; a bumped decoder
    // version decodes again (and replaces the plugin's rows), once.
    {
        auto addV = [&](const fs::path& p, int decoder) {
            CorpusAddOptions o;
            o.plugin = p.wstring();
            o.conninfo = db.conninfo;
            o.patterns = patterns;
            o.skqeBuild = "test";
            o.decoderVersionForTest = decoder;
            return CorpusAdd(o);
        };
        std::string ignored, pt;
        const std::string v1 = CorpusExtractorVersion(patterns, 0, &pt, &ignored);
        CHECK(v1.size() == std::string("decoder 2; catalog 0123456789ab").size() && v1.rfind("decoder " + std::to_string(kCorpusDecoderVersion) + "; catalog ", 0) == 0);
        CHECK(db.One("SELECT string_agg(DISTINCT version, ',') FROM skyrim.extractor WHERE name = 'skqe-plugin'") == v1);
        CHECK(db.One("SELECT description FROM skyrim.extractor WHERE name = 'skqe-plugin'").find("first used by skqe test") != std::string::npos);
        const fs::path f = loose / "Small.esp";
        const std::string before = Snapshot(db);
        CHECK(!addV(f, 0).decoded && Snapshot(db) == before);
        // Another decoder than the database's current one: refused until pg-schema records it.
        const CorpusAddResult early = addV(f, kCorpusDecoderVersion + 1);
        CHECK(early.exitCode == 1 && early.error.find("the database's current plugin decoder is " + v1) != std::string::npos);
        reg(kCorpusDecoderVersion + 1);
        CHECK(db.N("SELECT count(*) FROM skyrim.plugin WHERE is_current") == 0);  // every plugin is stale now
        const CorpusAddResult bumped = addV(f, kCorpusDecoderVersion + 1);
        CHECK(bumped.exitCode == 0 && bumped.decoded && bumped.contentId == s1.contentId && bumped.pluginId != s1.pluginId);
        CHECK(db.N("SELECT count(*) FROM skyrim.plugin WHERE plugin_id = " + std::to_string(s1.pluginId)) == 0);
        CHECK(db.N("SELECT count(*) FROM skyrim.form WHERE plugin_id = " + std::to_string(s1.pluginId)) == 0);
        CHECK(db.N("SELECT count(*) FROM skyrim.form WHERE plugin_id = " + std::to_string(bumped.pluginId)) == 3);
        const std::string v2 = "decoder " + std::to_string(kCorpusDecoderVersion + 1) + v1.substr(v1.find(";"));
        CHECK(db.One("SELECT decoder_version || ' ' || is_current FROM skyrim.plugin WHERE plugin_id = " + std::to_string(bumped.pluginId)) ==
              v2 + " true");
        // Only that (content, name): the other name of the same bytes keeps its rows and its version.
        CHECK(db.One("SELECT p.decoder_version FROM skyrim.plugin p JOIN skyrim.plugin_name n USING (name_id) WHERE n.name = 'Renamed.esp'") == v1);
        CHECK(db.N("SELECT count(*) FROM skyrim.plugin WHERE content_id = " + std::to_string(s1.contentId)) == 2);
        const std::string after = Snapshot(db);
        CHECK(!addV(f, kCorpusDecoderVersion + 1).decoded && Snapshot(db) == after);
        // A, B, A: back to the first version decodes again (the rows are B's), once.
        // REVIEW-3: the old plugin's per-type rows went with it, from the tables it recorded.
        CHECK(db.N("SELECT count(*) FROM skyrim.t_weap WHERE plugin_id = " + std::to_string(s1.pluginId)) == 0);
        CHECK(db.One("SELECT rec_tables @> '{t_kywd,t_tes4,t_tes4_mast,t_weap,t_weap_kwda}' FROM skyrim.plugin WHERE plugin_id = " +
                     std::to_string(bumped.pluginId)) == "t");
        CHECK(orphans() == 0);
        // A plugin written by a build that did not record its tables (rec_tables NULL, decoder past 1): every t_ table.
        CHECK(CorpusPgQuery(db.conninfo, "UPDATE skyrim.plugin SET rec_tables = NULL WHERE plugin_id = " + std::to_string(bumped.pluginId),
                            nullptr, &err));
        reg(0);
        // Back at the first version: nothing becomes current again by itself (only a writer makes a row current): the
        // plugins left at it are decoded again too.
        CHECK(db.N("SELECT count(*) FROM skyrim.plugin WHERE is_current") == 0);
        const CorpusAddResult back = addV(f, 0);
        CHECK(back.exitCode == 0 && back.decoded);
        CHECK(db.One("SELECT decoder_version FROM skyrim.plugin WHERE plugin_id = " + std::to_string(back.pluginId)) == v1);
        CHECK(!addV(f, 0).decoded && addV(loose / "other" / "Renamed.esp", 0).decoded && !addV(loose / "other" / "Renamed.esp", 0).decoded);
        CHECK(orphans() == 0 && db.N("SELECT count(*) FROM skyrim.t_weap WHERE plugin_id = " + std::to_string(bumped.pluginId)) == 0);
    }

    // 6d. Plugins that once could never be added: 33,000 records of one FormID (copy_no past smallint), a 6,000-byte
    // asset path and a 3,000-byte master name (past a btree entry), a 1.4 MB text (a tsvector past 1 MB).
    {
        Bytes many = Header({});
        Bytes recs;
        for (int i = 0; i < 33000; ++i) recs.add(Rec("KYWD", 0x800, Bytes()));
        many.add(Group("KYWD", 0, recs));
        Put(loose / "never" / "Many.esp", many.b);
        const CorpusAddResult a1 = add(loose / "never" / "Many.esp");
        CHECK(a1.exitCode == 0 && a1.decoded && a1.decodeStatus == "damaged");
        CHECK(db.N("SELECT max(copy_no) FROM skyrim.form WHERE plugin_id = " + std::to_string(a1.pluginId)) == 32999);

        const std::string longPath = "Long\\" + std::string(6000, 'a') + ".nif";
        Bytes lp = Header({}).add(Group("STAT", 0, Rec("STAT", 0x800, Sub("EDID", Zstring("LongPath")).add(Sub("MODL", Zstring(longPath.c_str()))))));
        Put(loose / "never" / "LongPath.esp", lp.b);
        const CorpusAddResult a2 = add(loose / "never" / "LongPath.esp");
        CHECK(a2.exitCode == 0 && a2.decoded);
        CHECK(db.N("SELECT octet_length(p.path) FROM skyrim.asset_ref a JOIN skyrim.path p USING (path_id) WHERE a.plugin_id = " +
                   std::to_string(a2.pluginId)) > 6000);
        CHECK(!add(loose / "never" / "LongPath.esp").decoded);

        const std::string longName = std::string(3000, 'm') + ".esm";
        Bytes ln = Header({longName.c_str()}).add(Group("KYWD", 0, Rec("KYWD", 0x00000800, Bytes())));
        Put(loose / "never" / "LongMaster.esp", ln.b);
        const CorpusAddResult a3 = add(loose / "never" / "LongMaster.esp");
        CHECK(a3.exitCode == 0 && a3.decoded);
        CHECK(db.N("SELECT octet_length(n.name) FROM skyrim.plugin_master m JOIN skyrim.plugin_name n USING (name_id) WHERE m.plugin_id = " +
                   std::to_string(a3.pluginId)) == 3004);
        CHECK(db.N("SELECT count(*) FROM skyrim.form f JOIN skyrim.plugin_name n ON n.name_id = f.form_key >> 24 WHERE f.plugin_id = " +
                   std::to_string(a3.pluginId) + " AND octet_length(n.name) = 3004") == 1);

        std::string body;
        char w[16];
        for (int i = 0; i < 180000; ++i) {
            snprintf(w, sizeof(w), "w%06d ", i);
            body += w;
        }
        Bytes desc;
        desc.add(Sub("XXXX", Bytes().u32(static_cast<uint32_t>(body.size() + 1)))).sig("DESC").u16(0).raw(body.c_str(), body.size() + 1);
        Bytes bk = Header({}).add(Group("BOOK", 0, Rec("BOOK", 0x800, Sub("EDID", Zstring("BigBook")).add(desc))));
        Put(loose / "never" / "BigText.esp", bk.b);
        const CorpusAddResult a4 = add(loose / "never" / "BigText.esp");
        CHECK(a4.exitCode == 0 && a4.decoded);
        CHECK(db.One("SELECT (octet_length(t.body) > 1000000)::text || (t.tsv IS NULL)::text FROM skyrim.text_use u JOIN skyrim.text t "
                     "USING (text_id) WHERE u.plugin_id = " + std::to_string(a4.pluginId)) == "truetrue");
    }

    // 6e. Reading failures are not results: the file goes away, or changes, while it is decoded -> exit 1, nothing of
    // the plugin stored; the next add stores it.
    {
        Bytes tr = Header({}).add(Group("KYWD", 0, Rec("KYWD", 0x800, Sub("EDID", Zstring("Transient")))));
        const fs::path f = loose / "transient" / "Transient.esp", away = loose / "transient" / "Transient.away";
        Put(f, tr.b);
        auto addHook = [&](const std::function<void()>& hook) {
            CorpusAddOptions o;
            o.plugin = f.wstring();
            o.conninfo = db.conninfo;
            o.patterns = patterns;
            o.skqeBuild = "test";
            o.afterLockForTest = hook;
            return CorpusAdd(o);
        };
        const std::string before = db.One("SELECT count(*) FROM skyrim.plugin");
        const CorpusAddResult gone = addHook([&] { tfs::rename(f, away); });
        tfs::rename(away, f);
        CHECK(gone.exitCode != 0 && gone.error.find("try again") != std::string::npos);
        CHECK(db.One("SELECT count(*) FROM skyrim.plugin") == before);
        const CorpusAddResult changed = addHook([&] {
            Bytes other = Header({}).add(Group("KYWD", 0, Rec("KYWD", 0x800, Sub("EDID", Zstring("Transient2")))));
            Put(f, other.b);
        });
        CHECK(changed.exitCode != 0 && changed.error.find("changed while it was read") != std::string::npos);
        CHECK(db.One("SELECT count(*) FROM skyrim.plugin") == before);
        Put(f, tr.b);
        // The lock is skqe's two-key one; and neither a role's timeouts nor a client encoding from the environment
        // touch the add.
        std::string locks;
        skqe::platform::SetEnv("PGOPTIONS", L"-c statement_timeout=20 -c idle_in_transaction_session_timeout=20");
        skqe::platform::SetEnv("PGCLIENTENCODING", L"LATIN1");
        const CorpusAddResult ok = addHook([&] {
            skqe::platform::SleepMs(300);  // idle in the transaction far longer than the role's timeout
            skqe::platform::SetEnv("PGOPTIONS", std::wstring());
            locks = db.One("SELECT count(*) FROM pg_locks WHERE locktype = 'advisory' AND classid = 1936421221 AND objsubid = 2 "
                           "AND database = (SELECT oid FROM pg_database WHERE datname = current_database())");
            skqe::platform::SetEnv("PGOPTIONS", L"-c statement_timeout=20 -c idle_in_transaction_session_timeout=20");
        });
        skqe::platform::SetEnv("PGOPTIONS", std::wstring());
        skqe::platform::SetEnv("PGCLIENTENCODING", std::wstring());
        CHECK(ok.exitCode == 0 && ok.decoded);
        if (ok.exitCode) fprintf(stderr, "  %s\n", ok.error.c_str());
        CHECK(locks == "1");
        Bytes cafe = Header({}).add(Group("KYWD", 0, Rec("KYWD", 0x800, Sub("EDID", Zstring("caf\xC3\xA9")))));
        Put(loose / "transient" / "Cafe.esp", cafe.b);
        skqe::platform::SetEnv("PGCLIENTENCODING", L"LATIN1");
        const CorpusAddResult enc = add(loose / "transient" / "Cafe.esp");
        skqe::platform::SetEnv("PGCLIENTENCODING", std::wstring());
        CHECK(enc.exitCode == 0 && db.One("SELECT encode(convert_to(edid, 'UTF8'), 'hex') FROM skyrim.form WHERE plugin_id = " +
                                          std::to_string(enc.pluginId)) == "636166c3a9");
    }

    // 6f. Dictionaries are looked up before they are inserted: a new plugin of known fields, paths and texts spends no
    // identity value but its own name's.
    {
        const auto seq = [&](const char* table, const char* col) {
            return db.N(std::string("SELECT coalesce(pg_sequence_last_value(pg_get_serial_sequence('skyrim.") + table + "', '" + col +
                        "')::regclass), 0)");
        };
        const int64_t f0 = seq("ref_field", "field_id"), p0 = seq("path", "path_id"), t0 = seq("text", "text_id"),
                      n0 = seq("plugin_name", "name_id");
        Put(loose / "again" / "Small4.esp", small.b);
        const CorpusAddResult r = add(loose / "again" / "Small4.esp");
        CHECK(r.exitCode == 0 && r.decoded);
        CHECK(seq("ref_field", "field_id") == f0 && seq("path", "path_id") == p0 && seq("text", "text_id") == t0 &&
              seq("plugin_name", "name_id") == n0 + 1);
    }

    // 6h. Spill files (REVIEW-3): every table spills (threshold 1 byte). SKQE_TMP naming a folder that does not exist
    // fails the add, nothing stored; a real folder gives the rows of an add without spilling.
    {
        Bytes sp = Header({}).add(Group("WEAP", 0, Weapon(0x800, "SpillA", 1).add(Weapon(0x801, "SpillB", 2))));
        Put(loose / "spill" / "Spill.esp", sp.b);
        CorpusAddOptions o;
        o.plugin = (loose / "spill" / "Spill.esp").wstring();
        o.conninfo = db.conninfo;
        o.patterns = patterns;
        o.skqeBuild = "test";
        o.spillBytesForTest = 1;
        const std::string before = Snapshot(db);
        skqe::platform::SetEnv("SKQE_TMP", (dir / "no-such-folder").wstring());
        const CorpusAddResult bad = CorpusAdd(o);
        CHECK(bad.exitCode != 0 && bad.error.find("spill file") != std::string::npos);
        CHECK(db.N("SELECT count(*) FROM skyrim.plugin p JOIN skyrim.plugin_name n USING (name_id) WHERE n.name = 'Spill.esp'") == 0);
        tfs::create_directories(dir / "spill-tmp");
        skqe::platform::SetEnv("SKQE_TMP", (dir / "spill-tmp").wstring());
        const CorpusAddResult good = CorpusAdd(o);
        skqe::platform::SetEnv("SKQE_TMP", std::wstring());
        CHECK(good.exitCode == 0 && good.decoded);
        CHECK(db.One("SELECT string_agg(edid || ':' || data_damage, ',' ORDER BY edid) FROM skyrim.t_weap WHERE plugin_id = " +
                     std::to_string(good.pluginId)) == "SpillA:1,SpillB:2");
        std::error_code ec2;
        CHECK(std::filesystem::is_empty(dir / "spill-tmp", ec2));  // the spill files are gone
        (void)before;
    }

    // 6g. String files shared between languages (REVIEW-2 follow-ups 1-3): an untranslated DLSTRINGS shipped as both
    // _german and _english, an empty ILSTRINGS. The german copy is added first; the english copy then files the shared
    // texts under english (whatever the order, the same end); repeated adds write nothing; a re-decode (another
    // decoder version) links each string file once.
    {
        Bytes hedr;
        hedr.f32(1.71f).u32(1).u32(0x801);
        Bytes lb = Rec("TES4", 0, Sub("HEDR", hedr), 0x80);
        lb.add(Group("BOOK", 0, Rec("BOOK", 0x800, Sub("EDID", Zstring("SharedBook")).add(Sub("FULL", Bytes().u32(1))).add(Sub("DESC", Bytes().u32(2))))));
        const std::vector<uint8_t> dl = WriteStringFile(1, {{2, "An old book."}}), il = WriteStringFile(2, {});
        const fs::path de = dir / "shared" / "de", en = dir / "shared" / "en";
        Put(de / "Shared.esp", lb.b);
        Put(de / "Strings" / "Shared_german.STRINGS", WriteStringFile(0, {{1, "Altes Buch"}}));
        Put(de / "Strings" / "Shared_german.DLSTRINGS", dl);
        Put(de / "Strings" / "Shared_german.ILSTRINGS", il);
        Put(en / "Shared.esp", lb.b);
        Put(en / "Strings" / "Shared_english.STRINGS", WriteStringFile(0, {{1, "Old Book"}}));
        Put(en / "Strings" / "Shared_english.DLSTRINGS", dl);
        Put(en / "Strings" / "Shared_english.ILSTRINGS", il);
        const CorpusAddResult a = add(de / "Shared.esp");
        CHECK(a.exitCode == 0 && a.decoded);
        const std::string p = std::to_string(a.pluginId);
        CHECK(db.One("SELECT t.language FROM skyrim.text_use u JOIN skyrim.text t USING (text_id) WHERE u.plugin_id = " + p +
                     " AND u.from_strings = 'D'") == "german");
        std::string before = Snapshot(db);
        const CorpusAddResult again = add(de / "Shared.esp");  // follow-up 2: the empty ILSTRINGS links nothing new
        CHECK(again.exitCode == 0 && !again.decoded && json(again).Find("strings")->Find("linked")->AsInt() == 0 && Snapshot(db) == before);
        const CorpusAddResult b = add(en / "Shared.esp");
        CHECK(b.exitCode == 0 && !b.decoded && b.pluginId == a.pluginId);
        CHECK(json(b).Find("strings")->Find("refiled")->AsInt() == 1);  // the shared DLSTRINGS (the empty ILSTRINGS has no texts)
        CHECK(db.One("SELECT string_agg(t.language || ':' || u.from_strings || ':' || t.body, ',' ORDER BY t.language, u.from_strings, t.body) "
                     "FROM skyrim.text_use u JOIN skyrim.text t USING (text_id) WHERE u.plugin_id = " + p) ==
              "english:D:An old book.,english:S:Old Book,german:S:Altes Buch");
        CHECK(db.N("SELECT count(*) FROM skyrim.plugin_strings WHERE plugin_id = " + p) == 4);  // de S, shared D, shared I, en S
        before = Snapshot(db);
        CHECK(!add(en / "Shared.esp").decoded && !add(de / "Shared.esp").decoded && Snapshot(db) == before);
        // Follow-up 1: a re-decode links each file once.
        CorpusAddOptions o;
        o.plugin = (en / "Shared.esp").wstring();
        o.conninfo = db.conninfo;
        o.patterns = patterns;
        o.skqeBuild = "test";
        o.decoderVersionForTest = 9;
        reg(9);
        const CorpusAddResult re = CorpusAdd(o);
        CHECK(re.exitCode == 0 && re.decoded);
        CHECK(db.One("SELECT count(*) || '/' || count(DISTINCT (text_id, form_key, field_id, idx, strings_content_id)) FROM skyrim.text_use "
                     "WHERE plugin_id = " + std::to_string(re.pluginId)) == "3/3");
        CHECK(db.N("SELECT count(*) FROM skyrim.plugin_strings WHERE plugin_id = " + std::to_string(re.pluginId)) == 4);
        o.decoderVersionForTest = 0;
        reg(0);
        CHECK(CorpusAdd(o).decoded);  // back to the current version
    }

    // 7. No match under the share root: stored without a file_content row.
    {
        Bytes lone = Header({}).add(Group("KYWD", 0, Rec("KYWD", 0x800, Sub("EDID", Zstring("Lone")))));
        const fs::path file = share / "mods" / "extracted" / "999" / "Nope" / "Lone.esp";
        Put(file, lone.b);
        const CorpusAddResult r = add(file, skqe::platform::ToUtf8(share.generic_wstring()));
        CHECK(r.exitCode == 0 && r.decoded && r.archOutId == 0 && r.pluginId > 0);
        CHECK(json(r).Find("note") && json(r).Find("note")->AsString().find("no public.arch_out row matches") == 0);
        CHECK(db.N("SELECT count(*) FROM skyrim.file_content WHERE content_id = " + std::to_string(r.contentId)) == 0);
    }

    // 8. Forms equal the SQLite corpus engine's (corpus build --full) for the same files: owner name, object ID, type.
    {
        const fs::path sq = dir / "full.db";
        skqe::CorpusDbOptions o;
        o.in = loose.wstring();
        o.out = sq.wstring();
        o.patterns = patterns;
        o.threads = 2;
        o.quiet = true;
        const skqe::CorpusDbResult r = skqe::BuildCorpusDb(o);
        CHECK(r.error.empty());
        sqlite3* h = nullptr;
        std::map<std::string, std::multiset<std::string>> lite, pg;
        if (skqe::SqliteOpen16(sq.wstring(), &h) == SQLITE_OK) {
            sqlite3_stmt* st = nullptr;
            sqlite3_prepare_v2(h,
                               "SELECT p.name, o.name || ':' || printf('%06X', f.form_key & 16777215) || ':' || f.type || ':' || "
                               "coalesce(f.edid, '-') FROM forms f JOIN plugins p USING (plugin_no) JOIN owner_names o ON o.name_no = "
                               "f.form_key >> 24",
                               -1, &st, nullptr);
            while (st && sqlite3_step(st) == SQLITE_ROW)
                lite[reinterpret_cast<const char*>(sqlite3_column_text(st, 0))].insert(
                    reinterpret_cast<const char*>(sqlite3_column_text(st, 1)));
            sqlite3_finalize(st);
        }
        sqlite3_close(h);
        for (const auto& row : db.Q("SELECT n.name, o.name || ':' || upper(lpad(to_hex(f.form_key & 16777215), 6, '0')) || ':' || f.type || ':' || "
                                    "coalesce(f.edid, '-') FROM skyrim.form f JOIN skyrim.plugin p USING (plugin_id) JOIN skyrim.plugin_name n "
                                    "ON n.name_id = p.name_id JOIN skyrim.plugin_name o ON o.name_id = f.form_key >> 24 "
                                    "WHERE n.name IN ('Small.esp', 'Renamed.esp', 'Loc.esp', 'Damaged.esp')"))
            pg[row[0]].insert(row[1]);
        CHECK(lite.size() >= 4);
        for (const char* n : {"Small.esp", "Renamed.esp", "Loc.esp", "Damaged.esp"}) {
            CHECK(!pg[n].empty() && pg[n] == lite[n]);
            if (pg[n] != lite[n]) fprintf(stderr, "  forms of %s differ: pg %zu, sqlite %zu\n", n, pg[n].size(), lite[n].size());
        }
    }

    tfs::remove_all(dir, ec);
    CHECK(CorpusPgQuery(server, "DROP DATABASE " + dbName + " WITH (FORCE)", nullptr, &err));
}

}  // namespace corpuspgtest
