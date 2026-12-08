// skqe-w navmesh-report and navmesh-world: the navmesh scans (src/edit/nav_report.h, nav_scan.h). Included in skqeedit.cpp.

// Loads the catalog the way check does.
bool LoadCatalogOnly(skqe::PatternCatalog* cat) {
    std::string text, err;
    if (!ReadFileText(ExeFolder() + L"patterns.json", &text) || !cat->Load(text, &err)) {
        fprintf(stderr, "data files: %s\n", err.c_str());
        return false;
    }
    return true;
}

// navmesh-report <plugin|folder>... --out <folder> [--data <folder>]... [--list <file>] [--shard i/n] [--no-overlap] [--no-rules] [--cap N]
// One folder of tables for all the plugins: what their navmeshes hold that is unusual (see nav_report.h). Masters are looked
// for in the --data folders, then in the folders of the plugins named.
int CmdNavReport(const std::vector<std::wstring>& args) {
    std::vector<std::wstring> files, dirs;
    std::wstring out;
    skqe::edit::navreport::Config cfg;
    int shard = 0, shards = 1;
    bool verbose = false;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& a = args[i];
        if (a == L"--out" && i + 1 < args.size()) out = args[++i];
        else if (a == L"--data" && i + 1 < args.size()) dirs.push_back(args[++i]);
        else if (a == L"--list" && i + 1 < args.size()) {
            std::ifstream f(skqe::platform::FsPath(args[++i]));
            std::string line;
            while (std::getline(f, line)) {
                while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
                if (!line.empty()) files.push_back(Widen(line));
            }
        } else if (a == L"--shard" && i + 1 < args.size()) {
            const std::wstring v = args[++i];
            const size_t s = v.find(L'/');
            if (s == std::wstring::npos) return 2;
            shard = std::stoi(v.substr(0, s)), shards = std::stoi(v.substr(s + 1));
        } else if (a == L"--verbose") verbose = true;
        else if (a == L"--no-overlap") cfg.overlap = false;
        else if (a == L"--no-rules") cfg.rules = false;
        else if (a == L"--cap" && i + 1 < args.size()) cfg.findingCap = static_cast<size_t>(std::stoul(args[++i]));
        else Collect(a, &files);
    }
    if (files.empty() || out.empty() || shards < 1 || shard < 0 || shard >= shards) {
        fprintf(stderr, "usage: skqe-w navmesh-report <plugin|folder|--list file>... --out <folder> [--data <folder>]... [--shard i/n] [--no-overlap] [--no-rules] [--cap N]\n");
        return 2;
    }
    if (!GuardedOutputFolder("navmesh-report --out", out)) return 2;
    cfg.outDir = out;
    skqe::PatternCatalog cat;
    if (!LoadCatalogOnly(&cat)) return 2;
    std::sort(files.begin(), files.end());
    // Without --data there is no fixed folder: every plugin finds its masters in its own folder only (never in the folder of the first plugin listed).
    skqe::edit::navscan::NavCache cache(cat, dirs);
    skqe::edit::navreport::Report report(cache, cfg);
    if (!report.ok()) {
        fprintf(stderr, "%s\n", report.error().c_str());
        return 2;
    }
    size_t done = 0, failed = 0, mine = 0;
    const auto t0 = std::chrono::steady_clock::now();
    for (size_t i = 0; i < files.size(); ++i) {
        if (static_cast<int>(i % shards) != shard) continue;
        ++mine;
        if (verbose) fprintf(stderr, "[%zu] %ls\n", i, PW(files[i])), fflush(stderr);
        std::string why;
        const auto t1 = std::chrono::steady_clock::now();
        if (!report.AddPlugin(files[i], &why)) {
            ++failed;
            fprintf(stderr, "%ls: %s\n", PW(files[i]), PW(why));
        } else {
            ++done;
        }
        const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t1).count();
        if (s > 5.0) fprintf(stderr, "%ls took %.1f s\n", PW(fs::path(files[i]).filename()), s);
        if (mine % 100 == 0) fprintf(stderr, "%zu plugins done (%.0f s)\n", mine, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    }
    report.Finish();
    printf("navmesh-report: %zu plugin(s) read, %zu not, tables in %ls\n", done, failed, PW(out));
    return failed && !done ? 1 : 0;
}

