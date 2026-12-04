// skqe corpus (src/corpus.h): a small corpus of hand-built plugins and a reference Data folder, indexed with
// CorpusBuild, then queried. Fixtures: two same-name copies of A.esp in different mod folders (both override the
// master's exterior cell TestCell, one with different refs), B.esp with persistent refs in Tamriel's persistent cell
// (one stands in TestCell's grid and is mapped there by position, one stands where no cell is known), a damaged
// plugin, a non-plugin file, and a reference Skyrim.esm that defines the world, its persistent cell and TestCell.
// Included by tests/test_skqe.cpp after the Bytes builders.
#include "corpus.h"

namespace corpustest {

namespace fs = std::filesystem;

inline Bytes GroupId(uint32_t label, uint32_t type, const Bytes& content) {
    Bytes g;
    g.sig("GRUP").u32(static_cast<uint32_t>(24 + content.size())).u32(label).u32(type).u32(0).u32(0).add(content);
    return g;
}

inline Bytes Ref(uint32_t formId, uint32_t base, float x, float y, uint32_t flags = 0) {
    Bytes data;
    data.f32(x).f32(y).f32(0).f32(0).f32(0).f32(0);
    return Rec("REFR", formId, Sub("NAME", Bytes().u32(base)).add(Sub("DATA", data)), flags);
}

inline Bytes Cell(uint32_t formId, const char* edid, bool grid, int x, int y, uint32_t flags = 0) {
    Bytes body = Sub("EDID", Zstring(edid)).add(Sub("DATA", Bytes().u16(2)));
    if (grid) body.add(Sub("XCLC", Bytes().u32(static_cast<uint32_t>(x)).u32(static_cast<uint32_t>(y)).u32(0)));
    return Rec("CELL", formId, body, flags);
}

// A world (0x3C, Tamriel) with its persistent cell 0xD74 (holding `persistentRefs`) and one exterior cell in a block.
inline Bytes World(uint32_t cellId, const char* cellEdid, const Bytes& persistentRefs, const Bytes& cellRefs,
                   const Bytes& cellTemp, uint32_t worldId = 0x3C, uint32_t persistentId = 0xD74) {
    Bytes inWorld;
    inWorld.add(Rec("CELL", persistentId, Sub("DATA", Bytes().u16(2)), 0x400));
    if (persistentRefs.size()) inWorld.add(GroupId(persistentId, 6, GroupId(persistentId, 8, persistentRefs)));
    Bytes cell = Cell(cellId, cellEdid, true, 1, 2);
    Bytes children;
    if (cellRefs.size()) children.add(GroupId(cellId, 8, cellRefs));
    if (cellTemp.size()) children.add(GroupId(cellId, 9, cellTemp));
    if (children.size()) cell.add(GroupId(cellId, 6, children));
    inWorld.add(GroupId(0, 4, GroupId(0, 5, cell)));
    Bytes top = Rec("WRLD", worldId, Sub("EDID", Zstring("Tamriel")));
    top.add(GroupId(worldId, 1, inWorld));
    return Group("WRLD", 0, top);
}

inline void Save(const fs::path& p, const Bytes& b) {
    tfs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary);
    f.write(reinterpret_cast<const char*>(b.b.data()), static_cast<std::streamsize>(b.b.size()));
}

inline const skqe::CorpusRow* FindRow(const skqe::CorpusResult& r, const std::string& mod, const std::string& form) {
    for (const auto& row : r.rows)
        if (row.modId == mod && row.form == form) return &row;
    return nullptr;
}

