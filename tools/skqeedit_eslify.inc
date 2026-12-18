// skqe-w eslify plan / verify (included by skqeedit.cpp, inside its anonymous namespace). Doc: SKQE_W_REFERENCE.md.
//
// plan   read only on Data. Eligibility, every dependent in Data, the map (compact-light's numbering, as a dry run),
//        plan.json with a stamp of every plugin read, the map as .json, .csv and _FormIDMap.txt.
// verify compares a folder of compacted plugins with the originals the plan stamped.

namespace eslify {

// An option's value is the next argument, unless that one is itself an option ("--out --dry-run": the value is missing).
bool HasValue(const std::vector<std::wstring>& args, size_t i) { return i + 1 < args.size() && args[i + 1].rfind(L"--", 0) != 0; }
bool OneOf(const std::wstring& a, std::initializer_list<const wchar_t*> names) {
    for (const wchar_t* n : names)
        if (a == n) return true;
    return false;
}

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

// Console text: printed, and copied to *g_tee when a command keeps it (eslify run writes it to run.txt).
std::string* g_tee = nullptr;
void Say(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    va_list ap2, ap3;
    va_copy(ap2, ap);
    va_copy(ap3, ap);  // (a va_list is used up by one call on Linux: each call gets a copy of its own)
    vprintf(fmt, ap);
    if (g_tee) {
        const int n = vsnprintf(nullptr, 0, fmt, ap2);
        if (n > 0) {
            std::string t(static_cast<size_t>(n) + 1, '\0');
            vsnprintf(t.data(), t.size(), fmt, ap3);
            t.pop_back();
            *g_tee += t;
        }
    }
    va_end(ap3);
    va_end(ap2);
    va_end(ap);
}

Value StampValue(const std::string& plugin, const std::string& role, const FileStamp& s, const std::wstring& path = {}) {
    Value v = Value::Map();
    v.Set("plugin", S(plugin));
    v.Set("role", S(role));
    if (!path.empty()) v.Set("path", S(Narrow(path)));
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
    const std::wstring local = skqe::platform::GameWindowsFolder("LOCALAPPDATA");  // (Linux: inside the game's Proton prefix)
    if (local.empty()) return {};
    fs::path p = fs::path(local) / L"Skyrim Special Edition" / L"Plugins.txt";
    return skqe::platform::Exists(p) ? p.wstring() : std::wstring();  // (ignoring case: the game folder's own spelling is Plugins.txt, a Proton prefix may hold plugins.txt)
}

// plan.sha256 beside plan.json: the SHA-256 of plan.json, so a hand-edited plan is refused (PlanCheck).
bool WritePlanStamp(const fs::path& planJson) {
    std::string sha;
    if (!FileSha256(planJson.wstring(), &sha)) return false;
    fs::path side = planJson;
    side.replace_filename(L"plan.sha256");
    if (!GuardedOutput("plan.sha256", side.wstring())) return false;
    std::ofstream f(skqe::edit::LongPathOf(side), std::ios::binary | std::ios::trunc);
    f << sha << "\n";
    return static_cast<bool>(f);
}

// The text of verify.txt (every line) and the console text (at most 10 FAIL lines per plugin).
void VerifyTexts(const VerifyReport& rep, const fs::path& planDir, const std::wstring& compacted, std::string* body, std::string* shown) {
    time_t now = time(nullptr);
    tm utc;
    skqe::platform::UtcTime(now, &utc);
    char when[32];
    strftime(when, sizeof when, "%Y-%m-%dT%H:%M:%SZ", &utc);
    *body = std::string("skqe-w eslify verify  ") + when + "\r\nplan: " + Narrow(planDir.wstring()) + "\r\ncompacted: " + Narrow(compacted) + "\r\n";
    *shown = *body;
    std::map<std::string, int> perPlugin;  // the console shows at most 10 FAIL lines per plugin; verify.txt all
    for (const auto& l : rep.lines) {
        *body += l + "\r\n";
        std::string key = l.substr(0, l.find(':'));
        if (l.rfind("FAIL", 0) != 0 || ++perPlugin[key] <= 10) *shown += l + "\r\n";
    }
    for (const auto& [key, n] : perPlugin)
        if (n > 10) *shown += "      ... " + key.substr(6) + ": " + std::to_string(n - 10) + " more (see verify.txt)\r\n";
    const std::string tail = rep.fails ? "RESULT: FAILED (" + std::to_string(rep.fails) + " problem(s))\r\n"
                                       : "RESULT: PASSED" + std::string(rep.warns ? " with " + std::to_string(rep.warns) + " warning(s)" : "") + "\r\n";
    *body += tail;
    *shown += tail;
}

bool BoolOfPlan(const Value& v, const char* key) {
    const Value* x = v.Find(key);
    return x && x->kind() == Value::Kind::Bool && x->AsBool();
}

bool IsAnomalyCode(const std::string& c) {
    return c == "injected_records" || c == "made_for_compacted_copy" || c == "new_id_references" || c == "dangling_references";
}

}  // namespace eslify

