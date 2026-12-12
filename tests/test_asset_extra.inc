// Tests added with the review fixes of check-assets, database mode: the corpus-facing output of ReadFileFacts / HasFactReader pinned
// (what `skqe corpus add-files` writes to PostgreSQL), dbq's file questions list a record once, db sync of the plain file name
// tables, scripts the Papyrus reader refuses. Included from tests/test_skqe.cpp after test_asset_loaded.inc.
#include "asset_facts.h"

namespace assetextra {

// One row of ReadFileFacts as text: table|cell|cell... (NULL for an empty cell).
inline std::string Row(const skqe::assets::FactRow& r) {
    std::string s = r.table;
    for (const auto& c : r.cells) {
        s += '|';
        switch (c.t) {
            case skqe::Cell::T::Null: s += "NULL"; break;
            case skqe::Cell::T::Int: s += std::to_string(c.i); break;
            case skqe::Cell::T::Real: {
                char buf[40];
                snprintf(buf, sizeof buf, "%g", c.d);
                s += buf;
                break;
            }
            default: s += c.s; break;
        }
    }
    return s;
}

inline std::vector<std::string> Facts(const char* ext, const std::string& bytes, std::string* error, bool textures = true, bool full = false) {
    std::vector<skqe::assets::FactRow> rows;
    bool more = false;
    *error = skqe::assets::ReadFileFacts(ext, reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), true, textures, &rows, &more, full);
    std::vector<std::string> out;
    for (const auto& r : rows) out.push_back(Row(r));
    if (getenv("SKQE_TEST_DUMP")) {
        fprintf(stderr, "facts %s: error '%s' more %d\n", ext, error->c_str(), more ? 1 : 0);
        for (const auto& l : out) fprintf(stderr, "    %s\n", l.c_str());
    }
    return out;
}

inline void RunFacts() {
    std::string err;
    // The readers `skqe corpus add-files` takes: the same extensions, the same byte counts as before build-assets learnt the .btr / .bto
    // LOD meshes, the sky shaders, the behaviour names and the script calls.
    for (const char* ext : {"dds", "tga", "nif", "wav", "xwm", "fuz", "lip", "pex", "hkx", "tri"}) CHECK(skqe::assets::HasFactReader(ext));
    for (const char* ext : {"btr", "bto", "esp", "bsa", "txt", ""}) CHECK(!skqe::assets::HasFactReader(ext) && skqe::assets::FactProbeBytes(ext) == 0);
    if (getenv("SKQE_TEST_DUMP"))
        for (const char* ext : {"dds", "tga", "nif", "wav", "xwm", "fuz", "lip", "pex", "hkx", "tri", "btr"})
            fprintf(stderr, "probe %s %zu max %zu\n", ext, skqe::assets::FactProbeBytes(ext), skqe::assets::FactMaxBytes(ext));
    // nif: a sky shader, NiSourceTexture and string extra data add no row and no cell; the texture set's textures are the nif_textures rows
    {
        const auto nif = Facts("nif", assetrefs::NamedFilesNif(), &err);
        CHECK(err.empty());
        CHECK(nif == (std::vector<std::string>{"nif|0|20.2.0.7|12|100|8|0|0|0|both|0|0", "nif_textures|0|0|BSShaderTextureSet|0|textures\\ref\\armor_d.dds|NULL"}));
        // (textures off: the nif row alone)
        CHECK(Facts("nif", assetrefs::NamedFilesNif(), &err, false) == (std::vector<std::string>{"nif|0|20.2.0.7|12|100|8|0|0|0|both|0|0"}));
    }
    // pex: the header row only (no pex_form_refs, no pex_lookups, three cells)
    CHECK(Facts("pex", assetloaded::FetchScript("Fixer"), &err) == (std::vector<std::string>{"pex|0|Fixer|NULL"}) && err.empty());
    // hkx: the packfile row and the class names, no hkx_refs
    {
        assetrefs::HkxPack project;
        project.objects = {{0, "hkbProjectData"}, {64, "hkbProjectStringData"}};
        project.strings(64 + 48, 400, 440, {"Characters\\XCharacter.hkx"});
        CHECK(Facts("hkx", project.Build(), &err) ==
              (std::vector<std::string>{"hkx|0|hk_2010.2.0-r1|8|se|1|project|NULL|NULL|NULL|NULL|NULL|NULL|NULL|NULL|NULL", "hkx_names|0|0|class|hkbProjectData|NULL|NULL|NULL",
                                        "hkx_names|0|1|class|hkbProjectStringData|NULL|NULL|NULL"}) &&
              err.empty());
    }
    // The byte counts of the readers (what add-files reads of a file): unchanged.
    {
        struct Want {
            const char* ext;
            size_t probe, max;
        };
        const Want want[] = {{"dds", 148, 148}, {"tga", 18, 18}, {"nif", 67108864, 67108864}, {"wav", 65536, 67108864}, {"xwm", 65536, 67108864}, {"fuz", 65536, 67108864},
                             {"lip", 64, 64},   {"pex", 16777216, 16777216}, {"hkx", 67108864, 67108864}, {"tri", 67108864, 67108864}};
        for (const Want& w : want) CHECK(skqe::assets::FactProbeBytes(w.ext) == w.probe && skqe::assets::FactMaxBytes(w.ext) == w.max);
        CHECK(skqe::assets::FactMaxBytes("btr") == 0 && skqe::assets::FactMaxBytes("bto") == 0);
    }
    // a .btr: no reader here (build-assets reads its textures, the corpus never did)
    {
        const auto btr = Facts("btr", corpusassetstest::TexturedNif(), &err);
        CHECK(btr.empty());
    }
}

