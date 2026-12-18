// skqe-w check-assets: asset files Skyrim SE cannot use, on four tiers (included by skqeedit.cpp).

const char* const kCheckAssetsUsage =
    "usage: skqe-w check-assets <folder | file.nif|.hkx|.dds|.pex | archive.bsa | plugin>... [--data <Data folder>]\n"
    "       [--tier 2-4] [--strict] [--json] [--csv <file>] [--summary] [--threads N]\n"
    "       skqe-w check-assets --plugin-db <x_plugin.db> --assets-db <x_assets.db> [--loaded proven|possible|all]\n"
    "       [--tier 2-4] [--strict] [--json] [--csv <file>] [--summary] [--threads N]\n"
    "       skqe-w check-assets --build [--data <Data folder>] [--load-order <plugins.txt>] [--out-dir <folder>] [--loaded ..] [--tier ..]\n"
    "       skqe-w check-assets --list-checks [--json]\n";

void ListAssetChecks(bool json) {
    using skqe::Value;
    if (json) {
        Value list = Value::List();
        for (const auto& r : skqe::assets::AssetRules()) {
            Value m = Value::Map();
            m.Set("id", Value::Str(r.id));
            m.Set("tier", Value::Int(r.tier));
            m.Set("type", Value::Str(r.type));
            m.Set("what", Value::Str(r.what));
            m.Set("why", Value::Str(r.why));
            list.Items().push_back(std::move(m));
        }
        std::string text;
        skqe::WriteJson(list, &text);
        puts(text.c_str());
        return;
    }
    for (const auto& r : skqe::assets::AssetRules())
        printf("%s  tier %d %-8s  %s\n    %s\n", r.id, r.tier, skqe::checks::TierName(r.tier), r.what, r.why);
}

std::string AssetReportJson(const skqe::assets::AssetCheckReport& rep, skqe::checks::TierSet tiers, bool summary, double seconds) {
    using skqe::Value;
    auto num = [](uint64_t v) { return Value::Int(static_cast<int64_t>(v)); };
    Value top = Value::Map();
    top.Set("mode", Value::Str("files"));
    top.Set("tiers", Value::Str(skqe::checks::TierSetText(tiers)));
    Value checked = Value::Map();
    checked.Set("nif", num(rep.nif));
    checked.Set("hkx", num(rep.hkx));
    checked.Set("dds", num(rep.dds));
    checked.Set("pex", num(rep.pex));
    checked.Set("loose_files", num(rep.looseFiles));
    checked.Set("archives", num(rep.archives));
    top.Set("checked", std::move(checked));
    top.Set("seconds", Value::Float(static_cast<int64_t>(seconds * 100) / 100.0));
    Value counts = Value::List();
    const auto& rules = skqe::assets::AssetRules();
    for (size_t i = 0; i < rules.size() && i < rep.counts.size(); ++i) {
        if (!rep.counts[i]) continue;
        Value m = Value::Map();
        m.Set("id", Value::Str(rules[i].id));
        m.Set("tier", Value::Int(rules[i].tier));
        m.Set("files", num(rep.counts[i]));
        m.Set("shown", Value::Bool(skqe::checks::HasTier(tiers, rules[i].tier)));
        m.Set("what", Value::Str(rules[i].what));
        counts.Items().push_back(std::move(m));
    }
    top.Set("counts", std::move(counts));
    if (!summary) {
        Value list = Value::List();
        for (const auto& f : rep.findings) {
            Value m = Value::Map();
            m.Set("id", Value::Str(f.rule->id));
            m.Set("tier", Value::Int(f.rule->tier));
            m.Set("tier_name", Value::Str(skqe::checks::TierName(f.rule->tier)));
            m.Set("file", Value::Str(f.file));
            if (!f.entry.empty()) m.Set("entry", Value::Str(f.entry));
            m.Set("detail", Value::Str(f.detail));
            m.Set("loaded", Value::Str("unknown"));  // (no load order here: nothing says whether the game loads it)
            list.Items().push_back(std::move(m));
        }
        top.Set("findings", std::move(list));
    }
    Value errors = Value::List();
    for (const auto& e : rep.errors) errors.Items().push_back(Value::Str(e));
    top.Set("errors", std::move(errors));
    Value notes = Value::List();
    for (const auto& e : rep.notes) notes.Items().push_back(Value::Str(e));
    top.Set("notes", std::move(notes));
    std::string text;
    skqe::WriteJson(top, &text);
    return text;
}

