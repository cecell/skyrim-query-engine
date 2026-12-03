// skqeedit eslify scan (included by skqeedit.cpp inside its anonymous namespace, after skqeedit_eslify_run.inc). Doc: SKQEEDIT_REFERENCE.md.
//
// Read only. For every compaction map of the catalog (<Data>\ESLification, and the out folder's) whose compacted plugin is what the
// out folder / Data holds: which plugins still use the old IDs, which patches inject records, which references no record answers,
// and the scripts, FaceGen and voice files and configs that still use old IDs.

namespace eslify {

struct PluginRef {
    std::string name;
    std::wstring path;
    std::vector<std::string> masters;  // lower case
    bool readable = false, active = false;
};

// Every plugin file of Data and of the out folder (the out folder's copy wins), with its master list from the TES4 header.
std::vector<PluginRef> ListPluginRefs(const std::wstring& data, const std::wstring& out, const std::set<std::string>& active, bool haveOrder) {
    std::vector<PluginRef> list;
    std::set<std::string> seen;
    std::error_code ec;
    for (const std::wstring& folder : {out, data}) {  // out first: it wins
        if (folder.empty()) continue;
        for (const auto& e : fs::directory_iterator(fs::path(folder), ec)) {
            std::error_code e2;
            if (!e.is_regular_file(e2)) continue;
            const std::string ext = Lower(e.path().extension().string());
            if (ext != ".esp" && ext != ".esm" && ext != ".esl") continue;
            PluginRef p;
            p.name = Narrow(e.path().filename().wstring());
            if (!seen.insert(Lower(p.name)).second) continue;
            p.path = e.path().wstring();
            p.active = !haveOrder || active.count(Lower(p.name));
            std::vector<std::string> ms;
            std::string why;
            p.readable = ReadTes4Masters(p.path, &ms, &why);
            for (auto& m : ms) p.masters.push_back(Lower(m));
            list.push_back(std::move(p));
        }
    }
    std::sort(list.begin(), list.end(), [](const PluginRef& a, const PluginRef& b) { return Lower(a.name) < Lower(b.name); });
    return list;
}

struct ScanHit {
    std::string plugin;
    bool active = true;
    int overrides = 0, refs = 0;
    int count = 0;                       // injected records / missing references
    std::string code, message;           // apply-map's refusal
    std::vector<std::string> examples;
};

struct MapScan {
    std::string plugin;
    size_t renumbered = 0;
    bool inEffect = false;
    std::string reason;
    bool absent = false;                 // the plugin is not in Data
    std::vector<ScanHit> toChange, anomalous, critical, unreadable;
    std::vector<ScanHit> partly, dangling, refused;  // what `eslify patch` refuses through apply-map (partly renumbered / dangling / other)
    std::vector<std::string> scriptsToPatch, computed, notInMap;
    std::vector<std::pair<std::string, std::string>> facegen, voice;  // old path, new path
    std::vector<std::pair<std::string, int>> configs;                 // Data-relative path, pairs on old IDs
    std::vector<std::string> notes;
    bool Any() const { return Changes() || !unreadable.empty() || !notes.empty(); }  // something to print
    bool Changes() const {
        return !toChange.empty() || !anomalous.empty() || !partly.empty() || !dangling.empty() || !refused.empty() || !critical.empty() || !scriptsToPatch.empty() || !computed.empty() || !facegen.empty() ||
               !voice.empty() || !configs.empty();
    }
};

}  // namespace eslify