// What `skqe corpus add-files` stores (ReadFileFacts `full`: build-assets schema 7's rows), pinned. This is the asset extractor
// version's contract: WHEN ANY OF THESE CHANGES (a beth-asset-metadata / bsa-reader pin, skqe's own readers, the row mapping), THE
// STORED OUTPUT CHANGED: bump kAssetDecoderVersion (src/corpus_assets_pg.h) in the same commit and set the `since` of the extractors
// whose rows changed (CorpusAssetExtractors), then update the pins here. Library commits that keep these rows need no bump.
inline void RunCorpusFacts() {
    std::string err;
    CHECK(skqe::kAssetDecoderVersion == 2);
    // nif: the texture set, the sky shader and the NiSourceTexture that reads a file (cells: id, idx, block, slot, path, path_id, raw,
    // name); nif_refs: the behaviour graph and BODYTRI's .tri, not the node name (id, idx, block, field, kind, raw, path, name, path_id)
    CHECK(Facts("nif", assetrefs::NamedFilesNif(), &err, true, true) ==
          (std::vector<std::string>{"nif|0|20.2.0.7|12|100|8|0|0|0|both|0|0",
                                    "nif_textures|0|0|BSShaderTextureSet|0|textures\\ref\\armor_d.dds|NULL|Ref\\Armor_D.DDS|armor_d.dds",
                                    "nif_textures|0|1|BSSkyShaderProperty|0|textures\\sky\\stars.dds|NULL|textures\\sky\\stars.dds|stars.dds",
                                    "nif_textures|0|2|NiSourceTexture|0|textures\\sky\\clouds.dds|NULL|Textures/Sky/Clouds.DDS|clouds.dds",
                                    "nif_refs|0|0|BSBehaviorGraphExtraData|BehaviorData|animation|Behaviors\\Door.hkx|meshes\\behaviors\\door.hkx|door.hkx|NULL",
                                    "nif_refs|0|1|NiStringExtraData|BODYTRI|other|actors\\ref\\body.tri|meshes\\actors\\ref\\body.tri|body.tri|NULL"}) &&
          err.empty());
    // hkx: the packfile row, the class names, and the names that link Havok files as stored (id, idx, kind, raw, path, name, path_id,
    // project_file_id)
    {
        assetrefs::HkxPack project;
        project.objects = {{0, "hkbProjectData"}, {64, "hkbProjectStringData"}};
        project.strings(64 + 48, 400, 440, {"Characters\\XCharacter.hkx"});
        CHECK(Facts("hkx", project.Build(), &err, true, true) ==
              (std::vector<std::string>{"hkx|0|hk_2010.2.0-r1|8|se|1|project|NULL|NULL|NULL|NULL|NULL|NULL|NULL|NULL|NULL",
                                        "hkx_names|0|0|class|hkbProjectData|NULL|NULL|NULL", "hkx_names|0|1|class|hkbProjectStringData|NULL|NULL|NULL",
                                        "hkx_refs|0|0|character|Characters\\XCharacter.hkx|NULL|xcharacter.hkx|NULL|NULL"}) &&
              err.empty());
    }
    // pex: the header row with parent_path, the fetches by number (pex_form_refs) and by EditorID / mod name (pex_lookups)
    CHECK(Facts("pex", assetrefs::FetchingScript("FixScript", "Quest"), &err, true, true) ==
          (std::vector<std::string>{
              "pex|0|FixScript|Quest|scripts\\quest.pex",
              "pex_form_refs|0|0|FixScript||OnInit|0|Game.GetFormFromFile|literal|2048|2048|fix.esp|literal|NULL|NULL",
              "pex_form_refs|0|1|FixScript||OnInit|1|Game.GetForm|literal|74565|74565|NULL|none|NULL|NULL",
              "pex_form_refs|0|2|FixScript||OnInit|3|Game.GetFormFromFile|dynamic|NULL|NULL|NULL|variable|::temp1|pluginVar",
              "pex_form_refs|0|3|FixScript||OnInit|7|MyWrapper.Fetch|literal|4660|4660|other.esm|literal|NULL|NULL",
              "pex_lookups|0|0|FixScript||OnInit|4|Quest.GetQuest|editor_id|MyQuest",
              "pex_lookups|0|1|FixScript||OnInit|5|Keyword.GetKeyword|editor_id|NULL",
              "pex_lookups|0|2|FixScript||OnInit|6|Game.GetModByName|mod_name|Dep.esp"}) &&
          err.empty());
    // The other kinds: the same rows as schema 6's (their extractors keep `since` 1).
    for (const auto& [ext, bytes] : std::vector<std::pair<const char*, std::string>>{{"dds", Dds(4, 4)}, {"tga", corpusassetstest::Tga()},
                                                                                     {"lip", corpusassetstest::Str(corpusassetstest::Lip())},
                                                                                     {"tri", corpusassetstest::Str(FaceGenTri())},
                                                                                     {"wav", corpusassetstest::Str(corpusassetstest::Riff("WAVE", 1, 1, 44100, 88200, 16, 88200))}}) {
        std::string e1, e2;
        CHECK(Facts(ext, bytes, &e1, true, true) == Facts(ext, bytes, &e2, true, false) && e1 == e2 && !Facts(ext, bytes, &e1).empty());
    }
    if (getenv("SKQE_TEST_DUMP")) {
        std::string e;
        Facts("nif", assetrefs::NamedFilesNif(), &e, true, true);
        assetrefs::HkxPack project;
        project.objects = {{0, "hkbProjectData"}, {64, "hkbProjectStringData"}};
        project.strings(64 + 48, 400, 440, {"Characters\\XCharacter.hkx"});
        Facts("hkx", project.Build(), &e, true, true);
        Facts("pex", assetrefs::FetchingScript("FixScript", "Quest"), &e, true, true);
    }
}

