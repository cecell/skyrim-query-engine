// skqe-w esmify plan / run / check / rollback / finish (included by skqeedit.cpp inside its anonymous namespace, after the
// eslify commands, whose out folder, lock, staging, commit and recovery it uses). Doc: SKQE_W_REFERENCE.md.
//
// For each plugin to convert (with --with-masters its plain masters first): analyse (edit/esmify.h), stop on any refusal,
// apply the fixes and set the ESM flag in a staging folder, check the staged file with a reader of its own, analyse it again.
// plan drops the staged files; run moves them into the out folder.

namespace esmify {

using namespace eslify;
using skqe::edit::EsmifyAnalysis;
using skqe::edit::EsmifyContext;
using skqe::edit::EsmifyHeader;
using skqe::edit::EsmifyItem;
using skqe::edit::EsmifyVerify;

struct Options {
    std::wstring data, plugin, loadOrder, out, outPlan;
    std::vector<std::string> persist;
    bool persistScripted = false, withMasters = false, noScripts = false, dryRun = false, allowUnread = false;
};

// One plugin of the run.
struct Target {
    std::string name;
    std::wstring input;
    EsmifyAnalysis found;
    EsmifyVerify verify;
    bool staged = false;
    std::string failure;  // why there is no new file, when no rule refuses the plugin
    size_t scripts = 0, configs = 0;
};

struct Job {
    Options opt;
    std::vector<std::wstring> overlays;  // read before Data: the staging folder, the out folder
    fs::path project, staging;           // staging empty: only analyse
    skqe::PatternCatalog cat;
    std::vector<Target> targets;
    std::vector<skqe::edit::JournalGroup> journal;
};

std::map<std::string, const EsmifyHeader*> NamesOf(const std::vector<EsmifyHeader>& headers) {
    std::map<std::string, const EsmifyHeader*> m;
    for (const auto& h : headers) m[Lower(h.name)] = &h;
    return m;
}

// The plugins.txt to use: the one given, else the game's own.
std::wstring OrderFile(const Options& o) { return o.loadOrder.empty() ? DefaultPluginsTxt() : o.loadOrder; }

// The plugin and, with --with-masters, every plain master below it, masters first.
bool ChainOf(const std::string& name, const std::map<std::string, const EsmifyHeader*>& headers, bool withMasters, std::set<std::string>* open, std::vector<std::string>* out) {
    const std::string low = Lower(name);
    const auto it = headers.find(low);
    if (it == headers.end()) return true;  // missing: the analysis of what names it refuses
    if (std::find_if(out->begin(), out->end(), [&](const std::string& n) { return Lower(n) == low; }) != out->end()) return true;
    if (!open->insert(low).second) {
        fprintf(stderr, "esmify: %s is a master of itself through its own masters\n", name.c_str());
        return false;
    }
    if (withMasters)
        for (const auto& m : it->second->masters) {
            const auto h = headers.find(Lower(m));
            if (h != headers.end() && h->second->readable && !h->second->master && !ChainOf(h->second->name, headers, true, open, out)) return false;
        }
    out->push_back(it->second->name);
    return true;
}

// Owner.esm:XXXXXX as the editor's plugin stores it.
bool StoredOf(const skqe::edit::Editor& ed, const std::string& form, uint32_t* out) {
    const size_t colon = form.rfind(':');
    if (colon == std::string::npos || form.size() - colon - 1 == 0 || form.size() - colon - 1 > 6) return false;
    char* end = nullptr;
    const unsigned long id = strtoul(form.c_str() + colon + 1, &end, 16);
    if (*end || !isxdigit(static_cast<unsigned char>(form[colon + 1]))) return false;
    const std::string owner = Lower(form.substr(0, colon));
    for (size_t i = 0; i < ed.masters().size(); ++i)
        if (Lower(ed.masters()[i]) == owner) return *out = static_cast<uint32_t>(i) << 24 | static_cast<uint32_t>(id), true;
    if (Lower(ed.document().name()) != owner) return false;
    *out = static_cast<uint32_t>(ed.masters().size()) << 24 | static_cast<uint32_t>(id);
    return true;
}

// The active plugins in the order the game loads them, as things are and with `name` a master.
bool OrderOf(const Options& opt, const std::vector<EsmifyHeader>& headers, const std::string& name, EsmifyContext* ctx, std::string* error) {
    const std::wstring file = OrderFile(opt);
    if (file.empty()) return true;
    std::vector<std::pair<std::string, std::wstring>> present;
    for (const auto& h : headers) present.emplace_back(h.name, h.path);
    skqe::BuildOptions bo;
    bo.data = opt.data;
    bo.loadOrderFile = file;
    std::vector<std::string> missing;
    std::vector<std::string> order = skqe::LoadOrder(bo, &present, error, &missing);
    if (!error->empty()) return false;
    std::map<std::string, int> rank;
    {
        // Every line has its place, that of a plugin that is switched off too.
        std::string text, line;
        ReadFileText(file, &text);
        if (text.rfind("\xEF\xBB\xBF", 0) == 0) text.erase(0, 3);
        std::istringstream lines(text);
        for (int i = 0; std::getline(lines, line); ++i) {
            while (!line.empty() && isspace(static_cast<unsigned char>(line.back()))) line.pop_back();
            if (!line.empty() && line[0] == '*') line.erase(0, 1);
            if (!line.empty() && line[0] != '#') rank.emplace(Lower(line), 2 * i);  // (room for one before each)
        }
    }
    // (what the list names before plugins.txt's plugins keeps its place even when plugins.txt names it too)
    for (const char* base : {"skyrim.esm", "update.esm", "dawnguard.esm", "hearthfires.esm", "dragonborn.esm"}) rank.erase(base);
    {
        std::string ccc, line;
        ReadFileText((fs::path(opt.data).lexically_normal() / L".." / L"Skyrim.ccc").lexically_normal().wstring(), &ccc);
        if (ccc.rfind("\xEF\xBB\xBF", 0) == 0) ccc.erase(0, 3);
        std::istringstream lines(ccc);
        while (std::getline(lines, line)) {
            while (!line.empty() && isspace(static_cast<unsigned char>(line.back()))) line.pop_back();
            rank.erase(Lower(line));
        }
    }
    const auto names = NamesOf(headers);
    // A plugin that is not active is usually about to be: it gets the place it will have, its masters too.
    std::set<std::string> active;
    for (const auto& n : order) active.insert(Lower(n));
    ctx->assumed = !active.count(Lower(name));
    const bool known = !ctx->assumed || rank.count(Lower(name)) != 0;
    // Without a line in plugins.txt: today the last before the first plugin that has it as a master (a patch for it), as a master the last
    // of the masters, and the first that its own masters allow: those keep their lines, and a mod manager puts it after them.
    int today = INT_MAX;
    for (const auto& n : order) {
        const auto h = names.find(Lower(n));
        const auto at = rank.find(Lower(n));
        if (h != names.end() && at != rank.end() && std::any_of(h->second->masters.begin(), h->second->masters.end(), [&](const std::string& m) { return Lower(m) == Lower(name); })) today = std::min(today, at->second - 1);
    }
    std::map<std::string, int> early = rank, now = rank;
    std::function<void(const std::string&)> add = [&](const std::string& n) {
        const auto h = names.find(Lower(n));
        if (h == names.end() || !active.insert(Lower(n)).second) return;
        for (const auto& m : h->second->masters) add(m);
        order.push_back(h->second->name);
        rank.emplace(Lower(n), INT_MAX);
        now.emplace(Lower(n), today);
        int after = -1;  // (the base plugins: the sort keeps this one behind them)
        for (const auto& m : h->second->masters) {
            const auto x = names.find(Lower(m));
            const auto at = early.find(Lower(m));
            if (x != names.end() && x->second->master && at != early.end()) after = std::max(after, at->second | 1);  // the free place behind a line
        }
        early.emplace(Lower(n), after);
    };
    if (ctx->assumed) add(name);
    ctx->oldOrder = skqe::edit::EsmifyGameOrder(order, now, names, {});
    ctx->newOrder = skqe::edit::EsmifyGameOrder(order, rank, names, {Lower(name)});
    if (!known) ctx->earlyOrder = skqe::edit::EsmifyGameOrder(order, early, names, {Lower(name)});
    ctx->haveOrder = true;
    return true;
}

// Analyses one plugin file. False (said) when it cannot be read.
bool Analyse(const Job& job, const std::wstring& path, const EsmifyContext& ctx0, const std::vector<std::string>& persist, EsmifyAnalysis* out) {
    Session s;
    if (!OpenSession(path, &s)) return false;
    s.editor->SetDataFolder(job.opt.data);
    s.editor->SetOverlayFolders(job.overlays);
    EsmifyContext ctx = ctx0;
    for (const auto& f : persist) {
        uint32_t id = 0;
        if (!StoredOf(*s.editor, f, &id)) {
            Say("esmify: --persist %s: expected Owner.esm:XXXXXX, the owner being the plugin or one of its masters\n", f.c_str());
            return false;
        }
        ctx.persist.insert(id);
    }
    skqe::edit::AnalyseEsmify(*s.editor, ctx, out);
    return true;
}

Value FormList(const skqe::edit::Editor& ed, const std::vector<uint32_t>& ids) {
    Value l = Value::List();
    for (uint32_t id : ids) l.Items().push_back(S(const_cast<skqe::edit::Editor&>(ed).FormKeyOf(id)));
    return l;
}

// The ops that turn the input into the new file.
std::vector<Value> OpsFor(const std::wstring& input, const EsmifyAnalysis& a) {
    std::vector<Value> ops;
    Session s;
    if (!OpenSession(input, &s)) return ops;
    auto op = [&](const char* name) {
        Value v = Value::Map();
        v.Set("op", S(name));
        return v;
    };
    for (uint32_t w : a.offsetWorlds) {
        Value v = op("remove-sub");
        v.Set("form", S(s.editor->FormKeyOf(w)));
        v.Set("sig", S("OFST"));
        ops.push_back(v);
    }
    std::vector<uint32_t> refs = a.persist;
    refs.insert(refs.end(), a.place.begin(), a.place.end());
    if (!refs.empty()) {
        Value v = op("persist-refs");
        v.Set("forms", FormList(*s.editor, refs));
        ops.push_back(v);
    }
    // The flag goes on once the records are right; the two ops after it only bring the header in line with them, and work only on a master.
    Value flag = op("set-header");
    flag.Set("esm", B(true));
    ops.push_back(flag);
    Value onam = op("rebuild-onam");
    onam.Set("deleted", B(true));
    ops.push_back(onam);
    ops.push_back(op("refresh-header"));
    return ops;
}

// One target: 0 fine (staged, or nothing to do), 2 refused or failed (said).
int DoTarget(Job& job, const std::string& name, bool isMain) {
    std::vector<EsmifyHeader> headers = skqe::edit::EsmifyHeaders(job.overlays, job.opt.data);
    const auto names = NamesOf(headers);
    const auto me = names.find(Lower(name));
    if (me == names.end()) {
        Say("esmify: %s is not in %s%s\n", name.c_str(), Narrow(job.opt.data).c_str(), job.overlays.empty() ? "" : " or the out folder");
        return 2;
    }
    job.targets.emplace_back();
    Target& t = job.targets.back();
    t.name = me->second->name;
    t.input = me->second->path;
    EsmifyContext ctx;
    std::string error;
    if (!OrderOf(job.opt, headers, t.name, &ctx, &error)) {
        Say("esmify: the load order: %s\n", error.c_str());
        return 2;
    }
    std::vector<EsmifyItem> outsideItems;
    if (!job.opt.noScripts) {
        skqe::edit::EsmifyOutside outside;
        if (!skqe::edit::ReadEsmifyOutside(job.opt.data, job.opt.out, OrderFile(job.opt), ExeFolder(), t.name, me->second->masters, &outside, &error)) {
            Say("esmify: scripts and configs: %s\n", error.c_str());
            return 2;
        }
        ctx.literals = std::move(outside.literals);
        outsideItems = std::move(outside.items);
        t.scripts = outside.scriptsRead;
        t.configs = outside.configsRead;
    }
    ctx.persistScripted = isMain && job.opt.persistScripted;
    ctx.allowUnread = job.opt.allowUnread;
    ctx.checkOnly = job.staging.empty();
    ctx.headers = std::move(headers);
    const std::vector<std::string> persist = isMain ? job.opt.persist : std::vector<std::string>();
    if (!Analyse(job, t.input, ctx, persist, &t.found)) {
        t.failure = "the plugin could not be analysed (the reason is above)";
        return 2;
    }
    t.found.items.insert(t.found.items.end(), outsideItems.begin(), outsideItems.end());
    if (job.opt.noScripts) t.found.items.push_back({"E-32", "report", "", "", "", "", "scripts and config files were not searched (--no-scripts): a FormID one of them names may stop resolving"});
    if (t.found.Refused()) return 2;
    if (t.found.wasMaster && (job.staging.empty() || !t.found.NeedsWork())) {
        // The rules look at what they know; the reader goes over the whole file.
        t.verify = skqe::edit::ReadAsMasterCheck(t.input, job.cat);
        // What a run would put right is listed as a fix already: a reference in the wrong place, and nothing else of that reference.
        std::set<std::string> misplaced, unflagged;
        for (const auto& i : t.found.items)
            if (i.action == "fix") (i.rule == "E-04" || i.rule == "E-05" ? misplaced : unflagged).insert(i.form);
        auto& p = t.verify.problems;
        p.erase(std::remove_if(p.begin(), p.end(), [&](const std::string& x) {
                    const std::string form = x.substr(0, x.find(": "));
                    return (misplaced.count(form) && x.find("would not read at start") != std::string::npos) || (unflagged.count(form) && x.find("among the persistent ones") != std::string::npos);
                }), p.end());
        if (!p.empty()) {
            t.failure = "the game would not read all of it as a master:";
            for (size_t i = 0; i < p.size() && i < 20; ++i) t.failure += "\n    " + p[i];
            if (p.size() > 20) t.failure += "\n    .. and " + std::to_string(p.size() - 20) + " more";
            return 2;
        }
    }
    if (job.staging.empty() || !t.found.NeedsWork()) return 0;

    OutputArgs o;
    o.out = (job.staging / Widen(t.name)).wstring();
    o.data = job.opt.data;
    o.overlays = job.overlays;
    o.overwrite = true;
    o.noMapDoc = true;
    o.how = "esmify";
    o.journalDefer = &job.journal;
    RunResult r;
    RunOne(t.input, OpsFor(t.input, t.found), o, &r);
    if (!r.ok) {
        const OpResult* res = r.results.empty() ? nullptr : &r.results.back();
        t.failure = res && !res->ok ? res->code + ": " + res->message : r.json.substr(0, 400);
        return 2;
    }
    t.verify = skqe::edit::VerifyEsmified(t.input, o.out, t.found, ctx.headers, job.cat, ctx.newOrder, ctx.earlyOrder);
    if (t.verify.problems.empty()) {
        // The same rules on the finished file: nothing may be left. (With --dry-run and plan the staging folder is in the overlays too.)
        EsmifyContext again = ctx;
        again.headers = skqe::edit::EsmifyHeaders(job.overlays, job.opt.data);
        EsmifyAnalysis left;
        if (!Analyse(job, o.out, again, persist, &left)) t.verify.problems.push_back("the new file does not read again");
        else if (left.Refused() || left.NeedsWork())
            for (const auto& i : left.items)
                if (i.action == "fix" || i.action == "refuse") t.verify.problems.push_back("still to do after the run: " + i.form + " " + i.what);
    }
    if (!t.verify.problems.empty()) {
        t.failure = "the new file did not pass its check, so nothing is kept:";
        for (size_t i = 0; i < t.verify.problems.size() && i < 20; ++i) t.failure += "\n    " + t.verify.problems[i];
        if (t.verify.problems.size() > 20) t.failure += "\n    .. and " + std::to_string(t.verify.problems.size() - 20) + " more (report.json)";
        return 2;
    }
    skqe::edit::EsmifyCopiedCells(o.out, t.input, ctx, job.cat, &t.found);
    t.staged = true;
    return 0;
}

const char* TitleOf(const std::string& rule) {
    static const std::map<std::string, const char*> titles = {
        {"E-01", "references something finds by FormID"},
        {"E-02", "references a script or config names"},
        {"E-03", "changes to references that are persistent elsewhere"},
        {"E-04", "persistent references stored in a grid cell"},
        {"E-05", "persistent references stored with the temporary ones"},
        {"E-06", "unique actors"},
        {"E-07", "cell position tables (OFST)"},
        {"E-08", "the header's list of overrides (ONAM)"},
        {"E-09", "the header's counters"},
        {"E-20", "masters that are not master-flagged"},
        {"E-21", "exterior cells the game would not find"},
        {"E-22", "cells the game would not read whole"},
        {"E-23", "damage"},
        {"E-30", "load order"},
        {"E-31", "exterior cells named by FormID"},
        {"E-32", "not known"},
        {"E-33", "references with scripts"},
        {"E-34", "large references"},
        {"E-35", "deleted navmeshes"},
        {"E-36", "other plugins' override lists"},
        {"E-37", "changes other masters make"},
        {"E-38", "master order"},
    };
    const auto it = titles.find(rule);
    return it == titles.end() ? "" : it->second;
}

// The report of one plugin; `most` lines per rule (0: all).
std::string ReportOf(const Target& t, size_t most) {
    const EsmifyAnalysis& a = t.found;
    std::string r = t.name + (a.wasMaster ? " (already loads as a master)" : "") + (a.light ? " (light)" : "") + "\n";
    auto line = [&](const EsmifyItem& i) {
        std::string l = "    ";
        if (!i.form.empty()) l += i.form + (i.type.empty() ? "" : " " + i.type) + (i.edid.empty() ? "" : " " + i.edid) + ": ";
        return l + i.what + "\n";
    };
    auto section = [&](const char* action, const char* head) {
        std::map<std::string, std::vector<const EsmifyItem*>> byRule;
        for (const auto& i : a.items)
            if (i.action == action) byRule[i.rule].push_back(&i);
        if (byRule.empty()) return;
        r += std::string("  ") + head + "\n";
        for (const auto& [rule, list] : byRule) {
            r += "   " + rule + " " + TitleOf(rule) + ": " + std::to_string(list.size()) + "\n";
            for (size_t k = 0; k < list.size(); ++k) {
                if (most && k == most) {
                    r += "    .. " + std::to_string(list.size() - most) + " more in report.txt\n";
                    break;
                }
                r += line(*list[k]);
            }
        }
    };
    section("refuse", "REFUSED:");
    if (!t.failure.empty()) r += "  FAILED: " + t.failure + "\n";
    section("fix", a.Refused() || !t.staged ? "To fix:" : "Fixed before the flag:");
    if (t.staged && !a.wasMaster) r += "   E-10 the ESM flag, last\n";
    if (!a.NeedsWork() && !a.Refused() && t.failure.empty()) r += "  Nothing to do: everything a master needs is in place.\n";
    if (a.orderJudged) {
        if (!a.orderNote.empty()) r += "  " + a.orderNote + ".\n";
        std::map<std::string, std::pair<size_t, size_t>> by;  // winner -> differing, equal
        for (const auto& l : a.losses) (l.same ? by[l.winner].second : by[l.winner].first)++;
        size_t differ = 0;
        for (const auto& l : a.losses) differ += !l.same;
        if (a.losses.empty()) {
            r += "  Load order: no record changes its winner.\n";
        } else {
            r += "  Load order: as a master it loads earlier and loses " + std::to_string(a.losses.size()) + " record(s); " + std::to_string(differ) +
                 " hold different data and need a patch that loads last (load_order_changes.csv):\n";
            std::vector<std::pair<std::string, std::pair<size_t, size_t>>> list(by.begin(), by.end());
            std::stable_sort(list.begin(), list.end(), [](const auto& x, const auto& y) { return x.second.first > y.second.first; });
            for (size_t k = 0; k < list.size(); ++k) {
                if (most && k == most) {
                    r += "    .. " + std::to_string(list.size() - most) + " more plugins in report.txt\n";
                    break;
                }
                r += "    " + list[k].first + ": " + std::to_string(list[k].second.first) + " different, " + std::to_string(list[k].second.second) + " the same\n";
            }
        }
    } else if (!a.orderNote.empty()) {
        r += "  Load order: not judged (" + a.orderNote + ").\n";
    }
    section("report", "To know:");
    section("note", "Notes:");
    if (t.staged) {
        r += "  Checked: " + std::to_string(t.verify.records) + " records, nothing changed but the above; as a master the game reads " + std::to_string(t.verify.atStart) + " references at start and " +
             std::to_string(t.verify.atCellLoad) + " references, lands and navmeshes with their cells.\n";
        for (const auto& c : t.verify.newCells) r += "    added: the persistent cell " + c + "\n";
        if (!a.wasMaster)
            r += "  Saves: FormIDs inside the plugin do not change, but its place in the load order does. Best on a new game; an existing save is untested.\n";
    }
    return r;
}

std::string CsvField(const std::string& s) {
    if (s.find_first_of(",\"\r\n") == std::string::npos) return s;
    std::string q = "\"";
    for (char c : s) q += c == '"' ? std::string("\"\"") : std::string(1, c);
    return q + "\"";
}

Value ReportJson(const Job& job) {
    Value root = Value::Map();
    root.Set("format", S("skqe-w-esmify-report"));
    root.Set("version", I(1));
    Value list = Value::List();
    for (const auto& t : job.targets) {
        const EsmifyAnalysis& a = t.found;
        Value v = Value::Map();
        v.Set("plugin", S(t.name));
        v.Set("input", S(Narrow(t.input)));
        v.Set("was_master", B(a.wasMaster));
        v.Set("light", B(a.light));
        v.Set("refused", B(a.Refused()));
        v.Set("needs_work", B(a.NeedsWork()));
        v.Set("made_persistent", I(static_cast<int64_t>(a.persist.size())));
        v.Set("moved", I(static_cast<int64_t>(a.place.size())));
        v.Set("onam_before", I(static_cast<int64_t>(a.onamHave)));
        v.Set("onam_after", I(static_cast<int64_t>(a.onamWant)));
        v.Set("scripts_read", I(static_cast<int64_t>(t.scripts)));
        v.Set("configs_read", I(static_cast<int64_t>(t.configs)));
        v.Set("load_order_judged", B(a.orderJudged));
        if (!a.orderNote.empty()) v.Set("load_order_note", S(a.orderNote));
        size_t differ = 0;
        for (const auto& l : a.losses) differ += !l.same;
        v.Set("records_lost", I(static_cast<int64_t>(a.losses.size())));
        v.Set("records_lost_different", I(static_cast<int64_t>(differ)));
        v.Set("verified", B(t.staged));
        Value items = Value::List();
        for (const auto& i : a.items) {
            Value x = Value::Map();
            x.Set("rule", S(i.rule));
            x.Set("action", S(i.action));
            if (!i.code.empty()) x.Set("code", S(i.code));
            if (i.fromOthers) x.Set("from_others", B(true));
            if (!i.form.empty()) x.Set("form", S(i.form));
            if (!i.type.empty()) x.Set("type", S(i.type));
            if (!i.edid.empty()) x.Set("editor_id", S(i.edid));
            x.Set("what", S(i.what));
            items.Items().push_back(std::move(x));
        }
        v.Set("items", items);
        Value problems = Value::List();
        for (const auto& p : t.verify.problems) problems.Items().push_back(S(p));
        v.Set("verify_problems", problems);
        list.Items().push_back(std::move(v));
    }
    root.Set("plugins", list);
    return root;
}

// report.txt, report.json and load_order_changes.csv into the project folder; the short report on the console.
bool WriteReports(const Job& job) {
    std::string text, csv = "plugin,form,type,editor_id,now_won_by,needs_patch\r\n";
    for (const auto& t : job.targets) {
        Say("\n%s", ReportOf(t, 5).c_str());
        text += ReportOf(t, 0) + "\n";
        for (const auto& l : t.found.losses)
            csv += CsvField(t.name) + "," + CsvField(l.form) + "," + l.type + "," + CsvField(l.edid) + "," + CsvField(l.winner) + "," + (l.same ? "no" : "yes") + "\r\n";
    }
    return WriteTextFile(job.project / L"report.txt", text) && WriteTextFile(job.project / L"report.json", skqe::edit::PrettyJson(ReportJson(job))) &&
           WriteTextFile(job.project / L"load_order_changes.csv", csv);
}

bool ParseArgs(const char* who, const std::vector<std::wstring>& args, Options* o, bool wantsOut, bool wantsPlan) {
    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& a = args[i];
        const bool valued = OneOf(a, {L"--data", L"--plugin", L"--load-order", L"--out", L"--out-plan", L"--overlay", L"--persist"});
        if (valued && !HasValue(args, i)) {
            fprintf(stderr, "%s: %ls needs a value\n", who, PW(a));
            return false;
        }
        if (a == L"--data") o->data = args[++i];
        else if (a == L"--plugin") o->plugin = args[++i];
        else if (a == L"--load-order") o->loadOrder = args[++i];
        else if (a == L"--out" && wantsOut) o->out = args[++i];
        else if (a == L"--overlay" && !wantsOut) o->out = args[++i];
        else if (a == L"--out-plan" && wantsPlan) o->outPlan = args[++i];
        else if (a == L"--persist") {
            std::string list = Narrow(args[++i]);
            for (size_t p = 0; p <= list.size();) {
                const size_t c = std::min(list.find(',', p), list.size());
                std::string f = list.substr(p, c - p);
                while (!f.empty() && f.front() == ' ') f.erase(0, 1);
                while (!f.empty() && f.back() == ' ') f.pop_back();
                if (!f.empty()) o->persist.push_back(f);
                p = c + 1;
            }
        } else if (a == L"--persist-scripted") o->persistScripted = true;
        else if (a == L"--with-masters") o->withMasters = true;
        else if (a == L"--no-scripts") o->noScripts = true;
        else if (a == L"--allow-unreadable") o->allowUnread = true;
        else if (a == L"--dry-run" && wantsOut) o->dryRun = true;
        else {
            fprintf(stderr, "%s: unknown option %ls\n", who, PW(a));
            return false;
        }
    }
    std::error_code ec;
    if (o->data.empty() || o->plugin.empty()) {
        fprintf(stderr, "%s: --data <Data> and --plugin X.esp are required (try: skqe-w help)\n", who);
        return false;
    }
    if (!fs::is_directory(fs::path(o->data), ec)) {
        fprintf(stderr, "%s: --data %ls is not a folder\n", who, PW(o->data));
        return false;
    }
    if (!o->out.empty() && !wantsOut && !fs::is_directory(fs::path(o->out), ec)) {
        fprintf(stderr, "%s: --overlay %ls is not a folder\n", who, PW(o->out));
        return false;
    }
    o->data = fs::absolute(fs::path(o->data), ec).wstring();
    if (fs::path(o->plugin).has_parent_path()) {
        fprintf(stderr, "%s: --plugin takes the name of a plugin in the data folder, not a path\n", who);
        return false;
    }
    if (!o->loadOrder.empty() && !fs::is_regular_file(fs::path(o->loadOrder), ec)) {
        fprintf(stderr, "%s: --load-order %ls is not a file\n", who, PW(o->loadOrder));
        return false;
    }
    return true;
}