// skqeedit eslify scan --data <Data> [--plugin X.esp] [--load-order plugins.txt] [--all-plugins] [--out <folder>] [--report <file>] [--pex <exe>] [--no-scripts]
int CmdEslifyScan(const std::vector<std::wstring>& args) {
    using namespace eslify;
    std::wstring data, plugin, loadOrder, out, report, pex;
    bool loadOrderGiven = false, allPlugins = false, noScripts = false;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& a = args[i];
        if (a == L"--data" && HasValue(args, i)) data = args[++i];
        else if (a == L"--plugin" && HasValue(args, i)) plugin = args[++i];
        else if (a == L"--load-order" && HasValue(args, i)) loadOrder = args[++i], loadOrderGiven = true;
        else if (a == L"--out" && HasValue(args, i)) out = args[++i];
        else if (a == L"--report" && HasValue(args, i)) report = args[++i];
        else if (a == L"--pex" && HasValue(args, i)) pex = args[++i];
        else if (a == L"--all-plugins") allPlugins = true;
        else if (a == L"--no-scripts") noScripts = true;
        else if (OneOf(a, {L"--data", L"--plugin", L"--load-order", L"--out", L"--report", L"--pex"})) {
            fprintf(stderr, "eslify scan: %ls needs a value\n", a.c_str());
            return 2;
        } else {
            fprintf(stderr, "eslify scan: unknown option %ls\n", a.c_str());
            return 2;
        }
    }
    if (data.empty()) {
        fprintf(stderr, "usage: skqeedit eslify scan --data <Data> [--plugin X.esp] [--load-order plugins.txt] [--all-plugins] [--out <folder>] [--report <file>] [--pex <exe>] [--no-scripts]\n");
        return 2;
    }
    std::error_code ec;
    if (!fs::is_directory(fs::path(data), ec)) {
        fprintf(stderr, "eslify scan: --data %ls is not a folder\n", data.c_str());
        return 2;
    }
    const std::wstring outDir = out.empty() ? std::wstring() : fs::absolute(fs::path(out), ec).wstring();
    if (!loadOrderGiven) loadOrder = DefaultPluginsTxt();
    if (!report.empty() && !GuardedOutput("--report", report)) return 2;
    skqe::PatternCatalog cat;
    {
        std::string text, err;
        if (!ReadFileText(ExeFolder() + L"patterns.json", &text) || !cat.Load(text, &err)) {
            fprintf(stderr, "patterns.json: %s\n", err.empty() ? "cannot read it next to skqeedit.exe" : err.c_str());
            return 2;
        }
    }
    const auto started = std::chrono::steady_clock::now();
    std::set<std::string> active;
    bool haveOrder = false;
    if (!loadOrder.empty()) {
        skqe::BuildOptions bo;
        bo.data = data;
        bo.loadOrderFile = loadOrder;
        std::string err;
        const auto names = skqe::LoadOrder(bo, nullptr, &err);
        if (!err.empty() && names.empty()) {
            fprintf(stderr, "eslify scan: %s\n", err.c_str());
            return 2;
        }
        haveOrder = true;
        for (const auto& n : names) active.insert(Lower(n));
    }
    std::vector<std::string> problems;
    const std::string onlyPlugin = plugin.empty() ? std::string() : Narrow(fs::path(plugin).filename().wstring());
    std::vector<CatalogMap> maps = ListCatalogMaps(data, outDir, onlyPlugin, &problems);
    if (!onlyPlugin.empty() && maps.empty()) {
        fprintf(stderr, "eslify scan: no compaction map for %s in %ls\\ESLification%s\n", onlyPlugin.c_str(), data.c_str(), outDir.empty() ? "" : " or the out folder's");
        return 2;
    }
    const std::vector<PluginRef> plugins = ListPluginRefs(data, outDir, active, haveOrder);
    size_t unreadablePlugins = 0;
    for (const auto& p : plugins) unreadablePlugins += !p.readable;

    Say("skqeedit eslify scan  (read only: nothing is changed)\n");
    Say("  data %s; load order %s; out %s\n", Narrow(data).c_str(), loadOrder.empty() ? "(none: every plugin counts as active)" : Narrow(loadOrder).c_str(),
        outDir.empty() ? "(none)" : Narrow(outDir).c_str());
    Say("  catalog: %zu compaction map(s)%s\n", maps.size(), allPlugins ? "; every plugin counts, inactive ones are marked" : "; active plugins are scanned");
    for (const auto& p : problems) Say("  catalog problem: %s\n", p.c_str());

    std::vector<MapScan> scans;
    fs::path scratch;  // the map documents of the patch check
    std::set<std::string> unreadableScripts;
    std::vector<std::string> unreadableScriptsList;
    // The fit of every map first: the sources (archives, config files) are indexed once for all the plugins that are in effect.
    std::vector<CatalogFit> fits;
    for (const CatalogMap& m : maps) fits.push_back(CheckCatalogMap(m, data, outDir, cat));
    skqe::edit::DataFiles shared;
    std::string sharedErr;
    bool haveShared = false;
    {
        skqe::edit::ConfigFormats formats;
        std::string fmtErr;
        if (skqe::edit::LoadConfigFormats(ExeFolder(), &formats, &fmtErr)) {
            skqe::edit::DataFilesOptions dfo;
            dfo.dataDir = data;
            dfo.outDir = outDir;
            dfo.loadOrder = loadOrder;
            dfo.allPlugins = allPlugins;
            dfo.cacheReads = true;
            for (size_t i = 0; i < maps.size(); ++i)
                if (fits[i].state == CatalogFit::Fits) skqe::edit::AddArchivePrefixes(maps[i].plugin, formats, &dfo, nullptr);
            haveShared = shared.Open(dfo, &sharedErr);
        }
    }
    for (size_t mi = 0; mi < maps.size(); ++mi) {
        const CatalogMap& m = maps[mi];
        MapScan ms;
        ms.plugin = m.plugin;
        ms.renumbered = m.oldToNew.size();
        CatalogFit& fit = fits[mi];
        if (fit.state != CatalogFit::Fits) {
            ms.reason = fit.reason;
            ms.absent = fit.state == CatalogFit::NotInData;
            scans.push_back(std::move(ms));
            continue;
        }
        ms.inEffect = true;
        if (!fit.note.empty()) ms.notes.push_back(fit.note);
        // The map as the document `eslify patch` applies; written (to a scratch folder, never Data) when a dependent needs the dry run.
        MapDocument doc;
        std::string source, docErr;
        const bool haveDoc = CatalogDocument(m, fit, &doc, &source, &docErr);
        std::wstring docJson;
        bool docWritten = false;
        std::string docWriteErr;
        OutputArgs dry;
        dry.dryRun = true;
        dry.journalRefusals = false;  // probes of the eslify command, not ops the user asked for
        dry.data = data;
        // plugins
        for (const PluginRef& p : plugins) {
            if (Lower(p.name) == Lower(m.plugin)) continue;
            if (!p.active && !allPlugins) continue;
            if (!p.readable) continue;
            if (std::find(p.masters.begin(), p.masters.end(), Lower(m.plugin)) == p.masters.end()) continue;
            DependentAnalysis an;
            std::string err;
            if (!AnalyseDependent(p.path, p.name, m.plugin, m.oldToNew, cat, false, &fit.targetIds, &an, &err, &fit.newIds)) {
                ScanHit h;
                h.plugin = p.name;
                h.active = p.active;
                h.examples.push_back(err);
                ms.unreadable.push_back(std::move(h));
                continue;
            }
            ScanHit h;
            h.plugin = p.name;
            h.active = p.active;
            h.overrides = an.overrides;
            for (const auto& r : an.visit) h.refs += r.refs;
            if (an.injectedCount > 0) {
                ScanHit x = h;
                x.count = an.injectedCount;
                x.examples = an.injected;
                ms.anomalous.push_back(std::move(x));
            } else if (!an.visit.empty()) {
                // Classified exactly as `eslify patch` does: the same apply-map dry run, with the catalog's map document.
                std::string code, message;
                std::vector<std::string> misses;
                bool refusedHere = false;
                if (!haveDoc) {
                    // no map document: the check cannot run; the plugin is still offered
                } else {
                    if (!docWritten) {
                        if (scratch.empty()) {
                            std::error_code e3;
                            scratch = fs::temp_directory_path(e3) / (L"skqeedit_scan_" + std::to_wstring(GetCurrentProcessId()));
                            fs::create_directories(skqe::edit::LongPathOf(scratch), e3);
                        }
                        const std::wstring base = (scratch / (L"map" + std::to_wstring(mi))).wstring();
                        docWritten = WriteMapDocument(base, doc, &docWriteErr);
                        docJson = base + L".json";
                    }
                    if (docWritten) {
                        skqe::Value op = skqe::Value::Map();
                        op.Set("op", skqe::Value::Str("apply-map"));
                        op.Set("map", skqe::Value::Str(Narrow(docJson)));
                        op.Set("check_target", skqe::Value::Bool(false));
                        RunResult r;
                        RunOne(p.path, {op}, dry, &r);
                        if (!r.ok) {
                            refusedHere = true;
                            if (!r.results.empty()) {
                                code = r.results.back().code;
                                message = r.results.back().message;
                                misses = r.results.back().possibleMisses;
                            }
                        }
                    } else if (ms.notes.empty() || ms.notes.back() != "the patch check could not run: " + docWriteErr) {
                        ms.notes.push_back("the patch check could not run: " + docWriteErr);
                    }
                }
                if (!refusedHere) {
                    ms.toChange.push_back(h);
                } else {
                    ScanHit x = h;
                    x.count = static_cast<int>(misses.size());
                    x.code = code;
                    x.message = message;
                    for (size_t i = 0; i < misses.size() && i < 5; ++i) x.examples.push_back(misses[i]);
                    if (code == "injected_records") ms.anomalous.push_back(std::move(x));
                    else if (code == "new_id_references" || code == "made_for_compacted_copy") ms.partly.push_back(std::move(x));
                    else if (code == "dangling_references") ms.dangling.push_back(std::move(x));
                    else ms.refused.push_back(std::move(x));
                }
            }
            if (an.missingRefs > 0) {
                ScanHit x = h;
                x.count = an.missingRefs;
                x.examples = an.missingExamples;
                ms.critical.push_back(std::move(x));
            }
        }
        // the files outside the plugins
        std::string err = docErr;
        if (!haveDoc) {
            ms.notes.push_back("the outside files were not checked: " + err);
        } else {
            skqe::edit::OutsideContext c;
            c.dataDir = data;
            c.outDir = outDir;
            c.loadOrder = loadOrder;
            c.allPlugins = allPlugins;
            c.dryRun = true;
            c.scanMode = true;
            c.targetPlugin = m.plugin;
            c.map = &doc;
            c.catalogMapPath = m.textPath;
            c.pexExe = pex;
            c.exeDir = ExeFolder();
            c.noScripts = noScripts;
            if (haveShared) c.sharedFiles = &shared;
            skqe::edit::OutsideResult res;
            RunOutsideFiles(c, &res);
            for (const auto& e : res.errors) ms.notes.push_back("outside files: " + e);
            for (const auto& f : res.files) {
                if (f.kind == skqe::edit::OutsideKind::FaceGen) ms.facegen.emplace_back(f.oldPath, f.path);
                else if (f.kind == skqe::edit::OutsideKind::Voice) ms.voice.emplace_back(f.oldPath, f.path);
                else if (f.kind == skqe::edit::OutsideKind::Config) {
                    int pairs = 0;
                    const std::string prefix = "MAP|" + f.path + "|";
                    for (const auto& l : res.configLines)
                        if (l.compare(0, prefix.size(), prefix) == 0) ++pairs;
                    ms.configs.emplace_back(f.path, pairs);
                }
            }
            for (const auto& s : res.scripts.patched) ms.scriptsToPatch.push_back(s);
            for (const auto& s : res.scripts.computed) ms.computed.push_back(s);
            for (const auto& s : res.scripts.notInMap) ms.notInMap.push_back(s);
            for (const auto& s : res.scripts.unreadable)
                if (unreadableScripts.insert(s).second) unreadableScriptsList.push_back(s);
        }
        scans.push_back(std::move(ms));
    }

    if (!scratch.empty()) {
        std::error_code e4;
        fs::remove_all(skqe::edit::LongPathOf(scratch), e4);
    }

    // ---- the text ---------------------------------------------------------------------------------------------------
    size_t inEffect = 0, withSomething = 0, notInEffect = 0, absent = 0, nCritical = 0, nAnomalous = 0;
    std::string rep;  // the --report, tagged lines
    auto tag = [&](const std::string& line) { rep += line + "\r\n"; };
    tag("SCAN|" + Narrow(data) + "|" + (outDir.empty() ? std::string("") : Narrow(outDir)) + "|" + (allPlugins ? "all-plugins" : "active"));
    for (const MapScan& ms : scans) {
        if (!ms.inEffect) {
            if (ms.absent) ++absent;
            else ++notInEffect;
            continue;
        }
        ++inEffect;
        nCritical += ms.critical.size();
        nAnomalous += ms.anomalous.size();
        tag("MAP|" + ms.plugin + "|" + std::to_string(ms.renumbered) + "|in effect");
        for (const auto& s : ms.notInMap) tag("SCRIPT|" + ms.plugin + "|notinmap|" + s);
        if (!ms.Any()) continue;
        if (ms.Changes()) ++withSomething;
        Say("\n%s (%zu FormIDs renumbered):\n", ms.plugin.c_str(), ms.renumbered);
        if (!ms.toChange.empty()) {
            Say("  plugins to renumber: %zu\n", ms.toChange.size());
            for (const auto& h : ms.toChange) {
                Say("    %s%s: %d override(s), %d reference(s)\n", h.plugin.c_str(), h.active ? "" : " (inactive)", h.overrides, h.refs);
                tag("PLUGIN|" + ms.plugin + "|" + h.plugin + "|" + (h.active ? "active" : "inactive") + "|" + std::to_string(h.overrides) + "|" + std::to_string(h.refs));
            }
        }
        if (!ms.anomalous.empty()) {
            Say("  ANOMALOUS (inject records into %s, or were made for another version of it; left as they are, to be replaced): %zu\n", ms.plugin.c_str(), ms.anomalous.size());
            for (const auto& h : ms.anomalous) {
                std::string ex;
                for (size_t i = 0; i < h.examples.size() && i < 5; ++i) ex += (ex.empty() ? "" : ", ") + h.examples[i];
                Say("    %s%s: %d injected record(s) (%s%s)\n", h.plugin.c_str(), h.active ? "" : " (inactive)", h.count, ex.c_str(), h.count > 5 ? ", ..." : "");
                tag("ANOMALOUS|" + ms.plugin + "|" + h.plugin + "|" + std::to_string(h.count) + "|" + ex);
            }
        }
        auto sayRefused = [&](const std::vector<ScanHit>& v, const char* head, const char* tagName) {
            if (v.empty()) return;
            Say("  %s: %zu\n", head, v.size());
            for (const auto& h : v) {
                std::string ex;
                for (size_t i = 0; i < h.examples.size(); ++i) ex += (ex.empty() ? "" : ", ") + h.examples[i];
                Say("    %s%s: %s%s%s\n", h.plugin.c_str(), h.active ? "" : " (inactive)", h.code.c_str(), ex.empty() ? "" : " e.g. ", ex.c_str());
                tag(std::string(tagName) + "|" + ms.plugin + "|" + h.plugin + "|" + h.code + "|" + std::to_string(h.count) + "|" + ex);
            }
        };
        sayRefused(ms.partly, "PARTLY RENUMBERED (mix old and new IDs, or were made for a compacted copy: `eslify patch` refuses them, to be replaced)", "PARTLY");
        sayRefused(ms.dangling, "DANGLING (point at IDs inside the new range that no record of the map holds: `eslify patch` refuses them)", "DANGLING");
        sayRefused(ms.refused, "REFUSED by `eslify patch`", "REFUSED");
        if (!ms.critical.empty()) {
            Say("  CRITICAL references no record answers: %zu plugin(s)\n", ms.critical.size());
            for (const auto& h : ms.critical) {
                Say("    %s%s: %d reference(s), e.g. %s\n", h.plugin.c_str(), h.active ? "" : " (inactive)", h.count, h.examples.empty() ? "" : h.examples[0].c_str());
                tag("CRITICAL|" + ms.plugin + "|" + h.plugin + "|" + std::to_string(h.count) + "|" + (h.examples.empty() ? std::string() : h.examples[0]));
            }
        }
        for (const auto& s : ms.scriptsToPatch) {
            Say("  script to patch: %s\n", s.c_str());
            tag("SCRIPT|" + ms.plugin + "|patch|" + s);
        }
        if (!ms.computed.empty()) {
            int total = 0;
            for (const auto& s : ms.computed) {
                const size_t c = s.find(": ");
                if (c != std::string::npos) total += atoi(s.c_str() + c + 2);
                tag("SCRIPT|" + ms.plugin + "|computed|" + s);
            }
            Say("  scripts: %d FormID(s) computed at run time, cannot be patched (%zu script(s))\n", total, ms.computed.size());
        }
        if (!ms.notInMap.empty()) {
            Say("  scripts: %zu script(s) name %s with an ID the map does not list (a warning, not counted as something to change)\n", ms.notInMap.size(), ms.plugin.c_str());
        }
        if (!ms.facegen.empty()) {
            Say("  FaceGen files with the old name and no new-named twin: %zu\n", ms.facegen.size());
            for (const auto& f : ms.facegen) {
                Say("    %s -> %s\n", f.first.c_str(), f.second.c_str());
                tag("FACEGEN|" + ms.plugin + "|" + f.first + "|" + f.second);
            }
        }
        if (!ms.voice.empty()) {
            Say("  voice files with the old name and no new-named twin: %zu\n", ms.voice.size());
            for (const auto& f : ms.voice) {
                Say("    %s -> %s\n", f.first.c_str(), f.second.c_str());
                tag("VOICE|" + ms.plugin + "|" + f.first + "|" + f.second);
            }
        }
        if (!ms.configs.empty()) {
            Say("  config files to change: %zu\n", ms.configs.size());
            for (const auto& f : ms.configs) {
                Say("    %s: %d pair(s)\n", f.first.c_str(), f.second);
                tag("CONFIG|" + ms.plugin + "|" + f.first + "|" + std::to_string(f.second));
            }
        }
        for (const auto& h : ms.unreadable) {
            Say("  not read: %s: %s\n", h.plugin.c_str(), h.examples.empty() ? "" : h.examples[0].c_str());
            tag("UNREAD|" + ms.plugin + "|" + h.plugin + "|" + (h.examples.empty() ? std::string() : h.examples[0]));
        }
        for (const auto& n : ms.notes) Say("  note: %s\n", n.c_str());
    }
    if (notInEffect) {
        Say("\nNot in effect, so not scanned:\n");
        for (const MapScan& ms : scans)
            if (!ms.inEffect && !ms.absent) {
                Say("  %s: %s\n", ms.plugin.c_str(), ms.reason.c_str());
                tag("NOTEFFECT|" + ms.plugin + "|" + ms.reason);
            }
    }
    if (absent) {
        Say("\nMapped, but the plugin is not in Data (not scanned):\n");
        for (const MapScan& ms : scans)
            if (!ms.inEffect && ms.absent) {
                Say("  %s: not in Data\n", ms.plugin.c_str());
                tag("ABSENT|" + ms.plugin);
            }
    }
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    Say("\nSummary: %zu eslification(s) in effect, %zu with something to change, %zu not in effect.%s %.1f s\n", inEffect, withSomething, notInEffect,
        absent ? (" " + std::to_string(absent) + " more mapped, not in Data.").c_str() : "", secs);
    Say("  CRITICAL references: %zu plugin(s); anomalous patches: %zu\n", nCritical, nAnomalous);
    if (unreadablePlugins) {
        Say("  %zu plugin(s) of Data and the out folder do not read their header (not checked):\n", unreadablePlugins);
        for (const auto& p : plugins)
            if (!p.readable) {
                Say("    %s\n", p.name.c_str());
                tag("UNREADHEADER|" + p.name + "|" + Narrow(p.path));
            }
    }
    if (withSomething) Say("Plugins: eslify patch --data <Data> --plugin <the plugin> --out <folder> renumbers one against every compacted master it names.\n");
    if (!unreadableScriptsList.empty()) {
        Say("Scripts that could not be read, so not checked: %zu\n", unreadableScriptsList.size());
        for (const auto& s : unreadableScriptsList) {
            Say("  %s\n", s.c_str());
            tag("UNREADABLE|" + s);
        }
    }
    tag("SUMMARY|" + std::to_string(inEffect) + "|" + std::to_string(withSomething) + "|" + std::to_string(notInEffect) + "|" + std::to_string(absent));
    if (!report.empty()) {
        std::ofstream f(skqe::edit::LongPathOf(fs::path(report)), std::ios::binary | std::ios::trunc);
        f.write(rep.data(), static_cast<std::streamsize>(rep.size()));
        if (!f) {
            fprintf(stderr, "eslify scan: cannot write %ls\n", report.c_str());
            return 2;
        }
    }
    return 0;
}
