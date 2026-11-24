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

// The folder every write of the run is checked against: nothing the run writes may resolve (past junctions and links) into it.
std::wstring g_runData;

// A path the run would write: refused in a game folder, and inside --data once junctions and links are resolved.
bool RunPathOk(const fs::path& p, const char* what = "eslify run") {
    if (!GuardedOutput(what, p.wstring())) return false;
    if (!g_runData.empty() && InsideOrSame(p, fs::path(g_runData))) {
        fprintf(stderr, "%s %ls: refused: it is inside Data (%ls) once junctions and links are resolved: Data is never written\n", what, p.c_str(), g_runData.c_str());
        return false;
    }
    return true;
}

bool WriteTextFile(const fs::path& p, const std::string& text) {
    if (!RunPathOk(p)) return false;
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(text.data(), static_cast<std::streamsize>(text.size()));
    f.close();
    return static_cast<bool>(f);
}

bool Exists(const fs::path& p) {
    std::error_code ec;
    return fs::exists(fs::symlink_status(p, ec));
}

// Moves a file to a place where nothing is: never opens an existing file for writing (an existing destination may be a hard
// link of a file somewhere else). Across volumes the bytes go to a temporary file beside the destination, which is then renamed.
bool MoveFileTo(const fs::path& from, const fs::path& to) {
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    if (Exists(to)) return false;
    if (MoveFileExW(from.c_str(), to.c_str(), 0)) return true;
    if (GetLastError() != ERROR_NOT_SAME_DEVICE) return false;
    const fs::path part = to.wstring() + L".skqe-part";
    DeleteFileW(part.c_str());
    if (!CopyFileW(from.c_str(), part.c_str(), TRUE)) return false;
    if (!MoveFileExW(part.c_str(), to.c_str(), 0)) {
        DeleteFileW(part.c_str());
        return false;
    }
    if (!DeleteFileW(from.c_str())) {
        DeleteFileW(to.c_str());
        return false;
    }
    return true;
}

