// dbq's file questions for SkQE's image tab: "mods with file", "records using texture" (direct and through a mesh),
// "meshes using texture", on a hand-built load order. Included by tests/test_skqe.cpp after Dds / Bsa / WriteFile.
// The tiny Data folder has no mesh, and there is no NIF builder: the mesh rows and the two asset_refs rows are injected
// with SQL into the built databases (nif_textures, files, paths; asset_refs).
namespace dbqtex {

inline void Sql(sqlite3* h, const char* sql) {
    char* msg = nullptr;
    if (sqlite3_exec(h, sql, nullptr, nullptr, &msg) != SQLITE_OK) {
        fprintf(stderr, "dbqtex: %s: %s\n", sql, msg ? msg : "?");
        CHECK(false);
    }
    sqlite3_free(msg);
}

inline void Run() {
    using skqe::dbq::Answer;
    namespace dbq = skqe::dbq;
    auto dir = std::filesystem::temp_directory_path() / ("skqe_tests_dbqtex_" + std::to_string(GetCurrentProcessId()));
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir / "Data");
    std::filesystem::create_directories(dir / "state");
    const std::wstring root = dir.wstring() + L"\\";
    const std::wstring data = root + L"Data\\";
    auto save = [&](const wchar_t* name, const Bytes& b) { WriteFile(data + name, std::string(b.b.begin(), b.b.end())); };
    Bytes master = Header({});
    master.b[8] = 1;  // ESM
    master.add(Group("WEAP", 0, Weapon(0x801, "TinySword", 7).add(Weapon(0x802, "TinyAxe", 9))));
    save(L"Tiny.esm", master);
    WriteFile(data + L"textures\\tiny\\a.dds", Dds(4, 4));
    WriteFile(data + L"textures\\tiny\\b.dds", Dds(8, 8));
    WriteFile(data + L"Tiny.bsa", Bsa("textures\\tiny", {{"b.dds", Dds(4, 4)}, {"c.dds", Dds(4, 4)}}));
    WriteFile(root + L"plugins.txt", "*Tiny.esm\r\n");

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
    {
        sqlite3* h = nullptr;
        CHECK(sqlite3_open16((root + L"a.db").c_str(), &h) == SQLITE_OK);
        Sql(h, "INSERT INTO paths(path_id,path,dir,name,ext,kind) VALUES(100,'meshes\\tiny\\sword.nif','meshes\\tiny','sword.nif','nif','mesh')");
        Sql(h, "INSERT INTO files(file_id,path_id,root_id,archive_id,size,mtime,in_data,is_winner) VALUES(100,100,1,NULL,900,1,1,1)");
        Sql(h, "INSERT INTO nif_textures(file_id,idx,block,slot,texture,path_id) VALUES(100,0,'BSShaderTextureSet',0,'textures\\tiny\\a.dds',"
               "(SELECT path_id FROM paths WHERE path='textures\\tiny\\a.dds'))");
        // a staging root with its own, winning copy of a.dds
        Sql(h, "INSERT INTO roots(root_id,kind,name,path,priority,file_count,total_size) VALUES(2,'staging','Tiny Mod A','C:\\stage\\Tiny Mod A\\',1,1,136)");
        Sql(h, "UPDATE files SET is_winner=0 WHERE path_id=(SELECT path_id FROM paths WHERE path='textures\\tiny\\a.dds')");
        Sql(h, "INSERT INTO files(file_id,path_id,root_id,archive_id,size,mtime,in_data,is_winner) VALUES(101,"
               "(SELECT path_id FROM paths WHERE path='textures\\tiny\\a.dds'),2,NULL,136,1,0,1)");
        sqlite3_close(h);
        CHECK(sqlite3_open16((root + L"p.db").c_str(), &h) == SQLITE_OK);
        // 0x801 names the texture itself (direct); 0x802 names the mesh (through it)
        Sql(h, "INSERT INTO asset_refs(form_key,plugin_no,path,path_id) VALUES(2049,0,'textures\\tiny\\a.dds',"
               "(SELECT path_id FROM ref_paths WHERE type='WEAP' AND path='ICON'))");
        Sql(h, "INSERT INTO asset_refs(form_key,plugin_no,path,path_id) VALUES(2050,0,'meshes\\tiny\\sword.nif',"
               "(SELECT path_id FROM ref_paths WHERE type='WEAP' AND path='MODL'))");
        sqlite3_close(h);
    }
    // dbq's own state goes to the temp folder, never the user's
    SetEnvironmentVariableW(L"SKQE_DBQ_STATE", (dir / "state").c_str());
    SetEnvironmentVariableW(L"LOCALAPPDATA", (dir / "state").c_str());

