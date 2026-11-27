// skqeedit eslify patch (included by skqeedit.cpp inside its anonymous namespace, after skqeedit_eslify_scan.inc). Doc: SKQEEDIT_REFERENCE.md.
//
// A patch installed later still uses the old IDs of the compacted plugins it names as masters. Every master with a catalog map in
// effect and old IDs left in the patch is applied in one run, in master order (apply-map per master, each step staged and verified),
// into the out folder with the same staging, lock, commit, backup, manifest and re-read as `eslify run`.

// skqeedit eslify patch --data <Data> --plugin <patch.esp> --out <folder> [--load-order plugins.txt] [--all-plugins] [--dry-run] [--pex <exe>] [--no-scripts] [--mod <folder>]
int CmdEslifyPatch(const std::vector<std::wstring>& args) {
    using namespace eslify;
    g_who = "eslify patch";
    std::wstring data, plugin, loadOrder, out, pex, mod, onlyMaster;
    bool loadOrderGiven = false, allPlugins = false, dryRun = false, noScripts = false, outGiven = false;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& a = args[i];
        if (a == L"--data" && HasValue(args, i)) data = args[++i];
        else if (a == L"--plugin" && HasValue(args, i)) plugin = args[++i];
        else if (a == L"--load-order" && HasValue(args, i)) loadOrder = args[++i], loadOrderGiven = true;
        else if (a == L"--out" && HasValue(args, i)) out = args[++i], outGiven = true;
        else if (a == L"--pex" && HasValue(args, i)) pex = args[++i];
        else if (a == L"--mod" && HasValue(args, i)) mod = args[++i];
        else if (a == L"--master" && HasValue(args, i)) onlyMaster = args[++i];
        else if (a == L"--all-plugins") allPlugins = true;
        else if (a == L"--dry-run") dryRun = true;
        else if (a == L"--no-scripts") noScripts = true;
        else if (a == L"--out") {
            fprintf(stderr, "eslify patch: --out is required: %s\n", kOutSentence);
            return 2;
        } else if (OneOf(a, {L"--data", L"--plugin", L"--load-order", L"--pex", L"--mod", L"--master"})) {
            fprintf(stderr, "eslify patch: %ls needs a value\n", a.c_str());
            return 2;
        } else {
            fprintf(stderr, "eslify patch: unknown option %ls\n", a.c_str());
            return 2;
        }
    }
    if (!outGiven || out.empty()) {
        fprintf(stderr, "eslify patch: --out is required: %s\n", kOutSentence);
        return 2;
    }
    if (data.empty() || plugin.empty()) {
        fprintf(stderr, "usage: skqeedit eslify patch --data <Data> --plugin <patch.esp> --out <folder> [--load-order plugins.txt] [--all-plugins] [--dry-run] [--pex <exe>] [--no-scripts] [--mod <folder>] [--master <name>]\n");
        return 2;
    }
    std::error_code ec;
    if (!fs::is_directory(fs::path(data), ec)) {
        fprintf(stderr, "eslify patch: --data %ls is not a folder\n", data.c_str());
        return 2;
    }
    if (!mod.empty() && !fs::is_directory(fs::path(mod), ec)) {
        fprintf(stderr, "eslify patch: --mod %ls is not a folder\n", mod.c_str());
        return 2;
    }
    const fs::path outDir = fs::absolute(fs::path(out), ec);
    std::vector<skqe::edit::JournalGroup> journalGroups;  // the saves into the staging folder, journaled once the files are in the out folder
    if (const int rc = CheckOutFolder("eslify patch", outDir, data)) return rc;
    if (!loadOrderGiven) loadOrder = DefaultPluginsTxt();
    skqe::PatternCatalog cat;
    {
        std::string t, e2;
        if (!ReadFileText(ExeFolder() + L"patterns.json", &t) || !cat.Load(t, &e2)) {
            fprintf(stderr, "patterns.json: %s\n", e2.empty() ? "cannot read it next to skqeedit.exe" : e2.c_str());
            return 2;
        }
    }

    // One run at a time per out folder: taken before the patch is read, so what is read is what the commit later checks.
    RunLock lock;
    if (const int rc = LockOutFolder("eslify patch", outDir, &lock)) return rc;

    // ---- the patch ----------------------------------------------------------------------------------------------------
    const fs::path given(plugin);
    const std::string patchName = SpelledIn(outDir.wstring(), SpelledIn(data, Narrow(given.filename().wstring())));
    fs::path srcPath;
    if (given.has_parent_path() && fs::is_regular_file(LP(given), ec)) {  // an explicit file
        srcPath = given;
        // A path to Data's copy while the out folder holds another copy of the same name would patch the stale one.
        const fs::path inOut = outDir / given.filename();
        if (!InsideOrSame(srcPath, outDir) && fs::is_regular_file(LP(inOut), ec)) {
            std::string a, b;
            if (!FileSha256(srcPath.wstring(), &a) || !FileSha256(inOut.wstring(), &b) || a != b) {
                fprintf(stderr, "eslify patch: %ls is given as a path, but the out folder already holds another copy of %s (%ls): that one is newer; give --plugin %s (the name only) to patch it, or remove it\n",
                        srcPath.c_str(), patchName.c_str(), inOut.c_str(), patchName.c_str());
                return 2;
            }
        }
    }
    else srcPath = PluginPathIn(data, outDir.wstring(), patchName);
    if (!fs::is_regular_file(LP(srcPath), ec)) {
        fprintf(stderr, "eslify patch: %s is not in %ls or the out folder\n", patchName.c_str(), data.c_str());
        return 2;
    }
    std::vector<std::string> masters;
    {
        std::string err;
        auto pl = skqe::Plugin::Open(srcPath.wstring(), cat, &err);
        if (!pl) {
            fprintf(stderr, "eslify patch: %s does not read: %s\n", patchName.c_str(), err.c_str());
            return 2;
        }
        masters = pl->mastersUtf8();
    }
    const std::string patchSource = InsideOrSame(srcPath, outDir) ? "out" : "loose";
    std::string patchReadSha;  // the patch as it was read: compared again right before the commit
    if (!FileSha256(srcPath.wstring(), &patchReadSha)) {
        fprintf(stderr, "eslify patch: cannot read %ls\n", srcPath.c_str());
        return 2;
    }

    // ---- every master with a catalog map in effect, and what the patch still has on old IDs -------------------------------------
    struct Step {
        std::string master;
        CatalogMap map;
        CatalogFit fit;
        MapDocument doc;
        std::string docSource;
        DependentAnalysis an;   // of the patch as it is read
    };
    std::vector<std::string> catalogProblems;
    const std::vector<CatalogMap> allMaps = ListCatalogMaps(data, outDir.wstring(), std::string(), &catalogProblems);
    std::vector<Step> steps;       // masters in effect with old IDs to renumber, in master order
    std::vector<std::string> inEffectMasters, notes;
    std::vector<std::pair<std::string, DependentAnalysis>> anomalous;
    skqe::Value critical = skqe::Value::List();
    std::vector<std::string> criticalText;
    for (const std::string& m : masters) {
        const CatalogMap* cm = nullptr;
        for (const auto& c : allMaps)
            if (Lower(c.plugin) == Lower(m)) cm = &c;
        if (!cm) continue;
        Step st;
        st.master = cm->plugin;
        st.map = *cm;
        st.fit = CheckCatalogMap(*cm, data, outDir.wstring(), cat);
        if (st.fit.state == CatalogFit::Overridden || st.fit.state == CatalogFit::Replaced || st.fit.state == CatalogFit::Partly) {
            // The master the game loads is not the one the map describes: renumbering against it would point the patch at records that are not there.
            const char* what = st.fit.state == CatalogFit::Overridden ? "out copy not deployed / overridden in Data"
                               : st.fit.state == CatalogFit::Replaced ? "replaced since eslification"
                                                                      : "partly renumbered";
            // With --master only that master is applied: the others are left for another run and do not stop this one.
            if (!onlyMaster.empty() && Lower(m) != Lower(Narrow(fs::path(onlyMaster).filename().wstring()))) {
                notes.push_back(m + ": its catalog map is not in effect [" + what + "]: left for another run (--master " + Narrow(onlyMaster) + " patches one master)");
                continue;
            }
            fprintf(stderr, "eslify patch: refused: %s names %s, whose catalog map is not in effect [%s]: %s\n", patchName.c_str(), m.c_str(), what, st.fit.reason.c_str());
            return 2;
        }
        if (st.fit.state != CatalogFit::Fits) {
            notes.push_back(m + ": its catalog map is not in effect (" + st.fit.reason + "): not applied");
            continue;
        }
        if (!st.fit.note.empty()) notes.push_back(m + ": " + st.fit.note);
        inEffectMasters.push_back(m);
        std::string err;
        if (!AnalyseDependent(srcPath.wstring(), patchName, cm->plugin, cm->oldToNew, cat, false, &st.fit.targetIds, &st.an, &err, &st.fit.newIds)) {
            fprintf(stderr, "eslify patch: %s: %s\n", patchName.c_str(), err.c_str());
            return 2;
        }
        if (st.an.injectedCount > 0) anomalous.emplace_back(cm->plugin, st.an);
        if (st.an.missingRefs > 0) {
            skqe::Value c = skqe::Value::Map();
            c.Set("plugin", S(patchName));
            c.Set("master", S(cm->plugin));
            c.Set("count", I(st.an.missingRefs));
            skqe::Value ex = skqe::Value::List();
            for (const auto& e : st.an.missingExamples) ex.Items().push_back(S(e));
            c.Set("examples", ex);
            critical.Items().push_back(std::move(c));
            std::string t = "  " + patchName + ": " + std::to_string(st.an.missingRefs) + " reference(s) to " + cm->plugin + " that no record answers";
            for (const auto& e : st.an.missingExamples) t += "\n    " + e;
            criticalText.push_back(t);
        }
        if (!st.an.visit.empty() && st.an.injectedCount == 0) steps.push_back(std::move(st));
    }
    auto sayCritical = [&] {
        if (criticalText.empty()) return;
        Say("\nCRITICAL MISSING REFERENCES: %s points at records that no record answers (built for another version of a master, most likely); those references are left as they are:\n",
            patchName.c_str());
        for (const auto& t : criticalText) Say("%s\n", t.c_str());
    };
    auto sayNotes = [&] {
        for (const auto& n : notes) Say("  note: %s\n", n.c_str());
    };
    if (!anomalous.empty()) {
        Say("eslify patch: %s\n", patchName.c_str());
        Say("\nINJECTION REPORT: %s injects records into a compacted master (or was made for another version of it): ANOMALOUS PATCH, refused; it is left as it is, nothing is written (injected IDs are never kept):\n", patchName.c_str());
        for (const auto& [m, an] : anomalous) {
            Say("  %s: %d injected record(s) under %s's index\n", patchName.c_str(), an.injectedCount, m.c_str());
            for (const auto& r : an.injected) Say("    injects %s\n", r.c_str());
        }
        sayCritical();
        sayNotes();
        Say("eslify patch: refused: replace %s with a version made for the current masters\n", patchName.c_str());
        return 2;
    }
    if (!onlyMaster.empty()) {
        // One master at a time: the others are left for another run (a patch's own config or script that names two compacted masters cannot be
        // renumbered for both in one pass).
        const std::string want = Lower(Narrow(fs::path(onlyMaster).filename().wstring()));
        std::vector<Step> keep;
        for (Step& st : steps) {
            if (Lower(st.master) == want) keep.push_back(std::move(st));
            else notes.push_back(st.master + ": left for another run (--master " + Narrow(onlyMaster) + " patches one master)");
        }
        steps = std::move(keep);
        bool named = false;
        for (const auto& m : masters) named = named || Lower(m) == want;
        if (!named) {
            fprintf(stderr, "eslify patch: --master %ls: %s does not name that master\n", onlyMaster.c_str(), patchName.c_str());
            return 2;
        }
    }
    if (steps.empty()) {
        Say("eslify patch: %s\n", patchName.c_str());
        if (inEffectMasters.empty()) Say("  nothing to do: %s names no master with a catalog map in effect\n", patchName.c_str());
        else {
            std::string l;
            for (const auto& m : inEffectMasters) l += (l.empty() ? "" : ", ") + m;
            Say("  nothing to do: %s has no old ID of %s (already renumbered)\n", patchName.c_str(), l.c_str());
        }
        sayCritical();
        sayNotes();
        return 0;
    }

    // ---- the project ---------------------------------------------------------------------------------
    fs::path project;
    {
        const fs::path projects = outDir / L"ESLification" / L"projects";
        for (int n = 1;; ++n) {
            std::string name = patchName + "_patch_" + TimeStampLocal() + (n > 1 ? "_" + std::to_string(n) : std::string()) + (dryRun ? "_dry-run" : "");
            project = projects / Widen(name);
            if (!fs::exists(LP(project), ec)) break;
        }
    }
    if (!RunPathOk(project / L"run.txt")) return 2;
    fs::create_directories(LP(project), ec);
    if (ec || !fs::is_directory(LP(project), ec)) {
        fprintf(stderr, "eslify patch: cannot make %ls\n", project.c_str());
        return 2;
    }
    std::string runText;
    g_tee = &runText;
    auto finish = [&](int rc) {
        g_tee = nullptr;
        WriteTextFile(project / L"run.txt", runText);
        return rc;
    };
    const fs::path staging = project / L"staging";
    const fs::path stagedState = project / L"staging.pexpatch.state";
    auto dropStaging = [&] {
        std::error_code e2;
        fs::remove_all(LP(staging), e2);
        fs::remove(LP(stagedState), e2);
        for (size_t k = 0; k < steps.size(); ++k) fs::remove_all(LP(project / (L"step" + std::to_wstring(k))), e2);
    };
    auto fail = [&](const std::string& why) {
        Say("eslify patch: %s\n", why.c_str());
        dropStaging();
        Say("eslify patch: FAILED: nothing was written into %s (the project folder keeps this log)\n", Narrow(outDir.wstring()).c_str());
        return finish(2);
    };
    Say("skqeedit eslify patch  %s\n", IsoUtcNow().c_str());
    Say("  patch %s (from %s); out %s; project %s%s\n", patchName.c_str(), patchSource.c_str(), Narrow(outDir.wstring()).c_str(), Narrow(project.wstring()).c_str(), dryRun ? "; dry-run" : "");
    for (const auto& p : catalogProblems) Say("  catalog problem: %s\n", p.c_str());
    {
        std::string l;
        for (const auto& s : steps) l += (l.empty() ? "" : ", ") + s.master;
        Say("  masters to apply, in master order: %s\n", l.c_str());
    }
    for (Step& st : steps) {
        std::string err;
        if (!CatalogDocument(st.map, st.fit, &st.doc, &st.docSource, &err)) return fail(st.master + ": cannot read its map: " + err);
        int refs = 0;
        for (const auto& r : st.an.visit) refs += r.refs;
        Say("  %s: %d override(s), %d reference(s) on old IDs; map: %s (%s, %zu row(s) change)\n", st.master.c_str(), st.an.overrides, refs, Narrow(st.map.textPath).c_str(),
            st.docSource.c_str(), st.map.oldToNew.size());
    }
    sayCritical();
    sayNotes();

    // ---- staging: one apply-map per master, each verified; the result of one is the input of the next -----------------------------
    if (!RunPathOk(staging / L"x")) return finish(2);
    dropStaging();
    fs::create_directories(LP(staging), ec);
    bool corrupt = false;
    {
        long cv = 0;
        corrupt = TestHookNumber(L"SKQEEDIT_ESLIFY_PATCH_CORRUPT", &cv) && cv != 0;  // test-only fault: inert unless SKQEEDIT_TEST_HOOKS=1
    }
    fs::path current = srcPath;
    std::string verifyBody;
    for (size_t k = 0; k < steps.size(); ++k) {
        Step& st = steps[k];
        const fs::path stepDir = project / (L"step" + std::to_wstring(k));
        fs::create_directories(LP(stepDir), ec);
        const fs::path stepOut = stepDir / Widen(patchName);
        std::string err;
        const std::wstring mapBase = (project / Widen(st.master + ".patchmap")).wstring();
        if (!WriteMapDocument(mapBase, st.doc, &err)) return fail(st.master + ": cannot write its map document: " + err);
        DependentAnalysis an;  // the patch as this step reads it
        if (k == 0) an = st.an;
        else if (!AnalyseDependent(current.wstring(), patchName, st.master, st.map.oldToNew, cat, false, &st.fit.targetIds, &an, &err, &st.fit.newIds))
            return fail(st.master + ": " + err);
        skqe::Value op = skqe::Value::Map();
        op.Set("op", S("apply-map"));
        op.Set("map", S(Narrow(mapBase + L".json")));
        op.Set("check_target", B(false));
        OutputArgs o;
        o.out = stepOut.wstring();
        o.data = data;
        o.overwrite = true;
        o.noMapDoc = true;
        o.how = "eslify patch";
        o.journalDefer = &journalGroups;
        RunResult r;
        RunOne(current.wstring(), {op}, o, &r);
        if (!r.ok) {
            const OpResult* res = r.results.empty() ? nullptr : &r.results.back();
            const std::string code = res ? res->code : std::string();
            if (IsAnomalyCode(code)) {
                Say("\nINJECTION REPORT: %s is an ANOMALOUS PATCH for %s (%s): refused, left as it is, nothing is written:\n  %s\n", patchName.c_str(), st.master.c_str(), code.c_str(),
                    res ? res->message.c_str() : "");
                dropStaging();
                Say("eslify patch: refused: nothing was written into %s\n", Narrow(outDir.wstring()).c_str());
                return finish(2);
            }
            return fail(st.master + ": apply-map refused it" + (res ? ": " + (code.empty() ? std::string() : code + ": ") + res->message : std::string()));
        }
        if (corrupt) fs::copy_file(LP(current), LP(stepOut), fs::copy_options::overwrite_existing, ec);
        // verify the step: only the planned records changed, to the planned values; nothing added or lost
        skqe::Value plan = skqe::Value::Map();
        plan.Set("eligible", B(true));
        plan.Set("patch_only", B(true));
        plan.Set("data", S(Narrow(data)));
        {
            skqe::Value d = skqe::Value::Map(), deps = skqe::Value::List();
            d.Set("plugin", S(patchName));
            d.Set("status", S("update"));
            d.Set("active", B(true));
            d.Set("master_index", I(an.masterIndex));
            d.Set("records", RecordsValue(an));
            deps.Items().push_back(std::move(d));
            plan.Set("dependents", deps);
            skqe::Value stamps = skqe::Value::List();
            FileStamp fs0;
            StampFile(current.wstring(), &fs0);
            stamps.Items().push_back(StampValue(patchName, "dependent", fs0, current.wstring()));
            plan.Set("stamps", stamps);
        }
        VerifyReport rep = VerifyCompacted(plan, st.doc, stepDir.wstring(), cat);
        std::string body, shown;
        Say("\nstep %zu of %zu: %s renumbered\n", k + 1, steps.size(), st.master.c_str());
        VerifyTexts(rep, project, stepDir.wstring(), &body, &shown);
        verifyBody += body + "\r\n";
        Say("%s", shown.c_str());
        if (rep.fails) {
            WriteTextFile(project / L"verify.txt", verifyBody);
            return fail("the staged patch failed verify at " + st.master + ": " + std::to_string(rep.fails) + " problem(s) (verify.txt)");
        }
        current = stepOut;
    }
    WriteTextFile(project / L"verify.txt", verifyBody);
    if (!MoveFileTo(current, staging / Widen(patchName))) return fail("cannot stage the patched " + patchName);
    // re-analysis of the staged patch against every applied map: no old ID left (a row whose old ID is also another row's new ID is
    // left out: after the renumbering it names the other record), nothing injected
    for (Step& st : steps) {
        std::unordered_set<uint32_t> newSet;
        for (const auto& [o, n] : st.map.oldToNew) newSet.insert(n);
        std::unordered_map<uint32_t, uint32_t> notChained;
        for (const auto& [o, n] : st.map.oldToNew)
            if (!newSet.count(o)) notChained[o] = n;
        DependentAnalysis again;
        std::string err;
        if (!AnalyseDependent((staging / Widen(patchName)).wstring(), patchName, st.master, notChained, cat, false, &st.fit.targetIds, &again, &err, &st.fit.newIds))
            return fail("the staged patch cannot be read back: " + err);
        if (!again.visit.empty()) return fail("the staged patch still has " + std::to_string(again.expected) + " old ID(s) of " + st.master);
        if (again.injectedCount) return fail("the staged patch injects records under " + st.master);
    }
    Say("  re-analysis: no old ID of %zu master(s) is left in the staged %s\n", steps.size(), patchName.c_str());

    // ---- the patch's own files for those masters' forms ---------------------------------------------------------------------------
    skqe::edit::OutsideResult outside;
    std::set<std::string> emitted;
    if (!mod.empty()) {
        for (const Step& st : steps) {
            skqe::edit::OutsideContext c;
            c.dataDir = mod;
            c.outDir = outDir.wstring();
            c.stagingDir = staging.wstring();
            c.projectDir = project.wstring();
            c.loadOrder = loadOrder;
            c.allPlugins = allPlugins;
            c.dryRun = dryRun;
            c.targetPlugin = st.master;
            c.map = &st.doc;
            c.catalogMapPath = st.map.textPath;
            c.pexExe = pex;
            c.exeDir = ExeFolder();
            c.noScripts = noScripts;
            // The master is not rewritten here, nor are the patch's own quests: no seq file is made; only the patch's own seq file is looked at.
            c.seqDependents.emplace_back(patchName, static_cast<uint32_t>(st.an.masterIndex));
            skqe::edit::OutsideResult r;
            const bool started = skqe::edit::RunOutsideFiles(c, &r);
            if (!started && r.errors.empty()) r.errors.push_back("the outside files pass could not start");
            for (const auto& f : r.files) {
                if (!emitted.insert(LowerPath(f.path)).second) {
                    outside.errors.push_back(f.path + " would be written for two masters (it names more than one of them): it cannot be renumbered for both in one pass; run again with --master <name> for each master in turn (the second run reads the first's result from the out folder), or fix it by hand");
                    continue;
                }
                outside.files.push_back(f);
                ++outside.counts[static_cast<size_t>(f.kind)];
            }
            for (const auto& x : r.notes) outside.notes.push_back(st.master + ": " + x);
            for (const auto& x : r.warnings) outside.warnings.push_back(st.master + ": " + x);
            for (const auto& x : r.errors) outside.errors.push_back(st.master + ": " + x);
            for (const auto& x : r.pending) outside.pending.push_back(x);
            for (const auto& x : r.configLines) outside.configLines.push_back(x);
            auto cat2 = [](std::vector<std::string>& to, const std::vector<std::string>& from) { to.insert(to.end(), from.begin(), from.end()); };
            cat2(outside.scripts.patched, r.scripts.patched);
            cat2(outside.scripts.notInMap, r.scripts.notInMap);
            cat2(outside.scripts.computed, r.scripts.computed);
            cat2(outside.scripts.unreadable, r.scripts.unreadable);
            outside.scripts.ran = outside.scripts.ran || r.scripts.ran;
            if (!r.pexState.empty()) {
                if (!outside.pexState.empty()) outside.errors.push_back("two masters of the patch both produced pex's state file: run with --no-scripts, or patch the masters one at a time with --master <name>");
                else outside.pexState = r.pexState;
            }
        }
    } else {
        outside.notes.push_back("the patch's own FaceGen, voice, config and script files were not looked at (give --mod <the patch mod's folder> to renumber them too)");
    }
    for (const auto& n : outside.notes) Say("  note: %s\n", n.c_str());
    for (const auto& w : outside.warnings) Say("  WARN: %s\n", w.c_str());
    for (const auto& p : outside.pending) Say("  pending: %s\n", p.c_str());
    for (const auto& e : outside.errors) Say("  ERROR: %s\n", e.c_str());
    if (!outside.errors.empty()) return fail("the outside files stopped the patch (" + std::to_string(outside.errors.size()) + " error(s) above)");

    // ---- the dry run stops here ---------------------------------------------------------------------------------------------------
    if (dryRun) {
        std::string w = "# eslify patch --dry-run: what a run would write into " + Narrow(outDir.wstring()) + "\r\n";
        w += "plugin  " + patchName + "  <- " + patchSource + "  (renumbered against " + std::to_string(steps.size()) + " master(s))\r\n";
        for (const auto& f : outside.files)
            w += std::string(skqe::edit::OutsideKindName(f.kind)) + "  " + f.path + "  <- " + f.source + (f.oldPath.empty() ? std::string() : "  (renamed from " + f.oldPath + ")") + "\r\n";
        if (!WriteTextFile(project / L"would_write.txt", w)) return finish(2);
        dropStaging();
        Say("\neslify patch --dry-run: %s would be renumbered against %zu master(s) (staged and verified); nothing was written outside the project folder\n", patchName.c_str(), steps.size());
        return finish(0);
    }

    // ---- what is staged is exactly what is listed ---------------------------------------------------------------------------
    std::vector<RunFile> files;
    {
        std::map<std::string, RunFile> byRel;
        auto add = [&](const std::string& rel, const std::string& kind, const std::string& source) {
            RunFile f;
            f.rel = rel;
            f.kind = kind;
            f.source = source;
            byRel[LowerPath(rel)] = f;
        };
        add(patchName, "plugin", patchSource);
        for (const auto& f : outside.files) {
            if (!SafeRelative(Widen(f.path))) return fail("the outside pass returned a path outside the out folder: " + f.path);
            const std::string rel = Narrow(fs::path(Widen(f.path)).make_preferred().wstring());
            if (byRel.count(LowerPath(rel))) return fail("the outside pass returned " + rel + ", which the patch writes itself");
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

    // ---- commit -----------------------------------------------------------------------------------------------------------------
    {
        long touch = 0;
        if (TestHookNumber(L"SKQEEDIT_ESLIFY_PATCH_TOUCH", &touch) && touch && InsideOrSame(srcPath, outDir) && RunPathOk(srcPath)) {  // test-only fault: the patch (an out copy only, never Data's) changes under the run
            std::ofstream t(LP(srcPath), std::ios::binary | std::ios::app);
            t.put('\0');
        }
        std::string now;
        if (!FileSha256(srcPath.wstring(), &now) || Lower(now) != Lower(patchReadSha))
            return fail(patchName + ": the patch changed while it was being renumbered (" + Narrow(srcPath.wstring()) + "): run again");
    }
    CommitJob job;
    job.who = "eslify patch";
    job.outDir = outDir;
    job.project = project;
    job.staging = staging;
    job.stagedState = stagedState;
    job.plugin = patchName;
    job.data = data;
    job.files = std::move(files);
    if (patchSource == "out") job.stampSha[Lower(patchName)] = patchReadSha;  // the commit checks the copy in out is the one that was read
    job.outside = &outside;
    for (const Step& st : steps) job.maps.push_back({st.master, &st.doc});
    job.dropStaging = dropStaging;
    {
        skqe::Value ms = skqe::Value::List();
        for (const Step& st : steps) {
            skqe::Value m = skqe::Value::Map();
            m.Set("master", S(st.master));
            m.Set("map", S(Narrow(st.map.textPath)));
            m.Set("map_from", S(st.map.fromOut ? "out" : "Data"));
            m.Set("map_document", S(st.docSource));
            m.Set("rows_that_change", I(static_cast<int64_t>(st.map.oldToNew.size())));
            m.Set("overrides", I(st.an.overrides));
            m.Set("expected_changes", I(st.an.expected));
            ms.Items().push_back(std::move(m));
        }
        job.extra.Set("command", S("patch"));
        job.extra.Set("masters_applied", ms);
        job.extra.Set("not_written", skqe::Value::List());
        job.extra.Set("injection_report", skqe::Value::List());
        job.extra.Set("critical_missing_references", critical);
    }
    if (const int rc = CommitStaged(job)) return finish(rc);
    FlushDeferredJournal(&journalGroups, outDir);
    Say("\neslify patch: %s done: %zu file(s) written into %s (%zu replaced, %zu unchanged; the replaced files are in %s)\n", patchName.c_str(), job.files.size() - job.unchangedCount,
        Narrow(outDir.wstring()).c_str(), job.replacedCount, job.unchangedCount, Narrow((project / L"backup").wstring()).c_str());
    Say("  manifest %s\n", Narrow((project / L"out_manifest.json").wstring()).c_str());
    return finish(0);
}
