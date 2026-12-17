// skqe-w eslify rollback <project> / eslify finish <project> (included by skqeedit_eslify_run.inc inside its namespace eslify; the
// commands are defined at the end of skqeedit_eslify_run.inc). Doc: SKQE_W_REFERENCE.md.
//
// A run that died while writing leaves out_manifest.json in state "committing", and the next run into that out folder refuses to
// start. `rollback` finishes the undo from the manifest (every replaced file put back from the project's backup folder, every new file
// removed, leftover .skqe-part files deleted) and marks the manifest "rolled_back". `finish` is for a run whose files are all in place
// but whose last manifest write failed: it checks every listed file against the manifest's SHA-256 and marks it "done".

struct ManifestEntry {
    fs::path dest, backup;
    std::string rel, sha, replacedSha;
    bool unchanged = false;
};

// 0 = done; otherwise the problems are printed.
int RecoverProject(bool rollback, const fs::path& project, const char* command) {
    static std::string name;  // (g_who keeps the pointer)
    name = std::string(command) + (rollback ? " rollback" : " finish");
    const char* who = name.c_str();
    g_who = who;  // the guard messages (WriteTextFile, RunPathOk) name this command
    const fs::path manifest = project / L"out_manifest.json";
    std::string text, err;
    skqe::Value mv;
    if (!ReadFileText(manifest.wstring(), &text) || !skqe::ParseJson(text, &mv, &err) || StrOf(mv, "format") != "skqeedit-eslify-manifest") {
        fprintf(stderr, "%s: cannot read %ls as an eslify manifest%s%s\n", who, PW(manifest), err.empty() ? "" : ": ", PW(err));
        return 2;
    }
    const std::string state = StrOf(mv, "state");
    // A finished esmify run can be undone as well: it writes plugins only, and each must still be the file the run wrote.
    const bool undo = rollback && state == "done" && StrOf(mv, "command") == "esmify";
    if (state != "committing" && !undo) {
        fprintf(stderr, "%s: %ls is in state \"%s\", not \"committing\": nothing to do\n", who, PW(manifest), PW(state));
        return 2;
    }
    const fs::path outDir = Widen(StrOf(mv, "out"));
    if (outDir.empty()) {
        fprintf(stderr, "%s: the manifest names no out folder\n", who);
        return 2;
    }
    if (const int rc = CheckOutFolder(who, outDir, Widen(StrOf(mv, "data")))) return rc;
    // The project must be one of this out folder's own, the one the manifest names: a manifest copied or edited to point elsewhere
    // would otherwise move files around in a folder it was never written for.
    {
        const fs::path projects = outDir / L"ESLification" / L"projects";
        if (!InsideOrSame(project, projects) || SameFolder(project, projects)) {
            fprintf(stderr, "%s: %ls is not a project folder under %ls: refused\n", who, PW(project), PW(projects));
            return 2;
        }
        if (!SameFolder(project, Widen(StrOf(mv, "project")))) {
            fprintf(stderr, "%s: the manifest names the project %s, not %ls: refused\n", who, StrOf(mv, "project").c_str(), PW(project));
            return 2;
        }
    }
    RunLock lock;
    std::error_code ec;
    fs::create_directories(LP(outDir / L"ESLification"), ec);
    if (!lock.Take(outDir / L"ESLification" / L"run.lock")) {
        fprintf(stderr, "%s: cannot take the lock of %ls: %s\n", who, PW(outDir), lock.error == RunLock::kHeld ? "another eslify run is using it" : WinErrorText(lock.error).c_str());
        return 2;
    }
    std::vector<ManifestEntry> entries;
    if (const skqe::Value* fl = mv.Find("files"))
        for (const skqe::Value& f : fl->Items()) {
            ManifestEntry e;
            e.rel = StrOf(f, "path");
            if (!SafeRelative(Widen(e.rel))) {
                fprintf(stderr, "%s: the manifest lists %s, which is not a path inside the out folder: refused\n", who, e.rel.c_str());
                return 2;
            }
            e.dest = UnderDir(outDir, e.rel);
            e.backup = UnderDir(project / L"backup", e.rel);
            e.sha = StrOf(f, "sha256");
            e.replacedSha = StrOf(f, "replaced_sha256");
            e.unchanged = BoolOfPlan(f, "unchanged");
            entries.push_back(std::move(e));
        }
    if (const skqe::Value* ps = mv.Find("pex_state")) {
        ManifestEntry e;
        e.dest = Widen(StrOf(*ps, "path"));
        {
            // The one place a run writes beside the out folder: <out>.pexpatch.state, nothing else.
            std::wstring o = outDir.wstring();
            while (!o.empty() && (o.back() == L'\\' || o.back() == L'/')) o.pop_back();
            if (!SameFolder(e.dest, fs::path(o + L".pexpatch.state"))) {
                fprintf(stderr, "%s: the manifest's pex_state path %s is not %ls.pexpatch.state: refused\n", who, StrOf(*ps, "path").c_str(), PW(o));
                return 2;
            }
        }
        e.rel = Narrow(e.dest.wstring());
        e.backup = project / L"backup" / e.dest.filename().wstring();
        e.sha = StrOf(*ps, "sha256");
        e.replacedSha = StrOf(*ps, "replaced_sha256");
        e.unchanged = BoolOfPlan(*ps, "unchanged");
        entries.push_back(std::move(e));
    }
    if (undo) {
        // Nothing is touched unless everything can be put back.
        size_t bad = 0;
        for (const auto& e : entries) {
            std::string now, old;
            if (e.unchanged) continue;
            const char* why = !Exists(e.dest) || !FileSha256(e.dest.wstring(), &now) ? "is no longer in the out folder"
                              : Lower(now) != Lower(e.sha)                           ? "is no longer the file the run wrote"
                              : !e.replacedSha.empty() && (!Exists(e.backup) || !FileSha256(e.backup.wstring(), &old) || Lower(old) != Lower(e.replacedSha))
                                  ? "has no good backup"
                              : !CanReplace(e.dest) ? "cannot be replaced: it is open in another program or read-only"
                              : !e.replacedSha.empty() && !CanReplace(e.backup) ? "has a backup that cannot be moved: it is open in another program or read-only"
                                                                                : nullptr;
            if (why) ++bad, fprintf(stderr, "%s: %s %s\n", who, e.rel.c_str(), why);
        }
        // A plugin that a later run in this out folder converted, with one converted here as its master, would lose it.
        auto names = [](const skqe::Value& m, const char* key) {
            std::set<std::string> out;
            if (const skqe::Value* l = m.Find(key))
                for (const skqe::Value& x : l->Items()) out.insert(Lower(x.AsString()));
            return out;
        };
        const std::set<std::string> mine = names(mv, "made_masters");
        for (auto it = fs::directory_iterator(LP(outDir / L"ESLification" / L"projects"), ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
            std::string mt, e3;
            skqe::Value other;
            if (SameFolder(it->path(), project) || !ReadFileText((it->path() / L"out_manifest.json").wstring(), &mt) || !skqe::ParseJson(mt, &other, &e3)) continue;
            if (StrOf(other, "state") == "committing") {
                ++bad, fprintf(stderr, "%s: %ls stopped half way (its state is \"committing\"): roll it back or finish it first\n", who, PW(it->path().filename().wstring()));
                continue;
            }
            if (StrOf(other, "command") != "esmify" || StrOf(other, "state") != "done") continue;
            for (const auto& name : names(other, "made_masters")) {
                skqe::edit::EsmifyHeader h;
                if (mine.count(name) || !skqe::edit::ReadEsmifyHeader((outDir / Widen(name)).wstring(), &h) || !h.master) continue;
                for (const auto& m : h.masters)
                    if (mine.count(Lower(m)))
                        ++bad, fprintf(stderr, "%s: %s was converted after %s and needs it master-flagged: undo that run first (%ls)\n", who, SpelledIn(outDir.wstring(), h.name).c_str(), m.c_str(), PW(it->path().filename().wstring()));
            }
        }
        if (bad) {
            fprintf(stderr, "%s: nothing was changed\n", who);
            return 2;
        }
        mv.Set("state", S("committing"));  // cut short from here on, the next rollback goes on
        if (!WriteTextFile(manifest, PrettyJson(mv))) {
            fprintf(stderr, "%s: cannot write %ls\n", who, PW(manifest));
            return 2;
        }
    }
    std::vector<std::string> problems;
    for (const auto& e : entries) {
        if (!RunPathOk(e.dest, who)) {
            problems.push_back(e.rel + ": refused: the save guard");
            continue;
        }
        std::string now;
        const bool there = Exists(e.dest) && FileSha256(e.dest.wstring(), &now);
        if (!rollback) {
            if (!there) problems.push_back(e.rel + ": is not in the out folder");
            else if (Lower(now) != Lower(e.sha)) problems.push_back(e.rel + ": is not the file the manifest lists (its SHA-256 differs)");
            continue;
        }
        if (e.unchanged) continue;
        skqe::platform::RemoveFile(LP(fs::path(e.dest.wstring() + L".skqe-part")));
        if (!e.replacedSha.empty()) {
            if (Exists(e.backup)) {
                if (there) {
                    if (Lower(now) != Lower(e.sha)) {
                        problems.push_back(e.rel + ": left alone: it is neither the new file nor missing, and the old one is still in " + Narrow(e.backup.wstring()));
                        continue;
                    }
                    std::error_code e2;
                    fs::remove(LP(e.dest), e2);
                    if (Exists(e.dest)) {
                        problems.push_back(e.rel + ": the new file cannot be removed");
                        continue;
                    }
                }
                if (!MoveFileTo(e.backup, e.dest)) problems.push_back(e.rel + ": the old file cannot be put back from " + Narrow(e.backup.wstring()));
            } else if (!there || Lower(now) != Lower(e.replacedSha)) {
                problems.push_back(e.rel + ": there is no backup and the file there is not the original (its SHA-256 is not replaced_sha256)");
            }
        } else if (there) {
            if (Lower(now) != Lower(e.sha)) {
                problems.push_back(e.rel + ": not deleted: it is not the new file the manifest lists");
                continue;
            }
            std::error_code e2;
            fs::remove(LP(e.dest), e2);
            if (Exists(e.dest)) problems.push_back(e.rel + ": the new file cannot be removed");
        }
    }
    if (!problems.empty()) {
        fprintf(stderr, "%s: %zu problem(s); the manifest stays in state \"committing\":\n", who, problems.size());
        for (const auto& p : problems) fprintf(stderr, "  %s\n", p.c_str());
        return 2;
    }
    mv.Set("state", S(rollback ? "rolled_back" : "done"));
    if (!WriteTextFile(manifest, PrettyJson(mv))) {
        fprintf(stderr, "%s: cannot write %ls\n", who, PW(manifest));
        return 2;
    }
    // A plan folder this run was given is marked as used, as the run itself would have done.
    if (!rollback) {
        const std::string plan = StrOf(mv, "plan");
        if (!plan.empty() && !SameFolder(Widen(plan), project) && fs::is_directory(LP(Widen(plan)), ec))
            WriteTextFile(fs::path(Widen(plan)) / L"committed.txt", "run into " + Narrow(outDir.wstring()) + ", project " + Narrow(project.wstring()) + ", " + IsoUtcNow() + "\r\n");
    }
    printf("%s: %ls is marked \"%s\"; the next run into %ls is not blocked by it\n", who, PW(manifest), rollback ? "rolled_back" : "done", PW(outDir));
    return 0;
}