// Every target of the job; stops at the first that is refused.
int DoAll(Job& job) {
    std::string t, e;
    if (!ReadFileText(ExeFolder() + L"patterns.json", &t) || !job.cat.Load(t, &e)) {
        Say("patterns.json: %s\n", e.empty() ? "cannot read it next to skqe-w" : e.c_str());
        return 2;
    }
    std::vector<std::string> chain;
    {
        const std::vector<EsmifyHeader> headers = skqe::edit::EsmifyHeaders(job.overlays, job.opt.data);
        std::set<std::string> open;
        if (!ChainOf(Narrow(job.opt.plugin), NamesOf(headers), job.opt.withMasters, &open, &chain)) return 2;
    }
    if (chain.empty()) chain.push_back(Narrow(job.opt.plugin));  // not there: DoTarget says so
    for (const auto& name : chain)
        if (const int rc = DoTarget(job, name, name == chain.back())) return rc;
    return 0;
}

void DropFolder(const fs::path& p) {
    std::error_code ec;
    if (!p.empty()) fs::remove_all(LP(p), ec);
}

int CmdPlan(const std::vector<std::wstring>& args) {
    g_who = "esmify plan";
    Job job;
    if (!ParseArgs(g_who, args, &job.opt, false, true)) return 2;
    if (job.opt.outPlan.empty()) {
        fprintf(stderr, "esmify plan: --out-plan <folder> is required: the report goes there\n");
        return 2;
    }
    std::error_code ec;
    g_runData = job.opt.data;
    job.project = fs::absolute(fs::path(job.opt.outPlan), ec);
    if (fs::exists(LP(job.project), ec) && (!fs::is_directory(LP(job.project), ec) || !fs::is_empty(LP(job.project), ec))) {
        fprintf(stderr, "esmify plan: --out-plan %ls exists and is not an empty folder\n", PW(job.project));
        return 2;
    }
    job.staging = job.project / L"staging";
    if (!RunPathOk(job.staging / L"x")) return 2;
    fs::create_directories(LP(job.staging), ec);
    job.overlays.push_back(job.staging.wstring());
    if (!job.opt.out.empty()) job.overlays.push_back(job.opt.out);
    const int rc = DoAll(job);
    DropFolder(job.staging);
    if (!WriteReports(job)) return 2;
    if (rc) Say("\nesmify plan: %s cannot be converted as it is (see above)\n", Narrow(job.opt.plugin).c_str());
    else Say("\nesmify plan: %s can be converted: the new file was made, checked and dropped again. Reports in %s\n", job.targets.back().name.c_str(), Narrow(job.project.wstring()).c_str());
    return rc;
}