// ---- database mode: the files the game provably loads ----

std::string LoadedReportJson(const skqe::assets::LoadedReport& rep, const skqe::assets::LoadedOptions& opt, bool summary, double seconds) {
    using skqe::Value;
    using skqe::assets::Loaded;
    auto num = [](uint64_t v) { return Value::Int(static_cast<int64_t>(v)); };
    const auto& rules = skqe::assets::AssetRules();
    Value top = Value::Map();
    top.Set("mode", Value::Str("database"));
    top.Set("tiers", Value::Str(skqe::checks::TierSetText(opt.tiers)));
    top.Set("loaded_filter", Value::Str(opt.show == skqe::assets::LoadedFilter::Proven ? "proven" : opt.show == skqe::assets::LoadedFilter::Possible ? "possible" : "all"));
    top.Set("plugin_db", Value::Str(rep.pluginDb));
    top.Set("assets_db", Value::Str(rep.assetsDb));
    top.Set("data_dir", Value::Str(rep.dataDir));
    top.Set("seconds", Value::Float(static_cast<int64_t>(seconds * 100) / 100.0));
    top.Set("peak_megabytes", Value::Float(static_cast<int64_t>(rep.peakMegabytes * 10) / 10.0));
    Value checked = Value::Map();
    checked.Set("nif", num(rep.checked[0]));
    checked.Set("hkx", num(rep.checked[1]));
    checked.Set("dds", num(rep.checked[2]));
    checked.Set("pex", num(rep.checkedScripts));
    checked.Set("script_form_calls", num(rep.scriptCalls));
    checked.Set("read_again", num(rep.reread));
    top.Set("checked", std::move(checked));
    Value used = Value::Map();
    used.Set("winning_forms", num(rep.winnerForms));
    used.Set("root_forms", num(rep.rootForms));
    used.Set("used_forms", num(rep.usedForms));
    used.Set("references", num(rep.edges));
    used.Set("script_fetched_forms", num(rep.scriptExact));
    used.Set("script_possible_forms", num(rep.scriptPossibleRoots));
    used.Set("script_lookups_without_owner", num(rep.scriptUnresolved));
    used.Set("file_nodes", num(rep.fileNodes));
    used.Set("file_edges", num(rep.fileEdges));
    used.Set("seconds_used_set", Value::Float(static_cast<int64_t>(rep.secondsUsed * 100) / 100.0));
    used.Set("seconds_file_graph", Value::Float(static_cast<int64_t>(rep.secondsFiles * 100) / 100.0));
    used.Set("seconds_checks", Value::Float(static_cast<int64_t>(rep.secondsChecks * 100) / 100.0));
    top.Set("graph", std::move(used));
    Value levels = Value::Map();
    for (int l = 0; l < 6; ++l) levels.Set(skqe::assets::LoadedName(static_cast<Loaded>(l)), num(rep.perLevel[l]));
    top.Set("levels", std::move(levels));
    Value counts = Value::List();
    for (size_t i = 0; i < rules.size() && i < rep.counts.size(); ++i) {
        if (!rep.counts[i]) continue;
        Value m = Value::Map();
        m.Set("id", Value::Str(rules[i].id));
        m.Set("tier", Value::Int(rules[i].tier));
        m.Set("files", num(rep.counts[i]));
        m.Set("what", Value::Str(rules[i].what));
        Value by = Value::Map();
        if (i < rep.byRuleLevel.size())
            for (int l = 0; l < 6; ++l)
                if (rep.byRuleLevel[i][l]) by.Set(skqe::assets::LoadedName(static_cast<Loaded>(l)), num(rep.byRuleLevel[i][l]));
        m.Set("levels", std::move(by));
        counts.Items().push_back(std::move(m));
    }
    top.Set("counts", std::move(counts));
    if (!summary) {
        Value list = Value::List();
        for (const auto& f : rep.findings) {
            Value m = Value::Map();
            m.Set("id", Value::Str(f.rule->id));
            m.Set("tier", Value::Int(f.tier));
            m.Set("tier_name", Value::Str(skqe::checks::TierName(f.tier)));
            m.Set("rule_tier", Value::Int(f.rule->tier));
            m.Set("file", Value::Str(f.file));
            if (!f.entry.empty()) m.Set("entry", Value::Str(f.entry));
            m.Set("path", Value::Str(f.path));
            m.Set("detail", Value::Str(f.detail));
            m.Set("loaded", Value::Str(skqe::assets::LoadedName(f.loaded)));
            m.Set("via", Value::Str(f.via));
            m.Set("records", Value::Int(f.records));
            m.Set("records_capped", Value::Bool(f.recordsCapped));
            list.Items().push_back(std::move(m));
        }
        top.Set("findings", std::move(list));
    }
    Value errors = Value::List();
    for (const auto& e : rep.errors) errors.Items().push_back(Value::Str(e));
    top.Set("errors", std::move(errors));
    Value notes = Value::List();
    for (const auto& e : rep.notes) notes.Items().push_back(Value::Str(e));
    top.Set("notes", std::move(notes));
    std::string text;
    skqe::WriteJson(top, &text);
    return text;
}