// What `eslify plan` and `eslify run` ask of the planner.
struct PlanRequest {
    std::wstring data, plugin, loadOrder, outPlan, overlay;
    bool overwrite = false, loadOrderGiven = false, replaceCatalogMap = false;
};

int EslifyPlanCore(const PlanRequest& rq);

// skqe-w eslify plan --data <Data> --plugin X.esp [--load-order plugins.txt] [--all-plugins] [--overlay <folder>] --out-plan <dir> [--overwrite]
int CmdEslifyPlan(const std::vector<std::wstring>& args) {
    using namespace eslify;
    PlanRequest rq;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& a = args[i];
        if (a == L"--data" && HasValue(args, i)) rq.data = args[++i];
        else if (a == L"--plugin" && HasValue(args, i)) rq.plugin = args[++i];
        else if (a == L"--load-order" && HasValue(args, i)) rq.loadOrder = args[++i], rq.loadOrderGiven = true;
        else if (a == L"--out-plan" && HasValue(args, i)) rq.outPlan = args[++i];
        else if (a == L"--overlay" && HasValue(args, i)) rq.overlay = args[++i];
        else if (a == L"--all-plugins") {
            // Every dependent in Data is planned, active or not; accepted for the command line of `eslify run`.
        } else if (a == L"--overwrite") rq.overwrite = true;
        else if (a == L"--replace-catalog-map") rq.replaceCatalogMap = true;
        else {
            fprintf(stderr, "eslify plan: unknown option %ls\n", PW(a));
            return 2;
        }
    }
    if (rq.data.empty() || rq.plugin.empty() || rq.outPlan.empty()) {
        fprintf(stderr, "usage: skqe-w eslify plan --data <Data> --plugin X.esp [--load-order plugins.txt] [--all-plugins] [--overlay <folder>] --out-plan <dir> [--overwrite]\n");
        return 2;
    }
    return EslifyPlanCore(rq);
}

