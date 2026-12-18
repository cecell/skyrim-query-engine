// skqe-w patch-decisions: per field of every override record of patch-like plugins, what the patch's author decided
// (src/patch_decisions.h). Included in skqeedit.cpp.

// patch-decisions <plugin|folder>... [--list file] --data <Data> [--load-order plugins.txt] [--ccc Skyrim.ccc] --db out.db [--csv-dir dir]
//                 [--slice name] [--all] [--threads N] [--shard i/n] [--max-value-bytes N] [--append]
int CmdPatchDecisions(const std::vector<std::wstring>& args) {
    std::vector<std::wstring> files, dirs;
    std::wstring dbPath, csvDir, loadOrder, ccc;
    std::string slice, cmdLine = "skqe-w patch-decisions";
    bool all = false, append = false;
    int shard = 0, shards = 1;
    unsigned threads = 0;
    skqe::decisions::RunOptions ro;
    for (const auto& a : args) cmdLine += " " + Narrow(a);
    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& a = args[i];
        const bool more = i + 1 < args.size();
        if (a == L"--db" && more) dbPath = args[++i];
        else if (a == L"--csv-dir" && more) csvDir = args[++i];
        else if (a == L"--data" && more) dirs.push_back(args[++i]);
        else if (a == L"--load-order" && more) loadOrder = args[++i];
        else if (a == L"--ccc" && more) ccc = args[++i];
        else if (a == L"--slice" && more) slice = Narrow(args[++i]);
        else if (a == L"--threads" && more) threads = static_cast<unsigned>(skqe::platform::WToI(args[++i].c_str()));
        else if (a == L"--max-value-bytes" && more) ro.scan.maxValueBytes = static_cast<size_t>(std::max(16, skqe::platform::WToI(args[++i].c_str())));
        else if (a == L"--all") all = true;
        else if (a == L"--append") append = true;
        else if (a == L"--list" && more) {
            std::string lerr;
            if (!skqe::profile::ReadPluginList(args[++i], &files, &lerr)) {
                fprintf(stderr, "patch-decisions: %s\n", lerr.c_str());
                return 2;
            }
        } else if (a == L"--shard" && more) {
            const std::wstring v = args[++i];
            const size_t s = v.find(L'/');
            if (s == std::wstring::npos) {
                fprintf(stderr, "patch-decisions: --shard i/n with 0 <= i < n\n");
                return 2;
            }
            shard = skqe::platform::WToI(v.substr(0, s).c_str()), shards = skqe::platform::WToI(v.substr(s + 1).c_str());
        } else if (a.rfind(L"--", 0) == 0) {
            fprintf(stderr, "patch-decisions: unknown option %ls\n", PW(a));
            return 2;
        } else Collect(a, &files);
    }
    if (shards < 1 || shard < 0 || shard >= shards) {
        fprintf(stderr, "patch-decisions: --shard i/n with 0 <= i < n\n");
        return 2;
    }
    if (!loadOrder.empty()) {
        if (dirs.empty()) {
            fprintf(stderr, "patch-decisions: --load-order needs --data (the folder the plugins are in)\n");
            return 2;
        }
        std::string err;
        skqe::BuildOptions bo;
        bo.data = dirs[0];
        bo.loadOrderFile = loadOrder;
        const std::vector<std::string> ordered = skqe::LoadOrder(bo, nullptr, &err);
        if (!err.empty()) {
            fprintf(stderr, "patch-decisions: %s\n", err.c_str());
            return 2;
        }
        ro.scan.loadOrder = ordered;
        if (files.empty())
            for (const auto& n : ordered) files.push_back((fs::path(dirs[0]) / Widen(n)).wstring());
    }
    if (files.empty() || dbPath.empty()) {
        fprintf(stderr, "usage: skqe-w patch-decisions <plugin|folder>... [--list file] --data <Data> [--load-order plugins.txt] [--ccc <Skyrim.ccc>] --db <out.db>\n"
                        "                        [--csv-dir <folder>] [--slice name] [--all] [--threads N] [--shard i/n] [--max-value-bytes N] [--append]\n");
        return 2;
    }
    if (!GuardedOutput("patch-decisions --db", dbPath) || !GuardedOutputFolder("patch-decisions --csv-dir", csvDir)) return 2;
    // The summary tables are checked now, before the scan and the database are written.
    if (!csvDir.empty()) {
        std::string refused;
        if (!skqe::decisions::CanWriteSummaries(csvDir, &refused)) {
            fprintf(stderr, "patch-decisions --csv-dir: refused: %s; nothing was written\n", refused.c_str());
            return 2;
        }
    }
    skqe::PatternCatalog cat;
    if (!LoadCatalogOnly(&cat)) return 2;
    std::vector<std::wstring> mine;
    for (size_t i = 0; i < files.size(); ++i)
        if (static_cast<int>(i % static_cast<size_t>(shards)) == shard) mine.push_back(files[i]);
    ro.scan.dataDirs = dirs;
    ro.scan.all = all;
    ro.db = dbPath;
    ro.append = append;
    ro.slice = slice;
    ro.threads = threads;
    ro.commandLine = cmdLine;
    if (ccc.empty() && !dirs.empty()) {
        const fs::path guess = fs::path(dirs[0]).parent_path() / L"Skyrim.ccc";
        std::error_code ec;
        if (fs::exists(guess, ec)) ccc = guess.wstring();
    }
    ro.scan.cccPath = ccc;  // the Creation Club plugins it lists count as Bethesda plugins, with the 80 named in data/bethesda_plugins.txt
    skqe::decisions::RunResult rr;
    const auto t0 = std::chrono::steady_clock::now();
    const bool ok = skqe::decisions::RunScan(cat, ro, mine, &rr);
    for (const auto& e : rr.errors) fprintf(stderr, "%s\n", e.c_str());
    for (const auto& a : rr.ambiguous) fprintf(stderr, "ambiguous master: %s\n", a.c_str());
    if (!ok) {
        fprintf(stderr, "patch-decisions: %s\n", rr.error.c_str());
        return 2;
    }
    printf("patch-decisions: %zu plugin(s) scanned (%llu override records, %llu field rows), %zu skipped, %zu not subjects, %zu not read, %.0f s, database %ls\n",
           rr.scanned, static_cast<unsigned long long>(rr.records), static_cast<unsigned long long>(rr.fields), rr.skipped, rr.notSubject, rr.failed,
           std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), PW(dbPath));
    if (!csvDir.empty()) {
        std::string err;
        if (!skqe::decisions::WriteSummaries(dbPath, csvDir, &err)) {
            fprintf(stderr, "patch-decisions: %s\n", err.c_str());
            return 2;
        }
        printf("patch-decisions: summaries in %ls\n", PW(csvDir));
    }
    return rr.failed && !rr.scanned ? 1 : 0;
}
