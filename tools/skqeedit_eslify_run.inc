// skqe-w eslify run (included by skqeedit.cpp inside its anonymous namespace, after skqeedit_eslify.inc). Doc:
// SKQE_W_REFERENCE.md.
//
// plan (overlay = the out folder) or a given plan, then: the target and every dependent that needs an update are
// renumbered into <project>\staging with apply-map, the staged plugins are verified against the plan, the outside files
// are staged (RunOutsideFiles), and only then does anything move into the out folder: a replaced file first goes to
// <project>\backup, every written file is re-read by SHA-256, out_manifest.json lists them all.

namespace eslify {

// The \?\ form of a path (names past 260 characters work): every file operation of run and patch goes through it.
fs::path LP(const fs::path& p) { return skqe::edit::LongPathOf(p); }

std::string TimeStampLocal() {
    time_t now = time(nullptr);
    tm lt;
    skqe::platform::LocalTime(now, &lt);
    char b[32];
    strftime(b, sizeof b, "%Y%m%d_%H%M%S", &lt);
    return b;
}

std::string IsoUtcNow() {
    time_t now = time(nullptr);
    tm utc;
    skqe::platform::UtcTime(now, &utc);
    char b[32];
    strftime(b, sizeof b, "%Y-%m-%dT%H:%M:%SZ", &utc);
    return b;
}

// Case-insensitive component-wise comparison of two paths after resolving them (the second may not exist yet).
std::vector<std::wstring> PathParts(const fs::path& p) {
    std::error_code ec;
    // the path the way the kernel reads it (Linux: backslashes are separators, a link is followed where it is met, so `link/..` is
    // the parent of what the link points to), then past what does not exist yet
    fs::path c = fs::weakly_canonical(fs::path(skqe::platform::KernelPath(p.wstring())), ec);
    if (ec) c = fs::path(skqe::platform::KernelPath(p.wstring()));  // (never the raw path: that would be a fail-open guard)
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
const char* g_who = "eslify run";  // the command named in the guard messages (eslify patch sets it)
bool RunPathOk(const fs::path& p, const char* what = nullptr) {
    if (!what) what = g_who;
    if (!GuardedOutput(what, p.wstring())) return false;
    if (!g_runData.empty() && InsideOrSame(p, fs::path(g_runData))) {
        fprintf(stderr, "%s %ls: refused: it is inside Data (%ls) once junctions and links are resolved: Data is never written\n", what, PW(p), PW(g_runData));
        return false;
    }
    return true;
}

bool WriteTextFile(const fs::path& p, const std::string& text) {
    if (!RunPathOk(p)) return false;
    std::error_code ec;
    fs::create_directories(LP(p.parent_path()), ec);
    std::ofstream f(LP(p), std::ios::binary | std::ios::trunc);
    f.write(text.data(), static_cast<std::streamsize>(text.size()));
    f.close();
    return static_cast<bool>(f);
}

bool Exists(const fs::path& p) {
    std::error_code ec;
    return fs::exists(fs::symlink_status(LP(p), ec));
}

// Moves a file to a place where nothing is: never opens an existing file for writing (an existing destination may be a hard
// link of a file somewhere else). Across volumes the bytes go to a temporary file beside the destination, which is then renamed.
bool MoveFileTo(const fs::path& from0, const fs::path& to0) {
    const fs::path from = LP(from0), to = LP(to0);
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    if (Exists(to)) return false;
    namespace pl = skqe::platform;
    // (a rename that never copies: across volumes the copy below goes to <to>.skqe-part, so no half-written file ever has the final
    // name; MovePath's MoveFileW on Windows would copy by itself, straight to `to`)
    if (pl::MoveNoCopy(from, to)) return true;
    if (!pl::ErrorIsCrossDevice(pl::LastError())) return false;
    const fs::path part = to.wstring() + L".skqe-part";
    pl::RemoveFile(part);
    if (!fs::copy_file(pl::ResolveCase(from), pl::ResolveCase(part), fs::copy_options::none, ec)) return false;
    if (!pl::MoveNoCopy(part, to)) {
        pl::RemoveFile(part);
        return false;
    }
    if (!pl::RemoveFile(from)) {
        pl::RemoveFile(to);
        return false;
    }
    return true;
}

// Can the file be renamed or deleted right now (nobody holds it open without delete sharing, it is not read-only)?
bool CanReplace(const fs::path& p0) { return skqe::platform::CanReplaceFile(LP(p0)); }

// The text of a system error code.
std::string WinErrorText(uint32_t code) { return skqe::platform::ErrorText(code) + " (error " + std::to_string(code) + ")"; }

// Test-only fault hooks (SKQE_W_ESLIFY_FAIL_MOVE, SKQE_W_ESLIFY_PATCH_CORRUPT, SKQE_W_ESLIFY_PATCH_TOUCH). They are compiled into every build (the tests run
// the release skqe-w.exe), so they are inert unless SKQE_W_TEST_HOOKS is exactly "1", and a hook's own value is read strictly: 1 to 9
// digits and nothing else, with the return value of GetEnvironmentVariableW checked against the buffer.
bool TestHookNumber(const char* name, long* out) {
    std::wstring on, v;
    if (!skqe::edit::SkqeWEnv("SKQE_W_TEST_HOOKS", &on) || on != L"1") return false;
    if (!skqe::edit::SkqeWEnv(name, &v) || v.size() > 9) return false;  // unset, empty, or longer than 9 digits
    for (wchar_t c : v)
        if (c < L'0' || c > L'9') return false;
    *out = wcstol(v.c_str(), nullptr, 10);
    return true;
}

// One run at a time per out folder: a lock file that exists only while it is held (skqe::platform::FileLock::LockTemporary: no sharing and
// delete-on-close on Windows, flock on Linux; removed with the lock, also when the process dies), so a run that dies releases it and a file
// left behind by a dead process is no lock. It names the process that holds it.
struct RunLock {
    skqe::platform::FileLock lock;
    uint32_t error = 0;  // the system's error number of a failed Take; kHeld when another run holds the lock
    static constexpr uint32_t kHeld = 0xFFFFFFFFu;
    bool Take(const fs::path& p0) {
        const fs::path want = LP(p0);
        const std::string who = "eslify run, process " + std::to_string(skqe::platform::ProcessId()) + "\r\n";
        if (!lock.LockTemporary(want, who)) {
            // (both numbers were captured by the failing call itself: nothing ran in between)
            error = lock.Held() ? kHeld : lock.Error();
            return false;
        }
        return true;
    }
};

std::string RelOf(const fs::path& base, const fs::path& p) {
    std::error_code ec;
    return Narrow(fs::relative(LP(p), LP(base), ec).wstring());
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
    // (both separators: UnderDir joins a path with backslashes as folders on Linux too)
    if (rel[0] == L'/' || rel[0] == L'\\' || (rel.size() > 1 && rel[1] == L':')) return false;
    const fs::path p(rel);
    if (p.is_absolute() || p.has_root_name() || p.has_root_directory()) return false;
    size_t at = 0;
    while (at <= rel.size()) {
        size_t end = rel.find_first_of(L"/\\", at);
        if (end == std::wstring::npos) end = rel.size();
        if (rel.compare(at, end - at, L"..") == 0) return false;
        at = end + 1;
    }
    return true;
}

// A Skyrim-relative path (backslashes) under a folder, joined with this system's separator before any guard sees it.
fs::path UnderDir(const fs::path& base, const std::string& rel) { return skqe::platform::JoinRel(base, Widen(rel)); }

struct RunFile {
    std::string rel;     // relative to the out folder
    std::string kind;    // plugin, map, script, config, facegen, voice, seq
    std::string source;  // out, loose, archive:<name>, generated
    std::string sha;     // of the staged bytes
    std::string replacedSha;
    std::string oldPath;     // a renamed file (FaceGen, voice): the path it was renamed from
    bool namedOldTint = false;  // FaceGen mesh: its source named the old tint
    bool unchanged = false;  // already in the out folder byte for byte: not written, not backed up
};

#include "skqeedit_eslify_commit.inc"

// The out folder rules (the same for run and patch), nothing made: not inside Data, not in a game folder, no junction leading into
// Data, and either missing, empty, or holding an ESLification\ folder. Sets the folder every write is checked against.
int CheckOutFolder(const char* who, const fs::path& outDir, const std::wstring& data) {
    std::error_code ec;
    if (InsideOrSame(outDir, fs::path(data))) {
        fprintf(stderr, "%s: --out %ls is inside Data (%ls): the out folder must be a folder of its own; Data is never written\n", who, PW(outDir), PW(data));
        return 2;
    }
    g_runData = data;
    if (!GuardedOutput("--out", (outDir / L"x.esp").wstring()) || !GuardedOutput("--out", (outDir / L"ESLification" / L"x").wstring())) return 2;
    // Nothing the run writes may lead, through a junction or a link under the out folder, into Data.
    // (each built from real path parts: on Linux a backslash is a file name character, and a link at out\ESLification would not be seen)
    for (const fs::path& sub : {outDir / L"x.esp", outDir / L"ESLification" / L"x", outDir / L"ESLification" / L"run.lock",
                                outDir / L"ESLification" / L"projects" / L"x" / L"x"})
        if (!RunPathOk(sub, "--out")) return 2;
    bool fine = false;
    const bool outExists = fs::exists(LP(outDir), ec);
    if (ec) {
        // An error is not "missing": the folder cannot be looked at, so nothing is written there.
        fprintf(stderr, "%s: --out %ls cannot be examined: %s\n", who, PW(outDir), PW(ec.message()));
        return 2;
    }
    if (!outExists) {
        fine = true;
    } else if (fs::is_directory(LP(outDir), ec)) {
        fine = fs::is_directory(LP(outDir / L"ESLification"), ec) || fs::is_empty(LP(outDir), ec);
    }
    if (!fine) {
        fprintf(stderr, "%s: --out %ls is refused (it exists, is not empty and has no ESLification\\ folder): --out is required: %s\n", who, PW(outDir), kOutSentence);
        return 2;
    }
    return 0;
}

// One run at a time per out folder (the lock is held until `lock` goes out of scope), and no earlier run that died while it was
// writing (its manifest still says "committing").
int LockOutFolder(const char* who, const fs::path& outDir, RunLock* lock) {
    std::error_code ec;
    fs::create_directories(LP(outDir / L"ESLification"), ec);
    if (!lock->Take(outDir / L"ESLification" / L"run.lock")) {
        const fs::path lockPath = outDir / L"ESLification" / L"run.lock";
        if (lock->error == RunLock::kHeld)
            fprintf(stderr, "%s: another eslify run is using %ls (%ls is held open by it): wait for it, or if no run is going on, close whatever holds that file\n", who, PW(outDir), PW(lockPath));
        else
            fprintf(stderr, "%s: cannot take the lock file %ls: %s\n", who, PW(lockPath), WinErrorText(lock->error).c_str());
        return 2;
    }
    for (auto it = fs::directory_iterator(LP(outDir / L"ESLification" / L"projects"), ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        std::string mt;
        if (!ReadFileText((it->path() / L"out_manifest.json").wstring(), &mt)) continue;
        skqe::Value mv;
        std::string e3;
        if (!skqe::ParseJson(mt, &mv, &e3) || StrOf(mv, "state") != "committing") continue;
        fprintf(stderr,
                "%s: %ls has an out_manifest.json in state \"committing\": an earlier run stopped while it was writing into %ls, so some files there may be half done.\n"
                "  to recover, either run  skqe-w eslify rollback \"%ls\"  or by hand, for every file the manifest lists:\n"
                "    - with a replaced_sha256: if %ls\\backup\\<path> exists, put it back over the file in the out folder; if there is no backup, the file there must already\n"
                "      match replaced_sha256 (the commit never touched it): leave it\n"
                "    - with no replaced_sha256: it is a new file; delete it from the out folder if it is there\n"
                "    - delete any leftover <file>.skqe-part beside a destination (a copy across volumes that was cut short)\n"
                "  then set \"state\" in that manifest to \"rolled_back\" (or delete the manifest) and run again\n",
                who, PW(it->path()), PW(outDir), PW(it->path()), PW(it->path()));
        return 2;
    }
    return 0;
}

#include "skqeedit_eslify_recover.inc"

}  // namespace eslify

// skqe-w eslify run --data <Data> --plugin X.esp --out <folder> [...]  |  eslify run <plan dir> --out <folder> [...]
int CmdEslifyRun(const std::vector<std::wstring>& args) {
    using namespace eslify;
    std::wstring planArg, data, plugin, loadOrder, out, pex;
    bool loadOrderGiven = false, allPlugins = false, dryRun = false, noScripts = false, outGiven = false, replaceCatalogMap = false;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& a = args[i];
        if (a == L"--data" && HasValue(args, i)) data = args[++i];
        else if (a == L"--plugin" && HasValue(args, i)) plugin = args[++i];
        else if (a == L"--load-order" && HasValue(args, i)) loadOrder = args[++i], loadOrderGiven = true;
        else if (a == L"--out" && HasValue(args, i)) out = args[++i], outGiven = true;
        else if (a == L"--pex" && HasValue(args, i)) pex = args[++i];
        else if (a == L"--all-plugins") allPlugins = true;
        else if (a == L"--dry-run") dryRun = true;
        else if (a == L"--no-scripts") noScripts = true;
        else if (a == L"--replace-catalog-map") replaceCatalogMap = true;
        else if (a == L"--out") {
            fprintf(stderr, "eslify run: --out is required: %s\n", kOutSentence);
            return 2;
        } else if (a == L"--data" || a == L"--plugin" || a == L"--load-order" || a == L"--pex") {
            fprintf(stderr, "eslify run: %ls needs a value\n", PW(a));
            return 2;
        } else if (a.rfind(L"--", 0) == 0) {
            fprintf(stderr, "eslify run: unknown option %ls\n", PW(a));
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
    if (!planArg.empty() && replaceCatalogMap) {
        fprintf(stderr, "eslify run: --replace-catalog-map is a planning option and a plan dir is already planned: plan again with --replace-catalog-map "
                        "(eslify run --data <Data> --plugin X.esp --out <folder> --replace-catalog-map --dry-run), then run that plan dir\n");
        return 2;
    }
    if (planArg.empty() && (data.empty() || plugin.empty())) {
        fprintf(stderr, "usage: skqe-w eslify run --data <Data> --plugin X.esp --out <folder> [--load-order plugins.txt] [--all-plugins] [--dry-run] [--pex <exe>] [--no-scripts] [--replace-catalog-map]\n"
                        "       skqe-w eslify run <plan dir> --out <folder> [--all-plugins] [--dry-run] [--pex <exe>] [--no-scripts]\n");
        return 2;
    }

    std::error_code ec;
    const fs::path outDir = fs::absolute(fs::path(out), ec);
    std::vector<skqe::edit::JournalGroup> journalGroups;  // the saves into the staging folder, journaled once the files are in the out folder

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
            fprintf(stderr, "eslify run: cannot read %ls%s%s\n", PW(planFile), err.empty() ? "" : ": ", PW(err));
            return 2;
        }
        if (StrOf(plan, "format") != "skqeedit-eslify-plan") {
            fprintf(stderr, "eslify run: %ls is not an eslify plan\n", PW(planFile));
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
    if (const int rc = CheckOutFolder("eslify run", outDir, data)) return rc;
    // One run at a time per out folder.
    RunLock lock;
    if (const int rc = LockOutFolder("eslify run", outDir, &lock)) return rc;
    // ---- a given plan must be this out folder's and still describe Data -----------------------------------------------
    skqe::PatternCatalog cat;
    {
        std::string t, e2;
        if (!ReadFileText(ExeFolder() + L"patterns.json", &t) || !cat.Load(t, &e2)) {
            fprintf(stderr, "patterns.json: %s\n", e2.empty() ? "cannot read it next to skqe-w.exe" : e2.c_str());
            return 2;
        }
    }
    if (!planArg.empty()) {
        const std::string ov = StrOf(plan, "overlay");
        if (ov.empty()) {
            fprintf(stderr, "eslify run: %ls was made without --overlay, so it did not read %ls: make the plan with `eslify plan --overlay <out>` or `eslify run --dry-run --out <out>`\n",
                    PW(planFile), PW(outDir));
            return 2;
        }
        if (!SameFolder(fs::path(Widen(ov)), outDir)) {
            fprintf(stderr, "eslify run: %ls was made for another out folder (%s), not %ls: plan again for this one\n", PW(planFile), PW(ov), PW(outDir));
            return 2;
        }
        if (!usedWhy.empty()) {
            fprintf(stderr, "eslify run: %ls was already run (%s): the out folder is no longer what it read: plan again (eslify run --dry-run --out <out>)\n", PW(planFile), PW(usedWhy));
            return 2;
        }
        std::vector<std::string> problems, notes;
        const std::wstring exe = skqe::platform::ExePath();
        if (!BoolOfPlan(plan, "eligible")) {
            problems.push_back("the plan says the plugin is not eligible");
            if (const skqe::Value* sr = plan.Find("stop_reasons"))
                for (const skqe::Value& r : sr->Items())
                    if (StrOf(r, "code") == "catalog_map_differs")
                        problems.push_back("the plan stopped on catalog_map_differs (a catalog map in the out folder is not the numbering this run would write): plan again with --replace-catalog-map to replace it");
        }
        PlanCheck(plan, planDir.wstring(), exe, ExeFolder() + L"patterns.json", &problems, &notes);
        if (!problems.empty()) {
            fprintf(stderr, "eslify run: %ls is stale or refused:\n", PW(planFile));
            for (const auto& p : problems) fprintf(stderr, "  %s\n", p.c_str());
            return 2;
        }
    } else if (!fs::is_directory(fs::path(data), ec)) {
        fprintf(stderr, "eslify run: --data %ls is not a folder\n", PW(data));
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
    fs::create_directories(LP(project), ec);
    if (ec || !fs::is_directory(LP(project), ec)) {
        fprintf(stderr, "eslify run: cannot make %ls\n", PW(project));
        return 2;
    }

    std::string runText;
    g_tee = &runText;
    auto finish = [&](int rc) {
        g_tee = nullptr;
        WriteTextFile(project / L"run.txt", runText);
        return rc;
    };
    Say("skqe-w eslify run  %s\n", IsoUtcNow().c_str());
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
            {
                std::string t0, e0;
                skqe::Value pv;
                if (ReadFileText((project / L"plan.json").wstring(), &t0) && skqe::ParseJson(t0, &pv, &e0))
                    if (const skqe::Value* sr = pv.Find("stop_reasons"))
                        for (const skqe::Value& r : sr->Items())
                            if (StrOf(r, "code") == "catalog_map_differs")
                                Say("eslify run: the plan stopped on catalog_map_differs: run again with --replace-catalog-map to replace the catalog map in the out folder (the old one goes to the project's backup)\n");
            }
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
            fs::copy_file(LP(planDir / n), LP(project / n), fs::copy_options::overwrite_existing, ec);
            if (ec) {
                Say("eslify run: cannot copy %ls into the project folder: %s\n", PW(n), PW(ec.message()));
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
        int masterIndex = -1;  // the target's index in this dependent's master list (the plan's master_index)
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
            if (const skqe::Value* mi = d.Find("master_index")) x.masterIndex = static_cast<int>(mi->AsInt());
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
        // The seq file comes from the renumbered target: the staged copy (a dry run has none: the source copy tells the same list size).
        if (dry) {
            auto src = readFrom.find(Lower(targetName));
            if (src != readFrom.end()) c.seqPluginPath = src->second;
        } else {
            c.seqPluginPath = (project / L"staging" / Widen(targetName)).wstring();
        }
        for (const auto& d : deps)
            if (d.status == "update" && d.masterIndex >= 0) c.seqDependents.emplace_back(d.name, static_cast<uint32_t>(d.masterIndex));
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
    auto outsideJson = [&](const skqe::edit::OutsideResult& r) { return OutsideJson(r); };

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

    // The references no record answers (plan.json's critical_missing_records): said here and in the manifest.
    skqe::Value critical = skqe::Value::List();
    if (const skqe::Value* cm = plan.Find("critical_missing_records")) {
        bool head = false;
        for (const skqe::Value& c : cm->Items()) {
            if (!head) {
                Say("\nCRITICAL MISSING REFERENCES: these plugins point at records of %s that no record answers (a patch built for another version of it, most likely); "
                    "those references are left as they are:\n", targetName.c_str());
                head = true;
            }
            const skqe::Value* cnt = c.Find("count");
            Say("  %s: %lld reference(s)%s\n", StrOf(c, "plugin").c_str(), static_cast<long long>(cnt ? cnt->AsInt() : 0),
                c.Find("made_for_compacted") && c.Find("made_for_compacted")->AsBool() ? " (all of them new IDs of the catalog map: made for the compacted copy)" : "");
            if (const skqe::Value* ex = c.Find("examples"))
                for (const skqe::Value& e : ex->Items()) Say("    %s\n", e.AsString().c_str());
            critical.Items().push_back(c);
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
        for (const auto& x : outside.notes)
            if (x.rfind("SEQ:", 0) == 0) w += "# NOTE: " + x + "\r\n";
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
        fs::remove_all(LP(staging), e2);
        fs::remove(LP(stagedState), e2);
    };
    auto fail = [&](const std::string& why) {
        Say("eslify run: %s\n", why.c_str());
        dropStaging();
        Say("eslify run: FAILED: nothing was written into %s (the project folder keeps the plan and this log)\n", Narrow(outDir.wstring()).c_str());
        return finish(2);
    };
    if (!RunPathOk(staging / L"x")) return finish(2);
    dropStaging();
    fs::create_directories(LP(staging), ec);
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
            o.how = "eslify run";
            o.journalDefer = &journalGroups;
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
        {
            // A content hash for the renumbered records that have no editor ID (placed references, navmeshes, ...), read from the compacted
            // plugin as it will be written: the catalog check compares a replaced copy of the plugin against it.
            std::string herr;
            auto stagedPlugin = skqe::Plugin::Open(LP(staging / Widen(targetName)).wstring(), cat, &herr);
            if (stagedPlugin) {
                const uint32_t self = static_cast<uint32_t>(stagedPlugin->masters().size());
                for (auto& row : finalDoc.rows) {
                    if (!row.placed || row.newId == row.oldId || !row.editorId.empty()) continue;
                    if (const skqe::Record* rec = stagedPlugin->Find((self << 24) | (row.newId & 0xFFFFFF))) row.hash = skqe::edit::RecordIdentityHash(*stagedPlugin, *rec);
                }
            }
        }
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
        fs::create_directories(LP(catDir), ec);
        if (!WriteMapDocument((catDir / Widen(targetName)).wstring(), finalDoc, &err)) return fail("cannot write the map document: " + err);
        fs::copy_file(LP(catalogTxt), LP(catDir / Widen(targetName + "_FormIDMap.txt")), fs::copy_options::overwrite_existing, ec);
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
            byRel[LowerPath(rel)].namedOldTint = f.namedOldTint;
        }
        std::set<std::string> seen;
        for (auto it = fs::recursive_directory_iterator(LP(staging), ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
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

    CommitJob job;
    job.who = "eslify run";
    job.outDir = outDir;
    job.project = project;
    job.staging = staging;
    job.stagedState = stagedState;
    job.plugin = targetName;
    job.data = data;
    job.files = std::move(files);
    job.stampSha = stampSha;
    if (!givenPlanDir.empty() && !SameFolder(givenPlanDir, project)) job.givenPlan = givenPlanDir;
    job.outside = &outside;
    job.maps.push_back({targetName, &map});
    job.dropStaging = dropStaging;
    job.extra.Set("not_written", strList(untouched));
    job.extra.Set("injection_report", injection);
    job.extra.Set("critical_missing_references", critical);
    if (const int rc = CommitStaged(job)) return finish(rc);
    FlushDeferredJournal(&journalGroups, outDir);
    const size_t replacedCount = job.replacedCount, unchangedCount = job.unchangedCount;

    // ---- the manifest, final; the plan this run was given is marked as used -------------------------------------------------------------
    if (!givenPlanDir.empty() && !SameFolder(givenPlanDir, project))
        WriteTextFile(givenPlanDir / L"committed.txt", "run into " + Narrow(outDir.wstring()) + ", project " + Narrow(project.wstring()) + ", " + IsoUtcNow() + "\r\n");
    Say("\neslify run: %s done: %zu file(s) written into %s (%zu replaced, %zu unchanged; the replaced files are in %s)\n", targetName.c_str(), job.files.size() - unchangedCount,
        Narrow(outDir.wstring()).c_str(), replacedCount, unchangedCount, Narrow((project / L"backup").wstring()).c_str());
    Say("  manifest %s\n", Narrow((project / L"out_manifest.json").wstring()).c_str());
    return finish(0);
}

// skqe-w eslify rollback <project>  |  eslify finish <project>
int CmdEslifyRecover(bool rollback, const std::vector<std::wstring>& args, const char* command) {
    if (args.size() != 1 || args[0].rfind(L"--", 0) == 0) {
        fprintf(stderr, "usage: skqe-w %s %s <project folder>   (the folder of a run whose out_manifest.json says \"committing\")\n", command, rollback ? "rollback" : "finish");
        return 2;
    }
    return eslify::RecoverProject(rollback, fs::path(args[0]), command);
}