int EslifyPlanCore(const PlanRequest& rq) {
    using namespace eslify;
    const std::wstring& data = rq.data;
    const std::wstring& plugin = rq.plugin;
    std::wstring loadOrder = rq.loadOrder;
    const std::wstring& outPlan = rq.outPlan;
    const bool overwrite = rq.overwrite, loadOrderGiven = rq.loadOrderGiven;
    std::error_code ovEc;
    const std::wstring overlay = rq.overlay.empty() ? std::wstring() : fs::absolute(rq.overlay, ovEc).wstring();
    // The guard looks at the file plan.json would be (past junctions and \\?\ forms), not at the folder alone.
    if (!GuardedOutput("--out-plan", (fs::path(outPlan) / L"plan.json").wstring())) return 2;
    if (!loadOrderGiven) loadOrder = DefaultPluginsTxt();
    std::string targetName = Narrow(fs::path(plugin).filename().wstring());
    const fs::path dataDir(data);
    std::error_code ec;
    // The name as Data spells it: it goes into plan.json, the map's !PLUGIN line and, later, the catalog and the out folder.
    {
        bool found = false;
        for (const std::wstring& folder : {data, overlay}) {
            if (folder.empty() || found) continue;
            for (const auto& e : fs::directory_iterator(fs::path(folder), ec)) {
                const std::string n = Narrow(e.path().filename().wstring());
                if (Lower(n) == Lower(targetName)) {
                    targetName = n;
                    found = true;
                    break;
                }
            }
        }
    }
    const fs::path targetPath = PluginPathIn(data, overlay, targetName);
    const fs::path planJson = fs::path(outPlan) / L"plan.json";
    if (fs::exists(planJson, ec) && !overwrite) {
        fprintf(stderr, "eslify plan: %ls exists (give --overwrite, or another --out-plan)\n", PW(planJson));
        return 2;
    }
    // The files the plan writes beside plan.json replace only an earlier plan's.
    {
        std::string why;
        const std::vector<std::wstring> inputs = {loadOrder};
        const auto listed = [](const std::string& head) {
            const std::string line = head.substr(0, head.find('\n'));
            const size_t bar = line.find('|');
            return head.empty() || (bar != std::string::npos && bar >= 4 && Lower(line.substr(bar - 4, 3)) == ".es" && line.find('|', bar + 1) != std::string::npos);
        };
        const auto stamp = [](const std::string& head) {
            return head.empty() || (head.size() >= 64 && head.find_first_not_of("0123456789abcdefABCDEF") >= 64);
        };
        const auto plan = [](const std::string& head) { return head.empty() || head.find("\"skqeedit-eslify-plan\"") != std::string::npos; };
        if (!skqe::MayWriteSideFile(planJson.wstring(), inputs, plan, &why) ||
            !skqe::MayWriteSideFile((fs::path(outPlan) / L"data_listing.txt").wstring(), inputs, listed, &why) ||
            !skqe::MayWriteSideFile((fs::path(outPlan) / L"plan.sha256").wstring(), inputs, stamp, &why)) {
            fprintf(stderr, "eslify plan: refused: %s; give another --out-plan. Nothing was written.\n", why.c_str());
            return 2;
        }
    }
    fs::create_directories(skqe::edit::LongPathOf(outPlan), ec);
    if (ec || !fs::is_directory(skqe::edit::LongPathOf(outPlan), ec)) {
        fprintf(stderr, "eslify plan: cannot make %ls\n", PW(outPlan));
        return 2;
    }

    skqe::PatternCatalog cat;
    {
        std::string text, err;
        if (!ReadFileText(ExeFolder() + L"patterns.json", &text) || !cat.Load(text, &err)) {
            fprintf(stderr, "patterns.json: %s\n", err.empty() ? "cannot read it next to skqe-w.exe" : err.c_str());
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
        skqe::platform::UtcTime(now, &utc);
        char when[32];
        strftime(when, sizeof when, "%Y-%m-%dT%H:%M:%SZ", &utc);
        out.Set("created", S(when));
    }
    out.Set("data", S(Narrow(data)));
    if (!overlay.empty()) out.Set("overlay", S(Narrow(overlay)));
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
        std::ofstream f(skqe::edit::LongPathOf(planJson), std::ios::binary | std::ios::trunc);
        const std::string text = PrettyJson(out);
        f.write(text.data(), static_cast<std::streamsize>(text.size()));
        f.close();
        WritePlanStamp(planJson);
        Say("eslify plan: %s\n  NOT ELIGIBLE (nothing planned; %ls records the reasons)\n", PW(summaryHead), PW(planJson));
        for (const auto& s : stops) Say("  STOP %s%s%s: %s\n", s.code.c_str(), s.plugin.empty() ? "" : " ", s.plugin.c_str(), s.message.c_str());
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
    dry.journalRefusals = false;  // probes of the eslify command, not ops the user asked for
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
    {
        std::set<std::string> seen;
        for (const std::wstring& folder : {data, overlay}) {
            if (folder.empty()) continue;
            for (const auto& e : fs::directory_iterator(fs::path(folder), ec)) {
                if (!e.is_regular_file(ec)) continue;
                std::string ext = Lower(e.path().extension().string());
                if (ext != ".esp" && ext != ".esm" && ext != ".esl") continue;
                const std::string n = Narrow(e.path().filename().wstring());
                if (seen.insert(Lower(n)).second) allNames.push_back(n);
            }
        }
    }
    std::vector<std::string> deps, unreadable;
    for (const auto& n : allNames) {
        if (Lower(n) == Lower(targetName)) continue;
        std::string err;
        std::vector<std::string> masters;
        const std::wstring nPath = PluginPathIn(data, overlay, n);
        auto pl = skqe::Plugin::Open(nPath, cat, &err);
        if (pl) {
            masters = pl->mastersUtf8();
        } else {
            // The records don't read: the header alone still tells whether it depends on the target. One that does, or
            // whose header does not read either, stops the plan: a run would leave it on the old IDs.
            std::string why;
            if (!ReadTes4Masters(nPath, &masters, &why)) {
                stops.push_back({"dependent_unreadable", n, "it does not read (" + err + "; its TES4 header: " + why + "), so it is not known whether it depends on " + targetName});
                unreadable.push_back(n + ": " + err);
                continue;
            }
            bool names = false;
            for (const auto& m : masters) names = names || Lower(m) == Lower(targetName);
            if (names) {
                stops.push_back({"dependent_unreadable", n, "it lists " + targetName + " as a master but does not read (" + err +
                                                              "): compacting would leave it on the old IDs. Repair or remove it, then plan again"});
                unreadable.push_back(n + ": " + err);
                continue;
            }
            unreadable.push_back(n + ": " + err);
        }
        for (const auto& m : masters)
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

    // The target's catalog map (read only): the new IDs a patch made for the compacted copy names.
    std::unordered_set<uint32_t> catalogNew;
    Value catalogInfo = Value::Map();
    {
        // The out folder's own catalog map first (an earlier run wrote it, and this one would replace it), then Data's.
        std::wstring cm;
        bool fromOut = false;
        if (!overlay.empty()) cm = FindCatalogMap(overlay, targetName), fromOut = !cm.empty();
        if (cm.empty()) cm = FindCatalogMap(data, targetName);
        if (!cm.empty()) {
            catalogInfo.Set("file", S(Narrow(fs::path(cm).filename().wstring())));
            catalogInfo.Set("from", S(fromOut ? "out folder" : "Data"));
            EslMap em;
            std::string err;
            if (!ReadEslMap(cm, &em, &err)) {
                catalogInfo.Set("error", S(err));
            } else if (!em.IsCompaction()) {
                catalogInfo.Set("kind", S(em.Kind()));
                catalogInfo.Set("note", S("not a compaction map: not used"));
            } else {
                size_t same = 0, onlyCatalog = 0, onlyPlan = 0;
                std::map<uint32_t, uint32_t> cat2, plan2;
                for (const auto& r : em.rows)
                    if (r.oldObj != r.newObj) {
                        cat2[r.oldObj] = r.newObj;
                        catalogNew.insert(r.newObj);
                    }
                for (const auto& [o, n] : moved) plan2[o] = n;
                for (const auto& [o, n] : cat2) {
                    auto it = plan2.find(o);
                    if (it != plan2.end() && it->second == n) ++same;
                    else ++onlyCatalog;
                }
                for (const auto& [o, n] : plan2)
                    if (!cat2.count(o)) ++onlyPlan;
                catalogInfo.Set("kind", S("compaction"));
                catalogInfo.Set("rows", I(static_cast<int64_t>(cat2.size())));
                catalogInfo.Set("same_as_this_numbering", I(static_cast<int64_t>(same)));
                catalogInfo.Set("only_in_catalog", I(static_cast<int64_t>(onlyCatalog)));
                catalogInfo.Set("only_in_this_plan", I(static_cast<int64_t>(onlyPlan)));
                catalogInfo.Set("identical", B(onlyCatalog == 0 && onlyPlan == 0));
            }
            // A map in the out folder that is not this numbering would be replaced by the run: stop, unless it is asked for.
            if (fromOut) {
                const Value* idv = catalogInfo.Find("identical");
                const bool same = idv && idv->kind() == Value::Kind::Bool && idv->AsBool();
                if (!same) {
                    if (rq.replaceCatalogMap) {
                        catalogInfo.Set("replace", B(true));
                    } else {
                        stops.push_back({"catalog_map_differs", targetName,
                                         Narrow(cm) + " is in the out folder and is not the numbering this run would write (an unreadable file, another kind of map, or other rows); the run would replace it: "
                                         "check it, or give --replace-catalog-map to replace it (the old file goes to the project's backup folder)"});
                    }
                }
            }
        }
    }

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
    stamps.Items().push_back(StampValue(targetName, "target", targetStamp, targetPath.wstring()));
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
        const fs::path path = PluginPathIn(data, overlay, name);
        DependentAnalysis& an = analyses[di];
        std::string err;
        const bool isActive = !haveOrder || active.count(Lower(name));
        if (!isActive) ++nInactive;
        Value d = Value::Map();
        d.Set("plugin", S(name));
        d.Set("active", B(isActive));
        if (!AnalyseDependent(path.wstring(), name, targetName, moved, cat, false, &own, &an, &err, catalogNew.empty() ? nullptr : &catalogNew)) {
            d.Set("status", S("unreadable"));
            d.Set("message", S(err));
            depList.Items().push_back(std::move(d));
            unreadable.push_back(name + ": " + err);
            stops.push_back({"dependent_unreadable", name, "it lists " + targetName + " as a master but does not read (" + err + ")"});
            continue;
        }
        FileStamp st;
        if (StampFile(path.wstring(), &st)) stamps.Items().push_back(StampValue(name, "dependent", st, path.wstring()));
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
            // Every missing reference a new ID of the target's catalog map: made for the compacted copy.
            const bool madeForCompacted = an.missingFromCatalogNew == an.missingRefs;
            d.Set("missing_refs_catalog_new", I(an.missingFromCatalogNew));
            if (madeForCompacted)
                d.Set("cause", S("made for the compacted " + targetName + ", but Data holds the original: deploy the compacted copy, or reinstall a patch built for the original"));
            Value c = Value::Map();
            c.Set("plugin", S(name));
            c.Set("count", I(an.missingRefs));
            c.Set("examples", ex);
            c.Set("made_for_compacted", B(madeForCompacted));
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
    out.Set("order_free_lists", Value::List());  // field signatures whose list values verify may compare as sets: none
    out.Set("known_lookalikes", Value::List());  // "Plugin|FORMID|SIG@offset": old-looking bytes in undecoded data accepted as not FormIDs: none
    if (!catalogInfo.Members().empty()) out.Set("catalog_map", catalogInfo);
    {
        // What the plan stands on: phase 3 and verify refuse when any of it changed (PlanCheck).
        std::string listing, listingSha, err;
        if (!DataListing(data, overlay, &listing, &listingSha)) {
            fprintf(stderr, "eslify plan: cannot list the plugins of %ls\n", PW(data));
            return 2;
        }
        const fs::path listingFile = fs::path(outPlan) / L"data_listing.txt";
        if (!GuardedOutput("data_listing.txt", listingFile.wstring())) return 2;
        {
            std::ofstream f(skqe::edit::LongPathOf(listingFile), std::ios::binary | std::ios::trunc);
            f.write(listing.data(), static_cast<std::streamsize>(listing.size()));
        }
        Value in = Value::Map();
        std::string sha;
        const std::wstring exe = skqe::platform::ExePath();
        if (FileSha256(exe, &sha)) in.Set("exe_sha256", S(sha));
        if (FileSha256(ExeFolder() + L"patterns.json", &sha)) in.Set("patterns_sha256", S(sha));
        std::error_code e2;
        if (!loadOrder.empty() && fs::exists(loadOrder, e2) && FileSha256(loadOrder, &sha)) {
            Value pt = Value::Map();
            pt.Set("path", S(Narrow(fs::absolute(loadOrder, e2).wstring())));
            pt.Set("sha256", S(sha));
            in.Set("plugins_txt", pt);
        }
        in.Set("data_listing_sha256", S(listingSha));
        Value files = Value::List();
        for (const std::wstring& f : {mapJson, mapBase.wstring() + L".csv", (fs::path(outPlan) / Widen(targetName + "_FormIDMap.txt")).wstring(), listingFile.wstring()}) {
            if (!FileSha256(f, &sha)) continue;
            Value fv = Value::Map();
            fv.Set("file", S(Narrow(fs::path(f).filename().wstring())));
            fv.Set("sha256", S(sha));
            files.Items().push_back(std::move(fv));
        }
        in.Set("files", files);
        // The catalog map and map document an earlier run left in the out folder (what the run would replace): stamped, absent or not,
        // so that one placed there after this plan is caught by plan-check and by the run.
        if (!overlay.empty()) {
            Value oc = Value::List();
            for (const std::string& n : {targetName + "_FormIDMap.txt", targetName + ".json"}) {
                std::error_code eAbs;
                const fs::path p = fs::absolute(fs::path(overlay) / L"ESLification" / Widen(n), eAbs);
                Value v = Value::Map();
                v.Set("path", S(Narrow(p.wstring())));
                v.Set("sha256", S(FileSha256(p.wstring(), &sha) ? sha : std::string()));
                oc.Items().push_back(std::move(v));
            }
            in.Set("out_catalog_files", oc);
        }
        out.Set("inputs", in);
    }
    {
        std::ofstream f(skqe::edit::LongPathOf(planJson), std::ios::binary | std::ios::trunc);
        const std::string text = PrettyJson(out);
        f.write(text.data(), static_cast<std::streamsize>(text.size()));
        f.close();
        if (!f || !WritePlanStamp(planJson)) {
            fprintf(stderr, "eslify plan: cannot write %ls\n", PW(planJson));
            return 2;
        }
    }

    // ---- the summary --------------------------------------------------------------------------------------------
    Say("eslify plan: %s\n", targetName.c_str());
    Say("  data %s; load order %s\n", Narrow(data).c_str(), loadOrder.empty() ? "(none: every plugin counts as active)" : Narrow(loadOrder).c_str());
    Say("  range %s; %zu own record(s): %zu renumbered, %zu kept; next object ID %s; %s\n", rangeText.c_str(), ownCount, movedCount, ownCount - movedCount,
           HexN(nextObjectId & 0xFFFFFF, 6).c_str(), eslFile ? "an .esl file: no ESL flag is set" : "the ESL flag will be set");
    Say("  %s itself: %zu record(s) to visit, %d expected change(s)\n", targetName.c_str(), targetAn.visit.size(), targetAn.expected);
    if (const Value* cmv = out.Find("catalog_map")) {
        if (cmv->Find("error")) Say("  catalog map %s: not read (%s)\n", StrOf(*cmv, "file").c_str(), StrOf(*cmv, "error").c_str());
        else if (cmv->Find("identical")) {
            Say("  catalog map %s: %s the numbering above (%lld row(s))\n", StrOf(*cmv, "file").c_str(), cmv->Find("identical")->AsBool() ? "identical to" : "DIFFERS from",
                   static_cast<long long>(cmv->Find("rows")->AsInt()));
        }
    }
    Say("  dependents in Data: %zu (%d to update, %d need no change, %d anomalous, %d not active)\n", deps.size(), nUpdate, nNone, nAnomalous, nInactive);
    for (const auto& l : lines) {
        const DependentAnalysis& a = *l.an;
        Say("\n  %s%s\n", l.name.c_str(), l.active ? "" : "   (not active in plugins.txt)");
        if (l.status == "anomalous") {
            Say("    ANOMALOUS PATCH (%s): %d record(s) injected under %s's index; left as it is, not updated; most likely out of date: replace it\n",
                   l.note.c_str(), a.injectedCount, targetName.c_str());
            for (const auto& s : a.injected) Say("      injects %s\n", s.c_str());
        }
        Say("    %zu record(s) to visit: %d override(s), %d expected change(s)", a.visit.size(), a.overrides, a.expected);
        if (a.rawOnly) Say(", %d found only by the raw-byte scan", a.rawOnly);
        Say("\n");
        if (l.status == "no_change") Say("    needs no change\n");
        if (a.missingRefs) {
            Say("    CRITICAL: %d reference(s) to %s that no record answers, e.g.\n", a.missingRefs, targetName.c_str());
            for (const auto& s : a.missingExamples) Say("      %s\n", s.c_str());
            if (a.missingFromCatalogNew == a.missingRefs)
                Say("    all of them are new IDs of %s's catalog map: made for the compacted %s, but Data holds the original: deploy the compacted copy, or "
                       "reinstall a patch built for the original\n", targetName.c_str(), targetName.c_str());
        }
    }
    if (!unreadable.empty()) {
        Say("\n  %zu plugin(s) of Data do not read (not checked for %s):\n", unreadable.size(), targetName.c_str());
        for (size_t i = 0; i < unreadable.size() && i < 10; ++i) Say("    %s\n", unreadable[i].c_str());
    }
    Say("\n  plan: %ls\n", PW(planJson));
    Say("  map: %ls (+ .csv, %s_FormIDMap.txt)\n", PW(mapJson), PW(targetName));
    if (!stops.empty()) {
        Say("\n  NOT ELIGIBLE:\n");
        for (const auto& s : stops) Say("  STOP %s%s%s: %s\n", s.code.c_str(), s.plugin.empty() ? "" : " ", s.plugin.c_str(), s.message.c_str());
        return 2;
    }
    Say("\n  eligible\n");
    return 0;
}

// skqe-w eslify verify <plan dir | plan.json> --compacted <folder>
int CmdEslifyVerify(const std::vector<std::wstring>& args) {
    using namespace eslify;
    std::wstring planArg, compacted;
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == L"--compacted" && HasValue(args, i)) compacted = args[++i];
        else if (args[i].rfind(L"--", 0) == 0) {
            fprintf(stderr, "eslify verify: unknown option %ls\n", PW(args[i]));
            return 2;
        } else planArg = args[i];
    }
    if (planArg.empty() || compacted.empty()) {
        fprintf(stderr, "usage: skqe-w eslify verify <plan dir> --compacted <folder>\n");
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
        fprintf(stderr, "eslify verify: cannot read %ls%s%s\n", PW(planFile), err.empty() ? "" : ": ", PW(err));
        return 2;
    }
    if (StrOf(plan, "format") != "skqeedit-eslify-plan") {
        fprintf(stderr, "eslify verify: %ls is not an eslify plan\n", PW(planFile));
        return 2;
    }
    // The project of a run that wrote into an out folder cannot be verified again: the plan no longer describes what the run
    // read (Data's listing now differs and the originals the run replaced are in the project's backup folder).
    {
        std::string mt;
        skqe::Value mv;
        if (ReadFileText((planDir / L"out_manifest.json").wstring(), &mt) && skqe::ParseJson(mt, &mv, &err)) {
            const std::string st = StrOf(mv, "state");
            if (st == "done" || st == "committing") {
                fprintf(stderr,
                        "eslify verify: %ls is the project of a run that already wrote into its out folder (out_manifest.json, state %s), so its plan no longer describes what the run read: it cannot "
                        "be verified again. The run verified the staged plugins before it wrote anything and re-read every written file against the SHA-256 in out_manifest.json; "
                        "verify a plan made before a run (eslify plan, or the dry-run's project) instead\n",
                        PW(planDir), st.c_str());
                return 2;
            }
        }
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
            fprintf(stderr, "patterns.json: %s\n", e2.empty() ? "cannot read it next to skqe-w.exe" : e2.c_str());
            return 2;
        }
    }
    VerifyReport rep;
    {
        // The plan must still describe Data (the originals, the plugin listing, plugins.txt, the plan's own files, this
        // exe): else nothing is compared.
        std::vector<std::string> problems;
        const std::wstring exe = skqe::platform::ExePath();
        std::vector<std::string> notes;
        const bool fresh = PlanCheck(plan, planDir.wstring(), exe, ExeFolder() + L"patterns.json", &problems, &notes);
        for (const auto& n : notes) rep.lines.push_back("note  " + n);
        if (!fresh) {
            for (const auto& p : problems) {
                rep.lines.push_back("FAIL  " + p);
                ++rep.fails;
            }
            rep.lines.push_back("note  the plan no longer describes Data: nothing was compared. Plan again.");
        } else {
            std::vector<std::string> keep = rep.lines;
            rep = VerifyCompacted(plan, map, compacted, cat);
            rep.lines.insert(rep.lines.begin(), keep.begin(), keep.end());
        }
    }
    std::string body, shown;
    VerifyTexts(rep, planDir, compacted, &body, &shown);
    fputs(shown.c_str(), stdout);
    const fs::path verifyTxt = planDir / L"verify.txt";
    std::string verifyWhy;
    if (!skqe::MayWriteSideFile(verifyTxt.wstring(), {}, [](const std::string& head) { return head.empty() || head.compare(0, 21, "skqe-w eslify verify ") == 0 || head.compare(0, 23, "skqeedit eslify verify ") == 0; }, &verifyWhy)) {
        fprintf(stderr, "eslify verify: verify.txt not written: %s\n", verifyWhy.c_str());
    } else if (GuardedOutput("verify.txt", verifyTxt.wstring())) {
        std::ofstream f(skqe::edit::LongPathOf(verifyTxt), std::ios::binary | std::ios::trunc);
        f.write(body.data(), static_cast<std::streamsize>(body.size()));
    }
    return rep.fails ? 2 : 0;
}