int CmdCheck(const std::vector<std::wstring>& args) {
    g_who = "esmify check";
    Job job;
    if (!ParseArgs(g_who, args, &job.opt, false, false)) return 2;
    if (job.opt.withMasters) {
        fprintf(stderr, "esmify check: it looks at one plugin and converts nothing: --with-masters does not apply\n");
        return 2;
    }
    if (!job.opt.out.empty()) job.overlays.push_back(job.opt.out);
    const int rc = DoAll(job);
    if (job.targets.empty()) return rc;
    const Target& t = job.targets.back();
    Say("%s", ReportOf(t, 0).c_str());
    if (!t.found.wasMaster) {
        Say("esmify check: %s is not master-flagged: the list is what esmify run would do\n", t.name.c_str());
        return 2;
    }
    // What is only likely (E-06), or what only other plugins, scripts and configs ask for, does not make a flagged plugin a broken one.
    size_t others = 0, clashes = 0;
    for (const auto& i : t.found.items) {
        others += i.action == "fix" && i.fromOthers;
        clashes += i.action == "report" && i.rule == "E-21" && i.fromOthers;
    }
    const bool bad = rc || std::any_of(t.found.items.begin(), t.found.items.end(), [](const EsmifyItem& i) { return i.action == "fix" && i.rule != "E-06" && !i.fromOthers; });
    const bool stuck = t.found.Refused() || !t.failure.empty();
    Say("esmify check: %s %s\n", t.name.c_str(),
        stuck ? "has the ESM flag and something wrong that esmify run does not repair: put that right first"
        : bad ? "has the ESM flag without everything it needs: esmify run repairs what is listed under \"To fix\""
              : "has what a master needs of its own");
    if (clashes) Say("  a run leaves as they are: %zu cell(s) above that lose their references to a plugin that loads later (a clash of the two, not a fault of %s)\n", clashes, t.name.c_str());
    if (others) Say("  %zu reference(s) above are asked for only by other plugins, scripts or configs: not a fault of %s, and esmify run makes them persistent\n", others, t.name.c_str());
    if (!bad && std::any_of(t.found.items.begin(), t.found.items.end(), [](const EsmifyItem& i) { return i.rule == "E-06"; }))
        Say("  (the unique actors above are a recommendation: esmify run makes them persistent)\n");
    return bad ? 2 : 0;
}