void LoadedProgress(const std::string& line) { fprintf(stderr, "check-assets: %s\n", line.c_str()); }

// Builds the pair of databases a load order needs, with one stamp: the settings' Data folder and load order unless given.
bool BuildPair(const std::wstring& data, const std::wstring& loadOrder, const std::wstring& outDir, const std::wstring& csvPath, int threads,
               std::wstring* pluginDb, std::wstring* assetsDb) {
    std::string err;
    std::string stamp;
    if (!skqe::ResolveStamp("", &stamp, &err)) {
        fprintf(stderr, "check-assets --build: %s\n", err.c_str());
        return false;
    }
    std::wstring dir = outDir.empty() ? skqe::platform::FromUtf8(skqe::GetSetting("output.dir")) : outDir;
    if (dir.empty()) {
        fprintf(stderr, "check-assets --build: give --out-dir <folder> (or set the output folder: skqe settings set output.dir <folder>)\n");
        return false;
    }
    std::wstring dataDir = data.empty() ? skqe::platform::FromUtf8(skqe::GetSetting("build.data")) : data;
    std::wstring order = loadOrder.empty() ? skqe::platform::FromUtf8(skqe::GetSetting("build.load_order")) : loadOrder;
    if (dataDir.empty()) {
        fprintf(stderr, "check-assets --build: give --data <Data folder> (or set it: skqe settings set build.data <folder>)\n");
        return false;
    }
    if (!GuardedOutputFolder("check-assets --out-dir", dir)) return false;
    // The Data folder itself is never written, whether or not a game folder sits above it (a copied or test Data has no exe).
    if (eslify::InsideOrSame(fs::path(dir), fs::path(dataDir))) {
        fprintf(stderr, "check-assets --build: --out-dir %ls is inside the Data folder (%ls), which is never written\n", PW(dir), PW(dataDir));
        return false;
    }
    if (!csvPath.empty() && eslify::InsideOrSame(fs::path(csvPath), fs::path(dataDir))) {
        fprintf(stderr, "check-assets --csv %ls: refused: it is inside the Data folder (%ls), which is never written\n", PW(csvPath), PW(dataDir));
        return false;
    }
    bool standard = false;
    if (!skqe::ResolveOutPath(std::wstring(), dir, "plugin", stamp, "", pluginDb, &standard, &err) || !skqe::ResolveOutPath(std::wstring(), dir, "assets", stamp, "", assetsDb, &standard, &err)) {
        fprintf(stderr, "check-assets --build: %s\n", err.c_str());
        return false;
    }
    skqe::BuildOptions b;
    b.out = *pluginDb;
    b.data = dataDir;
    b.loadOrderFile = order;
    b.threads = threads;
    b.early = false;
    b.stamp = stamp;
    fprintf(stderr, "check-assets --build: building %ls\n", PW(*pluginDb));
    if (skqe::BuildDb(b, &err) != 0) {
        fprintf(stderr, "check-assets --build: build-db failed: %s\n", err.c_str());
        return false;
    }
    skqe::AssetOptions a;
    a.out = *assetsDb;
    a.data = dataDir;
    a.loadOrderFile = order;
    a.threads = threads;
    a.stamp = stamp;
    fprintf(stderr, "check-assets --build: building %ls\n", PW(*assetsDb));
    if (skqe::BuildAssets(a, &err) != 0) {
        fprintf(stderr, "check-assets --build: build-assets failed: %s\n", err.c_str());
        return false;
    }
    return true;
}

