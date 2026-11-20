// skqeedit eslify plan / verify (included by skqeedit.cpp, inside its anonymous namespace). Doc: SKQEEDIT_REFERENCE.md.
//
// plan   read only on Data. Eligibility, every dependent in Data, the map (compact-light's numbering, as a dry run),
//        plan.json with a stamp of every plugin read, the map as .json, .csv and _FormIDMap.txt.
// verify compares a folder of compacted plugins with the originals the plan stamped.

namespace eslify {

using skqe::Value;

Value S(const std::string& s) { return Value::Str(s); }
Value I(int64_t n) { return Value::Int(n); }
Value B(bool b) { return Value::Bool(b); }

std::string HexN(uint32_t v, int digits) {
    char b[16];
    snprintf(b, sizeof b, "%0*X", digits, v);
    return b;
}

struct Stop {
    std::string code, plugin, message;
};

Value StampValue(const std::string& plugin, const std::string& role, const FileStamp& s) {
    Value v = Value::Map();
    v.Set("plugin", S(plugin));
    v.Set("role", S(role));
    v.Set("size", I(static_cast<int64_t>(s.size)));
    v.Set("crc32", S(s.crc32));
    v.Set("sha256", S(s.sha256));
    return v;
}

Value RecordsValue(const DependentAnalysis& a) {
    Value list = Value::List();
    for (const auto& r : a.visit) {
        Value row = Value::List();
        row.Items().push_back(S(HexN(r.formId, 8)));
        row.Items().push_back(I(r.isOverride ? 1 : 0));
        row.Items().push_back(I(r.refs));
        row.Items().push_back(I(r.raw));
        list.Items().push_back(std::move(row));
    }
    return list;
}

std::wstring DefaultPluginsTxt() {
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, static_cast<DWORD>(std::size(buf)));
    if (!n || n >= std::size(buf)) return {};
    fs::path p = fs::path(buf) / L"Skyrim Special Edition" / L"Plugins.txt";
    std::error_code ec;
    return fs::exists(p, ec) ? p.wstring() : std::wstring();
}

bool IsAnomalyCode(const std::string& c) {
    return c == "injected_records" || c == "made_for_compacted_copy" || c == "new_id_references" || c == "dangling_references";
}

}  // namespace eslify

