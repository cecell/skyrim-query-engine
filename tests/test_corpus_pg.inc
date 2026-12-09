// skqe corpus add / pg-schema (src/corpus_pg.h) against a real PostgreSQL: $SKQE_TEST_PG names a server (a libpq
// "key=value" connection string whose role may CREATE DATABASE, e.g. "host=127.0.0.1 port=55432 user=skqe
// dbname=postgres"). The test makes a database of its own (skqe_test_<pid>_<time>), with minimal copies of nas-corpus's
// public tables and schema skyrim from pg-schema, and drops it at the end; it never touches another database. Without
// SKQE_PG support, without $SKQE_TEST_PG or without a server, the cases are skipped (counted).
// Cases: a small plain plugin, a localized plugin with string tables in two languages, a damaged and an unreadable
// plugin, the same bytes twice (decoded once), the same bytes under two names, two parallel adds of one file, an
// arch_out match by path (and by --arch-out), no arch_out match; forms and keys equal the SQLite corpus engine's.
// Included by tests/test_skqe.cpp after the Bytes builders.
#include <thread>

#include "corpus.h"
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
                          "plugin_string", "form", "form_ref", "asset_ref", "ref_field", "text", "text_use", "extractor",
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
        const CorpusPgSchemaResult a = CorpusPgSchema(db.conninfo);
        CHECK(a.exitCode == 0 && a.message.find("created") != std::string::npos);
        const CorpusPgSchemaResult b = CorpusPgSchema(db.conninfo);
        CHECK(b.exitCode == 0 && b.message.find("up to date") != std::string::npos);
        int version = 0;
        const std::string text = CorpusPgSchemaText(&version);
        CHECK(version == 4 && db.One("SELECT version FROM skyrim.schema_version WHERE component = 'core'") == "4");
        // A core 3 database (no file_content.crc) is upgraded to 4; a newer one is refused.
        CHECK(CorpusPgQuery(db.conninfo, "ALTER TABLE skyrim.file_content DROP COLUMN crc; UPDATE skyrim.schema_version SET version = 3",
                            nullptr, &err));
        const CorpusPgSchemaResult up = CorpusPgSchema(db.conninfo);
        CHECK(up.exitCode == 0 && up.message.find("upgraded schema skyrim from core version 3 to 4") == 0);
        CHECK(db.One("SELECT version FROM skyrim.schema_version WHERE component = 'core'") == "4");
        CHECK(db.One("SELECT count(*) FROM information_schema.columns WHERE table_schema = 'skyrim' AND table_name = 'file_content' "
                     "AND column_name = 'crc'") == "1");
        CHECK(CorpusPgQuery(db.conninfo, "UPDATE skyrim.schema_version SET version = 5", nullptr, &err));
        CHECK(CorpusPgSchema(db.conninfo).exitCode != 0);
        CHECK(CorpusPgQuery(db.conninfo, "UPDATE skyrim.schema_version SET version = 4", nullptr, &err));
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
    {
        Bytes hedr;
        hedr.f32(1.71f).u32(1).u32(0x801);
        Bytes loc = Rec("TES4", 0, Sub("HEDR", hedr), 0x80);
        loc.add(Group("WEAP", 0, Rec("WEAP", 0x800, Sub("EDID", Zstring("LocSword")).add(Sub("FULL", Bytes().u32(1))).add(Sub("DESC", Bytes().u32(2))))));
        Put(loose / "loc" / "Loc.esp", loc.b);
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
    CHECK(db.One("SELECT status FROM skyrim.extraction") == "ok" && db.N("SELECT count(*) FROM skyrim.plugin_problem") == 0);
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
        CHECK(db.N("SELECT count(*) FROM skyrim.extraction") == 1);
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
        CHECK(db.One("SELECT string_agg(language || kind || id || '=' || text, ',' ORDER BY language, kind, id) FROM skyrim.plugin_string "
                     "WHERE plugin_id = " + p) == "englishD2=A sword.,englishS1=Iron Sword,germanS1=Eisenschwert");
        CHECK(db.One("SELECT string_agg(t.language || ':' || r.path || ':' || u.from_strings || ':' || t.body, ',' ORDER BY t.language, r.path) "
                     "FROM skyrim.text_use u JOIN skyrim.text t USING (text_id) JOIN skyrim.ref_field r USING (field_id) WHERE u.plugin_id = " + p) ==
              "english:WEAP.DESC:D:A sword.,english:WEAP.FULL:S:Iron Sword,german:WEAP.FULL:S:Eisenschwert");
        CHECK(db.One("SELECT ts_config::text FROM skyrim.text WHERE body = 'Eisenschwert'") == "german");
        // German has no DLSTRINGS: ID 2 is not found there.
        CHECK(db.One("SELECT code || ' ' || detail FROM skyrim.plugin_problem WHERE plugin_id = " + p).find("strings_unresolved german") == 0);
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
        CHECK(db.One("SELECT e.status FROM skyrim.extraction e JOIN skyrim.plugin p USING (content_id) WHERE p.plugin_id = " + p) == "partial");
        const CorpusAddResult u = add(loose / "bad" / "Broken.esp");
        CHECK(u.exitCode == 0 && u.decoded && u.decodeStatus == "unreadable");
        const std::string q = std::to_string(u.pluginId);
        CHECK(db.One("SELECT code FROM skyrim.plugin_problem WHERE plugin_id = " + q) == "unreadable");
        CHECK(db.N("SELECT count(*) FROM skyrim.form WHERE plugin_id = " + q) == 0);
        CHECK(db.One("SELECT e.status FROM skyrim.extraction e JOIN skyrim.plugin p USING (content_id) WHERE p.plugin_id = " + q) == "unreadable");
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
        CHECK(r.exitCode == 0 && r.decoded && r.archOutId == want && r.warnings.empty());
        const std::string a = std::to_string(r.archOutId);
        CHECK(db.One("SELECT p.path || '|' || coalesce(fc.option, '-') || '|' || fc.size_bytes || '|' || (fc.mtime = '2026-01-02 03:04:05+00') "
                     "|| '|' || fc.crc FROM skyrim.file_content fc JOIN skyrim.path p ON p.path_id = fc.data_path_id WHERE fc.arch_out_id = " + a) ==
              "Arch.esp|00 Core|" + std::to_string(ar.size()) + "|true|12345");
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
        // A wrong --arch-out: stored anyway, said so.
        const CorpusAddResult wrong = add(file, "/nowhere", 999999);
        CHECK(wrong.exitCode == 0 && wrong.archOutId == 0 && !wrong.warnings.empty());
        // The archive is replaced under its name: nas-corpus keeps the arch_out id, with a new crc and size. The file
        // is hashed and its file_content row linked to the new content; the old content stays.
        Bytes ar2 = Header({}).add(Group("WEAP", 0, Rec("WEAP", 0x800, Sub("EDID", Zstring("ArchSword2")))));
        Put(file, ar2.b);
        CHECK(CorpusPgQuery(db.conninfo, "UPDATE public.arch_out SET crc = 67890, size = " + std::to_string(ar2.size()) + " WHERE id = " + a,
                            nullptr, &err));
        const CorpusAddResult replaced = add(file, root);
        CHECK(replaced.exitCode == 0 && replaced.decoded && replaced.archOutId == want && replaced.contentId != r.contentId);
        CHECK(json(replaced).Find("file_content") && json(replaced).Find("file_content")->AsString() == "updated");
        CHECK(db.One("SELECT content_id || '|' || crc || '|' || size_bytes FROM skyrim.file_content WHERE arch_out_id = " + a) ==
              std::to_string(replaced.contentId) + "|67890|" + std::to_string(ar2.size()));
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
        CHECK(v1.size() == std::string("decoder 1; catalog 0123456789ab").size() && v1.rfind("decoder 1; catalog ", 0) == 0);
        CHECK(db.One("SELECT string_agg(DISTINCT version, ',') FROM skyrim.extractor") == v1);
        CHECK(db.One("SELECT description FROM skyrim.extractor").find("first used by skqe test") != std::string::npos);
        const fs::path f = loose / "Small.esp";
        const std::string before = Snapshot(db);
        CHECK(!addV(f, 0).decoded && Snapshot(db) == before);
        const CorpusAddResult bumped = addV(f, 2);
        CHECK(bumped.exitCode == 0 && bumped.decoded && bumped.contentId == s1.contentId && bumped.pluginId != s1.pluginId);
        CHECK(db.N("SELECT count(*) FROM skyrim.plugin WHERE plugin_id = " + std::to_string(s1.pluginId)) == 0);
        CHECK(db.N("SELECT count(*) FROM skyrim.form WHERE plugin_id = " + std::to_string(s1.pluginId)) == 0);
        CHECK(db.N("SELECT count(*) FROM skyrim.form WHERE plugin_id = " + std::to_string(bumped.pluginId)) == 3);
        CHECK(db.N("SELECT count(*) FROM skyrim.extraction e JOIN skyrim.extractor x USING (extractor_id) WHERE e.content_id = " +
                   std::to_string(s1.contentId) + " AND x.version = '" + v1.substr(0, 8) + "2" + v1.substr(9) + "'") == 1);
        // The content's other name went with the old version; its own add decodes it again.
        CHECK(db.N("SELECT count(*) FROM skyrim.plugin WHERE content_id = " + std::to_string(s1.contentId)) == 1);
        CHECK(addV(loose / "other" / "Renamed.esp", 2).decoded);
        const std::string after = Snapshot(db);
        CHECK(!addV(f, 2).decoded && !addV(loose / "other" / "Renamed.esp", 2).decoded && Snapshot(db) == after);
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