int CmdCheckAssetsLoaded(skqe::assets::LoadedOptions opt, const std::wstring& csvPath, bool json, bool summary, bool strict) {
    using skqe::assets::Loaded;
    const auto start = std::chrono::steady_clock::now();
    skqe::assets::LoadedReport rep;
    std::string err;
    opt.progress = LoadedProgress;
    // The report file never goes into the Data folder the pair was built from: refused before anything is read or written (one meta read).
    if (!csvPath.empty()) {
        const std::string dataDir = skqe::assets::PairDataDir(opt.pluginDb, opt.assetsDb);
        if (!dataDir.empty() && eslify::InsideOrSame(fs::path(csvPath), fs::path(skqe::platform::FromUtf8(dataDir)))) {
            fprintf(stderr, "check-assets --csv %ls: refused: it is inside the Data folder the databases were built from (%s), which is never written\n", PW(csvPath),
                    dataDir.c_str());
            return 2;
        }
    }
    if (!skqe::assets::CheckAssetsLoaded(opt, &rep, &err)) {
        fprintf(stderr, "check-assets: %s\n", err.c_str());
        return 2;
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    if (!csvPath.empty()) {
        FILE* csv = skqe::platform::OpenFile(skqe::platform::LongFsPath(csvPath), "wb");
        if (!csv) {
            fprintf(stderr, "cannot write %ls\n", PW(csvPath));
            return 2;
        }
        fputs("tier,id,file,entry,detail,what,loaded,via,records\n", csv);
        for (const auto& f : rep.findings)
            fprintf(csv, "%d,%s,%s,%s,%s,%s,%s,%s,%s%" PRId64 "\n", f.tier, f.rule->id, CsvField(f.file).c_str(), CsvField(f.entry).c_str(), CsvField(f.detail).c_str(),
                    CsvField(f.rule->what).c_str(), skqe::assets::LoadedName(f.loaded), CsvField(f.via).c_str(), f.recordsCapped ? ">=" : "", f.records);
        const bool bad = ferror(csv) != 0;
        if (fclose(csv) != 0 || bad) {
            fprintf(stderr, "cannot write %ls\n", PW(csvPath));
            return 2;
        }
    }
    // A finding fails the run only when the game provably loads the file.
    bool failing = false;
    for (const auto& f : rep.findings) failing = failing || (f.loaded == Loaded::Proven && (f.tier == 4 || (strict && f.tier == 3)));
    if (json) {
        puts(LoadedReportJson(rep, opt, summary, seconds).c_str());
    } else {
        const auto& rules = skqe::assets::AssetRules();
        if (!summary) {
            // One header per check: the findings come sorted by their effective tier first, so a check with proven (its own tier) and
            // not-proven (tier 1) findings would otherwise get two headers. Group them by check, highest check tier first.
            std::vector<const skqe::assets::LoadedFinding*> ordered;
            for (const auto& f : rep.findings) ordered.push_back(&f);
            std::stable_sort(ordered.begin(), ordered.end(), [](const skqe::assets::LoadedFinding* a, const skqe::assets::LoadedFinding* b) {
                if (a->rule->tier != b->rule->tier) return a->rule->tier > b->rule->tier;
                return a->rule < b->rule;
            });
            const skqe::assets::AssetRule* last = nullptr;
            for (const auto* fp : ordered) {
                const auto& f = *fp;
                if (f.rule != last) {
                    last = f.rule;
                    printf("tier %d %s  %s  %s (%" PRIu64 ")\n    %s\n", f.rule->tier, skqe::checks::TierName(f.rule->tier), last->id, last->what,
                           rep.counts[static_cast<size_t>(last - rules.data())], last->why);
                }
                printf("  %s%s%s: %s\n", f.file.c_str(), f.entry.empty() ? "" : ":", f.entry.c_str(), f.detail.c_str());
                printf("      loaded: %s%s, %s%" PRId64 " record(s)%s\n", skqe::assets::LoadedName(f.loaded), f.loaded == Loaded::PossibleScript ? " (a script may fetch it)" : "",
                       f.recordsCapped ? "at least " : "", f.records, f.tier != f.rule->tier ? ", counted as tier 1: not proven loaded" : "");
                if (!f.via.empty()) printf("      via: %s\n", f.via.c_str());
            }
        }
        printf("checked %" PRIu64 " nif, %" PRIu64 " hkx, %" PRIu64 " dds, %" PRIu64 " pex winning file(s) in %.1f s (used set %.1f s, file graph %.1f s, checks %.1f s; %" PRIu64
               " read again; peak %.0f MB)\n",
               rep.checked[0], rep.checked[1], rep.checked[2], rep.checkedScripts, seconds, rep.secondsUsed, rep.secondsFiles, rep.secondsChecks, rep.reread, rep.peakMegabytes);
        printf("used forms: %" PRIu64 " of %" PRIu64 " winning (%" PRIu64 " roots, %" PRIu64 " fetched by script literal, %" PRIu64 " possibly fetched)\n", rep.usedForms,
               rep.winnerForms, rep.rootForms, rep.scriptExact, rep.scriptPossibleRoots);
        uint64_t shown = 0, hiddenTier = 0, hiddenLevel = 0;
        for (size_t i = 0; i < rules.size() && i < rep.counts.size(); ++i) {
            if (!rep.counts[i]) continue;
            uint64_t inShown = 0;
            std::string by;
            for (int l = 0; l < 6; ++l) {
                const uint64_t n = i < rep.byRuleLevel.size() ? rep.byRuleLevel[i][l] : 0;
                if (!n) continue;
                by += std::string(by.empty() ? "" : ", ") + std::to_string(n) + " " + skqe::assets::LoadedName(static_cast<Loaded>(l));
            }
            for (const auto& f : rep.findings)
                if (f.rule == &rules[i]) ++inShown;
            shown += inShown;
            printf("  tier %d  %s  %8" PRIu64 "  %s  [%s]\n", rules[i].tier, rules[i].id, rep.counts[i], rules[i].what, by.c_str());
        }
        for (int l = 0; l < 6; ++l) {
            const Loaded lv = static_cast<Loaded>(l);
            const bool permitted = opt.show == skqe::assets::LoadedFilter::All || lv == Loaded::Proven ||
                                   (opt.show == skqe::assets::LoadedFilter::Possible && lv == Loaded::PossibleScript);
            (permitted ? hiddenTier : hiddenLevel) += rep.perLevel[l];
        }
        hiddenTier -= std::min(hiddenTier, shown);
        printf("findings shown: %" PRIu64 " (tiers %s, loaded: %s)", shown, skqe::checks::TierSetText(opt.tiers).c_str(),
               opt.show == skqe::assets::LoadedFilter::Proven ? "proven" : opt.show == skqe::assets::LoadedFilter::Possible ? "proven and possible" : "all");
        if (hiddenLevel) printf("; %" PRIu64 " not shown because the game does not provably load the file (--loaded possible | all)", hiddenLevel);
        if (hiddenTier) printf("; %" PRIu64 " more in other tiers (--tier 1-4)", hiddenTier);
        puts("");
        printf("by level, every tier:");
        for (int l = 0; l < 6; ++l) printf(" %s %" PRIu64 "%s", skqe::assets::LoadedName(static_cast<Loaded>(l)), rep.perLevel[l], l < 5 ? "," : "");
        puts("");
        for (const auto& n : rep.notes) printf("note: %s\n", n.c_str());
    }
    for (const auto& e : rep.errors) fprintf(stderr, "error: %s\n", e.c_str());
    if (failing) return 1;
    return rep.errors.empty() ? 0 : 2;
}

// Exit 0: nothing that fails. 1: a tier 4 finding is reported (with --strict a tier 3 one too; in database mode only a
// finding in a file the game provably loads counts). 2: usage, or something could not be read and nothing failed.
int CmdCheckAssets(const std::vector<std::wstring>& args) {
    skqe::assets::AssetCheckOptions opt;
    skqe::assets::LoadedOptions lopt;
    std::wstring csvPath, pluginDb, assetsDb, loadOrder, outDir;
    bool json = false, summary = false, strict = false, list = false, build = false, loadedGiven = false;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& a = args[i];
        if (a == L"--data" || a == L"--tier" || a == L"--csv" || a == L"--threads" || a == L"--plugin-db" || a == L"--assets-db" || a == L"--loaded" ||
            a == L"--load-order" || a == L"--out-dir") {
            if (i + 1 >= args.size() || args[i + 1].rfind(L"--", 0) == 0) {
                fprintf(stderr, "%ls needs a value\n", PW(a));
                return 2;
            }
            const std::wstring& v = args[++i];
            if (a == L"--data") opt.data = v;
            else if (a == L"--csv") csvPath = v;
            else if (a == L"--plugin-db") pluginDb = v;
            else if (a == L"--assets-db") assetsDb = v;
            else if (a == L"--load-order") loadOrder = v;
            else if (a == L"--out-dir") outDir = v;
            else if (a == L"--loaded") {
                loadedGiven = true;
                if (v == L"proven") lopt.show = skqe::assets::LoadedFilter::Proven;
                else if (v == L"possible") lopt.show = skqe::assets::LoadedFilter::Possible;
                else if (v == L"all") lopt.show = skqe::assets::LoadedFilter::All;
                else {
                    fprintf(stderr, "--loaded takes proven, possible or all\n");
                    return 2;
                }
            } else if (a == L"--tier") {
                std::string err;
                if (!skqe::checks::ParseTierFilter(Narrow(v), &opt.tiers, &err)) {
                    fprintf(stderr, "%s\n", err.c_str());
                    return 2;
                }
            } else {
                if (v.empty() || v.size() > 4 || v.find_first_not_of(L"0123456789") != std::wstring::npos) {
                    fprintf(stderr, "--threads needs a number\n");
                    return 2;
                }
                opt.threads = skqe::platform::WToI(v.c_str());
            }
        } else if (a == L"--json") json = true;
        else if (a == L"--summary") summary = true;
        else if (a == L"--strict") strict = true;
        else if (a == L"--list-checks") list = true;
        else if (a == L"--build") build = true;
        else if (a.rfind(L"--", 0) == 0) {
            fprintf(stderr, "unknown option %ls\n%s", PW(a), kCheckAssetsUsage);
            return 2;
        } else {
            opt.inputs.push_back(a);
        }
    }
    if (list) {
        ListAssetChecks(json);
        return 0;
    }
    const bool dbMode = !pluginDb.empty() || !assetsDb.empty() || build;
    if (dbMode) {
        if (!opt.inputs.empty()) {
            fprintf(stderr, "check-assets: give files or folders to check, or a database pair (--plugin-db and --assets-db, or --build), not both\n%s", kCheckAssetsUsage);
            return 2;
        }
        if (build && (!pluginDb.empty() || !assetsDb.empty())) {
            fprintf(stderr, "check-assets: --build makes the databases; it does not take --plugin-db or --assets-db\n");
            return 2;
        }
        if (!build && (pluginDb.empty() || assetsDb.empty())) {
            fprintf(stderr, "check-assets: --plugin-db and --assets-db go together (the plugin database and the assets database of one snapshot)\n");
            return 2;
        }
        if (!build && (!opt.data.empty() || !loadOrder.empty() || !outDir.empty())) {
            fprintf(stderr, "check-assets: --data, --load-order and --out-dir belong to --build; a database pair already holds them\n");
            return 2;
        }
    } else {
        if (loadedGiven) {
            fprintf(stderr, "check-assets: --loaded needs a load order: give --plugin-db and --assets-db (or --build)\n");
            return 2;
        }
        if (!loadOrder.empty() || !outDir.empty()) {
            fprintf(stderr, "check-assets: --load-order and --out-dir belong to --build\n");
            return 2;
        }
        if (opt.inputs.empty()) {
            fputs(kCheckAssetsUsage, stderr);
            return 2;
        }
    }
    // The report file is the only thing this command writes (besides the databases of --build): never in a game folder,
    // never under --data, never over a game file.
    if (!csvPath.empty()) {
        if (!GuardedOutput("check-assets --csv", csvPath)) return 2;
        if (!opt.data.empty() && eslify::InsideOrSame(fs::path(csvPath), fs::path(opt.data))) {
            fprintf(stderr, "check-assets --csv %ls: refused: it is inside --data (%ls), which is never written\n", PW(csvPath), PW(opt.data));
            return 2;
        }
        std::wstring e = fs::path(csvPath).extension().wstring();
        std::transform(e.begin(), e.end(), e.begin(), towlower);
        for (const wchar_t* game : {L".nif", L".hkx", L".dds", L".bsa", L".esp", L".esm", L".esl", L".db"}) {
            if (e == game) {
                fprintf(stderr, "check-assets --csv %ls: refused: that is the name of a game or database file; give a .csv\n", PW(csvPath));
                return 2;
            }
        }
        if (!GuardedReport("check-assets --csv", csvPath)) return 2;
    }
    if (dbMode) {
        lopt.tiers = opt.tiers;
        lopt.threads = opt.threads;
        if (build && !BuildPair(opt.data, loadOrder, outDir, csvPath, opt.threads, &pluginDb, &assetsDb)) return 2;
        lopt.pluginDb = pluginDb;
        lopt.assetsDb = assetsDb;
        return CmdCheckAssetsLoaded(lopt, csvPath, json, summary, strict);
    }
    const auto start = std::chrono::steady_clock::now();
    skqe::assets::AssetCheckReport rep;
    std::string err;
    if (!skqe::assets::CheckAssets(opt, &rep, &err)) {
        fprintf(stderr, "%s\n", err.c_str());
        return 2;
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    if (!csvPath.empty()) {
        FILE* csv = skqe::platform::OpenFile(skqe::platform::LongFsPath(csvPath), "wb");
        if (!csv) {
            fprintf(stderr, "cannot write %ls\n", PW(csvPath));
            return 2;
        }
        fputs("tier,id,file,entry,detail,what,loaded,via,records\n", csv);
        for (const auto& f : rep.findings)
            fprintf(csv, "%d,%s,%s,%s,%s,%s,unknown,,\n", f.rule->tier, f.rule->id, CsvField(f.file).c_str(), CsvField(f.entry).c_str(), CsvField(f.detail).c_str(),
                    CsvField(f.rule->what).c_str());
        const bool bad = ferror(csv) != 0;
        if (fclose(csv) != 0 || bad) {
            fprintf(stderr, "cannot write %ls\n", PW(csvPath));
            return 2;
        }
    }
    bool failing = false;
    for (const auto& f : rep.findings) failing = failing || f.rule->tier == 4 || (strict && f.rule->tier == 3);
    if (json) {
        puts(AssetReportJson(rep, opt.tiers, summary, seconds).c_str());
    } else {
        const auto& rules = skqe::assets::AssetRules();
        // The findings, under their check (they are sorted: highest tier first).
        if (!summary) {
            const skqe::assets::AssetRule* last = nullptr;
            for (const auto& f : rep.findings) {
                if (f.rule != last) {
                    last = f.rule;
                    printf("tier %d %s  %s  %s (%" PRIu64 ")\n    %s\n", last->tier, skqe::checks::TierName(last->tier), last->id, last->what,
                           rep.counts[static_cast<size_t>(last - rules.data())], last->why);
                }
                printf("  %s%s%s: %s\n", f.file.c_str(), f.entry.empty() ? "" : ":", f.entry.c_str(), f.detail.c_str());
            }
        }
        printf("checked %" PRIu64 " nif, %" PRIu64 " hkx, %" PRIu64 " dds, %" PRIu64 " pex (%" PRIu64 " loose file(s), %" PRIu64 " archive(s)) in %.1f s\n", rep.nif, rep.hkx,
               rep.dds, rep.pex, rep.looseFiles, rep.archives, seconds);
        uint64_t shown = 0, hidden = 0;
        for (size_t i = 0; i < rules.size() && i < rep.counts.size(); ++i) {
            if (!rep.counts[i]) continue;
            if (!skqe::checks::HasTier(opt.tiers, rules[i].tier)) {
                hidden += rep.counts[i];
                continue;
            }
            shown += rep.counts[i];
            printf("  tier %d  %s  %8" PRIu64 "  %s\n", rules[i].tier, rules[i].id, rep.counts[i], rules[i].what);
        }
        printf("findings in tiers %s: %" PRIu64, skqe::checks::TierSetText(opt.tiers).c_str(), shown);
        if (hidden) printf(" (%" PRIu64 " more in other tiers: --tier 1-4)", hidden);
        puts("");
        for (const auto& n : rep.notes) printf("note: %s\n", n.c_str());
    }
    for (const auto& e : rep.errors) fprintf(stderr, "error: %s\n", e.c_str());
    if (failing) return 1;
    return rep.errors.empty() ? 0 : 2;
}