// skqeedit eslify plan --data <Data> --plugin X.esp [--load-order plugins.txt] [--all-plugins] --out-plan <dir> [--overwrite]
int CmdEslifyPlan(const std::vector<std::wstring>& args) {
    using namespace eslify;
    std::wstring data, plugin, loadOrder, outPlan;
    bool overwrite = false, loadOrderGiven = false;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& a = args[i];
        if (a == L"--data" && i + 1 < args.size()) data = args[++i];
        else if (a == L"--plugin" && i + 1 < args.size()) plugin = args[++i];
        else if (a == L"--load-order" && i + 1 < args.size()) loadOrder = args[++i], loadOrderGiven = true;
        else if (a == L"--out-plan" && i + 1 < args.size()) outPlan = args[++i];
        else if (a == L"--all-plugins") {
            // Every dependent in Data is planned, active or not; accepted for the command line of `eslify run`.
        } else if (a == L"--overwrite") overwrite = true;
        else {
            fprintf(stderr, "eslify plan: unknown option %ls\n", a.c_str());
            return 2;
        }
    }
    if (data.empty() || plugin.empty() || outPlan.empty()) {
        fprintf(stderr, "usage: skqeedit eslify plan --data <Data> --plugin X.esp [--load-order plugins.txt] [--all-plugins] --out-plan <dir> [--overwrite]\n");
        return 2;
    }
    if (!GuardedOutput("--out-plan", outPlan)) return 2;
    if (!loadOrderGiven) loadOrder = DefaultPluginsTxt();
    const std::string targetName = Narrow(fs::path(plugin).filename().wstring());
    const fs::path dataDir(data);
    const fs::path targetPath = dataDir / Widen(targetName);
    std::error_code ec;
    const fs::path planJson = fs::path(outPlan) / L"plan.json";
    if (fs::exists(planJson, ec) && !overwrite) {
        fprintf(stderr, "eslify plan: %ls exists (give --overwrite, or another --out-plan)\n", planJson.c_str());
        return 2;
    }
    fs::create_directories(outPlan, ec);
    if (ec || !fs::is_directory(outPlan, ec)) {
        fprintf(stderr, "eslify plan: cannot make %ls\n", outPlan.c_str());
        return 2;
    }

    skqe::PatternCatalog cat;
    {
        std::string text, err;
        if (!ReadFileText(ExeFolder() + L"patterns.json", &text) || !cat.Load(text, &err)) {
            fprintf(stderr, "patterns.json: %s\n", err.empty() ? "cannot read it next to skqeedit.exe" : err.c_str());
            return 2;
        }
    }

    std::vector<Stop> stops;
    Value out = Value::Map();
    out.Set("format", S("skqeedit-eslify-plan"));
    out.Set("version", I(1));
    {
        time_t now = time(nullptr);
        tm utc;
        gmtime_s(&utc, &now);
        char when[32];
        strftime(when, sizeof when, "%Y-%m-%dT%H:%M:%SZ", &utc);
        out.Set("created", S(when));
    }
    out.Set("data", S(Narrow(data)));
    out.Set("plugin", S(targetName));
    out.Set("load_order", S(loadOrder.empty() ? std::string("(none: every plugin counts as active)") : Narrow(loadOrder)));

    auto finishStopped = [&](const std::string& summaryHead) {
        Value sl = Value::List();
        for (const auto& s : stops) {
            Value v = Value::Map();
            v.Set("code", S(s.code));
            if (!s.plugin.empty()) v.Set("plugin", S(s.plugin));
            v.Set("message", S(s.message));
            sl.Items().push_back(std::move(v));
        }
        out.Set("eligible", B(false));
        out.Set("stop_reasons", sl);
        std::ofstream f(planJson, std::ios::binary | std::ios::trunc);
        const std::string text = PrettyJson(out);
        f.write(text.data(), static_cast<std::streamsize>(text.size()));
        printf("eslify plan: %s\n  NOT ELIGIBLE (nothing planned; %ls records the reasons)\n", summaryHead.c_str(), planJson.c_str());
        for (const auto& s : stops) printf("  STOP %s%s%s: %s\n", s.code.c_str(), s.plugin.empty() ? "" : " ", s.plugin.c_str(), s.message.c_str());
        return 2;
    };

    // ---- the target ---------------------------------------------------------------------------------------------
    if (!fs::exists(targetPath, ec)) {
        stops.push_back({"target_missing", targetName, targetName + " is not in " + Narrow(data)});
        return finishStopped(targetName);
    }
    FileStamp targetStamp;
    if (!StampFile(targetPath.wstring(), &targetStamp)) {
        stops.push_back({"target_unreadable", targetName, "cannot read " + Narrow(targetPath.wstring())});
        return finishStopped(targetName);
    }
    std::unordered_set<uint32_t> own;
    size_t badMasterIndex = 0;
    {
        std::string err;
        if (!OwnIdsOf(targetPath.wstring(), cat, &own, &badMasterIndex, &err)) {
            stops.push_back({"target_unreadable", targetName, err});
            return finishStopped(targetName);
        }
    }
    if (badMasterIndex) {
        stops.push_back({"bad_master_index", targetName,
                         std::to_string(badMasterIndex) + " record(s) name a master index above the plugin's master list: it is damaged; nothing is planned"});
    }

    // The numbering: compact-light as a dry run, the one source of it.
    MapDocument map;
    uint32_t nextObjectId = 0;
    std::string rangeText, rowsText;
    size_t ownCount = 0, movedCount = 0;
    bool haveMap = false;
    OutputArgs dry;
    dry.dryRun = true;
    dry.data = data;
    if (!badMasterIndex) {
        skqe::Value op = Value::Map();
        op.Set("op", S("compact-light"));
        op.Set("esl", B(true));
        RunResult r;
        RunOne(targetPath.wstring(), {op}, dry, &r);
        if (!r.ok || r.results.empty() || !r.results.back().mapApplied) {
            const OpResult* res = r.results.empty() ? nullptr : &r.results.back();
            stops.push_back({res && !res->code.empty() ? res->code : std::string("compact_refused"), targetName,
                             res ? res->message : std::string("compact-light could not run on it")});
        } else {
            const OpResult& res = r.results.back();
            map = res.mapApplied->source;
            map.original = {};
            IdentityOf(targetPath.wstring(), &map.original);
            map.compacted = {};
            haveMap = true;
            nextObjectId = map.nextObjectId;
            for (const auto& c : res.changes) {
                if (c.field == "range") rangeText = c.after;
                // The last change is the one that stands: apply-map sets a first value, compact-light's finish (the light
                // plugin's own rule) replaces it.
                if (c.field == "HEDR next object ID") nextObjectId = static_cast<uint32_t>(strtoul(c.after.c_str(), nullptr, 16));
            }
            for (const auto& row : map.rows) {
                ++ownCount;
                if (row.placed && row.oldId != row.newId) ++movedCount;
            }
            // "000800-000FFF, N of M record(s) renumbered": strip the counts the rows give better.
            const size_t comma = rangeText.find(',');
            if (comma != std::string::npos) rangeText = rangeText.substr(0, comma);
            if (rangeText.size() >= 13) {
                char buf[40];
                snprintf(buf, sizeof buf, "0x%X-0x%X", static_cast<unsigned>(strtoul(rangeText.substr(0, 6).c_str(), nullptr, 16)),
                         static_cast<unsigned>(strtoul(rangeText.substr(7).c_str(), nullptr, 16)));
                rangeText = buf;
            }
        }
    }
    if (!haveMap || !stops.empty()) {
        // A refusal of compact-light, or a damaged plugin: no dependents to plan.
        return finishStopped(targetName);
    }

    const bool eslFile = [&] {
        std::string ext = fs::path(targetName).extension().string();
        return Lower(ext) == ".esl";
    }();

    // ---- the load order (which dependents are active) -----------------------------------------------------------
    std::set<std::string> active;
    std::vector<std::string> orderNames;
    bool haveOrder = false;
    if (!loadOrder.empty()) {
        skqe::BuildOptions bo;
        bo.data = data;
        bo.loadOrderFile = loadOrder;
        std::string err;
        orderNames = skqe::LoadOrder(bo, nullptr, &err);
        if (!err.empty() && orderNames.empty()) {
            fprintf(stderr, "eslify plan: %s\n", err.c_str());
            return 2;
        }
        haveOrder = true;
        for (const auto& n : orderNames) active.insert(Lower(n));
    }

    // ---- every plugin of Data that has the target as a master ---------------------------------------------------
    std::vector<std::string> allNames;
    for (const auto& e : fs::directory_iterator(dataDir, ec)) {
        if (!e.is_regular_file(ec)) continue;
        std::string ext = Lower(e.path().extension().string());
        if (ext != ".esp" && ext != ".esm" && ext != ".esl") continue;
        allNames.push_back(Narrow(e.path().filename().wstring()));
    }
    std::vector<std::string> deps, unreadable;
    for (const auto& n : allNames) {
        if (Lower(n) == Lower(targetName)) continue;
        std::string err;
        auto pl = skqe::Plugin::Open((dataDir / Widen(n)).wstring(), cat, &err);
        if (!pl) {
            unreadable.push_back(n + ": " + err);
            continue;
        }
        for (const auto& m : pl->mastersUtf8())
            if (Lower(m) == Lower(targetName)) {
                deps.push_back(n);
                break;
            }
    }
    {
        std::map<std::string, size_t> rank;
        for (size_t i = 0; i < orderNames.size(); ++i) rank[Lower(orderNames[i])] = i;
        std::sort(deps.begin(), deps.end(), [&](const std::string& a, const std::string& b) {
            auto ra = rank.find(Lower(a)), rb = rank.find(Lower(b));
            const size_t xa = ra == rank.end() ? SIZE_MAX : ra->second, xb = rb == rank.end() ? SIZE_MAX : rb->second;
            return xa != xb ? xa < xb : Lower(a) < Lower(b);
        });
    }

    // ---- the map, in both formats, then each plugin's analysis ---------------------------------------------------
    const fs::path mapBase = fs::path(outPlan) / Widen(targetName);
    {
        std::string err;
        if (!WriteMapDocument(mapBase.wstring(), map, &err)) {
            fprintf(stderr, "eslify plan: %s\n", err.c_str());
            return 2;
        }
    }
    std::unordered_map<uint32_t, uint32_t> moved;
    for (const auto& row : map.rows)
        if (row.placed && row.oldId != row.newId) moved[row.oldId] = row.newId;

    DependentAnalysis targetAn;
    {
        std::string err;
        if (!AnalyseDependent(targetPath.wstring(), targetName, targetName, moved, cat, true, nullptr, &targetAn, &err)) {
            fprintf(stderr, "eslify plan: %s\n", err.c_str());
            return 2;
        }
    }
    const uint32_t ownIndex = static_cast<uint32_t>(targetAn.masterIndex);
    {
        std::string err;
        const fs::path txt = fs::path(outPlan) / Widen(targetName + "_FormIDMap.txt");
        if (!WriteEslMap(txt.wstring(), map, ownIndex, &err)) {
            fprintf(stderr, "eslify plan: %s\n", err.c_str());
            return 2;
        }
    }
    const std::wstring mapJson = mapBase.wstring() + L".json";

    Value stamps = Value::List();
    stamps.Items().push_back(StampValue(targetName, "target", targetStamp));
    Value depList = Value::List();
    Value critical = Value::List();
    struct Line {
        std::string name, status, note;
        bool active;
        const DependentAnalysis* an;
    };
    std::vector<DependentAnalysis> analyses(deps.size());
    std::vector<Line> lines;
    int nUpdate = 0, nNone = 0, nAnomalous = 0, nInactive = 0, nExpected = 0;
    std::vector<std::string> oldHeaderLines;
    for (size_t di = 0; di < deps.size(); ++di) {
        const std::string& name = deps[di];
        const fs::path path = dataDir / Widen(name);
        DependentAnalysis& an = analyses[di];
        std::string err;
        const bool isActive = !haveOrder || active.count(Lower(name));
        if (!isActive) ++nInactive;
        Value d = Value::Map();
        d.Set("plugin", S(name));
        d.Set("active", B(isActive));
        if (!AnalyseDependent(path.wstring(), name, targetName, moved, cat, false, &own, &an, &err)) {
            d.Set("status", S("unreadable"));
            d.Set("message", S(err));
            depList.Items().push_back(std::move(d));
            unreadable.push_back(name + ": " + err);
            continue;
        }
        FileStamp st;
        if (StampFile(path.wstring(), &st)) stamps.Items().push_back(StampValue(name, "dependent", st));
        // What apply-map would say about it: the checks of a --dependents run (injections, made for a compacted copy,
        // the header rule). A dry run.
        skqe::Value a = Value::Map();
        a.Set("op", S("apply-map"));
        a.Set("map", S(Narrow(mapJson)));
        a.Set("check_target", B(false));
        RunResult r;
        RunOne(path.wstring(), {a}, dry, &r);
        std::string status = an.visit.empty() ? "no_change" : "update", code, message;
        if (!r.ok) {
            code = r.results.empty() ? std::string() : r.results.back().code;
            message = r.results.empty() ? std::string() : r.results.back().message;
            if (IsAnomalyCode(code)) {
                status = "anomalous";
            } else {
                status = "refused";
                stops.push_back({"dependent_refused", name, (code.empty() ? std::string() : code + ": ") + message});
            }
        } else if (r.hedrVersion < skqe::edit::kHedr171 && !r.results.empty() && r.results.back().mapApplied) {
            std::string ids;
            size_t n = 0;
            for (const auto& row : r.results.back().mapApplied->used)
                if (row.newId != row.oldId && row.newId < 0x800) {
                    if (n++ < 5) ids += (ids.empty() ? "" : ", ") + Hex6Id(row.oldId) + " -> " + Hex6Id(row.newId);
                }
            if (n) {
                stops.push_back({"dependent_header", name,
                                 "HEDR " + std::to_string(r.hedrVersion).substr(0, 4) + " (below 1.71) would receive " + std::to_string(n) +
                                     " object ID(s) below 0x800 (" + ids + (n > 5 ? ", ..." : "") +
                                     "), which it reads as Skyrim.esm forms. Resave it in the Creation Kit now, before compacting " + targetName});
            }
        }
        if (status == "update") {
            ++nUpdate;
            nExpected += an.expected;
        } else if (status == "no_change") {
            ++nNone;
        } else if (status == "anomalous") {
            ++nAnomalous;
        }
        d.Set("status", S(status));
        if (!code.empty()) d.Set("apply_map_code", S(code));
        if (!message.empty()) d.Set("message", S(message));
        d.Set("master_index", I(an.masterIndex));
        {
            char v[16];
            snprintf(v, sizeof v, "%.3f", an.hedr);
            d.Set("hedr", S(v));
        }
        d.Set("records_to_visit", I(static_cast<int64_t>(an.visit.size())));
        d.Set("overrides", I(an.overrides));
        d.Set("expected_changes", I(an.expected));
        d.Set("raw_only", I(an.rawOnly));
        d.Set("low_ids_received", I(an.lowWrites));
        d.Set("injected_count", I(an.injectedCount));
        {
            Value inj = Value::List();
            for (const auto& s : an.injected) inj.Items().push_back(S(s));
            d.Set("injected_records", inj);
        }
        d.Set("missing_refs", I(an.missingRefs));
        if (an.missingRefs) {
            Value ex = Value::List();
            for (const auto& s : an.missingExamples) ex.Items().push_back(S(s));
            d.Set("missing_examples", ex);
            Value c = Value::Map();
            c.Set("plugin", S(name));
            c.Set("count", I(an.missingRefs));
            c.Set("examples", ex);
            critical.Items().push_back(std::move(c));
        }
        d.Set("records", RecordsValue(an));
        depList.Items().push_back(std::move(d));
        lines.push_back({name, status, code, isActive, &an});
    }

    // ---- plan.json ----------------------------------------------------------------------------------------------
    out.Set("eligible", B(stops.empty()));
    {
        Value stopList = Value::List();
        for (const auto& s : stops) {
            Value v = Value::Map();
            v.Set("code", S(s.code));
            if (!s.plugin.empty()) v.Set("plugin", S(s.plugin));
            v.Set("message", S(s.message));
            stopList.Items().push_back(std::move(v));
        }
        out.Set("stop_reasons", stopList);
    }
    {
        Value t = Value::Map();
        t.Set("plugin", S(targetName));
        t.Set("own_index", I(ownIndex));
        {
            char v[16];
            snprintf(v, sizeof v, "%.3f", targetAn.hedr);
            t.Set("hedr", S(v));
        }
        t.Set("range", S(rangeText));
        t.Set("own_records", I(static_cast<int64_t>(ownCount)));
        t.Set("renumbered", I(static_cast<int64_t>(movedCount)));
        t.Set("kept", I(static_cast<int64_t>(ownCount - movedCount)));
        t.Set("esl_flag", B(!eslFile));
        t.Set("esl_file", B(eslFile));
        t.Set("next_object_id", S(HexN(nextObjectId & 0xFFFFFF, 6)));
        t.Set("records_to_visit", I(static_cast<int64_t>(targetAn.visit.size())));
        t.Set("expected_changes", I(targetAn.expected));
        t.Set("records", RecordsValue(targetAn));
        out.Set("target", t);
    }
    {
        Value counts = Value::Map();
        counts.Set("dependents", I(static_cast<int64_t>(deps.size())));
        counts.Set("to_update", I(nUpdate));
        counts.Set("no_change", I(nNone));
        counts.Set("anomalous", I(nAnomalous));
        counts.Set("inactive", I(nInactive));
        counts.Set("expected_changes_in_dependents", I(nExpected));
        counts.Set("unreadable_plugins", I(static_cast<int64_t>(unreadable.size())));
        out.Set("counts", counts);
    }
    out.Set("stamps", stamps);
    out.Set("dependents", depList);
    out.Set("critical_missing_records", critical);
    {
        Value ul = Value::List();
        for (const auto& u : unreadable) ul.Items().push_back(S(u));
        out.Set("unreadable_plugins", ul);
    }
    {
        Value m = Value::Map();
        m.Set("json", S(Narrow(fs::path(mapJson).filename().wstring())));
        m.Set("csv", S(Narrow(fs::path(mapBase.wstring() + L".csv").filename().wstring())));
        m.Set("catalog_text", S(targetName + "_FormIDMap.txt"));
        out.Set("map", m);
    }
    {
        // Phase 4 puts the inventory of scripts, configs and the files named by IDs here; today only the names of the
        // FaceGen, voice and SEQ files the map implies.
        Value o = Value::Map();
        o.Set("status", S("placeholder: scripts and configs are not inventoried yet"));
        Value files = Value::List();
        for (const auto& f : FilesNamedByIds(targetName, map.rows)) files.Items().push_back(S(f.oldPath + " -> " + (f.newPath.empty() ? "(regenerate: it lists quests by FormID)" : f.newPath)));
        o.Set("files_named_by_ids", files);
        out.Set("outside_files", o);
    }
    {
        std::ofstream f(planJson, std::ios::binary | std::ios::trunc);
        const std::string text = PrettyJson(out);
        f.write(text.data(), static_cast<std::streamsize>(text.size()));
        if (!f) {
            fprintf(stderr, "eslify plan: cannot write %ls\n", planJson.c_str());
            return 2;
        }
    }

    // ---- the summary --------------------------------------------------------------------------------------------
    printf("eslify plan: %s\n", targetName.c_str());
    printf("  data %s; load order %s\n", Narrow(data).c_str(), loadOrder.empty() ? "(none: every plugin counts as active)" : Narrow(loadOrder).c_str());
    printf("  range %s; %zu own record(s): %zu renumbered, %zu kept; next object ID %s; %s\n", rangeText.c_str(), ownCount, movedCount, ownCount - movedCount,
           HexN(nextObjectId & 0xFFFFFF, 6).c_str(), eslFile ? "an .esl file: no ESL flag is set" : "the ESL flag will be set");
    printf("  %s itself: %zu record(s) to visit, %d expected change(s)\n", targetName.c_str(), targetAn.visit.size(), targetAn.expected);
    printf("  dependents in Data: %zu (%d to update, %d need no change, %d anomalous, %d not active)\n", deps.size(), nUpdate, nNone, nAnomalous, nInactive);
    for (const auto& l : lines) {
        const DependentAnalysis& a = *l.an;
        printf("\n  %s%s\n", l.name.c_str(), l.active ? "" : "   (not active in plugins.txt)");
        if (l.status == "anomalous") {
            printf("    ANOMALOUS PATCH (%s): %d record(s) injected under %s's index; left as it is, not updated; most likely out of date: replace it\n",
                   l.note.c_str(), a.injectedCount, targetName.c_str());
            for (const auto& s : a.injected) printf("      injects %s\n", s.c_str());
        }
        printf("    %zu record(s) to visit: %d override(s), %d expected change(s)", a.visit.size(), a.overrides, a.expected);
        if (a.rawOnly) printf(", %d found only by the raw-byte scan", a.rawOnly);
        printf("\n");
        if (l.status == "no_change") printf("    needs no change\n");
        if (a.missingRefs) {
            printf("    CRITICAL: %d reference(s) to %s that no record answers, e.g.\n", a.missingRefs, targetName.c_str());
            for (const auto& s : a.missingExamples) printf("      %s\n", s.c_str());
        }
    }
    if (!unreadable.empty()) {
        printf("\n  %zu plugin(s) of Data do not read (not checked for %s):\n", unreadable.size(), targetName.c_str());
        for (size_t i = 0; i < unreadable.size() && i < 10; ++i) printf("    %s\n", unreadable[i].c_str());
    }
    printf("\n  plan: %ls\n", planJson.c_str());
    printf("  map: %ls (+ .csv, %s_FormIDMap.txt)\n", mapJson.c_str(), targetName.c_str());
    if (!stops.empty()) {
        printf("\n  NOT ELIGIBLE:\n");
        for (const auto& s : stops) printf("  STOP %s%s%s: %s\n", s.code.c_str(), s.plugin.empty() ? "" : " ", s.plugin.c_str(), s.message.c_str());
        return 2;
    }
    printf("\n  eligible\n");
    return 0;
}