int CmdRun(const std::vector<std::wstring>& args) {
    g_who = "esmify run";
    Job job;
    if (!ParseArgs(g_who, args, &job.opt, true, false)) return 2;
    if (job.opt.out.empty()) {
        fprintf(stderr, "esmify run: --out is required: %s\n", kOutSentence);
        return 2;
    }
    std::error_code ec;
    const fs::path outDir = fs::absolute(fs::path(job.opt.out), ec);
    job.opt.out = outDir.wstring();
    if (const int rc = CheckOutFolder(g_who, outDir, job.opt.data)) return rc;
    RunLock lock;
    if (const int rc = LockOutFolder(g_who, outDir, &lock)) return rc;
    const std::string spelled = SpelledIn(job.opt.out, SpelledIn(job.opt.data, Narrow(job.opt.plugin)));
    for (int n = 1;; ++n) {
        job.project = outDir / L"ESLification" / L"projects" / Widen(spelled + "_esmify_" + TimeStampLocal() + (n > 1 ? "_" + std::to_string(n) : "") + (job.opt.dryRun ? "_dry-run" : ""));
        if (!fs::exists(LP(job.project), ec)) break;
    }
    job.staging = job.project / L"staging";
    if (!RunPathOk(job.staging / L"x")) return 2;
    fs::create_directories(LP(job.staging), ec);
    if (ec) {
        fprintf(stderr, "esmify run: cannot make %ls\n", PW(job.project));
        return 2;
    }
    job.overlays = {job.staging.wstring(), outDir.wstring()};
    std::string log;
    g_tee = &log;
    auto finish = [&](int rc) {
        g_tee = nullptr;
        DropFolder(job.staging);
        WriteTextFile(job.project / L"run.txt", log);
        return rc;
    };
    Say("skqe-w esmify run  %s\n  out %s\n  project %s\n", IsoUtcNow().c_str(), Narrow(outDir.wstring()).c_str(), Narrow(job.project.wstring()).c_str());
    const int rc = DoAll(job);
    if (!WriteReports(job)) return finish(2);
    if (rc) {
        Say("\nesmify run: FAILED: nothing was written into %s (the project folder keeps the report)\n", Narrow(outDir.wstring()).c_str());
        return finish(2);
    }
    CommitJob commit;
    for (const auto& t : job.targets) {
        if (!t.staged) continue;
        RunFile f;
        f.rel = t.name;
        f.kind = "plugin";
        f.source = InsideOrSame(fs::path(t.input), outDir) ? "out" : "loose";
        std::string sha;
        if (!FileSha256((job.staging / Widen(t.name)).wstring(), &f.sha) || !FileSha256(t.input, &sha)) {
            Say("esmify run: cannot read %s back\n", t.name.c_str());
            return finish(2);
        }
        // A copy in the out folder must be the one that was read (none there: the one in Data was).
        if (f.source == "out") commit.stampSha[Lower(t.name)] = sha;
        commit.files.push_back(std::move(f));
    }
    if (commit.files.empty()) {
        Say("\nesmify run: nothing to do, nothing written\n");
        return finish(0);
    }
    if (job.opt.dryRun) {
        Say("\nesmify run --dry-run: %zu plugin(s) would be written; nothing was written outside the project folder\n", commit.files.size());
        return finish(0);
    }
    const skqe::edit::OutsideResult none;
    commit.who = g_who;
    commit.outDir = outDir;
    commit.project = job.project;
    commit.staging = job.staging;
    commit.stagedState = job.project / L"staging.pexpatch.state";
    commit.plugin = job.targets.back().name;
    commit.data = job.opt.data;
    commit.outside = &none;
    commit.dropStaging = [&] { DropFolder(job.staging); };
    commit.extra.Set("command", S("esmify"));
    {
        // Which plugins got the flag in this run (rollback: a plugin converted later must not lose its master).
        Value made = Value::List();
        for (const auto& t : job.targets)
            if (t.staged && !t.found.wasMaster) made.Items().push_back(S(t.name));
        commit.extra.Set("made_masters", made);
    }
    if (const int rc2 = CommitStaged(commit)) return finish(rc2);
    FlushDeferredJournal(&job.journal, outDir);
    Say("\nesmify run: done: %zu plugin(s) written into %s. Undo with: skqe-w esmify rollback \"%s\"\n", commit.files.size() - commit.unchangedCount, Narrow(outDir.wstring()).c_str(),
        Narrow(job.project.wstring()).c_str());
    return finish(0);
}

}  // namespace esmify

int CmdEsmify(const std::vector<std::wstring>& args) {
    if (!args.empty()) {
        const std::vector<std::wstring> rest(args.begin() + 1, args.end());
        if (args[0] == L"plan") return esmify::CmdPlan(rest);
        if (args[0] == L"run") return esmify::CmdRun(rest);
        if (args[0] == L"check") return esmify::CmdCheck(rest);
        if (args[0] == L"rollback") return CmdEslifyRecover(true, rest, "esmify");
        if (args[0] == L"finish") return CmdEslifyRecover(false, rest, "esmify");
        fprintf(stderr, "esmify: unknown subcommand %ls (plan, run, check, rollback, finish)\n", PW(args[0]));
        return 2;
    }
    fprintf(stderr, "usage: skqe-w esmify (plan | run | check | rollback | finish) ... (try: skqe-w help)\n");
    return 2;
}