// A script the Papyrus reader refuses although its header reads: build-assets writes files.error 'pex calls: <status>', its lookups
// are missing, and check-assets says how many scripts that is.
inline void RunPexCalls() {
    auto dir = tfs::temp_directory_path() / ("skqe_tests_pexcalls_" + std::to_string(skqe::platform::ProcessId()));
    std::error_code ec;
    tfs::remove_all(dir, ec);
    tfs::create_directories(dir / "Data");
    const std::wstring root = dir.wstring() + L"\\";
    const std::wstring data = root + L"Data\\";
    const std::string good = assetloaded::FetchScript("Good");
    WriteFile(data + L"scripts\\good.pex", good);
    WriteFile(data + L"scripts\\bad.pex", good.substr(0, good.size() - 4));  // its header reads, its body is cut off
    AssetOptions a;
    a.out = root + L"a.db";
    a.data = data;
    a.quiet = true;
    std::string err;
    CHECK(BuildAssets(a, &err) == 0);
    sqlite3* h = nullptr;
    CHECK(skqe::SqliteOpen16(a.out, &h) == SQLITE_OK);
    if (h) {
        auto q = [&](const char* path, const char* col) {
            return assetrefs::Q(h, std::string("SELECT ") + col + " FROM files f JOIN paths p ON p.path_id = f.path_id WHERE p.path = '" + path + "'")[0][0];
        };
        CHECK(q("scripts\\good.pex", "f.error") == "NULL" && q("scripts\\good.pex", "(SELECT count(*) FROM pex_form_refs x WHERE x.file_id = f.file_id)") == "3");
        CHECK(q("scripts\\bad.pex", "f.error") == "pex calls: truncated");
        CHECK(q("scripts\\bad.pex", "(SELECT count(*) FROM pex x WHERE x.file_id = f.file_id)") == "1");  // the header row is there
        CHECK(q("scripts\\bad.pex", "(SELECT count(*) FROM pex_form_refs x WHERE x.file_id = f.file_id)") == "0");
        CHECK(assetrefs::Q(h, "SELECT value FROM skqe_meta WHERE key = 'count_errors'")[0][0] == "1");
        sqlite3_close(h);
    }
    tfs::remove_all(dir, ec);
}

