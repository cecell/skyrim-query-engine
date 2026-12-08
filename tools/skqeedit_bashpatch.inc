// skqe-w bashed-patch: a bashed patch predicted from the load order and the bash tags applied to each plugin, compared with a real one
// (src/bashed_patch.h). Read only. Included in skqeedit.cpp.

// bashed-patch compare --input <config.json> --patch <patch.esp> --data <folder> --out <folder> [--winner-only] [--no-carry-compression] [--threads N]
int CmdBashedPatch(const std::vector<std::wstring>& args) {
    std::wstring input, patch, data, out;
    bool winnerOnly = false, noCarry = false, mergersDev = false;
    unsigned threads = 0;
    if (args.empty() || args[0] != L"compare") {
        fprintf(stderr, "usage: skqe-w bashed-patch compare --input <config.json> --patch <patch.esp> --data <Data> --out <folder> [--winner-only] [--no-carry-compression] [--threads N]\n");
        return 2;
    }
    for (size_t i = 1; i < args.size(); ++i) {
        const std::wstring& a = args[i];
        const bool more = i + 1 < args.size();
        if (a == L"--input" && more) input = args[++i];
        else if (a == L"--patch" && more) patch = args[++i];
        else if (a == L"--data" && more) data = args[++i];
        else if (a == L"--out" && more) out = args[++i];
        else if (a == L"--threads" && more) threads = static_cast<unsigned>(skqe::platform::WToI(args[++i].c_str()));
        else if (a == L"--winner-only") winnerOnly = true;
        else if (a == L"--no-carry-compression") noCarry = true;
        else if (a == L"--mergers" && more) mergersDev = args[++i] == L"dev";
        else {
            fprintf(stderr, "bashed-patch: unknown option %ls\n", PW(a));
            return 2;
        }
    }
    if (input.empty() || patch.empty() || data.empty() || out.empty()) {
        fprintf(stderr, "bashed-patch compare: --input, --patch, --data and --out are required\n");
        return 2;
    }
    if (!GuardedOutputFolder("bashed-patch --out", out)) return 2;
    std::ifstream f(skqe::platform::FsPath(input), std::ios::binary);
    if (!f) {
        fprintf(stderr, "bashed-patch: cannot read %ls\n", PW(input));
        return 2;
    }
    const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    skqe::bashpatch::Config cfg;
    std::string err;
    if (!skqe::bashpatch::LoadConfigJson(text, &cfg, &err)) {
        fprintf(stderr, "bashed-patch: %s\n", err.c_str());
        return 2;
    }
    cfg.data = data;
    cfg.threads = threads;
    if (winnerOnly) cfg.winnerOnly = true;
    if (noCarry) cfg.carryCompression = false;
    if (mergersDev) cfg.mergers315 = false;
    skqe::PatternCatalog cat;
    if (!LoadCatalogOnly(&cat)) return 2;
    skqe::bashtags::Table table;
    if (!table.LoadData(&err)) {
        fprintf(stderr, "bashed-patch: %s\n", err.c_str());
        return 2;
    }
    if (cfg.mergers315 && !table.AppendData(L"bash_tags_wb315.csv", &err)) {
        fprintf(stderr, "bashed-patch: bash_tags_wb315.csv: %s\n", err.c_str());
        return 2;
    }
    table.SetWinnerOnly(cfg.winnerOnly);
    skqe::bashpatch::CompareResult res;
    const auto t0 = std::chrono::steady_clock::now();
    const bool ok = skqe::bashpatch::ComparePatch(cat, table, cfg, patch, out, &res);
    for (const auto& m : res.messages) fprintf(stderr, "%s\n", m.c_str());
    if (!ok) {
        fprintf(stderr, "bashed-patch: %s\n", res.error.c_str());
        return 1;
    }
    printf("patch records %zu (+%zu new in the patch), predicted %zu: in both %zu, only in the patch %zu, only predicted %zu; %.0f s; tables in %ls\n",
           res.patchRecords, res.patchNewRecords, res.predictedRecords, res.both, res.onlyPatch, res.onlyPredicted,
           std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), out.c_str());
    return 0;
}
