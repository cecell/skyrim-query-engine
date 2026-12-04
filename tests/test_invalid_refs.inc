// skqe invalid-refs (src/invalid_refs.h): a small load order of hand-built plugins (synctest's Seed: Skyrim.esm's
// SteelSword names an undefined keyword, F.esp names a keyword of G.esp, a master that is not active), built with
// build-db, then read back: the whole load order, a plugin filter, --used-only, the JSON / CSV / text forms, and the
// refusals. Included by tests/test_skqe.cpp after test_db_sync.inc.
namespace invalidrefs {

namespace fs = std::filesystem;

inline void Run(const std::wstring& patterns) {
    synctest::Fixture fx;
    fx.dir = tfs::temp_directory_path() / ("skqe_tests_invalidrefs_" + std::to_string(skqe::platform::ProcessId()));
    std::error_code ec;
    tfs::remove_all(fx.dir, ec);
    fx.data = fx.dir / "Data";
    fx.lo = fx.dir / "plugins.txt";
    fx.patterns = patterns;
    tfs::create_directories(fx.data);
    synctest::Seed(fx);
    const fs::path db = fx.dir / "lo.db";
    CHECK(fx.Build(db) == 0);

    // The whole load order.
    skqe::InvalidRefsOptions o;
    o.db = db.wstring();
    skqe::InvalidRefsResult r = skqe::FindInvalidRefs(o);
    if (!r.error.empty()) fprintf(stderr, "invalidrefs: %s\n", r.error.c_str());
    CHECK(r.error.empty());
    CHECK(r.dbSource == "--db");
    CHECK(r.schemaVersion.size() > 0);
    CHECK(r.refs.size() == 2);
    const skqe::InvalidRef* steel = nullptr;
    const skqe::InvalidRef* f = nullptr;
    for (const auto& x : r.refs) {
        if (x.form == "Skyrim.esm:000811") steel = &x;
        if (x.form == "F.esp:000800") f = &x;
    }
    CHECK(steel && f);
    if (steel) {
        CHECK(steel->plugin == "Skyrim.esm");
        CHECK(steel->type == "WEAP");
        CHECK(steel->edid == "SteelSword");
        CHECK(steel->pointsTo == "Skyrim.esm:0009FF");
        CHECK(steel->target == "Skyrim.esm");
        CHECK(steel->reason == "undefined");
        CHECK(steel->field.find("KWDA") != std::string::npos);
        CHECK(!steel->holderUsed);
    }
    if (f) {
        CHECK(f->plugin == "F.esp");
        CHECK(f->edid == "FSword");
        CHECK(f->pointsTo == "G.esp:000801");
        CHECK(f->reason == "missing_master");
    }
    // Load order first: Skyrim.esm before F.esp, one count per plugin.
    CHECK(r.perPlugin.size() == 2 && r.perPlugin[0].plugin == "Skyrim.esm" && r.perPlugin[1].plugin == "F.esp");
    CHECK(r.perPlugin.size() == 2 && r.perPlugin[0].count == 1 && r.perPlugin[1].count == 1);

    // JSON: parses, and says what it read.
    {
        skqe::Value v;
        std::string err;
        const std::string js = skqe::InvalidRefsJson(r, false);
        CHECK(skqe::ParseJson(js, &v, &err));
        const skqe::Value* total = v.Find("total");
        const skqe::Value* refs = v.Find("refs");
        const skqe::Value* filter = v.Find("plugin_filter");
        CHECK(total && total->AsInt() == 2);
        CHECK(refs && refs->Items().size() == 2);
        CHECK(filter && filter->IsNull());
        CHECK(v.Find("database") && v.Find("stale") && v.Find("plugins"));
        if (refs && refs->Items().size() == 2) {
            const skqe::Value& first = refs->Items()[0];
            CHECK(first.Find("points_to") && first.Find("points_to")->AsString() == "Skyrim.esm:0009FF");
            CHECK(first.Find("reason") && first.Find("reason")->AsString() == "undefined");
            CHECK(first.Find("holder_used") && first.Find("holder_used")->kind() == skqe::Value::Kind::Bool);
        }
        skqe::Value s;
        CHECK(skqe::ParseJson(skqe::InvalidRefsJson(r, true), &s, &err));
        CHECK(s.Find("refs") == nullptr && s.Find("plugins") && s.Find("plugins")->Items().size() == 2);
    }
    // CSV and text.
    {
        const std::string csv = skqe::InvalidRefsCsv(r, false);
        CHECK(csv.rfind("plugin,form,type,edid,field,points_to,target_plugin,reason,holder_used,holder_in_cell\r\n", 0) == 0);
        CHECK(csv.find("F.esp,F.esp:000800,WEAP,FSword,") != std::string::npos);
        CHECK(skqe::InvalidRefsCsv(r, true) == "plugin,load_order,count\r\nSkyrim.esm,0,1\r\nF.esp," +
                                                   std::to_string(r.perPlugin[1].loadOrder) + ",1\r\n");
        const std::string text = skqe::InvalidRefsText(r, false);
        CHECK(text.rfind("2 invalid references in 2 plugins", 0) == 0);
        CHECK(text.find("-> G.esp:000801  master not loaded") != std::string::npos);
    }

    // A plugin filter, any case; ';' lists are split by the CLI, so here: two names, one repeated.
    o.plugins = {"f.ESP", "F.esp"};
    r = skqe::FindInvalidRefs(o);
    CHECK(r.error.empty() && r.refs.size() == 1 && r.plugins.size() == 1 && r.plugins[0] == "F.esp");
    o.plugins = {"Skyrim.esm", "A.esp"};  // A.esp has none: no row, no count
    r = skqe::FindInvalidRefs(o);
    CHECK(r.error.empty() && r.refs.size() == 1 && r.perPlugin.size() == 1 && r.plugins.size() == 2);
    o.plugins = {"Nope.esp"};
    r = skqe::FindInvalidRefs(o);
    CHECK(r.error.find("not in this database: Nope.esp") != std::string::npos);
    o.plugins.clear();

    // --used-only: neither record is referenced by another form.
    o.usedOnly = true;
    r = skqe::FindInvalidRefs(o);
    CHECK(r.error.empty() && r.refs.empty() && r.skippedUnused == 2);
    o.usedOnly = false;

    // Refusals: no such file; a database without the module.
    o.db = (fx.dir / "missing.db").wstring();
    CHECK(!skqe::FindInvalidRefs(o).error.empty());
    const fs::path noMod = fx.dir / "nomod.db";
    tfs::copy_file(db, noMod, fs::copy_options::overwrite_existing, ec);
    {
        sqlite3* h = nullptr;
        skqe::SqliteOpen16(noMod.wstring(), &h);
        sqlite3_exec(h, "DELETE FROM invalid_refs; UPDATE plugin_facts SET invalid_refs = NULL, invalid_refs_all = NULL;",
                     nullptr, nullptr, nullptr);
        sqlite3_close(h);
    }
    o.db = noMod.wstring();
    r = skqe::FindInvalidRefs(o);
    CHECK(r.error.find("skqe db add invalid_refs") != std::string::npos);

    tfs::remove_all(fx.dir, ec);
}

}  // namespace invalidrefs