// A perk whose fragment script has `n` fragments: the script is named once for the record and once per fragment.
inline Bytes Perk(uint32_t id, const char* edid, const char* script, const char* fragScript, int n) {
    Bytes frag;
    frag.u8(2).add(assetrefs::Str16(fragScript)).u16(static_cast<uint16_t>(n));
    for (int i = 0; i < n; ++i) frag.u32(static_cast<uint32_t>(i)).u8(0).add(assetrefs::Str16(fragScript)).add(assetrefs::Str16("Fragment_" + std::to_string(i)));
    return Rec("PERK", id, Sub("EDID", Zstring(edid)).add(Sub("VMAD", assetrefs::Vmad({script}, frag))));
}

// dbq: a record that names one file several times (a quest's fragments are one script, a name is in two lists) is listed once.
inline void RunDbq() {
    namespace dbq = skqe::dbq;
    auto dir = tfs::temp_directory_path() / ("skqe_tests_dbqdistinct_" + std::to_string(skqe::platform::ProcessId()));
    std::error_code ec;
    tfs::remove_all(dir, ec);
    tfs::create_directories(dir / "Data");
    tfs::create_directories(dir / "state");
    const std::wstring root = dir.wstring() + L"\\";
    const std::wstring data = root + L"Data\\";
    Bytes plugin = Header({});
    plugin.add(Group("PERK", 0, Perk(0x800, "MultiPerk", "MultiPerkScript", "PRKF_Multi_000800", 3)));
    WriteFile(data + L"textures\\x\\dup.dds", Dds(4, 4));
    WriteFile(data + L"Multi.esp", std::string(plugin.b.begin(), plugin.b.end()));
    WriteFile(root + L"plugins.txt", "*Multi.esp\r\n");
    std::string err;
    BuildOptions o;
    o.out = root + L"p.db";
    o.data = data;
    o.loadOrderFile = root + L"plugins.txt";
    o.quiet = true;
    CHECK(BuildDb(o, &err) == 0);
    AssetOptions a;
    a.out = root + L"a.db";
    a.data = data;
    a.loadOrderFile = root + L"plugins.txt";
    a.quiet = true;
    CHECK(BuildAssets(a, &err) == 0);
    sqlite3* h = nullptr;
    CHECK(skqe::SqliteOpen16(o.out, &h) == SQLITE_OK);
    if (h) {
        // the build keeps one row per name (the fragment script four times), the questions list the record once
        CHECK(assetrefs::Q(h, "SELECT count(*) FROM asset_refs WHERE name = 'prkf_multi_000800.pex'")[0][0] == "4");
        sqlite3_close(h);
    }
    skqe::platform::SetEnv("SKQE_DBQ_STATE", (dir / "state").wstring());
    skqe::platform::SetEnv("LOCALAPPDATA", (dir / "state").wstring());
    dbq::Engine e;
    CHECK(e.LoadFamilies(&err));
    CHECK(dbqfields::DropCompatViews(o.out) > 600);
    CHECK(e.Open({o.out}, &err));  // (the plugin database alone: the scripts are in no Data folder, so the assets database has no such file)
    auto ask = [&](const std::string& q) { return e.Ask(q, nullptr, 0, 0); };
    dbq::Answer r = ask("which records use scripts\\PRKF_Multi_000800.pex");
    if (r.kind != dbq::Answer::Kind::Rows) fprintf(stderr, "dbq: kind %d: %s | %s | %s\n", static_cast<int>(r.kind), r.message.c_str(), r.interpreted.c_str(), r.sql.c_str());
    CHECK(r.kind == dbq::Answer::Kind::Rows);
    CHECK(r.total == 1 && r.table.rows.size() == 1);
    if (!r.table.rows.empty()) CHECK(r.table.rows[0][0] == "Multi.esp:000800" && r.table.rows[0][1] == "PERK");
    // the files a plugin names that the game cannot find: each file once per record and field (the scripts are not in Data)
    dbq::Engine both;
    CHECK(both.LoadFamilies(&err));
    CHECK(both.Open({o.out, a.out}, &err));
    r = both.Ask("what files is Multi.esp missing", nullptr, 0, 0);
    CHECK(r.kind == dbq::Answer::Kind::Rows);
    CHECK(r.total == 2 && r.table.rows.size() == 2);
    {
        std::set<std::string> files;
        for (const auto& row : r.table.rows) files.insert(row[0]);
        CHECK(files == (std::set<std::string>{"scripts\\multiperkscript.pex", "scripts\\prkf_multi_000800.pex"}));
    }
    // the record that uses a texture, directly and through a mesh, is one row too: the same name twice in one record
    sqlite3* ph = nullptr;
    CHECK(skqe::SqliteOpen16(o.out, &ph) == SQLITE_OK);
    if (ph) {
        char* msg = nullptr;
        CHECK(sqlite3_exec(ph, "INSERT INTO asset_refs(form_key,plugin_no,path,path_id,form_id,idx,kind,raw,name,alt) SELECT form_key,plugin_no,'textures\\x\\dup.dds',path_id,form_id,idx,'texture','dup.dds','dup.dds',0 "
                               "FROM asset_refs WHERE name = 'multiperkscript.pex' UNION ALL SELECT form_key,plugin_no,'textures\\x\\dup.dds',path_id,form_id,idx+1,'texture','dup.dds','dup.dds',0 FROM asset_refs WHERE name = 'multiperkscript.pex'",
                           nullptr, nullptr, &msg) == SQLITE_OK);
        sqlite3_free(msg);
        sqlite3_close(ph);
    }
    dbq::Engine e2;
    CHECK(e2.LoadFamilies(&err));
    CHECK(e2.Open({o.out, a.out}, &err));
    r = e2.Ask("records using texture textures\\x\\dup.dds", nullptr, 0, 0);
    if (r.kind != dbq::Answer::Kind::Rows || r.total != 1) fprintf(stderr, "dbq: kind %d total %lld: %s | %s | %s\n", static_cast<int>(r.kind), static_cast<long long>(r.total), r.message.c_str(), r.interpreted.c_str(), r.sql.c_str());
    CHECK(r.kind == dbq::Answer::Kind::Rows && r.total == 1 && r.table.rows.size() == 1);
    tfs::remove_all(dir, ec);
}

