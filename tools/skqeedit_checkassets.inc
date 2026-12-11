// skqe-w check-assets: asset files Skyrim SE cannot use, on four tiers (included by skqeedit.cpp).

const char* const kCheckAssetsUsage =
    "usage: skqe-w check-assets <folder | file.nif|.hkx|.dds | archive.bsa | plugin>... [--data <Data folder>]\n"
    "       [--tier 2-4] [--strict] [--json] [--csv <file>] [--summary] [--threads N]\n"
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
    top.Set("tiers", Value::Str(skqe::checks::TierSetText(tiers)));
    Value checked = Value::Map();
    checked.Set("nif", num(rep.nif));
    checked.Set("hkx", num(rep.hkx));
    checked.Set("dds", num(rep.dds));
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

// Exit 0: nothing that fails. 1: a tier 4 finding is reported (with --strict a tier 3 one too). 2: usage, or something
// could not be read and nothing failed.
int CmdCheckAssets(const std::vector<std::wstring>& args) {
    skqe::assets::AssetCheckOptions opt;
    std::wstring csvPath;
    bool json = false, summary = false, strict = false, list = false;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& a = args[i];
        if (a == L"--data" || a == L"--tier" || a == L"--csv" || a == L"--threads") {
            if (i + 1 >= args.size() || args[i + 1].rfind(L"--", 0) == 0) {
                fprintf(stderr, "%ls needs a value\n", PW(a));
                return 2;
            }
            const std::wstring& v = args[++i];
            if (a == L"--data") opt.data = v;
            else if (a == L"--csv") csvPath = v;
            else if (a == L"--tier") {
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
    if (opt.inputs.empty()) {
        fputs(kCheckAssetsUsage, stderr);
        return 2;
    }
    // The report file is the only thing this command writes: never in a game folder, never under --data, never over a
    // game file.
    if (!csvPath.empty()) {
        if (!GuardedOutput("check-assets --csv", csvPath)) return 2;
        if (!opt.data.empty() && eslify::InsideOrSame(fs::path(csvPath), fs::path(opt.data))) {
            fprintf(stderr, "check-assets --csv %ls: refused: it is inside --data (%ls), which is never written\n", PW(csvPath), PW(opt.data));
            return 2;
        }
        std::wstring e = fs::path(csvPath).extension().wstring();
        std::transform(e.begin(), e.end(), e.begin(), towlower);
        for (const wchar_t* game : {L".nif", L".hkx", L".dds", L".bsa", L".esp", L".esm", L".esl"}) {
            if (e == game) {
                fprintf(stderr, "check-assets --csv %ls: refused: that is the name of a game file; give a .csv\n", PW(csvPath));
                return 2;
            }
        }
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
        fputs("tier,id,file,entry,detail,what\n", csv);
        for (const auto& f : rep.findings)
            fprintf(csv, "%d,%s,%s,%s,%s,%s\n", f.rule->tier, f.rule->id, CsvField(f.file).c_str(), CsvField(f.entry).c_str(),
                    CsvField(f.detail).c_str(), CsvField(f.rule->what).c_str());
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
        printf("checked %" PRIu64 " nif, %" PRIu64 " hkx, %" PRIu64 " dds (%" PRIu64 " loose file(s), %" PRIu64 " archive(s)) in %.1f s\n", rep.nif, rep.hkx,
               rep.dds, rep.looseFiles, rep.archives, seconds);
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
