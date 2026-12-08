// skqe-w eslify run / patch: the commit of a staged run into the out folder (included by skqeedit_eslify_run.inc inside its
// namespace eslify). Doc: SKQE_W_REFERENCE.md.
//
// Every destination is checked (the save guard, nothing inside Data once links are resolved, no folder in the way, not open in
// another program, a plugin there is the copy the plan read), out_manifest.json is written as "committing", every replaced file
// goes to <project>\backup, the staged files are moved in, each is read back (SHA-256; a FaceGeom mesh names the new tint and no
// old one; a config holds no ID a map still renumbers), and the manifest is written as "done". A failure rolls the move back.

// pex's state file, the one thing a run writes beside the out folder (<out>.pexpatch.state), staged beside the staging folder.
struct StateFile {
    bool have = false, unchanged = false;
    fs::path src, dest, backup;
    std::string sha, replacedSha;
};

struct CommitJob {
    const char* who = "eslify run";   // the command named in the messages
    fs::path outDir, project, staging, stagedState;
    fs::path givenPlan;               // the plan folder a run was given (its committed.txt is written when the run, or `finish`, completes)
    std::string plugin;               // the manifest's "plugin"
    std::wstring data;
    std::vector<RunFile> files;       // sha filled; replacedSha / unchanged are set here
    std::map<std::string, std::string> stampSha;  // lower plugin name -> the SHA-256 the plan read: a plugin in the out folder must be that copy
    const skqe::edit::OutsideResult* outside = nullptr;
    std::string outsidePexState;      // outside->pexState (kept here for the checks)
    skqe::Value extra = skqe::Value::Map();       // more members of the manifest (not_written, injection_report, ...)
    // The maps whose renumbering the written files must carry: plugin name -> its map. Re-read checks use them.
    std::vector<std::pair<std::string, const MapDocument*>> maps;
    std::function<void()> dropStaging;
    size_t replacedCount = 0, unchangedCount = 0;  // result
};

skqe::Value StrList(const std::vector<std::string>& v) {
    skqe::Value l = skqe::Value::List();
    for (const auto& x : v) l.Items().push_back(S(x));
    return l;
}

skqe::Value OutsideJson(const skqe::edit::OutsideResult& r) {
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
    o.Set("notes", StrList(r.notes));
    o.Set("warnings", StrList(r.warnings));
    o.Set("errors", StrList(r.errors));
    o.Set("pending", StrList(r.pending));
    skqe::Value sc = skqe::Value::Map();
    sc.Set("ran", B(r.scripts.ran));
    sc.Set("pex_exit_code", I(r.scripts.pexExitCode));
    sc.Set("patched", StrList(r.scripts.patched));
    sc.Set("computed_formids", StrList(r.scripts.computed));
    sc.Set("literals_not_in_map", StrList(r.scripts.notInMap));
    sc.Set("unreadable", StrList(r.scripts.unreadable));
    o.Set("scripts", sc);
    return o;
}