// Can the file be renamed or deleted right now (nobody holds it open without delete sharing, it is not read-only)?
bool CanReplace(const fs::path& p) {
    HANDLE h = CreateFileW(p.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}

// One run at a time per out folder: the lock file is held open with no sharing, and is deleted when the handle closes, so a run
// that dies releases it (a file left behind by a dead process is no lock).
struct RunLock {
    HANDLE h = INVALID_HANDLE_VALUE;
    bool Take(const fs::path& p) {
        h = CreateFileW(p.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        const std::string who = "eslify run, process " + std::to_string(GetCurrentProcessId()) + "\r\n";
        DWORD n = 0;
        WriteFile(h, who.data(), static_cast<DWORD>(who.size()), &n, nullptr);
        return true;
    }
    ~RunLock() {
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
};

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
    std::string oldPath;     // a renamed file (FaceGen, voice): the path it was renamed from
    bool unchanged = false;  // already in the out folder byte for byte: not written, not backed up
};

}  // namespace eslify

// skqeedit eslify run --data <Data> --plugin X.esp --out <folder> [...]  |  eslify run <plan dir> --out <folder> [...]
int CmdEslifyRun(const std::vector<std::wstring>& args) {
    using namespace eslify;
    std::wstring planArg, data, plugin, loadOrder, out, pex;
    bool loadOrderGiven = false, allPlugins = false, dryRun = false, noScripts = false, outGiven = false, replaceCatalogMap = false;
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
        else if (a == L"--replace-catalog-map") replaceCatalogMap = true;
        else if (a == L"--out") {
            fprintf(stderr, "eslify run: --out is required: %s\n", kOutSentence);
            return 2;
        } else if (a == L"--data" || a == L"--plugin" || a == L"--load-order" || a == L"--pex") {
            fprintf(stderr, "eslify run: %ls needs a value\n", a.c_str());
            return 2;
        } else if (a.rfind(L"--", 0) == 0) {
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
    fs::path planDir, planFile, givenPlanDir;
    std::string usedWhy;  // set when the plan given was already run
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
        givenPlanDir = planDir;
        // A plan whose project was committed has been used: the out folder is not what it read.
        {
            std::string& why = usedWhy;
            if (fs::exists(planDir / L"committed.txt", ec)) {
                std::string t;
                ReadFileText((planDir / L"committed.txt").wstring(), &t);
                why = "run into the out folder: " + (t.empty() ? std::string("(committed.txt)") : t.substr(0, t.find_first_of("\r\n")));
            } else if (std::string mt; ReadFileText((planDir / L"out_manifest.json").wstring(), &mt)) {
                skqe::Value mv;
                std::string e3;
                if (skqe::ParseJson(mt, &mv, &e3)) {
                    const std::string st = StrOf(mv, "state");
                    if (st == "done" || st == "committing") why = "it is the project of a run that wrote into the out folder (out_manifest.json, state " + st + ")";
                }
            }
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
    g_runData = data;
    if (!GuardedOutput("--out", (outDir / L"x.esp").wstring()) || !GuardedOutput("--out", (outDir / L"ESLification" / L"x").wstring())) return 2;
    // Nothing the run writes may lead, through a junction or a link under the out folder, into Data.
    for (const wchar_t* sub : {L"x.esp", L"ESLification\\x", L"ESLification\\run.lock", L"ESLification\\projects\\x\\x"})
        if (!RunPathOk(outDir / sub, "--out")) return 2;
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
    // One run at a time per out folder.
    RunLock lock;
    fs::create_directories(outDir / L"ESLification", ec);
    if (!lock.Take(outDir / L"ESLification" / L"run.lock")) {
        fprintf(stderr, "eslify run: another eslify run is using %ls (%ls is held open by it): wait for it, or if no run is going on, close whatever holds that file\n", outDir.c_str(),
                (outDir / L"ESLification" / L"run.lock").c_str());
        return 2;
    }
    // A run that died while it was writing (its manifest still says "committing") leaves the out folder half written.
    for (auto it = fs::directory_iterator(outDir / L"ESLification" / L"projects", ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        std::string mt;
        if (!ReadFileText((it->path() / L"out_manifest.json").wstring(), &mt)) continue;
        skqe::Value mv;
        std::string e3;
        if (!skqe::ParseJson(mt, &mv, &e3) || StrOf(mv, "state") != "committing") continue;
        fprintf(stderr,
                "eslify run: %ls has an out_manifest.json in state \"committing\": an earlier run stopped while it was writing into %ls, so some files there may be half done.\n"
                "  to recover: put every file the manifest lists with a replaced_sha256 back from %ls\\backup, delete the listed files that have none, then set \"state\" in that manifest to\n"
                "  \"recovered\" (or delete the manifest) and run again\n",
                it->path().c_str(), outDir.c_str(), it->path().c_str());
        return 2;
    }
    ec.clear();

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
        if (!usedWhy.empty()) {
            fprintf(stderr, "eslify run: %ls was already run (%s): the out folder is no longer what it read: plan again (eslify run --dry-run --out <out>)\n", planFile.c_str(), usedWhy.c_str());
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
    if (!RunPathOk(project / L"run.txt")) return 2;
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
        rq.replaceCatalogMap = replaceCatalogMap;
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
    std::map<std::string, std::string> stampSha;   // lower plugin name -> the SHA-256 the plan stamped
    if (const skqe::Value* st = plan.Find("stamps"))
        for (const skqe::Value& s : st->Items()) {
            readFrom[Lower(StrOf(s, "plugin"))] = Widen(StrOf(s, "path"));
            stampSha[Lower(StrOf(s, "plugin"))] = StrOf(s, "sha256");
        }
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
        c.loadOrder = pluginsTxt;
        c.allPlugins = allPlugins;
        c.dryRun = dry;
        c.targetPlugin = targetName;
        c.ownIndex = static_cast<uint32_t>(ownIndex);
        c.map = &map;
        c.catalogMapPath = catalogTxt;
        c.pexExe = pex;
        c.exeDir = ExeFolder();
        c.noScripts = noScripts;
        return c;
    };
    // The pass: false (or errors in the result) means the run must not write anything.
    auto runOutside = [&](bool dry, skqe::edit::OutsideResult* r) {
        const bool started = skqe::edit::RunOutsideFiles(outsideContext(dry), r);
        if (!started && r->errors.empty()) r->errors.push_back("the outside files pass could not start");
        return started && r->errors.empty();
    };
    auto sayOutside = [&](const skqe::edit::OutsideResult& r) {
        for (const auto& n : r.notes) Say("  note: %s\n", n.c_str());
        for (const auto& w : r.warnings) Say("  WARN: %s\n", w.c_str());
        for (const auto& p : r.pending) Say("  pending: %s\n", p.c_str());
        for (const auto& e : r.errors) Say("  ERROR: %s\n", e.c_str());
    };

    // What the outside pass found, for plan.json (a dry run) and out_manifest.json.
    auto strList = [](const std::vector<std::string>& v) {
        skqe::Value l = skqe::Value::List();
        for (const auto& x : v) l.Items().push_back(S(x));
        return l;
    };
    auto outsideJson = [&](const skqe::edit::OutsideResult& r) {
        skqe::Value o = skqe::Value::Map();
        skqe::Value counts = skqe::Value::Map();
        for (size_t k = 0; k < skqe::edit::kOutsideKinds; ++k) counts.Set(skqe::edit::OutsideKindName(static_cast<skqe::edit::OutsideKind>(k)), I(static_cast<int64_t>(r.counts[k])));
        o.Set("counts", counts);
        skqe::Value fl = skqe::Value::List();
        for (const auto& f : r.files) {
            skqe::Value v = skqe::Value::Map();
            v.Set("kind", S(skqe::edit::OutsideKindName(f.kind)));
            v.Set("path", S(f.path));
            if (!f.oldPath.empty()) v.Set("old_path", S(f.oldPath));
            v.Set("source", S(f.source));
            fl.Items().push_back(std::move(v));
        }
        o.Set("files", fl);
        o.Set("notes", strList(r.notes));
        o.Set("warnings", strList(r.warnings));
        o.Set("errors", strList(r.errors));
        o.Set("pending", strList(r.pending));
        skqe::Value sc = skqe::Value::Map();
        sc.Set("ran", B(r.scripts.ran));
        sc.Set("pex_exit_code", I(r.scripts.pexExitCode));
        sc.Set("patched", strList(r.scripts.patched));
        sc.Set("computed_formids", strList(r.scripts.computed));
        sc.Set("literals_not_in_map", strList(r.scripts.notInMap));
        sc.Set("unreadable", strList(r.scripts.unreadable));
        o.Set("scripts", sc);
        return o;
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
        skqe::edit::OutsideResult outside;
        const bool outsideOk = runOutside(true, &outside);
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
        for (const auto& f : outside.files) line(skqe::edit::OutsideKindName(f.kind), f.path, f.source, f.oldPath.empty() ? std::string() : "renamed from " + f.oldPath);
        w += "\r\n# not touched (anomalous patches, and plugins that need no change)\r\n";
        for (const auto& d : deps)
            if (d.status != "update") w += d.name + "  " + (d.status == "anomalous" ? "anomalous (" + d.code + "): left as it is" : std::string("needs no change: not written")) + "\r\n";
        for (const auto& p : outside.pending) w += "\r\n# pending (not regenerated, left as it is): " + p + "\r\n";
        if (outside.scripts.ran || !outside.scripts.computed.empty() || !outside.scripts.notInMap.empty() || !outside.scripts.unreadable.empty()) {
            w += "\r\n# scripts\r\n";
            for (const auto& x : outside.scripts.patched) w += "patched: " + x + "\r\n";
            for (const auto& x : outside.scripts.computed) w += "computed at run time: " + x + "\r\n";
            for (const auto& x : outside.scripts.notInMap) w += "not in the map: " + x + "\r\n";
            for (const auto& x : outside.scripts.unreadable) w += "unreadable: " + x + "\r\n";
        }
        for (const auto& x : outside.warnings) w += "# WARN: " + x + "\r\n";
        for (const auto& x : outside.errors) w += "# ERROR: " + x + "\r\n";
        if (!WriteTextFile(project / L"would_write.txt", w)) return finish(2);
        {
            skqe::Value of = outsideJson(outside);
            of.Set("status", S("inventoried"));
            if (const skqe::Value* old = plan.Find("outside_files"))
                if (const skqe::Value* named = old->Find("files_named_by_ids")) of.Set("files_named_by_ids", *named);
            of.Set("would_write", would);
            plan.Set("outside_files", of);
            const std::string text = PrettyJson(plan);
            if (!WriteTextFile(planFile, text) || !WritePlanStamp(planFile)) {
                Say("eslify run: cannot update the plan\n");
                return finish(2);
            }
        }
        if (!outsideOk) {
            Say("\neslify run --dry-run: a real run would stop at the outside files (%zu error(s) above); nothing was written outside the project folder\n", outside.errors.size());
            return finish(2);
        }
        Say("\neslify run --dry-run: %zu file(s) would be written (see %s); nothing was written outside the project folder\n", would.Items().size(),
            Narrow((project / L"would_write.txt").wstring()).c_str());
        Say("  run it for real with: eslify run %s --out %s\n", Narrow(project.wstring()).c_str(), Narrow(outDir.wstring()).c_str());
        return finish(0);
    }

    // ---- staging: renumber the target and every dependent the plan says to update ---------------------------------------------
    const fs::path staging = project / L"staging";
    const fs::path stagedState = project / L"staging.pexpatch.state";  // pex's state file, beside the staging folder
    auto dropStaging = [&] {
        std::error_code e2;
        fs::remove_all(staging, e2);
        fs::remove(stagedState, e2);
    };
    auto fail = [&](const std::string& why) {
        Say("eslify run: %s\n", why.c_str());
        dropStaging();
        Say("eslify run: FAILED: nothing was written into %s (the project folder keeps the plan and this log)\n", Narrow(outDir.wstring()).c_str());
        return finish(2);
    };
    if (!RunPathOk(staging / L"x")) return finish(2);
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
    skqe::edit::OutsideResult outside;
    const bool outsideOk = runOutside(false, &outside);
    sayOutside(outside);
    if (!outsideOk) return fail("the outside files stopped the run (" + std::to_string(outside.errors.size()) + " error(s) above)");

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
            if (!SafeRelative(Widen(f.path))) return fail("the outside pass returned a path outside the out folder: " + f.path);
            const std::string rel = Narrow(fs::path(Widen(f.path)).make_preferred().wstring());
            if (byRel.count(LowerPath(rel))) return fail("the outside pass returned " + rel + ", which the run writes itself");
            add(rel, skqe::edit::OutsideKindName(f.kind), f.source.empty() ? "generated" : f.source);
            byRel[LowerPath(rel)].oldPath = f.oldPath;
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
            const std::string rel = Narrow(fs::path(Widen(f.path)).make_preferred().wstring());
            for (const auto& r : files)
                if (LowerPath(r.rel) == LowerPath(rel) && !f.sha256.empty() && Lower(f.sha256) != Lower(r.sha)) return fail(rel + ": its SHA-256 is not the one the outside pass reported");
        }
        std::sort(files.begin(), files.end(), [](const RunFile& a, const RunFile& b) {
            const bool pa = a.kind == "plugin", pb = b.kind == "plugin";
            return pa != pb ? pa : LowerPath(a.rel) < LowerPath(b.rel);
        });
    }

    // The pex state file: the one thing a run writes beside the out folder (<out>.pexpatch.state), staged beside the staging folder.
    struct StateFile {
        bool have = false, unchanged = false;
        fs::path src, dest, backup;
        std::string sha, replacedSha;
    } pexState;
    if (!outside.pexState.empty()) {
        if (!SameFolder(fs::path(outside.pexState), stagedState)) return fail("the outside pass staged a file outside the staging folder: " + Narrow(outside.pexState));
        if (Exists(stagedState)) {
            std::wstring o = outDir.wstring();
            while (!o.empty() && (o.back() == L'\\' || o.back() == L'/')) o.pop_back();
            pexState.have = true;
            pexState.src = stagedState;
            pexState.dest = o + L".pexpatch.state";
            pexState.backup = project / L"backup" / (fs::path(o).filename().wstring() + L".pexpatch.state");
            if (!FileSha256(stagedState.wstring(), &pexState.sha)) return fail("cannot read the staged pex state file");
        }
    }

    // ---- commit: check every destination, journal, backup what is replaced, move the staged files in, re-read them ----------------
    // Phase A touches nothing: every destination is checked (the save guard, not inside Data once links are resolved, no folder in
    // the way, not open in another program, and, for a plugin, the copy there is the one the plan read).
    std::string statePrecheck;
    for (auto& f : files) {
        const fs::path dest = outDir / Widen(f.rel), backupPath = project / L"backup" / Widen(f.rel);
        if (!RunPathOk(dest) || !RunPathOk(backupPath)) return fail(f.rel + ": refused: the save guard");
        if (!Exists(dest)) continue;
        if (!fs::is_regular_file(dest, ec)) return fail(f.rel + ": cannot be replaced: it is not a plain file");
        if (!FileSha256(dest.wstring(), &f.replacedSha)) return fail(f.rel + ": cannot be replaced: the file there cannot be read");
        if (f.kind == "plugin") {
            auto read = stampSha.find(Lower(f.rel));
            if (read != stampSha.end() && Lower(read->second) != Lower(f.replacedSha))
                return fail(f.rel + ": the out folder holds a copy that is not the one the plan read (it changed after the plan was made): plan again");
        }
        if (f.replacedSha == f.sha) {
            f.unchanged = true;  // already there, byte for byte: nothing to write, nothing to back up
            continue;
        }
        if (!CanReplace(dest)) return fail(f.rel + ": cannot be replaced: it is open in another program or read-only; close it and run again");
        if (Exists(backupPath)) return fail(f.rel + ": cannot be backed up: " + Narrow(backupPath.wstring()) + " exists");
    }
    if (pexState.have) {
        if (!RunPathOk(pexState.dest) || !RunPathOk(pexState.backup)) return fail("the pex state file: refused: the save guard");
        if (Exists(pexState.dest)) {
            if (!fs::is_regular_file(pexState.dest, ec) || !FileSha256(pexState.dest.wstring(), &pexState.replacedSha)) return fail("the pex state file there cannot be replaced: it is not a readable plain file");
            if (pexState.replacedSha == pexState.sha) pexState.unchanged = true;
            else if (!CanReplace(pexState.dest)) return fail("the pex state file there cannot be replaced: it is open in another program or read-only");
            else if (Exists(pexState.backup)) return fail("the pex state file cannot be backed up: " + Narrow(pexState.backup.wstring()) + " exists");
        }
    }
    size_t replacedCount = 0, unchangedCount = 0;
    for (const auto& f : files) {
        if (f.unchanged) ++unchangedCount;
        else if (!f.replacedSha.empty()) ++replacedCount;
    }

    // The manifest: written as "committing" before the first move (what is going to be written, the hash of what it replaces),
    // "done" at the end, "rolled_back" when a failed commit was undone.
    std::vector<std::string> notRestored;
    struct Reread {
        std::string path, kind, result, detail;
    };
    std::vector<Reread> reread;
    auto writeManifest = [&](const std::string& state) {
        skqe::Value mf = skqe::Value::Map();
        mf.Set("format", S("skqeedit-eslify-manifest"));
        mf.Set("version", I(1));
        mf.Set("state", S(state));
        mf.Set("created", S(IsoUtcNow()));
        mf.Set("plugin", S(targetName));
        mf.Set("out", S(Narrow(outDir.wstring())));
        mf.Set("data", S(Narrow(data)));
        mf.Set("project", S(Narrow(project.wstring())));
        mf.Set("backup", S(Narrow((project / L"backup").wstring())));
        skqe::Value fl = skqe::Value::List();
        for (const auto& f : files) {
            skqe::Value v = skqe::Value::Map();
            v.Set("path", S(f.rel));
            v.Set("kind", S(f.kind));
            v.Set("source", S(f.source));
            v.Set("sha256", S(f.sha));
            if (!f.replacedSha.empty()) v.Set("replaced_sha256", S(f.replacedSha));
            if (f.unchanged) v.Set("unchanged", B(true));
            if (!f.oldPath.empty()) v.Set("old_path", S(f.oldPath));
            fl.Items().push_back(std::move(v));
        }
        mf.Set("files", fl);
        if (pexState.have) {
            skqe::Value v = skqe::Value::Map();
            v.Set("path", S(Narrow(pexState.dest.wstring())));
            v.Set("sha256", S(pexState.sha));
            if (!pexState.replacedSha.empty()) v.Set("replaced_sha256", S(pexState.replacedSha));
            if (pexState.unchanged) v.Set("unchanged", B(true));
            mf.Set("pex_state", v);
        }
        {
            skqe::Value o = outsideJson(outside);
            mf.Set("outside", o);
        }
        if (!reread.empty()) {
            skqe::Value rl = skqe::Value::List();
            for (const auto& r : reread) {
                skqe::Value v = skqe::Value::Map();
                v.Set("path", S(r.path));
                v.Set("kind", S(r.kind));
                v.Set("result", S(r.result));
                if (!r.detail.empty()) v.Set("detail", S(r.detail));
                rl.Items().push_back(std::move(v));
            }
            mf.Set("reread", rl);
        }
        skqe::Value left = skqe::Value::List();
        for (const auto& n : untouched) left.Items().push_back(S(n));
        mf.Set("not_written", left);
        mf.Set("injection_report", injection);
        mf.Set("pending", strList(outside.pending));
        mf.Set("warnings", strList(outside.warnings));
        mf.Set("notes", strList(outside.notes));
        if (!notRestored.empty()) mf.Set("not_restored", strList(notRestored));
        return WriteTextFile(project / L"out_manifest.json", PrettyJson(mf));
    };
    if (!writeManifest("committing")) return fail("cannot write out_manifest.json into the project folder");

    struct Moved {
        std::string rel;
        fs::path dest, backup;
        bool in = false;
    };
    std::vector<Moved> moved;
    auto rollback = [&] {
        for (auto it = moved.rbegin(); it != moved.rend(); ++it) {
            std::error_code e2;
            if (it->in) {
                fs::remove(it->dest, e2);
                if (Exists(it->dest)) {
                    notRestored.push_back(it->rel + ": the new file cannot be removed" + (it->backup.empty() ? std::string() : "; the old one stays in " + Narrow(it->backup.wstring())));
                    continue;
                }
            }
            if (!it->backup.empty() && Exists(it->backup) && !MoveFileTo(it->backup, it->dest))
                notRestored.push_back(it->rel + ": the old file cannot be put back from " + Narrow(it->backup.wstring()));
        }
    };
    auto failCommit = [&](const std::string& why) {
        Say("eslify run: %s\n", why.c_str());
        rollback();
        if (notRestored.empty()) {
            writeManifest("rolled_back");
            dropStaging();
            Say("eslify run: FAILED while writing into %s: the commit was rolled back (every file there is as it was; the project folder keeps the plan and this log)\n",
                Narrow(outDir.wstring()).c_str());
        } else {
            writeManifest("committing");
            Say("eslify run: FAILED while writing into %s and the commit could NOT be fully rolled back:\n", Narrow(outDir.wstring()).c_str());
            for (const auto& n : notRestored) Say("  not restored: %s\n", n.c_str());
            Say("  the replaced files are in %s; out_manifest.json stays in state \"committing\" until they are put back by hand\n", Narrow((project / L"backup").wstring()).c_str());
        }
        return finish(2);
    };
    // A test-only fault: SKQEEDIT_ESLIFY_FAIL_MOVE=<n> makes the n-th move (0-based) of a staged file fail.
    long failMove = -1;
    {
        wchar_t fm[32];
        if (GetEnvironmentVariableW(L"SKQEEDIT_ESLIFY_FAIL_MOVE", fm, static_cast<DWORD>(std::size(fm))) && fm[0]) failMove = _wtol(fm);
    }
    long moveNo = 0;
    for (auto& f : files) {
        const fs::path dest = outDir / Widen(f.rel), src = staging / Widen(f.rel);
        if (f.unchanged) {
            fs::remove(src, ec);
            continue;
        }
        Moved m;
        m.rel = f.rel;
        m.dest = dest;
        if (!f.replacedSha.empty()) {
            m.backup = project / L"backup" / Widen(f.rel);
            if (!MoveFileTo(dest, m.backup)) return failCommit(f.rel + ": cannot move the file it replaces to the backup");
        }
        moved.push_back(m);
        if (moveNo++ == failMove || !MoveFileTo(src, dest)) return failCommit(f.rel + ": cannot move it into the out folder");
        moved.back().in = true;
    }
    if (pexState.have && !pexState.unchanged) {
        Moved m;
        m.rel = "(pex state) " + Narrow(pexState.dest.wstring());
        m.dest = pexState.dest;
        if (!pexState.replacedSha.empty()) {
            m.backup = pexState.backup;
            if (!MoveFileTo(pexState.dest, m.backup)) return failCommit(m.rel + ": cannot move the file it replaces to the backup");
        }
        moved.push_back(m);
        if (moveNo++ == failMove || !MoveFileTo(pexState.src, pexState.dest)) return failCommit(m.rel + ": cannot move it into place");
        moved.back().in = true;
    }

    // ---- re-read: every written file is read back from the out folder; a FaceGeom mesh must name the new tint and no old one, a
    // config must hold no id the map renumbers
    {
        skqe::edit::ConfigFormats formats;
        std::string fmtErr;
        const bool haveFormats = skqe::edit::LoadConfigFormats(ExeFolder(), &formats, &fmtErr);
        std::set<uint32_t> newIds;
        for (const auto& r : map.rows)
            if (r.placed && r.newId != r.oldId) newIds.insert(r.newId & 0xFFFFFF);
        MapDocument notChained = map;  // the rows whose old id is not also some row's new id (a chain could renumber twice)
        notChained.rows.erase(std::remove_if(notChained.rows.begin(), notChained.rows.end(), [&](const MapRow& r) { return newIds.count(r.oldId & 0xFFFFFF) != 0; }), notChained.rows.end());
        const std::string lowTarget = Lower(targetName);
        auto stemId = [](const std::string& path, uint32_t* id) {
            const size_t c = path.find_last_of('\\'), d = path.find_last_of('.');
            if (d == std::string::npos || d <= (c == std::string::npos ? 0 : c + 1)) return false;
            const std::string stem = path.substr(c == std::string::npos ? 0 : c + 1, d - (c == std::string::npos ? 0 : c + 1));
            if (stem.size() != 8) return false;
            char* end = nullptr;
            *id = static_cast<uint32_t>(strtoul(stem.c_str(), &end, 16)) & 0xFFFFFF;
            return end && *end == 0;
        };
        size_t bad = 0;
        for (const auto& f : files) {
            Reread r;
            r.path = f.rel;
            r.kind = f.kind;
            r.result = "ok";
            const fs::path at = outDir / Widen(f.rel);
            std::string now;
            if (!FileSha256(at.wstring(), &now) || now != f.sha) {
                r.result = "failed";
                r.detail = "re-read from the out folder, its SHA-256 is not the staged bytes'";
            } else if (f.kind == "facegen" && LowerPath(f.rel).size() > 4 && LowerPath(f.rel).compare(LowerPath(f.rel).size() - 4, 4, ".nif") == 0) {
                uint32_t newId = 0, oldId = 0;
                std::vector<uint8_t> bytes;
                std::vector<std::string> strs;
                std::string err;
                {
                    std::ifstream in(at, std::ios::binary);
                    bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
                }
                if (!stemId(f.rel, &newId) || f.oldPath.empty() || !stemId(f.oldPath, &oldId)) {
                    r.result = "failed";
                    r.detail = "cannot tell which NPC the mesh belongs to from its names";
                } else if (!skqe::edit::NifAllStrings(bytes, &strs, &err)) {
                    r.result = "failed";
                    r.detail = "the mesh cannot be read back: " + err;
                } else {
                    char nb[64], ob[64];
                    snprintf(nb, sizeof nb, "%s00%06x.dds", "", newId);
                    snprintf(ob, sizeof ob, "%s00%06x.dds", "", oldId);
                    const std::string tintDir = "facetint\\" + lowTarget + "\\";
                    bool hasNew = false, hasOld = false;
                    for (auto x : strs) {
                        for (auto& c : x) c = c == '/' ? '\\' : static_cast<char>(tolower(static_cast<unsigned char>(c)));
                        if (x.find(tintDir + nb) != std::string::npos) hasNew = true;
                        if (x.find(tintDir + ob) != std::string::npos) hasOld = true;
                    }
                    if (!hasNew) {
                        r.result = "failed";
                        r.detail = "the mesh does not name the new tint (" + std::string(nb) + ")";
                    } else if (hasOld && !newIds.count(oldId)) {
                        r.result = "failed";
                        r.detail = "the mesh still names the old tint (" + std::string(ob) + ")";
                    }
                }
            } else if (f.kind == "config" && haveFormats) {
                const skqe::edit::ConfigFormat* fmt = skqe::edit::FormatFor(formats, f.rel);
                if (fmt) {
                    std::string text;
                    ReadFileText(at.wstring(), &text);
                    const skqe::edit::ConfigRemap again = skqe::edit::RemapConfig(*fmt, text, targetName, notChained);
                    if (again.mapped != 0) {
                        r.result = "failed";
                        r.detail = std::to_string(again.mapped) + " id(s) of " + targetName + " in it are still ones the map renumbers";
                    }
                }
            }
            if (r.result != "ok") {
                ++bad;
                Say("  re-read FAILED: %s: %s\n", r.path.c_str(), r.detail.c_str());
            }
            reread.push_back(std::move(r));
        }
        if (pexState.have) {
            Reread r;
            r.path = Narrow(pexState.dest.wstring());
            r.kind = "pex_state";
            r.result = "ok";
            std::string now;
            if (!FileSha256(pexState.dest.wstring(), &now) || now != pexState.sha) {
                r.result = "failed";
                r.detail = "re-read, its SHA-256 is not the staged bytes'";
                ++bad;
                Say("  re-read FAILED: %s: %s\n", r.path.c_str(), r.detail.c_str());
            }
            reread.push_back(std::move(r));
        }
        if (bad) return failCommit("re-read: " + std::to_string(bad) + " written file(s) failed the check");
        Say("  re-read: %zu file(s) ok (SHA-256 equal to the staged bytes; FaceGeom meshes name the new tint; configs hold no id still to renumber)\n", reread.size());
    }
    dropStaging();

    // ---- the manifest, final; the plan this run was given is marked as used -------------------------------------------------------------
    if (!writeManifest("done")) {
        Say("eslify run: the files are in the out folder, but out_manifest.json cannot be written\n");
        return finish(2);
    }
    if (!givenPlanDir.empty() && !SameFolder(givenPlanDir, project))
        WriteTextFile(givenPlanDir / L"committed.txt", "run into " + Narrow(outDir.wstring()) + ", project " + Narrow(project.wstring()) + ", " + IsoUtcNow() + "\r\n");
    Say("\neslify run: %s done: %zu file(s) written into %s (%zu replaced, %zu unchanged; the replaced files are in %s)\n", targetName.c_str(), files.size() - unchangedCount,
        Narrow(outDir.wstring()).c_str(), replacedCount, unchangedCount, Narrow((project / L"backup").wstring()).c_str());
    Say("  manifest %s\n", Narrow((project / L"out_manifest.json").wstring()).c_str());
    return finish(0);
}