// navmesh-world --plugins <file with one plugin path per line, in load order> [--member N | --all] --csv <file> [--mirrors] [--rule ID,..]
// The checks of one load order plugins, judged against the winners of the whole list (not only the masters; the road path rules C-NAVM-050 to 054 are the
// exception: each plugin's own NAVI against it and its masters): the findings of the last plugin (default), of plugin number N (0 is the first), or of every
// plugin, one row each.
int CmdNavWorld(const std::vector<std::wstring>& args) {
    std::wstring list, csvPath;
    long member = -1;
    bool all = false, mirrors = false, flip = false;
    std::set<std::string> only;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& a = args[i];
        if (a == L"--plugins" && i + 1 < args.size()) list = args[++i];
        else if (a == L"--csv" && i + 1 < args.size()) csvPath = args[++i];
        else if (a == L"--member" && i + 1 < args.size()) member = std::stol(args[++i]);
        else if (a == L"--all") all = true;
        else if (a == L"--mirrors") mirrors = true;
        else if (a == L"--flip") flip = true;
        else if (a == L"--rule" && i + 1 < args.size()) {
            const std::string v = Narrow(args[++i]);
            size_t p = 0;
            while (p <= v.size()) {
                size_t c = v.find(',', p);
                if (c == std::string::npos) c = v.size();
                if (c > p) only.insert(v.substr(p, c - p));
                p = c + 1;
            }
        }
    }
    if (list.empty() || csvPath.empty()) {
        fprintf(stderr, "usage: skqe-w navmesh-world --plugins <list file> --csv <out.csv> [--member N | --all] [--mirrors] [--flip] [--rule ID,..]\n");
        return 2;
    }
    if (!GuardedOutput("navmesh-world --csv", csvPath)) return 2;
    skqe::PatternCatalog cat;
    if (!LoadCatalogOnly(&cat)) return 2;
    std::vector<std::wstring> paths, dirs;
    {
        std::ifstream f(skqe::platform::FsPath(list));
        std::string line;
        while (std::getline(f, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (!line.empty()) paths.push_back(Widen(line));
        }
    }
    for (const auto& p : paths) {
        const std::wstring d = fs::path(p).parent_path().wstring();
        if (std::find(dirs.begin(), dirs.end(), d) == dirs.end()) dirs.push_back(d);
    }
    skqe::edit::navscan::NavCache cache(cat, dirs);
    std::vector<skqe::edit::navscan::NavCache::Loaded*> members;
    for (const auto& p : paths) {
        std::string why;
        auto* l = cache.Open(p, &why);
        if (!l) {
            fprintf(stderr, "%ls: %s\n", PW(p), PW(why));
            return 1;
        }
        members.push_back(l);
    }
    if (members.empty()) return 2;
    skqe::edit::navscan::NavWorld world(cache, members);
    if (!world.ambiguity().empty()) {
        fprintf(stderr, "navmesh-world: %s\n", world.ambiguity().c_str());
        return 1;
    }
    skqe::edit::navscan::Options opt;
    opt.keepMirrors = mirrors;
    opt.simulateSaveFlip = flip;
    opt.enabled = [&](const std::string& id) { return only.empty() || only.count(id) != 0; };
    FILE* csv = nullptr;
    if (!(csv = skqe::platform::OpenFile(std::filesystem::path(csvPath), "wb"))) {
        fprintf(stderr, "cannot write %ls\n", PW(csvPath));
        return 2;
    }
    fputs("plugin,rule,navmesh,cell,triangle,edge,triangle2,edge2,other,mirror,what\n", csv);
    size_t rows = 0;
    for (size_t idx = 0; idx < members.size(); ++idx) {
        if (!all && idx != (member >= 0 ? static_cast<size_t>(member) : members.size() - 1)) continue;
        std::vector<skqe::edit::navscan::Finding> fs2;
        if (const std::string np = world.PathsNotJudged(idx); !np.empty() && (only.empty() || only.count("C-NAVM-050") || only.count("C-NAVM-051") || only.count("C-NAVM-052") ||
                                                                          only.count("C-NAVM-053") || only.count("C-NAVM-054")))
            printf("navmesh-world: %s: the road path rules (C-NAVM-050 to 054) were not judged: %s\n", Narrow(fs::path(paths[idx]).filename().wstring()).c_str(), np.c_str());
        world.CheckMember(idx, opt, &fs2);
        for (const auto& f : fs2) {
            fprintf(csv, "%s,%s,%s,%s,%lld,%lld,%lld,%lld,%s,%d,%s\n", CsvField(f.plugin).c_str(), f.rule.c_str(), f.nav.c_str(), CsvField(f.cell).c_str(), static_cast<long long>(f.tri),
                    static_cast<long long>(f.edge), static_cast<long long>(f.tri2), static_cast<long long>(f.edge2), CsvField(f.other).c_str(), f.mirror ? 1 : 0, CsvField(f.what).c_str());
            ++rows;
        }
    }
    fclose(csv);
    printf("navmesh-world: %zu plugin(s), %zu finding(s) written to %ls\n", members.size(), rows, PW(csvPath));
    return 0;
}