    dbq::Engine e;
    CHECK(e.LoadFamilies(&err));
    CHECK(dbqfields::DropCompatViews(o.out) > 600);  // the questions read the physical tables only
    CHECK(e.Open({o.out, a.out}, &err));
    auto ask = [&](const std::string& q) { return e.Ask(q, nullptr, 0, 0); };

    // mods with file: the winner first; a BSA shows its archive path and the plugin that loads it
    Answer m = ask("mods with file textures\\tiny\\b.dds");
    CHECK(m.kind == Answer::Kind::Rows);
    CHECK(m.total == 2);
    CHECK(m.table.columns.size() == 5 && m.table.columns[0] == "source" && m.table.columns[1] == "plugin" && m.table.columns[2] == "winner" && m.table.columns[3] == "size");
    CHECK(m.table.rows.size() == 2 && m.table.rows[0][0] == "loose (Data)" && m.table.rows[0][2] == "Yes" && m.table.rows[1][2] == "No");
    CHECK(m.table.rows[1][0].find("tiny.bsa") != std::string::npos && m.table.rows[1][1] == "Tiny.esm");
    CHECK(m.note.find("--staging") != std::string::npos);
    // slashes either way, any case, textures\ optional
    m = ask("MODS WITH FILE tiny/B.DDS");
    CHECK(m.kind == Answer::Kind::Rows && m.total == 2);
    // a staging root names the mod; its winning copy comes first, the Data copy loses
    m = ask("mods with file textures\\tiny\\a.dds");
    CHECK(m.total == 2 && m.table.rows[0][0] == "Tiny Mod A" && m.table.rows[0][2] == "Yes" && m.table.rows[1][0] == "loose (Data)" && m.table.rows[1][2] == "No");
    m = ask("which mods contain textures\\tiny\\a.dds");
    CHECK(m.kind == Answer::Kind::Rows && m.total == 2);

    // an archive the ini loads shows "Skyrim.ini"; one nothing loads shows "not loaded" and never wins
    // (a fresh engine after each change: an open engine keeps what it read)
    {
        auto askFresh = [&](const char* q) {
            dbq::Engine fe;
            std::string ferr;
            CHECK(fe.LoadFamilies(&ferr));
            CHECK(fe.Open({o.out, a.out}, &ferr));
            return fe.Ask(q, nullptr, 0, 0);
        };
        sqlite3* h = nullptr;
        CHECK(sqlite3_open16((root + L"a.db").c_str(), &h) == SQLITE_OK);
        Sql(h, "UPDATE archives SET loaded_by='ini', plugin=NULL");
        sqlite3_close(h);
        Answer mi = askFresh("mods with file textures\\tiny\\b.dds");
        CHECK(mi.total == 2 && mi.table.rows[1][1] == "Skyrim.ini");
        CHECK(sqlite3_open16((root + L"a.db").c_str(), &h) == SQLITE_OK);
        Sql(h, "UPDATE archives SET loaded_by=NULL, plugin=NULL; UPDATE files SET is_winner=1 WHERE archive_id IS NOT NULL");
        sqlite3_close(h);
        mi = askFresh("mods with file textures\\tiny\\b.dds");
        CHECK(mi.total == 2 && mi.table.rows[1][1] == "not loaded" && mi.table.rows[1][2] == "No");
        CHECK(sqlite3_open16((root + L"a.db").c_str(), &h) == SQLITE_OK);
        Sql(h, "UPDATE archives SET loaded_by='plugin', plugin='Tiny.esm'; UPDATE files SET is_winner=0 WHERE archive_id IS NOT NULL");   // as built
        sqlite3_close(h);
    }

