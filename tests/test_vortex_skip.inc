// Vortex's own bookkeeping files are not game files: the name matcher, and a build / sync on a temp folder.
// Included by tests/test_skqe.cpp after Dds / WriteFile.
namespace vortexskip {

inline void Names() {
    const wchar_t* skipped[] = {L"vortex.deployment.json", L"Vortex.Deployment.json", L"VORTEX.DEPLOYMENT.JSON",
                                L"vortex.deployment.textures.json", L"vortex.deployment.skyrimse.dll.json",
                                L"Vortex.Deployment.json.8fpd5e.tmp", L"vortex.deployment.textures.json.a1b2.tmp",
                                L"__folder_managed_by_vortex", L"__Folder_Managed_By_Vortex"};
    for (const wchar_t* n : skipped) {
        if (!skqe::IsVortexBookkeeping(n)) fprintf(stderr, "vortexskip: should skip %ls\n", n);
        CHECK(skqe::IsVortexBookkeeping(n));
    }
    const wchar_t* kept[] = {L"myvortex.deployment.json.bak", L"myvortex.deployment.json", L"vortex.json", L"deployment.json",
                             L"vortex.deployment", L"vortex.deployment.", L"vortex.deployment.json.bak",
                             L"vortex.deployment.json.tmp", L"vortex.deployment.json..tmp", L"vortex.deploymentx.json",
                             L"vortex.deployment.txt", L"__folder_managed_by_vortex.txt", L"x__folder_managed_by_vortex",
                             L"vortex.deployment.json.a.b.tmp", L"vortex.esp", L""};
    for (const wchar_t* n : kept) {
        if (skqe::IsVortexBookkeeping(n)) fprintf(stderr, "vortexskip: should keep %ls\n", n);
        CHECK(!skqe::IsVortexBookkeeping(n));
    }
}

inline int64_t Count(const std::wstring& db, const char* sql) {
    sqlite3* h = nullptr;
    int64_t n = -1;
    if (sqlite3_open16(db.c_str(), &h) == SQLITE_OK) {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(h, sql, -1, &st, nullptr) == SQLITE_OK && sqlite3_step(st) == SQLITE_ROW) n = sqlite3_column_int64(st, 0);
        sqlite3_finalize(st);
    }
    sqlite3_close(h);
    return n;
}

inline void Run() {
    Names();
    auto dir = std::filesystem::temp_directory_path() / ("skqe_tests_vortexskip_" + std::to_string(GetCurrentProcessId()));
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    const std::wstring root = dir.wstring() + L"\\";
    const std::wstring data = root + L"Data\\";
    const std::wstring mod = root + L"stage\\ModA\\";
    WriteFile(data + L"textures\\a.dds", Dds(4, 4));
    WriteFile(data + L"vortex.deployment.json", std::string(100, 'x'));
    WriteFile(data + L"vortex.deployment.textures.json", std::string(50, 'x'));
    WriteFile(data + L"textures\\__folder_managed_by_vortex", "");
    WriteFile(data + L"textures\\Vortex.Deployment.json.8fpd5e.tmp", std::string(10, 'x'));
    WriteFile(data + L"myvortex.deployment.json.bak", "keep");
    WriteFile(data + L"vortex.json", "keep");
    WriteFile(mod + L"textures\\b.dds", Dds(4, 4));
    WriteFile(mod + L"vortex.deployment.json", std::string(7, 'x'));
    WriteFile(root + L"plugins.txt", "");

    std::string err;
    std::vector<std::string> phases;
    skqe::AssetOptions a;
    a.out = root + L"a.db";
    a.data = data;
    a.staging = root + L"stage";
    a.loadOrderFile = root + L"plugins.txt";
    a.quiet = true;
    a.phaseLog = &phases;
    CHECK(skqe::BuildAssets(a, &err) == 0);
    const char* kVortex = "SELECT count(*) FROM paths WHERE lower(name) LIKE 'vortex.deployment%' "
                          "OR lower(name) = '__folder_managed_by_vortex'";
    CHECK(Count(a.out, kVortex) == 0);
    CHECK(Count(a.out, "SELECT count(*) FROM files") == 4);  // a.dds, b.dds and the two look-alike names
    CHECK(Count(a.out, "SELECT count(*) FROM paths WHERE name IN ('myvortex.deployment.json.bak','vortex.json')") == 2);
    bool reported = false;
    for (const auto& l : phases)
        if (l.find("skipped vortex bookkeeping: 5 files (0.0 MB)") != std::string::npos) reported = true;
    if (!reported) {
        fprintf(stderr, "vortexskip: no count line; phases:\n");
        for (const auto& l : phases) fprintf(stderr, "  %s\n", l.c_str());
    }
    CHECK(reported);

    // A sync never adds them either, and still adds a real new file.
    WriteFile(data + L"vortex.deployment.meshes.json", std::string(20, 'x'));
    WriteFile(data + L"textures\\new.dds", Dds(8, 8));
    skqe::AssetSyncOptions so;
    so.db = a.out;
    so.quiet = true;
    so.threads = 2;
    skqe::AssetSyncResult sr;
    so.result = &sr;
    CHECK(skqe::SyncAssets(so, &err) == 0);
    if (Count(a.out, "SELECT count(*) FROM paths WHERE name = 'new.dds'") != 1)
        fprintf(stderr, "vortexskip: sync added %lld changed %lld removed %lld rebuilt %d %s; err=%s\n", (long long)sr.added,
                (long long)sr.changed, (long long)sr.removed, sr.rebuilt ? 1 : 0, sr.reason.c_str(), err.c_str());
    CHECK(Count(a.out, kVortex) == 0);
    CHECK(Count(a.out, "SELECT count(*) FROM paths WHERE name = 'new.dds'") == 1);
    CHECK(Count(a.out, "SELECT count(*) FROM files") == 5);
    std::filesystem::remove_all(dir, ec);
}

}  // namespace vortexskip