// db sync refills the plain file name tables (t_stat_mnam, t_vmad_scripts) and asset_refs of a plugin it re-reads: after the change a
// synced database holds what a fresh build of the same files holds.
inline Bytes SyncPlugin(bool v2) {
    Bytes p = Header({});
    Bytes stat = Sub("EDID", Zstring("RefStat")).add(Sub("MODL", Zstring("Ref\\Stat.nif")));
    stat.add(Sub("MNAM", assetrefs::Mnam(v2 ? std::vector<std::string>{"Ref\\Lod0.nif", "ref\\newlod1.nif"} : std::vector<std::string>{"Ref\\Lod0.nif", "", "ref\\lod2.nif", "Ref\\Lod3.nif"})));
    p.add(Group("STAT", 0, Rec("STAT", 0x800, stat)));
    Bytes acti = Rec("ACTI", 0x805, Sub("EDID", Zstring("RefActi")).add(Sub("VMAD", assetrefs::Vmad(v2 ? std::vector<std::string>{"OnlyScript"} : std::vector<std::string>{"RefScriptA", "refscriptB"}))));
    acti.add(Rec("ACTI", 0x806, Sub("EDID", Zstring("RefActi2")).add(Sub("VMAD", assetrefs::Vmad({"REFSCRIPTA"})))));
    if (v2) acti.add(Rec("ACTI", 0x808, Sub("EDID", Zstring("RefActi3")).add(Sub("VMAD", assetrefs::Vmad({"ThirdScript", "FourthScript", "fifthscript"})))));
    p.add(Group("ACTI", 0, acti));
    p.add(Group("PERK", 0, Perk(0x807, "RefPerk", "RefPerkScript", "PRKF_RefPerk_000807", v2 ? 3 : 1)));
    return p;
}