// skqe-w eslify plan-check <plan dir | plan.json>: does the plan still describe Data? What `eslify run` (phase 3) calls first.
int CmdEslifyPlanCheck(const std::vector<std::wstring>& args) {
    using namespace eslify;
    if (args.size() != 1 || args[0].rfind(L"--", 0) == 0) {
        fprintf(stderr, "usage: skqe-w eslify plan-check <plan dir>\n");
        return 2;
    }
    fs::path planDir(args[0]), planFile;
    std::error_code ec;
    if (fs::is_directory(planDir, ec)) planFile = planDir / L"plan.json";
    else {
        planFile = planDir;
        planDir = planDir.parent_path();
    }
    std::string text, err;
    skqe::Value plan;
    if (!ReadFileText(planFile.wstring(), &text) || !skqe::ParseJson(text, &plan, &err)) {
        fprintf(stderr, "eslify plan-check: cannot read %ls%s%s\n", PW(planFile), err.empty() ? "" : ": ", PW(err));
        return 2;
    }
    std::vector<std::string> problems;
    const std::wstring exe = skqe::platform::ExePath();
    if (!BoolOfPlan(plan, "eligible")) problems.push_back("the plan says the plugin is not eligible");
    std::vector<std::string> notes;
    PlanCheck(plan, planDir.wstring(), exe, ExeFolder() + L"patterns.json", &problems, &notes);
    if (problems.empty()) {
        printf("plan-check: %ls still describes Data\n", PW(planFile));
        for (const auto& n : notes) printf("  note: %s\n", n.c_str());
        return 0;
    }
    printf("plan-check: %ls is stale or refused:\n", PW(planFile));
    for (const auto& p : problems) printf("  %s\n", p.c_str());
    return 2;
}