// skqeedit eslify verify <plan dir | plan.json> --compacted <folder>
int CmdEslifyVerify(const std::vector<std::wstring>& args) {
    using namespace eslify;
    std::wstring planArg, compacted;
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == L"--compacted" && i + 1 < args.size()) compacted = args[++i];
        else if (args[i].rfind(L"--", 0) == 0) {
            fprintf(stderr, "eslify verify: unknown option %ls\n", args[i].c_str());
            return 2;
        } else planArg = args[i];
    }
    if (planArg.empty() || compacted.empty()) {
        fprintf(stderr, "usage: skqeedit eslify verify <plan dir> --compacted <folder>\n");
        return 2;
    }
    fs::path planDir(planArg), planFile;
    std::error_code ec;
    if (fs::is_directory(planDir, ec)) planFile = planDir / L"plan.json";
    else {
        planFile = planDir;
        planDir = planDir.parent_path();
    }
    std::string text, err;
    skqe::Value plan;
    if (!ReadFileText(planFile.wstring(), &text) || !skqe::ParseJson(text, &plan, &err)) {
        fprintf(stderr, "eslify verify: cannot read %ls%s%s\n", planFile.c_str(), err.empty() ? "" : ": ", err.c_str());
        return 2;
    }
    if (StrOf(plan, "format") != "skqeedit-eslify-plan") {
        fprintf(stderr, "eslify verify: %ls is not an eslify plan\n", planFile.c_str());
        return 2;
    }
    const skqe::Value* mapMember = plan.Find("map");
    MapDocument map;
    if (mapMember) {
        const fs::path mj = planDir / Widen(StrOf(*mapMember, "json"));
        if (!ReadMapDocument(mj.wstring(), &map, &err)) {
            fprintf(stderr, "eslify verify: %s\n", err.c_str());
            return 2;
        }
    }
    skqe::PatternCatalog cat;
    {
        std::string t, e2;
        if (!ReadFileText(ExeFolder() + L"patterns.json", &t) || !cat.Load(t, &e2)) {
            fprintf(stderr, "patterns.json: %s\n", e2.empty() ? "cannot read it next to skqeedit.exe" : e2.c_str());
            return 2;
        }
    }
    VerifyReport rep = VerifyCompacted(plan, map, compacted, cat);
    time_t now = time(nullptr);
    tm utc;
    gmtime_s(&utc, &now);
    char when[32];
    strftime(when, sizeof when, "%Y-%m-%dT%H:%M:%SZ", &utc);
    std::string body = std::string("skqeedit eslify verify  ") + when + "\r\nplan: " + Narrow(planDir.wstring()) + "\r\ncompacted: " + Narrow(compacted) + "\r\n";
    std::string shown = body;
    std::map<std::string, int> perPlugin;  // the console shows at most 10 FAIL lines per plugin; verify.txt all
    for (const auto& l : rep.lines) {
        body += l + "\r\n";
        std::string key = l.substr(0, l.find(':'));
        if (l.rfind("FAIL", 0) != 0 || ++perPlugin[key] <= 10) shown += l + "\r\n";
    }
    for (const auto& [key, n] : perPlugin)
        if (n > 10) shown += "      ... " + key.substr(6) + ": " + std::to_string(n - 10) + " more (see verify.txt)\r\n";
    const std::string tail = rep.fails ? "RESULT: FAILED (" + std::to_string(rep.fails) + " problem(s))\r\n"
                                       : "RESULT: PASSED" + std::string(rep.warns ? " with " + std::to_string(rep.warns) + " warning(s)" : "") + "\r\n";
    body += tail;
    shown += tail;
    fputs(shown.c_str(), stdout);
    const fs::path verifyTxt = planDir / L"verify.txt";
    if (GuardedOutput("verify.txt", verifyTxt.wstring())) {
        std::ofstream f(verifyTxt, std::ios::binary | std::ios::trunc);
        f.write(body.data(), static_cast<std::streamsize>(body.size()));
    }
    return rep.fails ? 2 : 0;
}

int CmdEslify(const std::vector<std::wstring>& args) {
    if (args.empty()) {
        fprintf(stderr, "usage: skqeedit eslify (plan | verify) ... (try: skqeedit help)\n");
        return 2;
    }
    std::vector<std::wstring> rest(args.begin() + 1, args.end());
    if (args[0] == L"plan") return CmdEslifyPlan(rest);
    if (args[0] == L"verify") return CmdEslifyVerify(rest);
    fprintf(stderr, "eslify: unknown subcommand %ls (plan, verify; run, scan, patch and check-headers come in later phases)\n", args[0].c_str());
    return 2;
}
