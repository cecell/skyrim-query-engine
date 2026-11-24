// skqeedit eslify run (included by skqeedit.cpp inside its anonymous namespace, after skqeedit_eslify.inc). Doc:
// SKQEEDIT_REFERENCE.md.
//
// plan (overlay = the out folder) or a given plan, then: the target and every dependent that needs an update are
// renumbered into <project>\staging with apply-map, the staged plugins are verified against the plan, the outside files
// are staged (RunOutsideFiles), and only then does anything move into the out folder: a replaced file first goes to
// <project>\backup, every written file is re-read by SHA-256, out_manifest.json lists them all.

namespace eslify {

std::string TimeStampLocal() {
    time_t now = time(nullptr);
    tm lt;
    localtime_s(&lt, &now);
    char b[32];
    strftime(b, sizeof b, "%Y%m%d_%H%M%S", &lt);
    return b;
}

std::string IsoUtcNow() {
    time_t now = time(nullptr);
    tm utc;
    gmtime_s(&utc, &now);
    char b[32];
    strftime(b, sizeof b, "%Y-%m-%dT%H:%M:%SZ", &utc);
    return b;
}

// Case-insensitive component-wise comparison of two paths after resolving them (the second may not exist yet).
std::vector<std::wstring> PathParts(const fs::path& p) {
    std::error_code ec;
    fs::path c = fs::weakly_canonical(p, ec);
    if (ec) c = fs::absolute(p, ec);
    std::vector<std::wstring> parts;
    for (const auto& x : c) {
        std::wstring w = x.wstring();
        while (!w.empty() && (w.back() == L'\\' || w.back() == L'/')) w.pop_back();
        if (w.empty()) continue;
        for (auto& ch : w) ch = static_cast<wchar_t>(towlower(ch));
        parts.push_back(w);
    }
    return parts;
}

bool InsideOrSame(const fs::path& child, const fs::path& parent) {
    const auto a = PathParts(child), b = PathParts(parent);
    if (b.empty() || a.size() < b.size()) return false;
    return std::equal(b.begin(), b.end(), a.begin());
}

bool SameFolder(const fs::path& a, const fs::path& b) { return PathParts(a) == PathParts(b); }

const char* const kOutSentence = "an empty folder, or a folder holding existing eslification projects (it has an ESLification\\ folder)";

// The path as the plugin is spelled in a folder (Data's spelling goes into the project name and the manifest).
std::string SpelledIn(const std::wstring& folder, const std::string& name) {
    std::error_code ec;
    if (folder.empty()) return name;
    for (const auto& e : fs::directory_iterator(fs::path(folder), ec))
        if (Lower(Narrow(e.path().filename().wstring())) == Lower(name)) return Narrow(e.path().filename().wstring());
    return name;
}

bool WriteTextFile(const fs::path& p, const std::string& text) {
    if (!GuardedOutput("eslify run", p.wstring())) return false;
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(text.data(), static_cast<std::streamsize>(text.size()));
    f.close();
    return static_cast<bool>(f);
}

// Moves a file (a rename; across volumes a copy then a delete).
bool MoveFileTo(const fs::path& from, const fs::path& to) {
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    fs::rename(from, to, ec);
    if (!ec) return true;
    ec.clear();
    fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
    if (ec) return false;
    fs::remove(from, ec);
    return true;
}

std::string RelOf(const fs::path& base, const fs::path& p) {
    std::error_code ec;
    return Narrow(fs::relative(p, base, ec).wstring());
}

std::string LowerPath(std::string s) {
    for (auto& c : s) {
        if (c == '/') c = '\\';
        c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

// A path an outside pass hands back must stay inside the folder it is relative to.
bool SafeRelative(const std::wstring& rel) {
    if (rel.empty()) return false;
    const fs::path p(rel);
    if (p.is_absolute() || p.has_root_name() || p.has_root_directory()) return false;
    for (const auto& x : p)
        if (x == L"..") return false;
    return true;
}

struct RunFile {
    std::string rel;     // relative to the out folder
    std::string kind;    // plugin, map, script, config, facegen, voice, seq
    std::string source;  // out, loose, archive:<name>, generated
    std::string sha;     // of the staged bytes
    std::string replacedSha;
};

}  // namespace eslify

// skqeedit eslify run --data <Data> --plugin X.esp --out <folder> [...]  |  eslify run <plan dir> --out <folder> [...]
int CmdEslifyRun(const std::vector<std::wstring>& args) {
    using namespace eslify;
    std::wstring planArg, data, plugin, loadOrder, out, pex;
    bool loadOrderGiven = false, allPlugins = false, dryRun = false, noScripts = false, outGiven = false;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& a = args[i];
        if (a == L"--data" && i + 1 < args.size()) data = args[++i];
        else if (a == L"--plugin" && i + 1 < args.size()) plugin = args[++i];
        else if (a == L"--load-order" && i + 1 < args.size()) loadOrder = args[++i], loadOrderGiven = true;
        else if (a == L"--out" && i + 1 < args.size()) out = args[++i], outGiven = true;
        else if (a == L"--pex" && i + 1 < args.size()) pex = args[++i];
        else if (a == L"--all-plugins") allPlugins = true;
        else if (a == L"--dry-run") dryRun = true;
        else if (a == L"--no-scripts") noScripts = true;
        else if (a.rfind(L"--", 0) == 0) {
            fprintf(stderr, "eslify run: unknown option %ls\n", a.c_str());
            return 2;
        } else if (planArg.empty()) planArg = a;
        else {
            fprintf(stderr, "eslify run: more than one plan dir given\n");
            return 2;
        }
    }
    if (!outGiven || out.empty()) {
        fprintf(stderr, "eslify run: --out is required: %s\n", kOutSentence);
        return 2;
    }
    if (!planArg.empty() && (!data.empty() || !plugin.empty() || loadOrderGiven)) {
        fprintf(stderr, "eslify run: a plan dir carries its own --data, --plugin and --load-order: give the plan dir and --out only\n");
        return 2;
    }
    if (planArg.empty() && (data.empty() || plugin.empty())) {
        fprintf(stderr, "usage: skqeedit eslify run --data <Data> --plugin X.esp --out <folder> [--load-order plugins.txt] [--all-plugins] [--dry-run] [--pex <exe>] [--no-scripts]\n"
                        "       skqeedit eslify run <plan dir> --out <folder> [--all-plugins] [--dry-run] [--pex <exe>] [--no-scripts]\n");
        return 2;
    }

    std::error_code ec;
    const fs::path outDir = fs::absolute(fs::path(out), ec);

    // ---- the plan, when one is given: read before anything is made ------------------------------------------------
    fs::path planDir, planFile;
    skqe::Value plan;
    if (!planArg.empty()) {
        planDir = fs::path(planArg);
        if (fs::is_directory(planDir, ec)) planFile = planDir / L"plan.json";
        else {
            planFile = planDir;
            planDir = planDir.parent_path();
        }
        std::string text, err;
        if (!ReadFileText(planFile.wstring(), &text) || !skqe::ParseJson(text, &plan, &err)) {
            fprintf(stderr, "eslify run: cannot read %ls%s%s\n", planFile.c_str(), err.empty() ? "" : ": ", err.c_str());
            return 2;
        }
        if (StrOf(plan, "format") != "skqeedit-eslify-plan") {
            fprintf(stderr, "eslify run: %ls is not an eslify plan\n", planFile.c_str());
            return 2;
        }
        data = Widen(StrOf(plan, "data"));
        plugin = Widen(StrOf(plan, "plugin"));
        if (const skqe::Value* inputs = plan.Find("inputs"))
            if (const skqe::Value* pt = inputs->Find("plugins_txt")) loadOrder = Widen(StrOf(*pt, "path"));
    }

    // ---- the out folder ---------------------------------------------------------------------------------------------
    if (InsideOrSame(outDir, fs::path(data))) {
        fprintf(stderr, "eslify run: --out %ls is inside Data (%ls): the out folder must be a folder of its own; Data is never written\n", outDir.c_str(), data.c_str());
        return 2;
    }
    if (!GuardedOutput("--out", (outDir / L"ESLification" / L"x").wstring())) return 2;
    {
        bool fine = false;
        if (!fs::exists(outDir, ec)) {
            fine = true;
        } else if (fs::is_directory(outDir, ec)) {
            fine = fs::is_directory(outDir / L"ESLification", ec) || fs::is_empty(outDir, ec);
        }
        if (!fine) {
            fprintf(stderr, "eslify run: --out %ls is refused (it exists, is not empty and has no ESLification\\ folder): --out is required: %s\n", outDir.c_str(), kOutSentence);
            return 2;
        }
    }

    // ---- a given plan must be this out folder's and still describe Data -----------------------------------------------
    skqe::PatternCatalog cat;
    {
        std::string t, e2;
        if (!ReadFileText(ExeFolder() + L"patterns.json", &t) || !cat.Load(t, &e2)) {
            fprintf(stderr, "patterns.json: %s\n", e2.empty() ? "cannot read it next to skqeedit.exe" : e2.c_str());
            return 2;
        }
    }
    if (!planArg.empty()) {
        const std::string ov = StrOf(plan, "overlay");
        if (ov.empty()) {
            fprintf(stderr, "eslify run: %ls was made without --overlay, so it did not read %ls: make the plan with `eslify plan --overlay <out>` or `eslify run --dry-run --out <out>`\n",
                    planFile.c_str(), outDir.c_str());
            return 2;
        }
        if (!SameFolder(fs::path(Widen(ov)), outDir)) {
            fprintf(stderr, "eslify run: %ls was made for another out folder (%s), not %ls: plan again for this one\n", planFile.c_str(), ov.c_str(), outDir.c_str());
            return 2;
        }
        std::vector<std::string> problems, notes;
        wchar_t exe[MAX_PATH * 4];
        GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
        if (!BoolOfPlan(plan, "eligible")) problems.push_back("the plan says the plugin is not eligible");
        PlanCheck(plan, planDir.wstring(), exe, ExeFolder() + L"patterns.json", &problems, &notes);
        if (!problems.empty()) {
            fprintf(stderr, "eslify run: %ls is stale or refused:\n", planFile.c_str());
            for (const auto& p : problems) fprintf(stderr, "  %s\n", p.c_str());
            return 2;
        }
    } else if (!fs::is_directory(fs::path(data), ec)) {
        fprintf(stderr, "eslify run: --data %ls is not a folder\n", data.c_str());
        return 2;
    }

    // ---- the project folder ---------------------------------------------------------------------------------------------
    const std::string targetSpelled = SpelledIn(outDir.wstring(), SpelledIn(data, Narrow(fs::path(plugin).filename().wstring())));
    fs::path project;
    {
        const fs::path projects = outDir / L"ESLification" / L"projects";
        for (int n = 1;; ++n) {
            std::string name = targetSpelled + "_" + TimeStampLocal() + (n > 1 ? "_" + std::to_string(n) : std::string()) + (dryRun ? "_dry-run" : "");
            project = projects / Widen(name);
            if (!fs::exists(project, ec)) break;
        }
    }
    if (!GuardedOutput("eslify run", (project / L"run.txt").wstring())) return 2;
    fs::create_directories(project, ec);
    if (ec || !fs::is_directory(project, ec)) {
        fprintf(stderr, "eslify run: cannot make %ls\n", project.c_str());
        return 2;
    }

    std::string runText;
    g_tee = &runText;
    auto finish = [&](int rc) {
        g_tee = nullptr;
        WriteTextFile(project / L"run.txt", runText);
        return rc;
    };
    Say("skqeedit eslify run  %s\n", IsoUtcNow().c_str());
    Say("  out %s\n  project %s\n", Narrow(outDir.wstring()).c_str(), Narrow(project.wstring()).c_str());

    if (planArg.empty()) {
        PlanRequest rq;
        rq.data = data;
        rq.plugin = plugin;
        rq.loadOrder = loadOrder;
        rq.loadOrderGiven = loadOrderGiven;
        rq.outPlan = project.wstring();
        rq.overlay = outDir.wstring();
        rq.overwrite = true;
        const int rc = EslifyPlanCore(rq);
        if (rc != 0) {
            Say("eslify run: not eligible: nothing was staged, nothing was written outside %s\n", Narrow(project.wstring()).c_str());
            return finish(2);
        }
        planDir = project;
        planFile = project / L"plan.json";
        std::string text, err;
        if (!ReadFileText(planFile.wstring(), &text) || !skqe::ParseJson(text, &plan, &err)) {
            Say("eslify run: cannot read the plan just made: %s\n", err.c_str());
            return finish(2);
        }
        if (const skqe::Value* inputs = plan.Find("inputs"))
            if (const skqe::Value* pt = inputs->Find("plugins_txt")) loadOrder = Widen(StrOf(*pt, "path"));
    } else {
        // The plan is copied into this project: its own files (the plan, its stamp, the listing, the map files).
        std::set<std::wstring> names{L"plan.json", L"plan.sha256", L"data_listing.txt"};
        if (const skqe::Value* inputs = plan.Find("inputs"))
            if (const skqe::Value* files = inputs->Find("files"))
                for (const skqe::Value& f : files->Items()) names.insert(Widen(StrOf(f, "file")));
        for (const auto& n : names) {
            fs::copy_file(planDir / n, project / n, fs::copy_options::overwrite_existing, ec);
            if (ec) {
                Say("eslify run: cannot copy %ls into the project folder: %s\n", n.c_str(), ec.message().c_str());
                return finish(2);
            }
        }
        Say("  plan %s (checked: it still describes Data and the out folder)\n", Narrow(planDir.wstring()).c_str());
        planDir = project;
        planFile = project / L"plan.json";
    }

    const skqe::Value* targetV = plan.Find("target");
    const std::string targetName = StrOf(plan, "plugin");
    if (!targetV || targetName.empty() || !BoolOfPlan(plan, "eligible")) {
        Say("eslify run: the plan is not eligible\n");
        return finish(2);
    }
    const int ownIndex = static_cast<int>(targetV->Find("own_index") ? targetV->Find("own_index")->AsInt() : 0);
    const bool eslFlag = BoolOfPlan(*targetV, "esl_flag");
    MapDocument map;
    {
        std::string err;
        const skqe::Value* mm = plan.Find("map");
        if (!mm || !ReadMapDocument((project / Widen(StrOf(*mm, "json"))).wstring(), &map, &err)) {
            Say("eslify run: cannot read the plan's map: %s\n", err.c_str());
            return finish(2);
        }
    }
    std::map<std::string, std::wstring> readFrom;  // lower plugin name -> the file the plan read
    if (const skqe::Value* st = plan.Find("stamps"))
        for (const skqe::Value& s : st->Items()) readFrom[Lower(StrOf(s, "plugin"))] = Widen(StrOf(s, "path"));
    auto sourceOf = [&](const std::string& name) {
        auto it = readFrom.find(Lower(name));
        return it != readFrom.end() && InsideOrSame(fs::path(it->second), outDir) ? std::string("out") : std::string("loose");
    };

    struct Dep {
        std::string name, status, code, message;
        std::vector<std::string> injected;
        int injectedCount = 0;
    };
    std::vector<Dep> deps;
    if (const skqe::Value* dl = plan.Find("dependents"))
        for (const skqe::Value& d : dl->Items()) {
            Dep x;
            x.name = StrOf(d, "plugin");
            x.status = StrOf(d, "status");
            x.code = StrOf(d, "apply_map_code");
            x.message = StrOf(d, "message");
            if (const skqe::Value* inj = d.Find("injected_records"))
                for (const skqe::Value& v : inj->Items()) x.injected.push_back(v.AsString());
            x.injectedCount = static_cast<int>(d.Find("injected_count") ? d.Find("injected_count")->AsInt() : 0);
            deps.push_back(std::move(x));
        }
    std::vector<std::string> updated, untouched;
    for (const auto& d : deps) (d.status == "update" ? updated : untouched).push_back(d.name);

    const std::wstring catalogTxt = (project / Widen(targetName + "_FormIDMap.txt")).wstring();
    const std::string mapTxtRel = "ESLification\\" + targetName + "_FormIDMap.txt";
    const std::string mapJsonRel = "ESLification\\" + targetName + ".json";
    const std::string mapCsvRel = "ESLification\\" + targetName + ".csv";
    const std::wstring pluginsTxt = loadOrder;

    auto outsideContext = [&](bool dry) {
        skqe::edit::OutsideContext c;
        c.dataDir = data;
        c.outDir = outDir.wstring();
        c.stagingDir = (project / L"staging").wstring();
        c.projectDir = project.wstring();
        c.loadOrderPath = pluginsTxt;
        c.allPlugins = allPlugins;
        c.dryRun = dry;
        c.targetName = targetName;
        c.ownIndex = ownIndex;
        c.map = &map;
        c.catalogMapPath = catalogTxt;
        c.dependentsWritten = updated;
        c.pexPath = pex;
        c.noScripts = noScripts;
        return c;
    };
    auto sayOutside = [&](const skqe::edit::OutsideResult& r) {
        for (const auto& n : r.notes) Say("  note: %s\n", n.c_str());
        for (const auto& w : r.warnings) Say("  WARN: %s\n", w.c_str());
        for (const auto& p : r.pending) Say("  pending: %s\n", p.c_str());
        for (const auto& e : r.errors) Say("  ERROR: %s\n", e.c_str());
    };

    // The injection report: anomalous patches (and any plugin the plan leaves alone for a reason) are never touched.
    skqe::Value injection = skqe::Value::List();
    {
        bool head = false;
        for (const auto& d : deps) {
            if (d.status != "anomalous") continue;
            if (!head) {
                Say("\nINJECTION REPORT: these plugins inject records into %s or were made for another version of it; they are left as they are:\n", targetName.c_str());
                head = true;
            }
            Say("  %s (%s): %d injected record(s)%s\n", d.name.c_str(), d.code.c_str(), d.injectedCount, d.message.empty() ? "" : (", " + d.message).c_str());
            for (const auto& r : d.injected) Say("    injects %s\n", r.c_str());
            skqe::Value v = skqe::Value::Map();
            v.Set("plugin", S(d.name));
            v.Set("code", S(d.code));
            v.Set("injected_count", I(d.injectedCount));
            skqe::Value recs = skqe::Value::List();
            for (const auto& r : d.injected) recs.Items().push_back(S(r));
            v.Set("records", recs);
            if (!d.message.empty()) v.Set("message", S(d.message));
            injection.Items().push_back(std::move(v));
        }
    }

    // ---- --dry-run: the inventory, nothing else --------------------------------------------------------------------------
    if (dryRun) {
        skqe::edit::OutsideResult outside = skqe::edit::RunOutsideFiles(outsideContext(true));
        sayOutside(outside);
        std::string w = "# eslify run --dry-run: what a run would write into " + Narrow(outDir.wstring()) + "\r\n";
        skqe::Value would = skqe::Value::List();
        auto line = [&](const std::string& kind, const std::string& rel, const std::string& source, const std::string& note) {
            w += kind + "  " + rel + "  <- " + source + (note.empty() ? "" : "  (" + note + ")") + "\r\n";
            skqe::Value v = skqe::Value::Map();
            v.Set("path", S(rel));
            v.Set("kind", S(kind));
            v.Set("source", S(source));
            would.Items().push_back(std::move(v));
        };
        line("plugin", targetName, sourceOf(targetName), eslFlag ? "the target; renumbered, ESL flag set" : "the target; renumbered");
        for (const auto& n : updated) line("plugin", n, sourceOf(n), "dependent; references renumbered");
        line("map", mapTxtRel, "generated", "");
        line("map", mapJsonRel, "generated", "");
        line("map", mapCsvRel, "generated", "");
        for (const auto& f : outside.files) line(f.kind, Narrow(f.relPath), f.source, "");
        w += "\r\n# not touched (anomalous patches, and plugins that need no change)\r\n";
        for (const auto& d : deps)
            if (d.status != "update") w += d.name + "  " + (d.status == "anomalous" ? "anomalous (" + d.code + "): left as it is" : std::string("needs no change: not written")) + "\r\n";
        for (const auto& p : outside.pending) w += "\r\n# pending: " + p + "\r\n";
        if (!WriteTextFile(project / L"would_write.txt", w)) return finish(2);
        {
            skqe::Value of = skqe::Value::Map();
            of.Set("status", S("inventoried"));
            if (const skqe::Value* old = plan.Find("outside_files"))
                if (const skqe::Value* named = old->Find("files_named_by_ids")) of.Set("files_named_by_ids", *named);
            of.Set("would_write", would);
            skqe::Value ns = skqe::Value::List();
            for (const auto& n : outside.notes) ns.Items().push_back(S(n));
            of.Set("notes", ns);
            skqe::Value ws = skqe::Value::List();
            for (const auto& n : outside.warnings) ws.Items().push_back(S(n));
            of.Set("warnings", ws);
            skqe::Value ps = skqe::Value::List();
            for (const auto& n : outside.pending) ps.Items().push_back(S(n));
            of.Set("pending", ps);
            plan.Set("outside_files", of);
            const std::string text = PrettyJson(plan);
            if (!WriteTextFile(planFile, text) || !WritePlanStamp(planFile)) {
                Say("eslify run: cannot update the plan\n");
                return finish(2);
            }
        }
        Say("\neslify run --dry-run: %zu file(s) would be written (see %s); nothing was written outside the project folder\n", would.Items().size(),
            Narrow((project / L"would_write.txt").wstring()).c_str());
        Say("  run it for real with: eslify run %s --out %s\n", Narrow(project.wstring()).c_str(), Narrow(outDir.wstring()).c_str());
        return finish(0);
    }

    // ---- staging: renumber the target and every dependent the plan says to update ---------------------------------------------
    const fs::path staging = project / L"staging";
    auto dropStaging = [&] {
        std::error_code e2;
        fs::remove_all(staging, e2);
    };
    auto fail = [&](const std::string& why) {
        Say("eslify run: %s\n", why.c_str());
        dropStaging();
        Say("eslify run: FAILED: nothing was written into %s (the project folder keeps the plan and this log)\n", Narrow(outDir.wstring()).c_str());
        return finish(2);
    };
    if (!GuardedOutput("eslify run", (staging / L"x").wstring())) return finish(2);
    dropStaging();
    fs::create_directories(staging, ec);
    MapDocument finalDoc = map;
    finalDoc.dependents.clear();
    finalDoc.anomalous.clear();
    {
        const std::string mapJson = Narrow((project / Widen(StrOf(*plan.Find("map"), "json"))).wstring());
        std::vector<std::string> stagedNames{targetName};
        stagedNames.insert(stagedNames.end(), updated.begin(), updated.end());
        for (size_t i = 0; i < stagedNames.size(); ++i) {
            const std::string& name = stagedNames[i];
            auto from = readFrom.find(Lower(name));
            if (from == readFrom.end() || from->second.empty()) return fail(name + ": the plan does not say which file it read: plan again");
            skqe::Value op = skqe::Value::Map();
            op.Set("op", S("apply-map"));
            op.Set("map", S(mapJson));
            op.Set("check_target", B(false));
            if (i == 0 && eslFlag) op.Set("esl", B(true));
            OutputArgs o;
            o.out = (staging / Widen(name)).wstring();
            o.data = data;
            o.overwrite = true;
            o.noMapDoc = true;
            RunResult r;
            RunOne(from->second, {op}, o, &r);
            if (!r.ok) {
                const OpResult* res = r.results.empty() ? nullptr : &r.results.back();
                return fail(name + ": apply-map refused it" + (res ? ": " + (res->code.empty() ? std::string() : res->code + ": ") + res->message : std::string()) +
                            (r.json.empty() ? std::string() : " [" + r.json.substr(0, 300) + "]"));
            }
            if (i > 0 && !r.results.empty() && r.results.back().mapApplied) {
                const MapApplied& a = *r.results.back().mapApplied;
                DependentSection d;
                d.plugin = name;
                IdentityOf(from->second, &d.original);
                IdentityOf(o.out, &d.updated);
                d.usesRecords = a.usesRecords;
                d.map = a.used;
                finalDoc.dependents.push_back(std::move(d));
            }
        }
        Say("  staged %zu plugin(s): %s%s\n", stagedNames.size(), targetName.c_str(), updated.empty() ? "" : (" and " + std::to_string(updated.size()) + " dependent(s)").c_str());
    }

    // ---- verify the staged plugins -----------------------------------------------------------------------------------------
    {
        VerifyReport rep = VerifyCompacted(plan, map, staging.wstring(), cat);
        std::string body, shown;
        VerifyTexts(rep, project, staging.wstring(), &body, &shown);
        WriteTextFile(project / L"verify.txt", body);
        Say("\n%s", shown.c_str());
        if (rep.fails) return fail("the staged plugins failed verify: " + std::to_string(rep.fails) + " problem(s) (verify.txt)");
    }

    // ---- the outside files -------------------------------------------------------------------------------------------------
    skqe::edit::OutsideResult outside = skqe::edit::RunOutsideFiles(outsideContext(false));
    sayOutside(outside);
    if (!outside.errors.empty()) return fail("the outside files stopped the run (" + std::to_string(outside.errors.size()) + " error(s) above)");

    // ---- the map files, staged beside everything else ---------------------------------------------------------------------------
    {
        IdentityOf((staging / Widen(targetName)).wstring(), &finalDoc.compacted);
        for (const auto& d : deps) {
            if (d.status != "anomalous") continue;
            AnomalousPatch a;
            a.plugin = d.name;
            auto from = readFrom.find(Lower(d.name));
            if (from != readFrom.end()) IdentityOf(from->second, &a.identity);
            a.status = d.message.empty() ? std::string() : d.message;
            a.records = d.injected;
            finalDoc.anomalous.push_back(std::move(a));
        }
        std::string err;
        const fs::path catDir = staging / L"ESLification";
        fs::create_directories(catDir, ec);
        if (!WriteMapDocument((catDir / Widen(targetName)).wstring(), finalDoc, &err)) return fail("cannot write the map document: " + err);
        fs::copy_file(catalogTxt, catDir / Widen(targetName + "_FormIDMap.txt"), fs::copy_options::overwrite_existing, ec);
        if (ec) return fail("cannot stage the catalog map: " + ec.message());
    }

    // ---- what is staged is exactly what is listed -------------------------------------------------------------------------------
    std::vector<RunFile> files;
    {
        std::map<std::string, RunFile> byRel;  // lower rel
        auto add = [&](const std::string& rel, const std::string& kind, const std::string& source) {
            RunFile f;
            f.rel = rel;
            f.kind = kind;
            f.source = source;
            byRel[LowerPath(rel)] = f;
        };
        add(targetName, "plugin", sourceOf(targetName));
        for (const auto& n : updated) add(n, "plugin", sourceOf(n));
        add(mapTxtRel, "map", "generated");
        add(mapJsonRel, "map", "generated");
        add(mapCsvRel, "map", "generated");
        for (const auto& f : outside.files) {
            if (!SafeRelative(f.relPath)) return fail("the outside pass returned a path outside the out folder: " + Narrow(f.relPath));
            const std::string rel = Narrow(fs::path(f.relPath).make_preferred().wstring());
            if (byRel.count(LowerPath(rel))) return fail("the outside pass returned " + rel + ", which the run writes itself");
            add(rel, f.kind.empty() ? "other" : f.kind, f.source.empty() ? "generated" : f.source);
        }
        std::set<std::string> seen;
        for (auto it = fs::recursive_directory_iterator(staging, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            std::error_code e2;
            if (!it->is_regular_file(e2)) continue;
            const std::string rel = RelOf(staging, it->path());
            auto f = byRel.find(LowerPath(rel));
            if (f == byRel.end()) return fail("an unlisted file was staged: " + rel);
            seen.insert(f->first);
            if (!FileSha256(it->path().wstring(), &f->second.sha)) return fail("cannot read the staged file " + rel);
        }
        for (const auto& [low, f] : byRel) {
            if (!seen.count(low)) return fail("a listed file was not staged: " + f.rel);
            files.push_back(f);
        }
        // The pass says what it staged: its hashes must be the bytes there.
        for (const auto& f : outside.files) {
            const std::string rel = Narrow(fs::path(f.relPath).make_preferred().wstring());
            for (const auto& r : files)
                if (LowerPath(r.rel) == LowerPath(rel) && !f.sha256.empty() && Lower(f.sha256) != Lower(r.sha)) return fail(rel + ": its SHA-256 is not the one the outside pass reported");
        }
        std::sort(files.begin(), files.end(), [](const RunFile& a, const RunFile& b) {
            const bool pa = a.kind == "plugin", pb = b.kind == "plugin";
            return pa != pb ? pa : LowerPath(a.rel) < LowerPath(b.rel);
        });
    }

    // ---- commit: backup what is replaced, move the staged files in, re-read them --------------------------------------------------
    struct Moved {
        fs::path dest, backup;
        bool in = false;
    };
    std::vector<Moved> moved;
    auto rollback = [&] {
        for (auto it = moved.rbegin(); it != moved.rend(); ++it) {
            std::error_code e2;
            if (it->in) fs::remove(it->dest, e2);
            if (!it->backup.empty() && fs::exists(it->backup, e2)) MoveFileTo(it->backup, it->dest);
        }
    };
    size_t replacedCount = 0;
    for (auto& f : files) {
        const fs::path dest = outDir / Widen(f.rel), src = staging / Widen(f.rel);
        if (!GuardedOutput("eslify run", dest.wstring())) {
            rollback();
            return fail(f.rel + ": refused: the save guard");
        }
        Moved m;
        m.dest = dest;
        std::string existing;
        if (fs::exists(dest, ec)) {
            if (!FileSha256(dest.wstring(), &existing)) {
                rollback();
                return fail(f.rel + ": cannot read the file it would replace");
            }
        }
        if (!existing.empty() && existing == f.sha) {
            // Already there, byte for byte.
            fs::remove(src, ec);
            continue;
        }
        if (!existing.empty()) {
            m.backup = project / L"backup" / Widen(f.rel);
            if (!GuardedOutput("eslify run", m.backup.wstring()) || !MoveFileTo(dest, m.backup)) {
                rollback();
                return fail(f.rel + ": cannot move the file it replaces to the backup");
            }
            f.replacedSha = existing;
            ++replacedCount;
        }
        moved.push_back(m);
        if (!MoveFileTo(src, dest)) {
            rollback();
            return fail(f.rel + ": cannot move it into the out folder");
        }
        moved.back().in = true;
    }
    for (const auto& f : files) {
        std::string now;
        if (!FileSha256((outDir / Widen(f.rel)).wstring(), &now) || now != f.sha) {
            rollback();
            return fail(f.rel + ": re-read from the out folder, its SHA-256 is not the staged bytes' (the commit was undone)");
        }
    }
    dropStaging();

    // ---- the manifest -----------------------------------------------------------------------------------------------------------------
    {
        skqe::Value mf = skqe::Value::Map();
        mf.Set("format", S("skqeedit-eslify-manifest"));
        mf.Set("version", I(1));
        mf.Set("created", S(IsoUtcNow()));
        mf.Set("plugin", S(targetName));
        mf.Set("out", S(Narrow(outDir.wstring())));
        mf.Set("data", S(Narrow(data)));
        mf.Set("project", S(Narrow(project.wstring())));
        skqe::Value fl = skqe::Value::List();
        for (const auto& f : files) {
            skqe::Value v = skqe::Value::Map();
            v.Set("path", S(f.rel));
            v.Set("kind", S(f.kind));
            v.Set("source", S(f.source));
            v.Set("sha256", S(f.sha));
            if (!f.replacedSha.empty()) v.Set("replaced_sha256", S(f.replacedSha));
            fl.Items().push_back(std::move(v));
        }
        mf.Set("files", fl);
        skqe::Value left = skqe::Value::List();
        for (const auto& n : untouched) left.Items().push_back(S(n));
        mf.Set("not_written", left);
        mf.Set("injection_report", injection);
        auto strList = [](const std::vector<std::string>& v) {
            skqe::Value l = skqe::Value::List();
            for (const auto& x : v) l.Items().push_back(S(x));
            return l;
        };
        mf.Set("pending", strList(outside.pending));
        mf.Set("warnings", strList(outside.warnings));
        mf.Set("notes", strList(outside.notes));
        if (!WriteTextFile(project / L"out_manifest.json", PrettyJson(mf))) {
            Say("eslify run: the files are in the out folder, but out_manifest.json cannot be written\n");
            return finish(2);
        }
    }
    Say("\neslify run: %s done: %zu file(s) written into %s (%zu replaced; the replaced files are in %s)\n", targetName.c_str(), files.size(), Narrow(outDir.wstring()).c_str(),
        replacedCount, Narrow((project / L"backup").wstring()).c_str());
    Say("  manifest %s\n", Narrow((project / L"out_manifest.json").wstring()).c_str());
    return finish(0);
}
