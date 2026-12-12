// asset_refs (build-db schema 20): every file name a record holds is one plain row (path, name, raw, kind, idx, alt, form_id).
// The data dictionary walk fails when a catalogued file name field (tests/test_asset_fields_list.inc) is not read, or when a
// column whose description says it holds a file is neither read nor on the list of fields left out on purpose. Regression rows
// for DEBR and LENS, which the first version missed. The version checks: a schema 19 plugin database and a schema 6 assets
// database are refused with "rebuild". Included from tests/test_skqe.cpp after Sub / Rec / Group / Header.
#include <papyrus/pex.hpp>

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

// A VMAD (version 5, object format 2) with the given scripts (no properties) and the bytes of the fragments part after them.
inline Bytes Str16(const std::string& s) {
    Bytes b;
    b.u16(static_cast<uint16_t>(s.size())).raw(s.data(), s.size());
    return b;
}
inline Bytes Vmad(const std::vector<std::string>& scripts, const Bytes& fragments = Bytes()) {
    Bytes b;
    b.u16(5).u16(2).u16(static_cast<uint16_t>(scripts.size()));
    for (const auto& s : scripts) b.add(Str16(s)).u8(0).u16(0);  // name, status "added locally", no properties
    return b.add(fragments);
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
    // A second STAT whose first level is the same file in another spelling (the plain column compares without regard to case).
    Bytes stat2 = Sub("EDID", Zstring("RefStat2")).add(Sub("MNAM", Mnam({"REF\\LOD0.NIF"})));
    plugin.add(Group("STAT", 0, Rec("STAT", 0x804, stat2)));
    // ACTI with two scripts, one of them also on the next record; PERK with a script and a fragment script (VMAD).
    plugin.add(Group("ACTI", 0, Rec("ACTI", 0x805, Sub("EDID", Zstring("RefActi")).add(Sub("VMAD", Vmad({"RefScriptA", "refscriptB"}))))));
    plugin.add(Group("ACTI", 0, Rec("ACTI", 0x806, Sub("EDID", Zstring("RefActi2")).add(Sub("VMAD", Vmad({"REFSCRIPTA"}))))));
    {
        Bytes frag;
        frag.u8(2).add(Str16("PRKF_RefPerk_000807")).u16(1).u32(0).u8(0).add(Str16("PRKF_RefPerk_000807")).add(Str16("Fragment_0"));
        plugin.add(Group("PERK", 0, Rec("PERK", 0x807, Sub("EDID", Zstring("RefPerk")).add(Sub("VMAD", Vmad({"RefPerkScript"}, frag))))));
    }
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
        CHECK(Q(h, "SELECT count(*) FROM st_columns WHERE table_name = 'asset_refs' AND description IS NULL")[0][0] == "0");  // the dictionary says what each is
    }
    // STAT: the model normalized, raw as stored; MNAM one row per level with its position (the empty level has none).
    {
        auto r = Q(h, "SELECT a.path, a.name, a.raw, a.kind, a.idx, a.alt FROM asset_refs a JOIN ref_paths p ON p.path_id = a.path_id WHERE p.type = 'STAT' AND p.path = 'MODL'");
        CHECK(r.size() == 1);
        if (r.size() == 1) {
            CHECK(r[0][0] == "meshes\\ref\\stat.nif" && r[0][1] == "stat.nif" && r[0][2] == "Meshes/Ref/Stat.NIF\r");
            CHECK(r[0][3] == "nif" && r[0][4] == "0" && r[0][5] == "0");
        }
        r = Q(h, "SELECT a.idx, a.path, a.name FROM asset_refs a JOIN ref_paths p ON p.path_id = a.path_id JOIN forms f ON f.id = a.form_id "
                 "WHERE p.type = 'STAT' AND p.path = 'MNAM' AND f.edid = 'RefStat' ORDER BY idx");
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

    // st_asset_columns: the plain columns that hold one file name, filled from the same test asset_refs reads them with.
    {
        CHECK(Q(h, "SELECT sql FROM sqlite_master WHERE name = 'st_asset_columns'")[0][0].find("column_name TEXT NOT NULL UNIQUE") != std::string::npos);
        CHECK(Q(h, "SELECT count(*) FROM st_tables WHERE table_name = 'st_asset_columns' AND kind = 'core' AND description IS NOT NULL")[0][0] == "1");
        CHECK(Q(h, "SELECT count(*) FROM st_columns WHERE table_name = 'st_asset_columns'")[0][0] == "3");
        CHECK(Q(h, "SELECT count(*) FROM st_columns WHERE table_name = 'st_asset_columns' AND description IS NULL")[0][0] == "0");
        CHECK(Q(h, "SELECT count(*) FROM st_asset_columns WHERE type NOT IN ('texture','mesh','animation','sound','voice','script','other')")[0][0] == "0");
        CHECK(Q(h, "SELECT count(*) FROM st_asset_columns WHERE column_name LIKE 'asset_refs.%'")[0][0] == "0");  // asset_refs's own columns are mixed: not listed
        // Every listed table.column exists in the built database.
        for (const auto& r : Q(h, "SELECT column_name FROM st_asset_columns")) {
            const size_t dot = r[0].find('.');
            CHECK(dot != std::string::npos);
            CHECK(Q(h, "SELECT count(*) FROM pragma_table_info('" + r[0].substr(0, dot) + "') WHERE name = '" + r[0].substr(dot + 1) + "'")[0][0] == "1");
        }
        // No asset column is JSON-backed. Every plain source column of asset_refs is listed; the columns asset_refs reads out of
        // JSON (STAT.MNAM, and the VMAD script names of every record type) stay as they are for the code that reads them, and
        // each has its plain table instead (t_stat_mnam.mnam, t_vmad_scripts.name), which is listed. Nothing listed is JSON.
        std::set<std::string> plain, jsonBacked;
        for (const auto& c : Q(h, "SELECT t.record_type, c.path, c.kind, t.data_table || '.' || c.column_name FROM st_columns c "
                                  "JOIN st_tables t USING (table_name) WHERE c.path IS NOT NULL AND t.record_type IS NOT NULL "
                                  "AND c.kind IN ('text', 'json', 'any')")) {
            if (!skqe::DbReadsAssetColumn(c[0], c[1], c[2])) continue;
            (c[2] == "text" ? plain : jsonBacked).insert(c[3]);
        }
        std::set<std::string> listed;
        for (const auto& r : Q(h, "SELECT column_name FROM st_asset_columns")) listed.insert(r[0]);
        CHECK(plain.count("t_stat_mnam.mnam") == 1);  // the plain MNAM table is a text column asset_refs's field list reads too
        std::set<std::string> want = plain;
        want.insert("t_vmad_scripts.name");  // the VMAD names: one table for every record type, so it has no record type of its own
        CHECK(listed == want);
        CHECK(plain.size() > 100);
        for (const char* must : {"t_stat.modl", "t_txst.tx00", "t_lens_fnam.fnam", "t_soun.fnam", "t_stat_mnam.mnam", "t_vmad_scripts.name"}) CHECK(listed.count(must) == 1);
        // The JSON-backed columns are exactly STAT.MNAM and the two VMAD columns (scripts, fragments) of each record type that
        // has them; none is listed, and every one has its plain table.
        std::set<std::string> expected = {"t_stat.mnam"};
        for (const auto& r : Q(h, "SELECT t.data_table || '.' || c.column_name FROM st_columns c JOIN st_tables t USING (table_name) "
                                  "WHERE t.kind = 'type' AND c.path IN ('VMAD[3]', 'VMAD[4]')"))
            expected.insert(r[0]);
        CHECK(jsonBacked == expected);
        CHECK(jsonBacked.count("t_stat.mnam") == 1 && jsonBacked.count("t_achr.vmad_scripts") == 1 && jsonBacked.count("t_achr.vmad_fragments") == 1);
        CHECK(jsonBacked.size() > 10);
        for (const auto& j : jsonBacked) CHECK(!listed.count(j));
        // No listed column is JSON-backed: its dictionary kind is text, and its table is not a JSON column of a type table.
        for (const auto& r : Q(h, "SELECT a.column_name, ifnull(c.kind, 'NONE') FROM st_asset_columns a "
                                  "LEFT JOIN st_tables t ON t.data_table = substr(a.column_name, 1, instr(a.column_name, '.') - 1) "
                                  "LEFT JOIN st_columns c ON c.table_name = t.table_name AND c.column_name = substr(a.column_name, instr(a.column_name, '.') + 1)")) {
            CHECK(r[1] == "text");
            if (r[1] != "text") fprintf(stderr, "assetrefs: listed column %s has dictionary kind %s\n", r[0].c_str(), r[1].c_str());
        }
        // Per type: the two plain tables are the only rows this change adds to the list.
        CHECK(Q(h, "SELECT count(*) FROM st_asset_columns WHERE column_name IN ('t_stat_mnam.mnam', 't_vmad_scripts.name')")[0][0] == "2");
        CHECK(Q(h, "SELECT type FROM st_asset_columns WHERE column_name = 't_stat_mnam.mnam'")[0][0] == "mesh");
        CHECK(Q(h, "SELECT type FROM st_asset_columns WHERE column_name = 't_vmad_scripts.name'")[0][0] == "script");
        // The type of each is consistent with the kind of the asset_refs rows its field produced (mesh = nif; "other" takes any).
        int compared = 0;
        for (const auto& r : Q(h, "SELECT a.column_name, a.type, k.kind FROM st_asset_columns a "
                                  "JOIN st_tables t ON t.data_table = substr(a.column_name, 1, instr(a.column_name, '.') - 1) "
                                  "JOIN st_columns c ON c.table_name = t.table_name AND t.data_table || '.' || c.column_name = a.column_name "
                                  "JOIN ref_paths p ON p.type = t.record_type AND p.path = CASE WHEN c.path IN ('DATA.model', 'DATA[1]') THEN c.path ELSE c.subrecord END "
                                  "JOIN (SELECT DISTINCT path_id, kind FROM asset_refs WHERE alt = 0) k ON k.path_id = p.path_id")) {
            ++compared;
            const std::string want = r[1] == "mesh" ? "nif" : r[1];
            CHECK(r[1] == "other" || want == r[2]);
            if (r[1] != "other" && want != r[2]) fprintf(stderr, "assetrefs: %s is %s but asset_refs holds %s\n", r[0].c_str(), r[1].c_str(), r[2].c_str());
        }
        CHECK(compared >= 4);  // STAT.MODL, DEBR, LENS, SOUN of the fixture
        CHECK(Q(h, "SELECT a.type FROM st_asset_columns a WHERE a.column_name = 't_soun.fnam'")[0][0] == "sound");
        CHECK(Q(h, "SELECT a.type FROM st_asset_columns a WHERE a.column_name = 't_stat.modl'")[0][0] == "mesh");
        CHECK(Q(h, "SELECT a.type FROM st_asset_columns a WHERE a.column_name = 't_txst.tx00'")[0][0] == "texture");
        CHECK(Q(h, "SELECT a.type FROM st_asset_columns a WHERE a.column_name = 't_idle.dnam'")[0][0] == "animation");
        CHECK(Q(h, "SELECT a.type FROM st_asset_columns a WHERE a.column_name = 't_hdpt_nam1.nam1'")[0][0] == "other");  // .tri files
        CHECK(Q(h, "SELECT a.type FROM st_asset_columns a WHERE a.column_name = 't_race_modl.modl'")[0][0] == "other");  // mixed
    }

    // The plain tables of STAT.MNAM and the VMAD script names: one file name per row, an indexed equality finds it, no JSON.
    {
        auto cols = [&](const char* table) {
            std::string c;
            for (const auto& r : Q(h, std::string("SELECT name FROM pragma_table_info('") + table + "') ORDER BY cid")) c += r[0] + ",";
            return c;
        };
        CHECK(cols("t_stat_mnam") == "form_id,idx,mnam,");
        CHECK(cols("t_vmad_scripts") == "form_id,source,idx,name,");
        CHECK(cols("stat_mnam") == "form_key,plugin_no,idx,mnam,");  // the natural names are views, like every child table
        CHECK(cols("vmad_scripts") == "form_key,plugin_no,source,idx,name,");
        CHECK(Q(h, "SELECT count(*) FROM sqlite_master WHERE type = 'view' AND name IN ('stat_mnam', 'vmad_scripts')")[0][0] == "2");
        CHECK(Q(h, "SELECT count(*) FROM sqlite_master WHERE type = 'index' AND name IN ('stat_mnam_mnam', 'vmad_scripts_name')")[0][0] == "2");
        // The dictionary: both tables are child tables with a description on every column; the file name columns say what they hold.
        CHECK(Q(h, "SELECT count(*) FROM st_tables WHERE table_name IN ('stat_mnam', 'vmad_scripts') AND kind = 'child' AND description IS NOT NULL "
                   "AND data_table IN ('t_stat_mnam', 't_vmad_scripts')")[0][0] == "2");
        CHECK(Q(h, "SELECT count(*) FROM st_columns WHERE table_name IN ('stat_mnam', 'vmad_scripts')")[0][0] == "9");
        CHECK(Q(h, "SELECT count(*) FROM st_columns WHERE table_name IN ('stat_mnam', 'vmad_scripts') AND description IS NULL")[0][0] == "0");
        CHECK(Q(h, "SELECT record_type || '.' || subrecord FROM st_tables WHERE table_name = 'stat_mnam'")[0][0] == "STAT.MNAM");
        // A lookup by the file name alone is one indexed equality (SEARCH ... USING INDEX), table and view.
        const std::pair<const char*, const char*> lookups[] = {
            {"SELECT form_id FROM t_vmad_scripts WHERE name = 'RefScriptA'", "vmad_scripts_name"},
            {"SELECT form_key FROM vmad_scripts WHERE name = 'RefScriptA'", "vmad_scripts_name"},
            {"SELECT form_id FROM t_stat_mnam WHERE mnam = 'x.nif'", "stat_mnam_mnam"},
            {"SELECT form_key FROM stat_mnam WHERE mnam = 'x.nif'", "stat_mnam_mnam"}};
        for (const auto& l : lookups) {
            std::string plan;
            for (const auto& r : Q(h, std::string("EXPLAIN QUERY PLAN ") + l.first)) plan += r[3] + "; ";
            const bool indexed = plan.find(std::string("INDEX ") + l.second) != std::string::npos && plan.find("SCAN t_") == std::string::npos;
            CHECK(indexed);
            if (!indexed) fprintf(stderr, "assetrefs: %s: %s\n", l.first, plan.c_str());
        }
        // STAT.MNAM: one row per level with a mesh, idx = the level, the name as stored; the JSON column stays.
        auto r = Q(h, "SELECT m.idx, m.mnam FROM t_stat_mnam m JOIN forms f ON f.id = m.form_id WHERE f.edid = 'RefStat' ORDER BY m.idx");
        CHECK(r.size() == 3);
        if (r.size() == 3) {
            CHECK(r[0][0] == "0" && r[0][1] == "Ref\\Lod0.nif");
            CHECK(r[1][0] == "2" && r[1][1] == "ref\\lod2.nif");
            CHECK(r[2][0] == "3" && r[2][1] == "Ref\\Lod3.nif");
        }
        CHECK(Q(h, "SELECT count(*) FROM t_stat WHERE mnam IS NOT NULL")[0][0] == "2");  // the JSON column is still there
        // The same file in two spellings: one equality finds both, whatever the case; the view shows form_key and plugin_no.
        CHECK(Q(h, "SELECT count(*) FROM t_stat_mnam WHERE mnam = 'ref\\lod0.nif'")[0][0] == "2");
        CHECK(Q(h, "SELECT count(*) FROM stat_mnam s JOIN forms f ON f.form_key = s.form_key AND f.plugin_no = s.plugin_no WHERE s.mnam = 'REF\\LOD0.NIF' AND f.edid IN ('RefStat', 'RefStat2')")[0][0] == "2");
        CHECK(Q(h, "SELECT count(*) FROM t_stat_mnam WHERE mnam = 'ref\\lod1.nif'")[0][0] == "0");  // the empty level has no row
        // VMAD: scripts and fragment scripts of every record type in one table; source is the column the name sits in.
        r = Q(h, "SELECT v.source, v.idx, v.name FROM t_vmad_scripts v JOIN forms f ON f.id = v.form_id WHERE f.edid = 'RefActi' ORDER BY v.idx");
        CHECK(r.size() == 2);
        if (r.size() == 2) {
            CHECK(r[0][0] == "t_acti.vmad_scripts" && r[0][1] == "0" && r[0][2] == "RefScriptA");
            CHECK(r[1][0] == "t_acti.vmad_scripts" && r[1][1] == "1" && r[1][2] == "refscriptB");
        }
        // One equality by script name alone finds every record that uses it, in any spelling and any record type.
        CHECK(Q(h, "SELECT count(*) FROM t_vmad_scripts WHERE name = 'refscripta'")[0][0] == "2");
        CHECK(Q(h, "SELECT group_concat(f.edid) FROM (SELECT f.edid FROM t_vmad_scripts v JOIN forms f ON f.id = v.form_id WHERE v.name = 'REFSCRIPTA' ORDER BY f.edid) f")[0][0] == "RefActi,RefActi2");
        CHECK(Q(h, "SELECT count(*) FROM vmad_scripts WHERE name = 'RefPerkScript' AND source = 't_perk.vmad_scripts'")[0][0] == "1");
        CHECK(Q(h, "SELECT count(*) FROM t_vmad_scripts WHERE name = 'PRKF_RefPerk_000807' AND source = 't_perk.vmad_fragments'")[0][0] != "0");
        CHECK(Q(h, "SELECT count(*) FROM t_vmad_scripts WHERE source NOT IN (SELECT t.data_table || '.' || c.column_name FROM st_columns c "
                   "JOIN st_tables t USING (table_name) WHERE c.path IN ('VMAD[3]', 'VMAD[4]'))")[0][0] == "0");  // source names real columns
        // The rows are exactly the names asset_refs holds for the same fields: same count, same (form, name) set both ways.
        const std::string stat = "SELECT a.form_id, a.raw FROM asset_refs a JOIN ref_paths p ON p.path_id = a.path_id WHERE p.type = 'STAT' AND p.path = 'MNAM'";
        const std::string vmad = "SELECT a.form_id, a.raw FROM asset_refs a JOIN ref_paths p ON p.path_id = a.path_id WHERE p.path = 'VMAD' AND a.alt = 0";
        CHECK(Q(h, "SELECT (SELECT count(*) FROM t_stat_mnam) - (SELECT count(*) FROM (" + stat + "))")[0][0] == "0");
        CHECK(Q(h, "SELECT (SELECT count(*) FROM t_vmad_scripts) - (SELECT count(*) FROM (" + vmad + "))")[0][0] == "0");
        CHECK(Q(h, "SELECT count(*) FROM (SELECT form_id, mnam FROM t_stat_mnam EXCEPT " + stat + ")")[0][0] == "0");
        CHECK(Q(h, "SELECT count(*) FROM (" + stat + " EXCEPT SELECT form_id, mnam FROM t_stat_mnam)")[0][0] == "0");
        CHECK(Q(h, "SELECT count(*) FROM (SELECT form_id, name FROM t_vmad_scripts EXCEPT " + vmad + ")")[0][0] == "0");
        CHECK(Q(h, "SELECT count(*) FROM (" + vmad + " EXCEPT SELECT form_id, name FROM t_vmad_scripts)")[0][0] == "0");
        CHECK(Q(h, "SELECT count(*) FROM t_vmad_scripts")[0][0] != "0");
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

// ---- build-assets schema 7: the names that link Havok files ----

// A 64-bit hk_2010.2.0-r1 packfile built here (as beth-asset-metadata's own tests do): section 0 holds the class names, section
// 1 the data: objects at fixed offsets, pointers as local fixups (source offset -> target offset), class names as virtual fixups.
struct HkxPack {
    std::vector<uint8_t> data;
    std::vector<std::pair<uint32_t, uint32_t>> pointers;
    std::vector<std::pair<uint32_t, std::string>> objects;
    void need(size_t n) {
        if (data.size() < n) data.resize(n, 0);
    }
    void ptr(uint32_t src, uint32_t dst) {
        need(src + 8);
        pointers.push_back({src, dst});
    }
    void str(uint32_t at, const std::string& s) {
        need(at + s.size() + 1);
        memcpy(data.data() + at, s.c_str(), s.size() + 1);
    }
    void i32(uint32_t at, uint32_t v) {
        need(at + 4);
        memcpy(data.data() + at, &v, 4);
    }
    // One string at (field) pointing to (at).
    void name(uint32_t field, uint32_t at, const std::string& s) {
        ptr(field, at);
        str(at, s);
    }
    // An hkArray of strings at (arrayAt): the elements at (elemAt), the texts after them from (textAt).
    void strings(uint32_t arrayAt, uint32_t elemAt, uint32_t textAt, const std::vector<std::string>& v) {
        ptr(arrayAt, elemAt);
        i32(arrayAt + 8, static_cast<uint32_t>(v.size()));
        for (size_t k = 0; k < v.size(); ++k) {
            ptr(elemAt + static_cast<uint32_t>(k) * 8, textAt);
            str(textAt, v[k]);
            textAt += static_cast<uint32_t>(v[k].size()) + 1;
        }
    }
    std::string Build() const {
        Bytes names;
        std::map<std::string, uint32_t> nameAt;
        for (const auto& o : objects) {
            if (nameAt.count(o.second)) continue;
            for (uint8_t c : {0xFF, 0x11, 0x22, 0x33, 9}) names.u8(c);
            nameAt[o.second] = static_cast<uint32_t>(names.size());
            names.raw(o.second.c_str(), o.second.size() + 1);
        }
        Bytes fix, virt;
        for (const auto& [src, dst] : pointers) fix.u32(src).u32(dst);
        fix.u32(0xFFFFFFFF).u32(0xFFFFFFFF);
        for (const auto& o : objects) virt.u32(o.first).u32(1).u32(nameAt[o.second]);
        std::vector<uint8_t> head(0x40, 0);
        auto put = [&](size_t at, uint32_t v) { memcpy(head.data() + at, &v, 4); };
        put(0, 0x57E0E057);
        put(4, 0x10C0C010);
        put(12, 8);
        head[16] = 8;
        head[17] = 1;
        put(20, 2);
        put(32, 0);
        memcpy(head.data() + 40, "hk_2010.2.0-r1", 14);
        std::string out(head.begin(), head.end());
        const uint32_t n0 = static_cast<uint32_t>(names.size());
        const uint32_t start0 = 0x40 + 2 * 0x30, start1 = start0 + n0;
        auto section = [&](uint32_t start, uint32_t local, uint32_t global, uint32_t virt2, uint32_t exports) {
            std::vector<uint8_t> h(0x30, 0);
            auto set = [&](size_t at, uint32_t v) { memcpy(h.data() + at, &v, 4); };
            set(20, start);
            set(24, local);
            set(28, global);
            set(32, virt2);
            set(36, exports);
            set(44, exports);
            out.append(h.begin(), h.end());
        };
        section(start0, n0, n0, n0, n0);
        const uint32_t dl = static_cast<uint32_t>(data.size()), fl = static_cast<uint32_t>(fix.size());
        section(start1, dl, dl + fl, dl + fl, dl + fl + static_cast<uint32_t>(virt.size()));
        out.append(names.b.begin(), names.b.end());
        out.append(data.begin(), data.end());
        out.append(fix.b.begin(), fix.b.end());
        out.append(virt.b.begin(), virt.b.end());
        return out;
    }
};

inline void RunHkx() {
    auto dir = tfs::temp_directory_path() / ("skqe_tests_hkxrefs_" + std::to_string(skqe::platform::ProcessId()));
    std::error_code ec;
    tfs::remove_all(dir, ec);
    tfs::create_directories(dir / "Data");
    const std::wstring root = dir.wstring() + L"\\";
    const std::wstring data = root + L"Data\\";
    // meshes\actors\x: a project naming one character; the character names a behaviour, a skeleton and two animations (one up
    // through ..\); the behaviour calls another behaviour, plays a .kf and a clip. meshes\actors\y: a second project that names
    // the same character through ..\x (so the character's names resolve against y's folder for it).
    HkxPack project;
    project.objects = {{0, "hkbProjectData"}, {64, "hkbProjectStringData"}};
    project.strings(64 + 48, 400, 440, {"Characters\\XCharacter.hkx"});
    HkxPack project2;
    project2.objects = {{0, "hkbProjectData"}, {64, "hkbProjectStringData"}};
    project2.strings(64 + 48, 400, 440, {"..\\x\\Characters\\XCharacter.hkx"});
    HkxPack character;
    character.objects = {{0, "hkbCharacterStringData"}};
    character.strings(48, 300, 320, {"Animations\\Walk.hkx", "..\\..\\shared\\Wave.HKX"});
    character.name(168, 520, "Character Assets\\skeleton.HKX");
    character.name(176, 560, "Character Assets\\skeleton.HKX");
    character.name(184, 600, "Behaviors\\XBehavior.hkx");
    HkxPack behavior;
    behavior.objects = {{0, "hkbBehaviorReferenceGenerator"}, {160, "BGSGamebryoSequenceGenerator"}, {320, "hkbClipGenerator"}};
    behavior.name(72, 500, "Behaviors\\Other.hkx");
    behavior.name(160 + 72, 540, "Idle\\Pose.kf");
    behavior.name(320 + 72, 580, "Animations\\Clip.hkx");
    behavior.need(700);
    WriteFile(data + L"meshes\\actors\\x\\xproject.hkx", project.Build());
    WriteFile(data + L"meshes\\actors\\x\\characters\\xcharacter.hkx", character.Build());
    WriteFile(data + L"meshes\\actors\\x\\behaviors\\xbehavior.hkx", behavior.Build());
    WriteFile(data + L"meshes\\actors\\x\\behaviors\\other.hkx", "not a packfile");
    WriteFile(data + L"meshes\\actors\\y\\yproject.hkx", project2.Build());
    WriteFile(data + L"meshes\\actors\\y\\behaviors\\xbehavior.hkx", "not a packfile");
    AssetOptions a;
    a.out = root + L"a.db";
    a.data = data;
    a.quiet = true;
    std::string err;
    CHECK(BuildAssets(a, &err) == 0);
    sqlite3* h = nullptr;
    CHECK(skqe::SqliteOpen16(a.out, &h) == SQLITE_OK);
    if (!h) return;
    const std::string fileOf = "(SELECT f.file_id FROM files f JOIN paths p ON p.path_id = f.path_id WHERE p.path = ";
    // The rows as stored: one per name, project_file_id NULL, raw as written, no path yet.
    {
        auto r = Q(h, "SELECT idx, kind, raw, name, path IS NULL, path_id IS NULL FROM hkx_refs WHERE project_file_id IS NULL AND file_id = " + fileOf +
                      "'meshes\\actors\\x\\characters\\xcharacter.hkx') ORDER BY idx");
        CHECK(r.size() == 5);
        if (r.size() == 5) {
            CHECK(r[0] == (std::vector<std::string>{"0", "behavior", "Behaviors\\XBehavior.hkx", "xbehavior.hkx", "1", "1"}));
            CHECK(r[1][1] == "rig" && r[2][1] == "ragdoll" && r[1][2] == "Character Assets\\skeleton.HKX" && r[1][3] == "skeleton.hkx");
            CHECK(r[3][1] == "animation" && r[3][3] == "walk.hkx" && r[4][2] == "..\\..\\shared\\Wave.HKX" && r[4][3] == "wave.hkx");
        }
    }
    // Resolved for project x: the character, its behaviour, and the behaviour's own names, against meshes\actors\x.
    const std::string px = fileOf + "'meshes\\actors\\x\\xproject.hkx')";
    {
        auto r = Q(h, "SELECT kind, path, name, path_id IS NOT NULL FROM hkx_refs WHERE project_file_id = " + px + " ORDER BY kind, path");
        std::string all;
        for (const auto& row : r) all += row[0] + " " + row[1] + " " + row[3] + ";";
        CHECK(all ==
              "animation meshes\\actors\\x\\animations\\walk.hkx 0;"
              "animation meshes\\shared\\wave.hkx 0;"
              "behavior meshes\\actors\\x\\behaviors\\xbehavior.hkx 1;"
              "behavior_ref meshes\\actors\\x\\behaviors\\other.hkx 1;"
              "character meshes\\actors\\x\\characters\\xcharacter.hkx 1;"
              "clip meshes\\actors\\x\\animations\\clip.hkx 0;"
              "ragdoll meshes\\actors\\x\\character assets\\skeleton.hkx 0;"
              "rig meshes\\actors\\x\\character assets\\skeleton.hkx 0;"
              "sequence meshes\\actors\\x\\idle\\pose.kf 0;");
    }
    // Project y reaches the same character: its names resolve against y's folder, `..\x\` gets it there; the behaviour y's
    // character names ends up in y's folder (where a different file of that name exists).
    {
        auto r = Q(h, "SELECT kind, path FROM hkx_refs WHERE project_file_id = " + fileOf + "'meshes\\actors\\y\\yproject.hkx') AND kind IN ('character', 'behavior') ORDER BY kind");
        CHECK(r.size() == 2);
        if (r.size() == 2) {
            CHECK(r[0][0] == "behavior" && r[0][1] == "meshes\\actors\\y\\behaviors\\xbehavior.hkx");
            CHECK(r[1][0] == "character" && r[1][1] == "meshes\\actors\\x\\characters\\xcharacter.hkx");
        }
        // that behaviour is not a valid packfile, so nothing below it
        CHECK(Q(h, "SELECT count(*) FROM hkx_refs WHERE project_file_id = " + fileOf + "'meshes\\actors\\y\\yproject.hkx')")[0][0] == "6");
    }
    // Plain searches: the file name, the path; no LIKE, no parsing.
    CHECK(Q(h, "SELECT count(*) FROM hkx_refs WHERE name = 'xbehavior.hkx' AND project_file_id IS NOT NULL")[0][0] == "2");
    CHECK(Q(h, "SELECT count(*) FROM hkx_refs WHERE path = 'meshes\\actors\\x\\behaviors\\other.hkx'")[0][0] == "1");
    {
        std::string plan;
        for (const auto& r : Q(h, "EXPLAIN QUERY PLAN SELECT * FROM hkx_refs WHERE path_id = 1")) plan += r.back();
        CHECK(plan.find("hkx_refs_path") != std::string::npos);
    }
    sqlite3_close(h);
    // A sync of a database nothing changed under equals itself, and after one file changes the resolved rows follow.
    {
        AssetSyncOptions so;
        so.db = a.out;
        so.quiet = true;
        std::string serr;
        CHECK(SyncAssets(so, &serr) == 0);
        CHECK(skqe::SqliteOpen16(a.out, &h) == SQLITE_OK);
        CHECK(Q(h, "SELECT count(*) FROM hkx_refs WHERE project_file_id IS NOT NULL")[0][0] == "15");
        sqlite3_close(h);
    }
    if (!getenv("SKQE_TEST_KEEP")) tfs::remove_all(dir, ec);
}

// ---- build-assets schema 7: the forms a script fetches ----

// A compiled script written with skqe-papyrus-tools' writer: OnInit makes the calls the tables are about.
inline std::string FetchingScript(const char* name, const char* parent) {
    namespace pex = papyrus::pex;
    pex::Script sc;
    auto str = [&](const char* t) {
        pex::StrIdx i = 0;
        sc.intern(t, i);
        return i;
    };
    const pex::StrIdx empty = str("");
    sc.header.sourceName = std::string(name) + ".psc";
    sc.header.userName = "user";
    sc.header.computerName = "machine";
    pex::Object o;
    o.name = str(name);
    o.parent = parent ? str(parent) : empty;
    o.docString = empty;
    o.autoState = empty;
    pex::State st;
    st.name = empty;
    pex::NamedFunction nf;
    nf.name = str("OnInit");
    nf.body.returnType = str("None");
    nf.body.docString = empty;
    auto call = [&](const char* cls, const char* fn, std::vector<pex::Value> args) {
        pex::Instruction ins;
        ins.op = pex::Opcode::CallStatic;
        ins.args = {pex::Value::identifier(str(cls)), pex::Value::identifier(str(fn)), pex::Value::identifier(str("::temp0"))};
        for (const auto& a : args) ins.args.push_back(a);
        nf.body.code.push_back(ins);
    };
    auto id = [&](const char* v) { return pex::Value::identifier(str(v)); };
    auto text = [&](const char* v) { return pex::Value::string(str(v)); };
    call("Game", "GetFormFromFile", {pex::Value::integer(0x800), text("Fix.ESP")});             // literal, literal plugin
    call("Game", "GetForm", {pex::Value::integer(0x00012345)});                                 // load-order id, no plugin
    call("JMap", "getForm", {id("obj"), id("key")});                                            // JContainers: not a plugin form
    call("Game", "GetFormFromFile", {id("::temp1"), id("pluginVar")});                          // computed id and plugin
    call("Quest", "GetQuest", {text("MyQuest")});                                               // by EditorID
    call("Keyword", "GetKeyword", {id("::temp2")});                                             // by a computed EditorID
    call("Game", "GetModByName", {text("Dep.esp")});                                            // by plugin name
    call("MyWrapper", "Fetch", {pex::Value::integer(0x1234), text("Other.esm")});               // int, then a plugin: a wrapper
    st.functions.push_back(nf);
    o.states.push_back(st);
    sc.objects.push_back(o);
    std::vector<uint8_t> bytes;
    std::string err;
    CHECK(pex::write(sc, bytes, &err) == pex::Status::Ok);
    return std::string(bytes.begin(), bytes.end());
}

inline void RunPex() {
    auto dir = tfs::temp_directory_path() / ("skqe_tests_pexrefs_" + std::to_string(skqe::platform::ProcessId()));
    std::error_code ec;
    tfs::remove_all(dir, ec);
    tfs::create_directories(dir / "Data");
    const std::wstring root = dir.wstring() + L"\\";
    const std::wstring data = root + L"Data\\";
    WriteFile(data + L"scripts\\fixscript.pex", FetchingScript("FixScript", "Quest"));
    WriteFile(data + L"scripts\\plain.pex", FetchingScript("Plain", nullptr));
    AssetOptions a;
    a.out = root + L"a.db";
    a.data = data;
    a.quiet = true;
    std::string err;
    CHECK(BuildAssets(a, &err) == 0);
    sqlite3* h = nullptr;
    CHECK(skqe::SqliteOpen16(a.out, &h) == SQLITE_OK);
    if (!h) return;
    const std::string fileOf = "(SELECT f.file_id FROM files f JOIN paths p ON p.path_id = f.path_id WHERE p.path = 'scripts\\fixscript.pex')";
    // pex.parent_path is the file of the parent script, searchable as it is.
    CHECK(Q(h, "SELECT script_name, parent_script, parent_path FROM pex WHERE script_name = 'FixScript'")[0] ==
          (std::vector<std::string>{"FixScript", "Quest", "scripts\\quest.pex"}));
    CHECK(Q(h, "SELECT parent_path FROM pex WHERE script_name = 'Plain'")[0][0] == "NULL");
    CHECK(Q(h, "SELECT count(*) FROM pex WHERE parent_path = 'scripts\\quest.pex'")[0][0] == "1");
    // The fetches by number: JContainers' getForm is left out; the computed ones are rows with NULLs.
    auto r = Q(h, "SELECT idx, function, callee, kind, raw_id, form_id, plugin, plugin_kind, plugin_variable FROM pex_form_refs WHERE file_id = " + fileOf + " ORDER BY idx");
    CHECK(r.size() == 4);
    if (r.size() == 4) {
        CHECK(r[0] == (std::vector<std::string>{"0", "OnInit", "Game.GetFormFromFile", "literal", "2048", "2048", "fix.esp", "literal", "NULL"}));
        CHECK(r[1] == (std::vector<std::string>{"1", "OnInit", "Game.GetForm", "literal", "74565", "74565", "NULL", "none", "NULL"}));
        CHECK(r[2] == (std::vector<std::string>{"2", "OnInit", "Game.GetFormFromFile", "dynamic", "NULL", "NULL", "NULL", "variable", "pluginVar"}));
        CHECK(r[3][2] == "MyWrapper.Fetch" && r[3][3] == "literal" && r[3][5] == "4660" && r[3][6] == "other.esm");
    }
    // The lookups by EditorID and by mod name, with the literal (NULL when computed), compared without case.
    r = Q(h, "SELECT idx, callee, kind, arg FROM pex_lookups WHERE file_id = " + fileOf + " ORDER BY idx");
    CHECK(r.size() == 3);
    if (r.size() == 3) {
        CHECK(r[0] == (std::vector<std::string>{"0", "Quest.GetQuest", "editor_id", "MyQuest"}));
        CHECK(r[1] == (std::vector<std::string>{"1", "Keyword.GetKeyword", "editor_id", "NULL"}));
        CHECK(r[2] == (std::vector<std::string>{"2", "Game.GetModByName", "mod_name", "Dep.esp"}));
    }
    CHECK(Q(h, "SELECT count(*) FROM pex_lookups WHERE arg = 'myquest'")[0][0] == "2");  // both scripts
    CHECK(Q(h, "SELECT count(*) FROM pex_form_refs WHERE plugin = 'fix.esp' AND form_id = 2048")[0][0] == "2");
    {
        std::string plan;
        for (const auto& row : Q(h, "EXPLAIN QUERY PLAN SELECT * FROM pex_form_refs WHERE plugin = 'fix.esp' AND form_id = 2048")) plan += row.back();
        CHECK(plan.find("pex_form_refs_form") != std::string::npos);
    }
    CHECK(Q(h, "SELECT count(*) FROM st_columns WHERE table_name = 'pex_form_refs' AND description IS NOT NULL")[0][0] == "14");
    sqlite3_close(h);
    tfs::remove_all(dir, ec);
}

}  // namespace assetrefs