inline void Run(const std::wstring& patterns) {
    std::ifstream pf(skqe::platform::ResolveCase(patterns), std::ios::binary);
    std::stringstream ss;
    ss << pf.rdbuf();
    skqe::PatternCatalog cat;
    std::string err;
    CHECK(cat.Load(ss.str(), &err));

    const fs::path dir = tfs::temp_directory_path() / ("skqe_tests_corpus_" + std::to_string(skqe::platform::ProcessId()));
    std::error_code ec;
    tfs::remove_all(dir, ec);
    const fs::path corpus = dir / "plugins", data = dir / "game" / "Data", db = dir / "corpus.db";

    // Reference: Skyrim.esm defines Tamriel, its persistent cell (with one persistent ref at 1,2) and TestCell at 1,2.
    Save(data / "Skyrim.esm",
         Header({}).add(World(0xF00, "TestCell", Ref(0x1000, 0x7, 5000, 9000, 0x400), Ref(0x1001, 0x7, 4200, 8300),
                              Rec("NAVM", 0x1002, Bytes()))));
    { std::ofstream ccc(dir / "game" / "Skyrim.ccc"); ccc << "ccMissing.esl\n"; }

    // Two copies of A.esp: both override TestCell; 100's adds a REFR, edits (and deletes) Skyrim's REFR and adds a NAVM.
    Save(corpus / "100" / "A.esp",
         Header({"Skyrim.esm"}).add(World(0xF00, "TestCell", Bytes(), Bytes(),
                                          Ref(0x01000800, 0x7, 4300, 8400).add(Ref(0x1001, 0x7, 4200, 8300, 0x20))
                                              .add(Rec("NAVM", 0x01000801, Bytes())))));
    Save(corpus / "200" / "Data" / "A.esp",
         Header({"Skyrim.esm"}).add(World(0xF00, "TestCell", Bytes(), Bytes(), Ref(0x01000900, 0x7, 4400, 8500))));
    // B.esp: persistent refs in Tamriel's persistent cell: one stands in TestCell (1,2), one at -1,-1 (no cell known).
    Save(corpus / "300" / "B.esp",
         Header({"Skyrim.esm"}).add(World(0xF01, "OtherCell", Ref(0x01000800, 0x7, 4100.5f, 8200, 0x400)
                                                                  .add(Ref(0x01000801, 0x7, -10, -10, 0x400)),
                                          Bytes(), Bytes())));
    // Damaged: a header that runs past the file. And a file that is not a plugin.
    Save(corpus / "400" / "Bad.esp", Bytes().sig("TES4").u32(5000).u32(0).u32(0).u32(0).u32(0).sig("HEDR"));
    { std::ofstream t(corpus / "400" / "readme.txt"); t << "not a plugin"; }

    skqe::CorpusBuildOptions o;
    o.in = corpus.wstring();
    o.out = db.wstring();
    o.reference = data.wstring();
    o.threads = 4;
    o.quiet = true;
    skqe::CorpusBuildResult b = skqe::CorpusBuild(o, cat);
    if (!b.error.empty()) fprintf(stderr, "corpus build: %s\n", b.error.c_str());
    CHECK(b.error.empty());
    CHECK(b.plugins == 4);
    CHECK(b.referencePlugins == 1);
    CHECK(b.damaged == 1);
    CHECK(b.refPos == 3);        // Skyrim's persistent ref and B's two
    CHECK(b.refPosMapped == 2);  // B's ref at -1,-1 has no cell
    CHECK(b.dbBytes > 0);

    // The damaged plugin has a row with its error; the same-name copies are both there, keyed by path.
    {
        sqlite3* h = nullptr;
        skqe::SqliteOpen16(db, &h);
        CHECK(Query(h, "SELECT mod_id || '|' || rel_path FROM plugins WHERE error IS NOT NULL") == "400|400/Bad.esp");
        CHECK(Query(h, "SELECT COUNT(*) FROM plugins WHERE name = 'A.esp'") == "2");
        CHECK(Query(h, "SELECT rel_path FROM plugins WHERE mod_id = '200'") == "200/Data/A.esp");
        CHECK(Query(h, "SELECT masters FROM plugins WHERE mod_id = '300'") == "[\"Skyrim.esm\"]");
        CHECK(Query(h, "SELECT COUNT(*) FROM plugins WHERE reference = 1 AND name = 'Skyrim.esm'") == "1");
        CHECK(Query(h, "SELECT COUNT(*) FROM cells WHERE persistent = 1") == "4");
        CHECK(Query(h, "SELECT grid_x || ',' || grid_y FROM ref_pos rp JOIN plugins p ON p.id = rp.plugin_id"
                       " WHERE p.mod_id = '300' AND rp.cell_obj IS NULL") == "-1,-1");
        sqlite3_close(h);
    }

    skqe::CorpusQuery q;
    q.db = db.wstring();
    q.target = "Skyrim.esm:000F00";
    skqe::CorpusResult r = skqe::CorpusCell(q);
    CHECK(r.error.empty());
    CHECK(r.cell.edid == "TestCell");
    CHECK(r.cell.world == "Skyrim.esm:00003C" && r.cell.worldEdid == "Tamriel");
    CHECK(r.cell.hasGrid && r.cell.gridX == 1 && r.cell.gridY == 2 && !r.cell.interior);
    CHECK(r.rows.size() == 4);  // 100: new + deleted override, 200: new, 300: by position
    const skqe::CorpusRow* added = FindRow(r, "100", "A.esp:000800");
    const skqe::CorpusRow* edited = FindRow(r, "100", "Skyrim.esm:001001");
    const skqe::CorpusRow* other = FindRow(r, "200", "A.esp:000900");
    const skqe::CorpusRow* byPos = FindRow(r, "300", "B.esp:000800");
    CHECK(added && added->isNew && !added->byPosition && added->relPath == "100/A.esp");
    CHECK(edited && !edited->isNew && (edited->flags & 0x20));
    CHECK(other && other->relPath == "200/Data/A.esp");
    CHECK(byPos && byPos->byPosition && byPos->isNew && byPos->type == "REFR");
    CHECK(!FindRow(r, "300", "B.esp:000801"));
    for (const auto& row : r.rows) CHECK(!row.reference);

    // The reference rows come with --with-reference: Skyrim's own ref in the cell and its persistent ref by position.
    q.withReference = true;
    r = skqe::CorpusCell(q);
    CHECK(r.rows.size() == 6);
    const skqe::CorpusRow* refPos = FindRow(r, "", "Skyrim.esm:001000");
    CHECK(refPos && refPos->reference && refPos->byPosition);
    q.withReference = false;

    // NAVM; an 8-digit FormID; an EditorID; placed.
    q.types = {"NAVM"};
    q.target = "00000F00";
    r = skqe::CorpusCell(q);
    CHECK(r.error.empty() && r.rows.size() == 1 && r.rows[0].form == "A.esp:000801" && r.rows[0].modId == "100");
    q.types = {};
    q.target = "testcell";
    r = skqe::CorpusCell(q);
    CHECK(r.error.empty() && r.cell.key == "Skyrim.esm:000F00" && r.rows.size() == 4);
    q.target = "05000F00";
    r = skqe::CorpusCell(q);
    CHECK(r.error.find("Plugin.esp:000F00") != std::string::npos);
    q.target = "NoSuchCell";
    r = skqe::CorpusCell(q);
    CHECK(!r.error.empty());

    // Output forms.
    q.target = "Skyrim.esm:000F00";
    r = skqe::CorpusCell(q);
    std::string json = skqe::CorpusFormatCell(r, "json", false);
    CHECK(json.find("\"form\":\"B.esp:000800\",\"type\":\"REFR\",\"change\":\"new\",\"deleted\":false,"
                    "\"persistent\":true,\"by_position\":true") != std::string::npos);
    CHECK(json.find("\"grid_x\":1,\"grid_y\":2") != std::string::npos);
    std::string csv = skqe::CorpusFormatCell(r, "csv", false);
    CHECK(csv.rfind("mod_id,plugin,form,type,change,deleted,persistent,rel_path\r\n", 0) == 0);
    CHECK(csv.find("300,B.esp,B.esp:000800,REFR,new,,yes (by position),300/B.esp") != std::string::npos);
    std::string text = skqe::CorpusFormatCell(r, "text", false);
    CHECK(text.find("cell Skyrim.esm:000F00 TestCell in Tamriel (Skyrim.esm:00003C) at 1,2") == 0);
    CHECK(text.find("4 records in 3 plugin copies of 3 mods") != std::string::npos);
    std::string sum = skqe::CorpusFormatCell(r, "json", true);
    CHECK(sum.find("{\"mod_id\":\"100\",\"plugin\":\"A.esp\",\"rel_path\":\"100/A.esp\",\"records\":2,\"new\":1,"
                   "\"override\":1,\"deleted\":1,\"persistent\":0,\"by_position\":0,\"types\":{\"REFR\":2}}") != std::string::npos);
    CHECK(skqe::CorpusFormatCell(r, "csv", true).find("300,B.esp,1,1,0,0,1,1,REFR:1,300/B.esp") != std::string::npos);

    // who: every copy that adds or edits a form.
    q.target = "Skyrim.esm:000F00";
    r = skqe::CorpusWho(q);
    CHECK(r.error.empty() && r.rows.size() == 2);
    for (const auto& row : r.rows) CHECK(row.type == "CELL" && !row.isNew && row.parent == "Skyrim.esm:00003C" && row.parentEdid == "Tamriel");
    q.target = "Skyrim.esm:001001";
    r = skqe::CorpusWho(q);
    CHECK(r.rows.size() == 1 && r.rows[0].modId == "100" && r.rows[0].parentEdid == "TestCell");
    CHECK(skqe::CorpusFormatWho(r, q.target, "json").find("\"deleted\":true,\"in\":\"Skyrim.esm:000F00\",\"in_edid\":\"TestCell\"") !=
          std::string::npos);
    q.target = "TestCell";
    r = skqe::CorpusWho(q);
    CHECK(!r.error.empty());

    // Not a corpus database.
    q.db = (dir / "nothing.db").wstring();
    r = skqe::CorpusCell(q);
    CHECK(!r.error.empty());

    // ---- The full dump: build-db's engine over the same corpus ----
    const fs::path full = dir / "full.db";
    skqe::CorpusDbOptions fo;
    fo.in = corpus.wstring();
    fo.out = full.wstring();
    fo.reference = data.wstring();
    fo.patterns = patterns;
    fo.threads = 4;
    fo.quiet = true;
    skqe::CorpusDbResult fb = skqe::BuildCorpusDb(fo);
    if (!fb.error.empty()) fprintf(stderr, "corpus build --full: %s\n", fb.error.c_str());
    CHECK(fb.error.empty());
    CHECK(fb.plugins == 4 && fb.referencePlugins == 1);
    CHECK(fb.failed.size() == 1 && fb.failed[0].first == "400/Bad.esp");
    CHECK(fb.refCells == 3 && fb.refCellsMapped == 2);
    {
        sqlite3* h = nullptr;
        skqe::SqliteOpen16(full, &h);
        // Every copy its own plugins row; owners by name; the same form shares one key across copies.
        CHECK(Query(h, "SELECT count(*) FROM plugins WHERE name = 'A.esp'") == "2");
        CHECK(Query(h, "SELECT group_concat(x, ';') FROM (SELECT mod_id || '|' || rel_path AS x FROM plugins WHERE name = 'A.esp' ORDER BY rel_path)") ==
              "100|100/A.esp;200|200/Data/A.esp");
        CHECK(Query(h, "SELECT is_reference || (load_order IS NULL) FROM plugins WHERE name = 'Skyrim.esm'") == "11");
        CHECK(Query(h, "SELECT name FROM owner_names WHERE name_no = 1") == "Skyrim.esm");
        CHECK(Query(h, "SELECT count(DISTINCT plugin_no) || ',' || count(DISTINCT form_key) FROM forms_v WHERE form = 'Skyrim.esm:000F00'") ==
              "3,1");  // Skyrim.esm and both A.esp copies
        CHECK(Query(h, "SELECT count(*) FROM forms_v WHERE form = 'A.esp:000800'") == "1");
        CHECK(Query(h, "SELECT count(*) FROM forms WHERE is_winner") == "0");
        CHECK(Query(h, "SELECT load_error IS NOT NULL FROM plugins WHERE rel_path = '400/Bad.esp'") == "1");
        // Every field decoded: the REFR position, the CELL grid, the xref (NAME -> its base).
        CHECK(Query(h, "SELECT count(*) FROM form_refs_v WHERE path = 'NAME' AND ref = 'Skyrim.esm:000007'") == "7");
        CHECK(Query(h, "SELECT count(*) FROM persistent_cells") == "1");
        CHECK(Query(h, "SELECT group_concat(x, ';') FROM (SELECT grid_x || ',' || grid_y || ',' || (cell_key IS NULL) AS x FROM ref_cells rc"
                       " JOIN forms f ON f.id = rc.form_id JOIN plugins p ON p.plugin_no = f.plugin_no WHERE p.mod_id = '300'"
                       " ORDER BY f.form_key)") == "1,2,0;-1,-1,1");
        CHECK(!Query(h, "SELECT value FROM skqe_meta WHERE key = 'corpus_root'").empty());
        sqlite3_close(h);
    }
    // The same answers as the header index.
    skqe::CorpusQuery fq;
    fq.db = full.wstring();
    fq.target = "Skyrim.esm:000F00";
    fq.explain = true;
    r = skqe::CorpusCell(fq);
    CHECK(r.error.empty() && r.rows.size() == 4);
    CHECK(r.cell.edid == "TestCell" && r.cell.worldEdid == "Tamriel" && r.cell.hasGrid && r.cell.gridX == 1 && r.cell.gridY == 2);
    CHECK(r.plan.find("forms_parent_type") != std::string::npos && r.plan.find("ref_cells_cell") != std::string::npos);
    byPos = FindRow(r, "300", "B.esp:000800");
    edited = FindRow(r, "100", "Skyrim.esm:001001");
    CHECK(byPos && byPos->byPosition && byPos->isNew);
    CHECK(edited && !edited->isNew && (edited->flags & 0x20));
    fq.withReference = true;
    r = skqe::CorpusCell(fq);
    CHECK(r.rows.size() == 6);
    fq.withReference = false;
    fq.types = {"NAVM"};
    fq.target = "testcell";
    r = skqe::CorpusCell(fq);
    CHECK(r.error.empty() && r.rows.size() == 1 && r.rows[0].form == "A.esp:000801");
    fq.types = {};
    fq.target = "Skyrim.esm:001001";
    r = skqe::CorpusWho(fq);
    CHECK(r.rows.size() == 1 && r.rows[0].modId == "100" && r.rows[0].parentEdid == "TestCell" &&
          r.rows[0].parent == "Skyrim.esm:000F00");
    CHECK(r.plan.find("forms_key") != std::string::npos);
    // db sync refuses a corpus database.
    {
        skqe::SyncOptions so;
        so.db = full.wstring();
        so.quiet = true;
        std::string serr;
        CHECK(skqe::SyncDb(so, &serr) != 0 && serr.find("corpus database") != std::string::npos);
    }

    tfs::remove_all(dir, ec);
}

}  // namespace corpustest