inline std::string Dump(sqlite3* h, const char* sql) {
    std::string out;
    for (const auto& r : assetrefs::Q(h, sql)) out += r[0] + "\n";
    return out;
}

inline void RunSync() {
    auto dir = tfs::temp_directory_path() / ("skqe_tests_syncnames_" + std::to_string(skqe::platform::ProcessId()));
    std::error_code ec;
    tfs::remove_all(dir, ec);
    tfs::create_directories(dir / "Data");
    const std::wstring root = dir.wstring() + L"\\";
    const std::wstring data = root + L"Data\\";
    auto put = [&](const wchar_t* name, const Bytes& b) {
        const std::wstring path = data + name;
        std::error_code e2;
        tfs::remove(path, e2);  // (never overwrite a file a build may still map)
        WriteFile(path, std::string(b.b.begin(), b.b.end()));
    };
    Bytes other = Header({});
    other.add(Group("STAT", 0, Rec("STAT", 0x800, Sub("EDID", Zstring("OtherStat")).add(Sub("MNAM", assetrefs::Mnam({"Other\\Lod0.nif"}))))));
    put(L"Other.esp", other);
    put(L"Refs.esp", SyncPlugin(false));
    WriteFile(root + L"plugins.txt", "*Other.esp\r\n*Refs.esp\r\n");
    auto build = [&](const std::wstring& out) {
        BuildOptions o;
        o.out = out;
        o.data = data;
        o.loadOrderFile = root + L"plugins.txt";
        o.quiet = true;
        std::string err;
        const int rc = BuildDb(o, &err);
        if (rc) fprintf(stderr, "sync names: build-db: %s\n", err.c_str());
        CHECK(rc == 0);
    };
    const std::wstring synced = root + L"synced.db", fresh = root + L"fresh.db";
    build(synced);
    // the plugin changes: a STAT's LOD meshes (one gone, one new), an ACTI's script list (shorter), another ACTI new, a perk with more fragments
    put(L"Refs.esp", SyncPlugin(true));
    SyncOptions so;
    so.db = synced;
    so.loadOrderFile = root + L"plugins.txt";
    so.threads = 3;
    so.quiet = true;
    so.maxShare = 1000.0;  // (two tiny plugins: the share of changed bytes is over 100%, and sync would build fresh)
    std::string err;
    SyncResult sr;
    const int rc = SyncDb(so, &err, &sr);
    if (rc) fprintf(stderr, "sync names: %s\n", err.c_str());
    CHECK(rc == 0 && sr.action == "synced" && sr.changed == 1);
    if (sr.action != "synced") fprintf(stderr, "sync names: action '%s' (%s)\n", sr.action.c_str(), sr.reason.c_str());
    build(fresh);
    std::string report;
    const bool same = CompareDbs(synced, fresh, &report, 2);
    if (!same) fprintf(stderr, "sync names: synced and fresh differ:\n%s\n", report.c_str());
    CHECK(same);
    sqlite3 *hs = nullptr, *hf = nullptr;
    CHECK(skqe::SqliteOpen16(synced, &hs) == SQLITE_OK && skqe::SqliteOpen16(fresh, &hf) == SQLITE_OK);
    if (hs && hf) {
        const char* queries[] = {
            "SELECT f.edid || ',' || s.idx || ',' || s.mnam FROM t_stat_mnam s JOIN forms f ON f.id = s.form_id ORDER BY 1",
            "SELECT f.edid || ',' || v.source || ',' || v.idx || ',' || v.name FROM t_vmad_scripts v JOIN forms f ON f.id = v.form_id ORDER BY 1",
            "SELECT f.edid || ',' || p.type || '.' || p.path || ',' || a.idx || ',' || a.kind || ',' || a.raw || ',' || a.path || ',' || a.alt FROM asset_refs a "
            "JOIN forms f ON f.id = a.form_id JOIN ref_paths p ON p.path_id = a.path_id ORDER BY 1",
            "SELECT count(*) FROM asset_refs"};
        for (const char* q : queries) {
            const std::string a = Dump(hs, q), b = Dump(hf, q);
            if (a != b) fprintf(stderr, "sync names: differ for %s\nsynced:\n%s\nfresh:\n%s\n", q, a.c_str(), b.c_str());
            CHECK(a == b && !a.empty());
        }
        // (and the change really arrived)
        const std::string mnam = Dump(hs, queries[0]), scripts = Dump(hs, queries[1]);
        CHECK(assetloaded::Has(mnam, "RefStat,1,ref\\newlod1.nif") && !assetloaded::Has(mnam, "Lod3") && assetloaded::Has(mnam, "OtherStat,0,Other\\Lod0.nif"));
        CHECK(assetloaded::Has(scripts, "RefActi,t_acti.vmad_scripts,0,OnlyScript") && !assetloaded::Has(scripts, "refscriptB") && assetloaded::Has(scripts, "RefActi3,t_acti.vmad_scripts,2,fifthscript"));
        CHECK(assetloaded::Has(scripts, "RefPerk,t_perk.vmad_fragments,3,PRKF_RefPerk_000807"));
    }
    if (hs) sqlite3_close(hs);
    if (hf) sqlite3_close(hf);
    tfs::remove_all(dir, ec);
}

inline void Run() {
    RunFacts();
    RunCorpusFacts();
    RunPexCalls();
    RunDbq();
    RunSync();
}

}  // namespace assetextra