int CmdEslifyRun(const std::vector<std::wstring>& args);  // skqeedit_eslify_run.inc
int CmdEslifyRecover(bool rollback, const std::vector<std::wstring>& args, const char* command = "eslify");  // rollback | finish (skqeedit_eslify_run.inc)
int CmdEslifyScan(const std::vector<std::wstring>& args);  // skqeedit_eslify_scan.inc
int CmdEslifyPatch(const std::vector<std::wstring>& args);  // skqeedit_eslify_patch.inc
#include "skqeedit_eslify_headers.inc"

int CmdEslify(const std::vector<std::wstring>& args) {
    if (args.empty()) {
        fprintf(stderr, "usage: skqe-w eslify (plan | verify | plan-check | run | scan | patch | check-headers | rollback | finish) ... (try: skqe-w help)\n");
        return 2;
    }
    std::vector<std::wstring> rest(args.begin() + 1, args.end());
    if (args[0] == L"plan") return CmdEslifyPlan(rest);
    if (args[0] == L"verify") return CmdEslifyVerify(rest);
    if (args[0] == L"plan-check") return CmdEslifyPlanCheck(rest);
    if (args[0] == L"run") return CmdEslifyRun(rest);
    if (args[0] == L"rollback") return CmdEslifyRecover(true, rest);
    if (args[0] == L"finish") return CmdEslifyRecover(false, rest);
    if (args[0] == L"scan") return CmdEslifyScan(rest);
    if (args[0] == L"patch") return CmdEslifyPatch(rest);
    if (args[0] == L"check-headers") return CmdEslifyCheckHeaders(rest);
    fprintf(stderr, "eslify: unknown subcommand %ls (plan, verify, plan-check, run, scan, patch, check-headers)\n", PW(args[0]));
    return 2;
}