    // records using texture: the direct reference first, then the record whose mesh uses it (via = mesh [slot])
    Answer r = ask("records using texture textures\\tiny\\a.dds");
    CHECK(r.kind == Answer::Kind::Rows);
    CHECK(r.total == 2);
    CHECK(r.table.columns.size() == 5 && r.table.columns[0] == "plugin" && r.table.columns[1] == "form" && r.table.columns[2] == "type" && r.table.columns[3] == "field" && r.table.columns[4] == "via");
    CHECK(r.table.rows.size() == 2);
    CHECK(r.table.rows[0][1] == "Tiny.esm:000801 TinySword" && r.table.rows[0][3] == "ICON" && r.table.rows[0][4].empty());
    CHECK(r.table.rows[1][1] == "Tiny.esm:000802 TinyAxe" && r.table.rows[1][3] == "MODL" && r.table.rows[1][4] == "meshes\\tiny\\sword.nif [0]");
    r = ask("which records use the texture tiny/a.dds");
    CHECK(r.kind == Answer::Kind::Rows && r.total == 2);

    // meshes using texture (the existing family): mesh, slot (own column), where found
    Answer w = ask("meshes using texture textures\\tiny\\a.dds");
    CHECK(w.kind == Answer::Kind::Rows && w.total == 1);
    CHECK(w.table.columns.size() >= 5 && w.table.columns[0] == "mesh" && w.table.columns[1] == "slot" && w.table.columns[4] == "mesh_from");
    CHECK(w.table.rows[0][0] == "meshes\\tiny\\sword.nif" && w.table.rows[0][1] == "0" && w.table.rows[0][4] == "loose");

    // without the asset database, the file questions say so (SkQE shows error.kind no_database)
    dbq::Engine pe;
    CHECK(pe.LoadFamilies(&err));
    CHECK(pe.Open({o.out}, &err));
    // (Asked as free text, an engine without assets falls back to other readings; the panel runs these three questions
    // by family, so that is the path checked here.)
    for (const auto& [family, slot, kind] : {std::tuple<const char*, const char*, const char*>{"a_mods_with_file", "file", "file"},
                                              {"b_records_using_texture", "texture", "texture"}}) {
        dbq::Interpretation in;
        in.family = family;
        in.slots.push_back({slot, kind, "textures\\tiny\\b.dds", -1});
        Answer n = pe.Run(in, 0, 0);
        CHECK(n.kind != Answer::Kind::Rows);
        CHECK(n.message.find("asset database") != std::string::npos || n.message.find("both databases") != std::string::npos);
    }
    // A free-text question for the database that isn't loaded says which one it needs, instead of answering a weaker
    // reading from the other database ("how many female npcs in skyrim.esm" with only assets once answered FaceGen files).
    {
        dbq::Engine ae;
        CHECK(ae.LoadFamilies(&err));
        CHECK(ae.Open({a.out}, &err));
        for (const char* q : {"how many female npcs are in skyrim.esm", "female npcs", "who wins IronSword"}) {
            Answer n = ae.Ask(q, nullptr, 0, 0);
            if (n.kind == Answer::Kind::Rows || n.message.find("plugin database") == std::string::npos)
                fprintf(stderr, "dbqtex: \"%s\" without a plugin db: %s\n", q, n.message.c_str());
            CHECK(n.kind != Answer::Kind::Rows && n.message.find("plugin database") != std::string::npos);
        }
        Answer f = ae.Ask("which meshes use b.dds", nullptr, 0, 0);  // an asset question still answers
        CHECK(f.message.find("plugin database") == std::string::npos);
    }
    std::filesystem::remove_all(dir, ec);
}

}  // namespace dbqtex