// 0: done (the files are in the out folder, the manifest says "done", staging is dropped). 2: nothing was written, or the commit was
// rolled back; the messages are said.
int CommitStaged(CommitJob& job) {
    const std::string who = job.who;
    std::error_code ec;
    const fs::path& outDir = job.outDir;
    const fs::path& project = job.project;
    const fs::path& staging = job.staging;
    std::vector<RunFile>& files = job.files;
    const skqe::edit::OutsideResult& outside = *job.outside;
    auto fail = [&](const std::string& why) {
        Say("%s: %s\n", who.c_str(), why.c_str());
        job.dropStaging();
        Say("%s: FAILED: nothing was written into %s (the project folder keeps the plan and this log)\n", who.c_str(), Narrow(outDir.wstring()).c_str());
        return 2;
    };

    // The pex state file: the one thing a run writes beside the out folder (<out>.pexpatch.state), staged beside the staging folder.
    StateFile pexState;
    if (!outside.pexState.empty()) {
        if (!SameFolder(fs::path(outside.pexState), job.stagedState)) return fail("the outside pass staged a file outside the staging folder: " + Narrow(outside.pexState));
        if (Exists(job.stagedState)) {
            std::wstring o = outDir.wstring();
            while (!o.empty() && (o.back() == L'\\' || o.back() == L'/')) o.pop_back();
            pexState.have = true;
            pexState.src = job.stagedState;
            pexState.dest = o + L".pexpatch.state";
            pexState.backup = project / L"backup" / (fs::path(o).filename().wstring() + L".pexpatch.state");
            if (!FileSha256(job.stagedState.wstring(), &pexState.sha)) return fail("cannot read the staged pex state file");
        }
    }

    // ---- commit: check every destination, journal, backup what is replaced, move the staged files in, re-read them ----------------
    // Phase A touches nothing: every destination is checked (the save guard, not inside Data once links are resolved, no folder in
    // the way, not open in another program, and, for a plugin, the copy there is the one the plan read).
    for (auto& f : files) {
        const fs::path dest = UnderDir(outDir, f.rel), backupPath = UnderDir(project / L"backup", f.rel);
        if (!RunPathOk(dest) || !RunPathOk(backupPath)) return fail(f.rel + ": refused: the save guard");
        if (!Exists(dest)) continue;
        if (!fs::is_regular_file(LP(dest), ec)) return fail(f.rel + ": cannot be replaced: it is not a plain file");
        if (!FileSha256(dest.wstring(), &f.replacedSha)) return fail(f.rel + ": cannot be replaced: the file there cannot be read");
        if (f.kind == "plugin") {
            auto read = job.stampSha.find(Lower(f.rel));
            if (read != job.stampSha.end() && Lower(read->second) != Lower(f.replacedSha))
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
            if (!fs::is_regular_file(LP(pexState.dest), ec) || !FileSha256(pexState.dest.wstring(), &pexState.replacedSha)) return fail("the pex state file there cannot be replaced: it is not a readable plain file");
            if (pexState.replacedSha == pexState.sha) pexState.unchanged = true;
            else if (!CanReplace(pexState.dest)) return fail("the pex state file there cannot be replaced: it is open in another program or read-only");
            else if (Exists(pexState.backup)) return fail("the pex state file cannot be backed up: " + Narrow(pexState.backup.wstring()) + " exists");
        }
    }
    job.replacedCount = job.unchangedCount = 0;
    for (const auto& f : files) {
        if (f.unchanged) ++job.unchangedCount;
        else if (!f.replacedSha.empty()) ++job.replacedCount;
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
        mf.Set("plugin", S(job.plugin));
        mf.Set("out", S(Narrow(outDir.wstring())));
        mf.Set("data", S(Narrow(job.data)));
        mf.Set("project", S(Narrow(project.wstring())));
        if (!job.givenPlan.empty()) mf.Set("plan", S(Narrow(job.givenPlan.wstring())));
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
        mf.Set("outside", OutsideJson(outside));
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
        for (const auto& [k, v] : job.extra.Members()) mf.Set(k, v);
        mf.Set("pending", StrList(outside.pending));
        mf.Set("warnings", StrList(outside.warnings));
        mf.Set("notes", StrList(outside.notes));
        if (!notRestored.empty()) mf.Set("not_restored", StrList(notRestored));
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
                fs::remove(LP(it->dest), e2);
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
        Say("%s: %s\n", who.c_str(), why.c_str());
        rollback();
        if (notRestored.empty()) {
            const bool marked = writeManifest("rolled_back");
            job.dropStaging();
            Say("%s: FAILED while writing into %s: the commit was rolled back (every file there is as it was; the project folder keeps the plan and this log)\n", who.c_str(),
                Narrow(outDir.wstring()).c_str());
            if (!marked)
                Say("%s: BUT out_manifest.json could not be marked \"rolled_back\": it still says \"committing\", so the NEXT RUN INTO THIS OUT FOLDER WILL REFUSE TO START. The files are as they were: "
                    "clear it with  skqe-w eslify rollback \"%s\"  (or set \"state\" in that manifest to \"rolled_back\" by hand)\n", who.c_str(), Narrow(project.wstring()).c_str());
        } else {
            writeManifest("committing");
            Say("%s: FAILED while writing into %s and the commit could NOT be fully rolled back:\n", who.c_str(), Narrow(outDir.wstring()).c_str());
            for (const auto& n : notRestored) Say("  not restored: %s\n", n.c_str());
            Say("  the replaced files are in %s; out_manifest.json stays in state \"committing\" until they are put back by hand\n", Narrow((project / L"backup").wstring()).c_str());
        }
        return 2;
    };
    // A test-only fault: SKQE_W_TEST_HOOKS=1 and SKQE_W_ESLIFY_FAIL_MOVE=<n> make the n-th move (0-based) of a staged file fail.
    long failMove = -1;
    TestHookNumber("SKQE_W_ESLIFY_FAIL_MOVE", &failMove);  // inert unless SKQE_W_TEST_HOOKS=1
    long moveNo = 0;
    for (auto& f : files) {
        const fs::path dest = UnderDir(outDir, f.rel), src = UnderDir(staging, f.rel);
        if (f.unchanged) {
            fs::remove(LP(src), ec);
            continue;
        }
        Moved m;
        m.rel = f.rel;
        m.dest = dest;
        if (!f.replacedSha.empty()) {
            m.backup = UnderDir(project / L"backup", f.rel);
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
        // Per map: the new IDs, and the map without the rows whose old id is also some row's new id (a chain could renumber twice).
        struct PerMap {
            std::string plugin, lower;
            std::set<uint32_t> newIds, oldIds;  // the rows that move: their new IDs, their old IDs
            MapDocument notChained;
        };
        std::vector<PerMap> perMap;
        for (const auto& [name, mp] : job.maps) {
            PerMap pm;
            pm.plugin = name;
            pm.lower = Lower(name);
            for (const auto& r : mp->rows)
                if (r.placed && r.newId != r.oldId) pm.newIds.insert(r.newId & 0xFFFFFF), pm.oldIds.insert(r.oldId & 0xFFFFFF);
            pm.notChained = *mp;
            pm.notChained.rows.erase(std::remove_if(pm.notChained.rows.begin(), pm.notChained.rows.end(), [&](const MapRow& r) { return pm.newIds.count(r.oldId & 0xFFFFFF) != 0; }),
                                     pm.notChained.rows.end());
            perMap.push_back(std::move(pm));
        }
        auto stemId = [](const std::string& path, uint32_t* id) {
            const size_t c = path.find_last_of('\\'), d = path.find_last_of('.');
            if (d == std::string::npos || d <= (c == std::string::npos ? 0 : c + 1)) return false;
            const std::string stem = path.substr(c == std::string::npos ? 0 : c + 1, d - (c == std::string::npos ? 0 : c + 1));
            if (stem.size() != 8) return false;
            char* end = nullptr;
            *id = static_cast<uint32_t>(strtoul(stem.c_str(), &end, 16)) & 0xFFFFFF;
            return end && *end == 0;
        };
        // The plugin folder a FaceGeom path sits in ("...\facegeom\<plugin>\<id>.nif").
        auto pluginOfFaceGeom = [](const std::string& rel) {
            const std::string low = LowerPath(rel);
            const std::string key = "\\facegeom\\";
            const size_t a = low.find(key);
            if (a == std::string::npos) return std::string();
            const size_t b = low.find('\\', a + key.size());
            return b == std::string::npos ? std::string() : low.substr(a + key.size(), b - a - key.size());
        };
        size_t bad = 0;
        for (const auto& f : files) {
            Reread r;
            r.path = f.rel;
            r.kind = f.kind;
            r.result = "ok";
            const fs::path at = UnderDir(outDir, f.rel);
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
                    std::ifstream in(LP(at), std::ios::binary);
                    bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
                }
                const PerMap* pm = nullptr;
                const std::string folder = pluginOfFaceGeom(f.rel);
                for (const auto& x : perMap)
                    if (x.lower == folder) pm = &x;
                if (!pm || !stemId(f.rel, &newId) || f.oldPath.empty() || !stemId(f.oldPath, &oldId)) {
                    r.result = "failed";
                    r.detail = "cannot tell which NPC the mesh belongs to from its names";
                } else if (!skqe::edit::NifAllStrings(bytes, &strs, &err)) {
                    r.result = "failed";
                    r.detail = "the mesh cannot be read back: " + err;
                } else {
                    char nb[64], ob[64];
                    snprintf(nb, sizeof nb, "%s00%06x.dds", "", newId);
                    snprintf(ob, sizeof ob, "%s00%06x.dds", "", oldId);
                    const std::string tintDir = "facetint\\" + pm->lower + "\\";
                    bool hasNew = false;
                    std::string stillOld;
                    for (auto x : strs) {
                        for (auto& c : x) c = c == '/' ? '\\' : static_cast<char>(tolower(static_cast<unsigned char>(c)));
                        const size_t at = x.find(tintDir);
                        if (at == std::string::npos) continue;
                        if (x.find(tintDir + nb) != std::string::npos) hasNew = true;
                        // any tint of this plugin whose ID is an old ID of a moved record (and not also some record's new ID) is one left behind
                        const std::string tail = x.substr(at + tintDir.size());
                        if (tail.size() >= 12 && tail.compare(8, 4, ".dds") == 0) {
                            char* end = nullptr;
                            const std::string idText = tail.substr(0, 8);  // (named: end points into it, and is read below)
                            const uint32_t tid = static_cast<uint32_t>(strtoul(idText.c_str(), &end, 16)) & 0xFFFFFF;
                            if (end && *end == 0 && pm->oldIds.count(tid) && !pm->newIds.count(tid) && stillOld.empty()) stillOld = tail.substr(0, 12);
                        }
                    }
                    // The mesh must name its own NPC's new tint only if its source named the old one (a copied face names another NPC's tint).
                    if (f.namedOldTint && !hasNew) {
                        r.result = "failed";
                        r.detail = "the mesh does not name the new tint (" + std::string(nb) + ")";
                    } else if (!stillOld.empty()) {
                        r.result = "failed";
                        r.detail = "the mesh still names the old tint " + stillOld + " of a moved NPC";
                    }
                }
            } else if (f.kind == "seq") {
                // The file must be the start-game quests of the plugin as it is now in the out folder.
                std::string why;
                std::unique_ptr<skqe::edit::Document> doc;
                std::vector<uint32_t> entries;
                const std::wstring want = skqe::edit::SeqFileNameOf(Widen(job.plugin));
                if (Lower(Narrow(want)) != Lower(f.rel.substr(f.rel.find_last_of("\\/") == std::string::npos ? 0 : f.rel.find_last_of("\\/") + 1))) {
                    r.result = "failed";
                    r.detail = "cannot tell which plugin the seq file belongs to from its name";
                } else if (!(doc = skqe::edit::Document::Open(LP(outDir / Widen(job.plugin)).wstring(), &why)) || !skqe::edit::SeqEntriesOf(*doc, &entries, &why)) {
                    r.result = "failed";
                    r.detail = "the plugin cannot be read back to check the seq file: " + why;
                } else {
                    const skqe::edit::Bytes expect = skqe::edit::SeqBytes(entries);
                    std::ifstream in(LP(at), std::ios::binary);
                    const std::string got((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                    if (got.size() != expect.size() || !std::equal(got.begin(), got.end(), expect.begin(), [](char a, uint8_t b) { return static_cast<uint8_t>(a) == b; })) {
                        r.result = "failed";
                        r.detail = "the seq file is not the start-game quests of the written " + job.plugin;
                    }
                }
            } else if (f.kind == "config" && haveFormats) {
                const skqe::edit::ConfigFormat* fmt = skqe::edit::FormatFor(formats, f.rel);
                if (fmt) {
                    std::string text;
                    ReadFileText(at.wstring(), &text);
                    for (const auto& pm : perMap) {
                        const skqe::edit::ConfigRemap again = skqe::edit::RemapConfig(*fmt, text, pm.plugin, pm.notChained);
                        if (again.mapped != 0) {
                            r.result = "failed";
                            r.detail = std::to_string(again.mapped) + " id(s) of " + pm.plugin + " in it are still ones the map renumbers";
                            break;
                        }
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
    job.dropStaging();

    // ---- the manifest, final
    if (!writeManifest("done")) {
        Say("%s: the files ARE written into the out folder and read back correctly, but out_manifest.json could not be marked \"done\" (it still says \"committing\"). Do NOT restore the backups. "
            "The NEXT RUN INTO THIS OUT FOLDER WILL REFUSE TO START until it is cleared: run  skqe-w eslify finish \"%s\"  (it checks every listed file and marks the project done), "
            "or set \"state\" in that manifest to \"done\" by hand\n", who.c_str(), Narrow(project.wstring()).c_str());
        return 2;
    }
    return 0;
}
