// asset_refs (build-db schema 20): every file name a record holds is one plain row (path, name, raw, kind, idx, alt, form_id).
// The data dictionary walk fails when a catalogued file name field (tests/test_asset_fields_list.inc) is not read, or when a
// column whose description says it holds a file is neither read nor on the list of fields left out on purpose. Regression rows
// for DEBR and LENS, which the first version missed. The version checks: a schema 19 plugin database and a schema 6 assets
// database are refused with "rebuild". Included from tests/test_skqe.cpp after Sub / Rec / Group / Header.
namespace assetrefs {

struct ExpectedField {
    const char* type;
    const char* path;
};
const ExpectedField kExpected[] = {
#include "test_asset_fields_list.inc"
};

inline std::vector<std::vector<std::string>> Q(sqlite3* h, const std::string& sql) {
    std::vector<std::vector<std::string>> rows;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(h, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) {
        fprintf(stderr, "assetrefs: %s: %s\n", sql.c_str(), sqlite3_errmsg(h));
        CHECK(false);
        return rows;
    }
    while (sqlite3_step(st) == SQLITE_ROW) {
        std::vector<std::string> r;
        for (int i = 0; i < sqlite3_column_count(st); ++i) {
            const char* t = reinterpret_cast<const char*>(sqlite3_column_text(st, i));
            r.push_back(t ? t : "NULL");
        }
        rows.push_back(r);
    }
    sqlite3_finalize(st);
    return rows;
}

// A subrecord of `n` zero-padded 260-byte names (STAT.MNAM: four LOD levels).
inline Bytes Mnam(const std::vector<std::string>& names) {
    Bytes b;
    for (size_t i = 0; i < 4; ++i) {
        std::string s = i < names.size() ? names[i] : "";
        s.resize(260, '\0');
        b.raw(s.data(), s.size());
    }
    return b;
}

inline void Run() {
    auto dir = tfs::temp_directory_path() / ("skqe_tests_assetrefs_" + std::to_string(skqe::platform::ProcessId()));
    std::error_code ec;
    tfs::remove_all(dir, ec);
    tfs::create_directories(dir / "Data");
    const std::wstring root = dir.wstring() + L"\\";
    const std::wstring data = root + L"Data\\";
    Bytes plugin = Header({});
    plugin.b[8] = 1;  // ESM
    // STAT: the model as the author wrote it (case, slashes, a trailing CR), and the four LOD levels with a gap.
    Bytes stat = Sub("EDID", Zstring("RefStat")).add(Sub("MODL", Zstring("Meshes/Ref/Stat.NIF\r"))).add(Sub("MNAM", Mnam({"Ref\\Lod0.nif", "", "ref\\lod2.nif", "Ref\\Lod3.nif"})));
    plugin.add(Group("STAT", 0, Rec("STAT", 0x800, stat)));
    // DEBR: two debris models (a child table, DATA = percentage, model, flags).
    Bytes debr = Sub("EDID", Zstring("RefDebris"));
    debr.add(Sub("DATA", Bytes().u8(50).add(Zstring("Ref\\Debris\\Chunk1.nif")).u8(0)));
    debr.add(Sub("DATA", Bytes().u8(50).add(Zstring("Ref\\Debris\\Chunk2.nif")).u8(0)));
    plugin.add(Group("DEBR", 0, Rec("DEBR", 0x801, debr)));
    // LENS: two sprite textures.
    Bytes lens = Sub("EDID", Zstring("RefLens"));
    lens.add(Sub("FNAM", Zstring("effects\\lensflares\\Rays01_d.dds")));
    lens.add(Sub("FNAM", Zstring("Effects/LensFlares/Glow.DDS")));
    plugin.add(Group("LENS", 0, Rec("LENS", 0x802, lens)));
    // SOUN: a .wav the game plays as .xwm when there is no .wav.
    Bytes soun = Sub("EDID", Zstring("RefSound")).add(Sub("FNAM", Zstring("fx\\Ref\\Boom.wav")));
    plugin.add(Group("SOUN", 0, Rec("SOUN", 0x803, soun)));
    WriteFile(data + L"Refs.esm", std::string(plugin.b.begin(), plugin.b.end()));
    WriteFile(root + L"plugins.txt", "*Refs.esm\r\n");

    std::string err;
    BuildOptions o;
    o.out = root + L"p.db";
    o.data = data;
    o.loadOrderFile = root + L"plugins.txt";
    o.quiet = true;
    CHECK(BuildDb(o, &err) == 0);
    sqlite3* h = nullptr;
    CHECK(skqe::SqliteOpen16(o.out, &h) == SQLITE_OK);
    if (!h) return;

    CHECK(Q(h, "SELECT value FROM skqe_meta WHERE key = 'schema_version'")[0][0] == std::to_string(skqe::DbSchemaVersion()));
    CHECK(skqe::DbSchemaVersion() == 20);
    // The columns: plain, one file name per row, searchable without LIKE.
    {
        std::string cols;
        for (const auto& r : Q(h, "SELECT name FROM pragma_table_info('asset_refs') ORDER BY cid")) cols += r[0] + ",";
        CHECK(cols == "form_key,plugin_no,path,path_id,form_id,idx,kind,raw,name,alt,");
        CHECK(Q(h, "SELECT count(*) FROM sqlite_master WHERE type = 'index' AND name IN ('asset_refs_path', 'asset_refs_name', 'asset_refs_form')")[0][0] == "3");
    }
    // STAT: the model normalized, raw as stored; MNAM one row per level with its position (the empty level has none).
    {
        auto r = Q(h, "SELECT a.path, a.name, a.raw, a.kind, a.idx, a.alt FROM asset_refs a JOIN ref_paths p ON p.path_id = a.path_id WHERE p.type = 'STAT' AND p.path = 'MODL'");
        CHECK(r.size() == 1);
        if (r.size() == 1) {
            CHECK(r[0][0] == "meshes\\ref\\stat.nif" && r[0][1] == "stat.nif" && r[0][2] == "Meshes/Ref/Stat.NIF\r");
            CHECK(r[0][3] == "nif" && r[0][4] == "0" && r[0][5] == "0");
        }
        r = Q(h, "SELECT a.idx, a.path, a.name FROM asset_refs a JOIN ref_paths p ON p.path_id = a.path_id WHERE p.type = 'STAT' AND p.path = 'MNAM' ORDER BY idx");
        CHECK(r.size() == 3);
        if (r.size() == 3) {
            CHECK(r[0][0] == "0" && r[0][1] == "meshes\\ref\\lod0.nif" && r[0][2] == "lod0.nif");
            CHECK(r[1][0] == "2" && r[1][2] == "lod2.nif");  // idx is the level: the empty level 1 is not a row
            CHECK(r[2][0] == "3" && r[2][2] == "lod3.nif");
        }
        // the plain name column finds the files with no LIKE: the same file named by two fields
        CHECK(Q(h, "SELECT count(*) FROM asset_refs WHERE name = 'lod3.nif'")[0][0] == "1");
        // form_id joins forms
        CHECK(Q(h, "SELECT f.edid FROM asset_refs a JOIN forms f ON f.id = a.form_id WHERE a.name = 'stat.nif'")[0][0] == "RefStat");
    }
    // DEBR (the old lookup keyed DATA[1] while the column is DATA.model) and LENS: rows exist, one per list item.
    {
        auto r = Q(h, "SELECT a.name, a.idx, a.kind, f.edid FROM asset_refs a JOIN forms f ON f.id = a.form_id JOIN ref_paths p ON p.path_id = a.path_id "
                      "WHERE p.type = 'DEBR' ORDER BY a.idx");
        CHECK(r.size() == 2);
        if (r.size() == 2) {
            CHECK(r[0][0] == "chunk1.nif" && r[0][1] == "0" && r[0][2] == "nif" && r[0][3] == "RefDebris");
            CHECK(r[1][0] == "chunk2.nif" && r[1][1] == "1");
        }
        r = Q(h, "SELECT a.name, a.idx, a.kind, a.path FROM asset_refs a JOIN ref_paths p ON p.path_id = a.path_id WHERE p.type = 'LENS' ORDER BY a.idx");
        CHECK(r.size() == 2);
        if (r.size() == 2) {
            CHECK(r[0][0] == "rays01_d.dds" && r[0][1] == "0" && r[0][2] == "texture" && r[0][3] == "textures\\effects\\lensflares\\rays01_d.dds");
            CHECK(r[1][0] == "glow.dds" && r[1][1] == "1");
        }
    }
    // A .wav gets the .xwm row the game plays: alt = 1, same raw and field.
    {
        auto r = Q(h, "SELECT a.name, a.alt, a.kind, a.raw FROM asset_refs a JOIN ref_paths p ON p.path_id = a.path_id WHERE p.type = 'SOUN' ORDER BY a.alt");
        CHECK(r.size() == 2);
        if (r.size() == 2) {
            CHECK(r[0][0] == "boom.wav" && r[0][1] == "0" && r[0][2] == "sound");
            CHECK(r[1][0] == "boom.xwm" && r[1][1] == "1" && r[1][3] == "fx\\Ref\\Boom.wav");
        }
    }

    // The data dictionary walk. st_columns.path of every column against the file name field list, and the other way round.
    {
        std::set<std::string> read;
        std::map<std::string, std::string> kinds;  // "TYPE path" -> kind, text json or any only
        std::vector<std::vector<std::string>> reverse;
        const auto cols = Q(h, "SELECT t.record_type, c.path, c.kind, ifnull(c.description, ''), c.table_name || '.' || c.column_name "
                               "FROM st_columns c JOIN st_tables t USING (table_name) WHERE c.path IS NOT NULL AND t.record_type IS NOT NULL "
                               "AND c.kind IN ('text', 'json', 'any')");
        CHECK(cols.size() > 500);
        for (const auto& c : cols) {
            kinds[c[0] + " " + c[1]] = c[2];
            if (skqe::DbReadsAssetColumn(c[0], c[1], c[2])) read.insert(c[0] + " " + c[1]);
            else reverse.push_back(c);
        }
        int missing = 0;
        for (const auto& e : kExpected) {
            const std::string key = std::string(e.type) + " " + e.path;
            if (!kinds.count(key)) continue;  // the dictionary has no such column (a field the catalogue lists under another path)
            if (!read.count(key)) {
                fprintf(stderr, "assetrefs: %s (%s) names a file but asset_refs does not read it\n", key.c_str(), kinds[key].c_str());
                ++missing;
            }
        }
        CHECK(missing == 0);
        // A catalogued field must exist in the dictionary at all (a rename would otherwise hide it from the walk).
        int unknown = 0;
        for (const auto& e : kExpected)
            if (!kinds.count(std::string(e.type) + " " + e.path)) {
                fprintf(stderr, "assetrefs: %s %s is not a text / json / any column of the dictionary\n", e.type, e.path);
                ++unknown;
            }
        CHECK(unknown == 0);
        // Columns whose description says they hold a file, and that asset_refs does not read, are named here on purpose.
        static const std::set<std::string> kLeftOut = {
            "bptd_nam1.nam1",          // the Creation Kit's source file of a limb replacement (empty in the game's data)
            "tes4_mast.mast",          // masters are plugins
        };
        int undeclared = 0;
        for (const auto& c : reverse) {
            std::string d = c[3];
            for (char& ch : d) ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
            const bool says = d.find("filename") != std::string::npos || d.find("file name") != std::string::npos ||
                              (d.size() >= 7 && d.compare(d.size() - 7, 7, "texture") == 0) || d == "image" || d.find("icon image") == 0;
            if (!says || kLeftOut.count(c[4])) continue;
            fprintf(stderr, "assetrefs: %s (%s: \"%s\") says it holds a file and asset_refs does not read it\n", c[4].c_str(), c[1].c_str(), c[3].c_str());
            ++undeclared;
        }
        CHECK(undeclared == 0);
    }

    // The schema 19 reader: a plugin database from before this change is refused with the way out, by dbq and by db add.
    {
        sqlite3_close(h);
        h = nullptr;
        const std::wstring old = root + L"old19.db";
        tfs::copy_file(root + L"p.db", old);
        CHECK(skqe::SqliteOpen16(old, &h) == SQLITE_OK);
        CHECK(sqlite3_exec(h, "UPDATE skqe_meta SET value = '19' WHERE key = 'schema_version'", nullptr, nullptr, nullptr) == SQLITE_OK);
        sqlite3_close(h);
        h = nullptr;
        skqe::platform::SetEnv("SKQE_DBQ_STATE", (dir / "state").wstring());
        skqe::platform::SetEnv("LOCALAPPDATA", (dir / "state").wstring());
        skqe::dbq::Engine e;
        CHECK(e.LoadFamilies(&err));
        std::string why;
        CHECK(!e.Open({old}, &why));
        CHECK(why.find("older skqe") != std::string::npos && why.find("rebuild it with skqe build-db") != std::string::npos);
        AddOptions ad;
        ad.db = old;
        ad.modules = {"navmesh"};
        ad.quiet = true;
        std::string aerr;
        CHECK(AddModules(ad, &aerr) != 0 && aerr.find("schema version 19") != std::string::npos && aerr.find("rebuild it with build-db") != std::string::npos);
    }
    tfs::remove_all(dir, ec);
}

// ---- build-assets schema 7: the names a mesh holds ----

inline void Sz(Bytes& b, const char* s) { b.u32(static_cast<uint32_t>(strlen(s))).raw(s, strlen(s)); }
inline void Sh(Bytes& b, const char* s) { b.u8(static_cast<uint8_t>(strlen(s))).raw(s, strlen(s)); }

// A Skyrim NIF with a header string table and: a texture set, a sky shader, two NiSourceTextures (one reads a file), a behaviour
// graph extra data and two string extra data (BODYTRI's .tri and a node name).
inline std::string NamedFilesNif() {
    const char* strings[] = {"Behaviors\\Door.hkx", "BODYTRI", "actors\\ref\\body.tri", "Prn", "WeaponSword", "Textures/Sky/Clouds.DDS", "BehaviorData"};
    Bytes set;
    set.u32(1);
    Sz(set, "Ref\\Armor_D.DDS");
    Bytes sky;
    for (uint32_t v : {0u, 0u, 0xFFFFFFFFu, 0u, 0u}) sky.u32(v);
    for (int i = 0; i < 4; ++i) sky.u32(0);
    Sz(sky, "textures\\sky\\stars.dds");
    sky.u32(0);
    auto source = [](uint8_t external, uint32_t file) {
        Bytes t;
        t.u32(0xFFFFFFFFu).u32(0).u32(0xFFFFFFFFu).u8(external).u32(file);
        return t;
    };
    auto extra = [](uint32_t name, uint32_t value) { return Bytes().u32(name).u32(value); };
    const std::vector<Bytes> bodies = {Bytes().u32(0), set, sky, source(1, 5), source(0, 0xFFFFFFFFu), extra(6, 0), extra(1, 2), extra(3, 4)};
    Bytes b;
    const char* line = "Gamebryo File Format, Version 20.2.0.7\n";
    b.raw(line, strlen(line));
    b.u32(0x14020007).u8(1).u32(12).u32(static_cast<uint32_t>(bodies.size())).u32(100);
    Sh(b, "a");
    Sh(b, "p");
    Sh(b, "e");
    b.u16(6);
    for (const char* t : {"NiNode", "BSShaderTextureSet", "BSSkyShaderProperty", "NiSourceTexture", "BSBehaviorGraphExtraData", "NiStringExtraData"}) Sz(b, t);
    for (uint16_t t : {0, 1, 2, 3, 3, 4, 5, 5}) b.u16(t);
    for (const auto& body : bodies) b.u32(static_cast<uint32_t>(body.b.size()));
    b.u32(7).u32(40);
    for (const char* t : strings) Sz(b, t);
    b.u32(0);
    for (const auto& body : bodies) b.add(body);
    return corpusassetstest::Str(b);
}

inline void RunAssets() {
    auto dir = tfs::temp_directory_path() / ("skqe_tests_assetnames_" + std::to_string(skqe::platform::ProcessId()));
    std::error_code ec;
    tfs::remove_all(dir, ec);
    tfs::create_directories(dir / "Data");
    tfs::create_directories(dir / "state");
    const std::wstring root = dir.wstring() + L"\\";
    const std::wstring data = root + L"Data\\";
    WriteFile(data + L"meshes\\ref\\names.nif", NamedFilesNif());
    WriteFile(data + L"meshes\\ref\\lod.btr", corpusassetstest::TexturedNif());
    WriteFile(data + L"textures\\sky\\stars.dds", Dds(4, 4));
    WriteFile(data + L"meshes\\behaviors\\door.hkx", "not a packfile");
    AssetOptions a;
    a.out = root + L"a.db";
    a.data = data;
    a.quiet = true;
    std::string err;
    CHECK(BuildAssets(a, &err) == 0);
    sqlite3* h = nullptr;
    CHECK(skqe::SqliteOpen16(a.out, &h) == SQLITE_OK);
    if (!h) return;
    CHECK(Q(h, "SELECT value FROM skqe_meta WHERE key = 'schema_version'")[0][0] == "7");
    // nif_textures: one row per name, the plain path in `texture`, the file name alone in `name`, the text as stored in `raw`.
    {
        auto r = Q(h, "SELECT t.idx, t.block, t.slot, t.texture, t.raw, t.name, t.path_id IS NOT NULL FROM nif_textures t "
                 "WHERE t.file_id = (SELECT f.file_id FROM files f JOIN paths p ON p.path_id = f.path_id WHERE p.path = 'meshes\\ref\\names.nif') ORDER BY t.idx");
        CHECK(r.size() == 3);
        if (r.size() == 3) {
            CHECK(r[0] == (std::vector<std::string>{"0", "BSShaderTextureSet", "0", "textures\\ref\\armor_d.dds", "Ref\\Armor_D.DDS", "armor_d.dds", "0"}));
            CHECK(r[1] == (std::vector<std::string>{"1", "BSSkyShaderProperty", "0", "textures\\sky\\stars.dds", "textures\\sky\\stars.dds", "stars.dds", "1"}));
            CHECK(r[2] == (std::vector<std::string>{"2", "NiSourceTexture", "0", "textures\\sky\\clouds.dds", "Textures/Sky/Clouds.DDS", "clouds.dds", "0"}));
        }
    }
    // nif_refs: the behaviour graph and BODYTRI's .tri; the node name (Prn) names no file.
    {
        auto r = Q(h, "SELECT idx, block, field, kind, raw, path, name, path_id IS NOT NULL FROM nif_refs ORDER BY idx");
        CHECK(r.size() == 2);
        if (r.size() == 2) {
            CHECK(r[0] == (std::vector<std::string>{"0", "BSBehaviorGraphExtraData", "BehaviorData", "animation", "Behaviors\\Door.hkx", "meshes\\behaviors\\door.hkx", "door.hkx", "1"}));
            CHECK(r[1] == (std::vector<std::string>{"1", "NiStringExtraData", "BODYTRI", "other", "actors\\ref\\body.tri", "meshes\\actors\\ref\\body.tri", "body.tri", "0"}));
        }
    }
    // A .btr LOD mesh: its textures, and no nif row.
    {
        auto r = Q(h, "SELECT t.name FROM nif_textures t WHERE t.file_id = (SELECT f.file_id FROM files f JOIN paths p ON p.path_id = f.path_id "
                      "WHERE p.path = 'meshes\\ref\\lod.btr') ORDER BY t.idx");
        CHECK(r.size() == 4 && r[0][0] == "a.dds" && r[1][0] == "a_n.dds" && r[2][0] == "glow.dds" && r[3][0] == "gradient.dds");
        CHECK(Q(h, "SELECT count(*) FROM nif WHERE file_id = (SELECT f.file_id FROM files f JOIN paths p ON p.path_id = f.path_id WHERE p.path = 'meshes\\ref\\lod.btr')")[0][0] == "0");
    }
    // The searches are on plain columns with indexes (no LIKE, no JSON).
    for (const char* sql : {"SELECT * FROM nif_textures WHERE name = 'stars.dds'", "SELECT * FROM nif_refs WHERE name = 'door.hkx'",
                            "SELECT * FROM nif_refs WHERE path_id = 1"}) {
        std::string plan;
        for (const auto& r : Q(h, std::string("EXPLAIN QUERY PLAN ") + sql)) plan += r.back() + ";";
        CHECK(plan.find("USING INDEX") != std::string::npos || plan.find("USING COVERING INDEX") != std::string::npos);
    }
    // The dictionary lists the new table and columns.
    CHECK(Q(h, "SELECT count(*) FROM st_columns WHERE table_name = 'nif_refs'")[0][0] == "9");
    CHECK(Q(h, "SELECT count(*) FROM st_columns WHERE table_name = 'nif_textures' AND column_name IN ('raw', 'name') AND description IS NOT NULL")[0][0] == "2");
    sqlite3_close(h);

    // A schema 6 assets database: dbq refuses it with the way out, a sync would rebuild (and --no-rebuild refuses).
    {
        const std::wstring old = root + L"old6.db";
        tfs::copy_file(a.out, old);
        CHECK(skqe::SqliteOpen16(old, &h) == SQLITE_OK);
        CHECK(sqlite3_exec(h, "UPDATE skqe_meta SET value = '6' WHERE key = 'schema_version'", nullptr, nullptr, nullptr) == SQLITE_OK);
        sqlite3_close(h);
        skqe::platform::SetEnv("SKQE_DBQ_STATE", (dir / "state").wstring());
        skqe::platform::SetEnv("LOCALAPPDATA", (dir / "state").wstring());
        skqe::dbq::Engine e;
        CHECK(e.LoadFamilies(&err));
        std::string why;
        CHECK(!e.Open({old}, &why));
        CHECK(why.find("older skqe") != std::string::npos && why.find("rebuild it with skqe build-assets") != std::string::npos);
        AssetSyncOptions so;
        so.db = old;
        so.quiet = true;
        so.noRebuild = true;
        std::string serr;
        CHECK(SyncAssets(so, &serr) != 0 && serr.find("schema version 6") != std::string::npos);
    }
    tfs::remove_all(dir, ec);
}

}  // namespace assetrefs
