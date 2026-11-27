// skqeedit log: reads the journal (journal.h) back: filters, text / JSON / CSV, and the rollback plan.
#include <windows.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

#include "edit/journal.h"

namespace skqe::edit {
namespace {

namespace fs = std::filesystem;

std::string Utf8Of(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring WideOf(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string Lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string JsonOf(const Value& v) {
    std::string s;
    WriteJson(v, &s);
    return s;
}

std::string StrOf(const Value& v, const char* key) {
    const Value* x = v.Find(key);
    if (!x) return {};
    if (x->IsString()) return x->AsString();
    if (x->kind() == Value::Kind::Int) return std::to_string(x->AsInt());
    return {};
}

struct Group {
    Value header;
    std::vector<Value> entries;
};

struct Filters {
    std::vector<std::string> forms, edids, plugins, types, ops, fields, causes, opIds, batches;
    size_t last = 0;
    std::string since, until;  // UTC, as the journal writes times: compared as text
    bool EntryFilters() const { return !forms.empty() || !edids.empty() || !types.empty() || !fields.empty() || !causes.empty(); }
};

bool AnyEq(const std::vector<std::string>& want, const std::string& have) {
    if (want.empty()) return true;
    for (const std::string& w : want)
        if (Lower(w) == Lower(have)) return true;
    return false;
}

std::string NameOf(const std::string& path) {
    const size_t k = path.find_last_of("\\/");
    return k == std::string::npos ? path : path.substr(k + 1);
}

bool SamePath(const std::string& a, const std::string& b) {
    std::error_code ec;
    return Lower(fs::path(WideOf(a)).lexically_normal().string()) == Lower(fs::path(WideOf(b)).lexically_normal().string()) || Lower(a) == Lower(b);
}

bool HeaderMatches(const Group& g, const Filters& f) {
    const Value& h = g.header;
    if (!f.opIds.empty() && !AnyEq(f.opIds, StrOf(h, "op_id"))) return false;
    if (!f.batches.empty() && !AnyEq(f.batches, StrOf(h, "batch"))) return false;
    if (!f.ops.empty() && !AnyEq(f.ops, StrOf(h, "op_name"))) return false;
    if (!f.plugins.empty()) {
        bool any = false;
        for (const std::string& p : f.plugins) {
            if (p.find_first_of("\\/") != std::string::npos) {
                any = any || SamePath(p, StrOf(h, "output")) || SamePath(p, StrOf(h, "input"));
            } else {
                any = any || Lower(p) == Lower(StrOf(h, "plugin")) || Lower(p) == Lower(NameOf(StrOf(h, "output"))) || Lower(p) == Lower(NameOf(StrOf(h, "input")));
            }
        }
        if (!any) return false;
    }
    const std::string t = StrOf(h, "time");
    if (!f.since.empty() && t < f.since) return false;
    if (!f.until.empty() && t >= f.until) return false;
    return true;
}

bool EntryMatches(const Value& e, const Filters& f) {
    if (!f.forms.empty()) {
        bool any = false;
        for (const std::string& w : f.forms) {
            if (Lower(w) == Lower(StrOf(e, "form"))) any = true;
            if (const Value* l = e.Find("forms"))
                for (const Value& x : l->Items()) any = any || (x.IsString() && Lower(x.AsString()) == Lower(w));
        }
        if (!any) return false;
    }
    if (!f.edids.empty() && !AnyEq(f.edids, StrOf(e, "edid"))) return false;
    if (!f.types.empty() && !AnyEq(f.types, StrOf(e, "type"))) return false;
    if (!f.causes.empty() && !AnyEq(f.causes, StrOf(e, "cause"))) return false;
    if (!f.fields.empty()) {
        const std::string field = StrOf(e, "field");
        bool any = false;
        for (const std::string& w : f.fields) any = any || (!field.empty() && JournalFieldsOverlap(w, field));
        if (!any) return false;
    }
    return true;
}

// ---- times ----------------------------------------------------------------------------------------------------------------

// "2026-11-27", "2026-11-27 15:30", "2026-11-27T15:30:01", "...Z" (UTC); anything without Z is local time. Out: UTC in the
// journal's form. *dateOnly: no time part was given.
bool ParseTime(const std::string& textIn, std::string* out, bool* dateOnly) {
    std::string t = textIn;
    bool utc = false;
    if (!t.empty() && (t.back() == 'Z' || t.back() == 'z')) {
        utc = true;
        t.pop_back();
    }
    int Y = 0, M = 0, D = 0, h = 0, m = 0, s = 0, ms = 0;
    int n = 0;
    char sep = 0;
    if (sscanf_s(t.c_str(), "%d-%d-%d%n", &Y, &M, &D, &n) < 3) return false;
    *dateOnly = true;
    if (static_cast<size_t>(n) < t.size()) {
        sep = t[n];
        if (sep != 'T' && sep != ' ' && sep != 't') return false;
        const char* rest = t.c_str() + n + 1;
        int got = sscanf_s(rest, "%d:%d:%d.%d", &h, &m, &s, &ms);
        if (got < 2) return false;
        *dateOnly = false;
    }
    if (M < 1 || M > 12 || D < 1 || D > 31 || h > 23 || m > 59 || s > 59) return false;
    SYSTEMTIME st{};
    st.wYear = static_cast<WORD>(Y), st.wMonth = static_cast<WORD>(M), st.wDay = static_cast<WORD>(D);
    st.wHour = static_cast<WORD>(h), st.wMinute = static_cast<WORD>(m), st.wSecond = static_cast<WORD>(s), st.wMilliseconds = static_cast<WORD>(ms);
    SYSTEMTIME u = st;
    if (!utc && !TzSpecificLocalTimeToSystemTime(nullptr, &st, &u)) return false;
    char b[48];
    snprintf(b, sizeof(b), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", u.wYear, u.wMonth, u.wDay, u.wHour, u.wMinute, u.wSecond, u.wMilliseconds);
    *out = b;
    return true;
}

std::string AddDay(const std::string& utcIso) {
    SYSTEMTIME st{};
    int ms = 0;
    sscanf_s(utcIso.c_str(), "%hd-%hd-%hdT%hd:%hd:%hd.%d", &st.wYear, &st.wMonth, &st.wDay, &st.wHour, &st.wMinute, &st.wSecond, &ms);
    FILETIME ft;
    SystemTimeToFileTime(&st, &ft);
    ULARGE_INTEGER u;
    u.LowPart = ft.dwLowDateTime, u.HighPart = ft.dwHighDateTime;
    u.QuadPart += 24ull * 3600 * 10000000ull;
    ft.dwLowDateTime = u.LowPart, ft.dwHighDateTime = u.HighPart;
    FileTimeToSystemTime(&ft, &st);
    char b[48];
    snprintf(b, sizeof(b), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, ms);
    return b;
}

// A journal time as local time, for the text view.
std::string LocalText(const std::string& utcIso) {
    SYSTEMTIME u{}, l{};
    int ms = 0;
    if (sscanf_s(utcIso.c_str(), "%hd-%hd-%hdT%hd:%hd:%hd.%d", &u.wYear, &u.wMonth, &u.wDay, &u.wHour, &u.wMinute, &u.wSecond, &ms) < 6) return utcIso;
    if (!SystemTimeToTzSpecificLocalTime(nullptr, &u, &l)) return utcIso;
    char b[64];
    snprintf(b, sizeof(b), "%04d-%02d-%02d %02d:%02d:%02d.%03d", l.wYear, l.wMonth, l.wDay, l.wHour, l.wMinute, l.wSecond, ms);
    return std::string(b) + " (local)";
}

// ---- reading --------------------------------------------------------------------------------------------------------------

bool ReadGroups(const std::wstring& folder, std::vector<Group>* out, std::string* err, std::vector<std::string>* skipped) {
    std::error_code ec;
    if (!fs::is_directory(folder, ec)) {
        *err = "no journal folder " + Utf8Of(folder) + " (nothing has been journaled there)";
        return false;
    }
    std::vector<fs::path> files;
    for (const auto& de : fs::directory_iterator(folder, ec)) {
        const std::wstring n = de.path().filename().wstring();
        if (n.rfind(L"journal-", 0) == 0 && de.path().extension() == L".jsonl") files.push_back(de.path());
    }
    std::sort(files.begin(), files.end());
    std::map<std::string, size_t> byId;
    for (const fs::path& f : files) {
        std::ifstream in(f, std::ios::binary);
        std::string line;
        size_t lineNo = 0;
        while (std::getline(in, line)) {
            ++lineNo;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty()) continue;
            Value v;
            std::string perr;
            if (!ParseJson(line, &v, &perr) || v.kind() != Value::Kind::Map) {
                if (skipped) skipped->push_back(Utf8Of(f.filename().wstring()) + " line " + std::to_string(lineNo) + ": not JSON (a torn write?), skipped");
                continue;
            }
            const std::string kind = StrOf(v, "line"), id = StrOf(v, "op_id");
            if (kind == "op") {
                byId[id] = out->size();
                out->push_back({std::move(v), {}});
            } else if (kind == "entry") {
                auto it = byId.find(id);
                if (it != byId.end()) out->at(it->second).entries.push_back(std::move(v));
            }
        }
    }
    return true;
}

// ---- output ---------------------------------------------------------------------------------------------------------------

std::string Short(const std::string& s, size_t n = 90) { return s.size() <= n ? s : s.substr(0, n - 3) + "..."; }

std::string ValueText(const Value* v) {
    if (!v || v->IsNull()) return "(none)";
    if (v->IsString()) return v->AsString();
    return JsonOf(*v);
}

std::string EntryLine(const Value& e, bool raw) {
    const std::string kind = StrOf(e, "kind"), cause = StrOf(e, "cause");
    std::string s = "  [" + cause + (cause == "asked" ? " " : "") + "] ";
    auto who = [&]() {
        std::string w = StrOf(e, "form");
        if (!StrOf(e, "type").empty() && StrOf(e, "type") != w) w += " " + StrOf(e, "type");
        if (!StrOf(e, "edid").empty()) w += " " + StrOf(e, "edid");
        return w;
    };
    const std::string why = StrOf(e, "why").empty() ? std::string() : "  (" + StrOf(e, "why") + ")";
    if (kind == "value") {
        s += who() + "  " + StrOf(e, "field") + ": " + Short(ValueText(e.Find("before"))) + " -> " + Short(ValueText(e.Find("after"))) + why;
    } else if (kind == "sub") {
        s += who() + "  subrecord " + StrOf(e, "field") + " " + StrOf(e, "change") + why;
        if (raw) s += "\n        before " + Short(StrOf(e, "before_hex"), 400) + "\n        after  " + Short(StrOf(e, "after_hex"), 400);
    } else if (kind == "record") {
        s += who() + "  record " + StrOf(e, "change") + why;
        if (raw && !StrOf(e, "before_hex").empty()) s += "\n        before " + Short(StrOf(e, "before_hex"), 400);
    } else if (kind == "group") {
        s += "group " + StrOf(e, "key") + " " + StrOf(e, "change") + " (" + StrOf(e, "records") + " record(s)";
        if (const Value* forms = e.Find("forms")) {
            size_t k = 0;
            for (const Value& x : forms->Items()) s += (k++ ? ", " : ": ") + x.AsString();
        }
        s += ")" + why;
    } else if (kind == "masters") {
        s += "masters: " + JsonOf(*e.Find("before")) + " -> " + JsonOf(*e.Find("after")) + why;
    } else if (kind == "string") {
        s += "string " + StrOf(e, "language") + " " + StrOf(e, "table") + " " + StrOf(e, "string_id") + ": " + Short(ValueText(e.Find("before"))) + " -> " +
             Short(ValueText(e.Find("after"))) + why;
    } else {
        s += kind;
    }
    return s;
}

std::string CsvField(const std::string& s) {
    if (s.find_first_of(",\"\r\n") == std::string::npos) return s;
    std::string q = "\"";
    for (char c : s) q += c == '"' ? std::string("\"\"") : std::string(1, c);
    return q + "\"";
}

// ---- the rollback plan ----------------------------------------------------------------------------------------------------

Value PlanOpOf(const Group& g) {
    Value actions = Value::List();
    std::vector<std::string> notes;
    // records put back whole (the bytes from before the op), then what the op added goes, then what it removed comes back
    for (const Value& e : g.entries) {
        if (StrOf(e, "kind") != "record" || StrOf(e, "change") != "changed" || e.Find("within")) continue;
        if (StrOf(e, "before_hex").empty()) {
            notes.push_back(StrOf(e, "form") + ": the journal holds no bytes of it (not restored)");
            continue;
        }
        Value a = Value::Map();
        a.Set("do", Value::Str("replace-record"));
        a.Set("id", Value::Str(StrOf(e, "id")));
        a.Set("form", Value::Str(StrOf(e, "form")));
        a.Set("hex", Value::Str(StrOf(e, "before_hex")));
        actions.Items().push_back(std::move(a));
    }
    for (const Value& e : g.entries) {
        const std::string kind = StrOf(e, "kind");
        if ((kind != "record" && kind != "group") || StrOf(e, "change") != "added" || e.Find("within")) continue;
        Value a = Value::Map();
        a.Set("do", Value::Str("remove-node"));
        if (const Value* p = e.Find("parent")) a.Set("parent", *p);
        a.Set("key", Value::Str(StrOf(e, "key")));
        if (!StrOf(e, "form").empty()) a.Set("form", Value::Str(StrOf(e, "form")));
        actions.Items().push_back(std::move(a));
    }
    std::vector<const Value*> removed;
    for (const Value& e : g.entries) {
        const std::string kind = StrOf(e, "kind");
        if ((kind == "record" || kind == "group") && StrOf(e, "change") == "removed" && !e.Find("within")) removed.push_back(&e);
    }
    std::stable_sort(removed.begin(), removed.end(), [](const Value* x, const Value* y) {
        const std::string px = x->Find("parent") ? JsonOf(*x->Find("parent")) : std::string(), py = y->Find("parent") ? JsonOf(*y->Find("parent")) : std::string();
        if (px != py) return px < py;
        const Value* ax = x->Find("at");
        const Value* ay = y->Find("at");
        return (ax ? ax->AsInt() : 0) < (ay ? ay->AsInt() : 0);
    });
    for (const Value* e : removed) {
        if (StrOf(*e, "before_hex").empty()) {
            notes.push_back(StrOf(*e, "key") + ": the journal holds no bytes of it (not restored)");
            continue;
        }
        Value a = Value::Map();
        a.Set("do", Value::Str("insert-node"));
        if (const Value* p = e->Find("parent")) a.Set("parent", *p);
        a.Set("at", Value::Int(e->Find("at") ? e->Find("at")->AsInt() : 0));
        a.Set("hex", Value::Str(StrOf(*e, "before_hex")));
        if (!StrOf(*e, "form").empty()) a.Set("form", Value::Str(StrOf(*e, "form")));
        actions.Items().push_back(std::move(a));
    }
    for (const Value& e : g.entries)
        if (StrOf(e, "kind") == "string") {
            notes.push_back("string table entries changed by this op are not restored (the tables are files beside the plugin)");
            break;
        }
    std::string note = "rolls back " + StrOf(g.header, "op_id") + " (" + StrOf(g.header, "op_name") + " at " + StrOf(g.header, "time") + ") of " +
                       StrOf(g.header, "output") + ", which held SHA-256 " + StrOf(g.header, "output_sha256") + " after it; the input of that op had SHA-256 " +
                       StrOf(g.header, "input_sha256") + " (the file as it was before the ops of its call).";
    for (const std::string& n : notes) note += " " + n + ".";
    Value op = Value::Map();
    op.Set("op", Value::Str("restore"));
    op.Set("note", Value::Str(note));
    op.Set("journal_op_id", Value::Str(StrOf(g.header, "op_id")));
    op.Set("actions", std::move(actions));
    return op;
}

}  // namespace

const char* JournalLogHelp() {
    return R"(skqeedit log [filters] [output]      what the ops saved so far changed, from the journal

The journal: every op that changed a plugin is written once its save succeeded (not a dry run, not a refused op or save), one
group per op: the op as given, the files with SHA-256, and one entry per changed value: form, type, editor ID, field (as set
takes it), the value before and after, "cause" asked (the field the op named) or ripple (anything else it changed: a count
kept in sync, a reference cleared, ONAM, header counts, FormIDs renumbered...) and the raw bytes of every changed subrecord and
record. Entries are computed by comparing the bytes before and after the op, so a ripple an op never reported is still there.
Files: JSON Lines, one per month, in %LOCALAPPDATA%\skqeedit\journal (or SKQEEDIT_JOURNAL, or --journal <folder>). Every
skqeedit command that saves takes --journal <folder> and --no-journal.

Filters (combinable: all of them must hold; a filter given twice takes either value):
  --last N              only the last N ops (after the other filters)
  --since T  --until T  a time range: 2026-11-27, "2026-11-27 15:30", 2026-11-27T15:30:00Z (no Z: local time; a date alone
                        for --until takes the whole day). Times are shown in local time
  --op set              the op's name           --op-id ID     one op        --batch ID   the ops of one call
  --plugin X.esp        the plugin (name, or the path of its input or output)
  --form Owner.esm:XXXXXX   --edid X   --type NPC_   --field DATA.value (DATA matches DATA.value too)
  --cause asked|ripple
An op is listed when it passes the op filters and has an entry passing the entry filters (form, edid, type, field, cause); with
entry filters only the entries that pass are shown.

Output:
  (default)             text, grouped by op: its header, then its entries
  --json                the groups as a JSON list: {"op":{header},"entries":[..]}
  --csv                 one row per op
  --entries             one row per entry (with --json: a list of entries, with their op's id, time and name)
  --raw                 text: the bytes of subrecords and records too
  --rollback-plan [--out F [--overwrite]]
                        an `apply` ops file that puts back the before bytes of the selected ops, last first: one `restore` op
                        per journaled op (changed records back whole, added ones removed, removed ones inserted again). Run it
                        by hand: skqeedit apply <the output> --ops plan.json --out <restored>. It is never applied
                        automatically. The ops must have written one file, and it must be as they left it.
Exit 0 when something was found, 1 when nothing was, 2 for a usage problem.
)";
}

int JournalLogCommand(const std::vector<std::wstring>& args, std::string* out, std::string* err) {
    Filters f;
    bool json = false, csv = false, entriesOnly = false, raw = false, plan = false, overwrite = false;
    std::wstring folder = JournalFolder(), planOut;
    auto bad = [&](const std::string& m) {
        *err += "log: " + m + " (skqeedit log --help)\n";
        return 2;
    };
    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& a = args[i];
        auto val = [&](std::string* v) {
            if (i + 1 >= args.size()) return false;
            *v = Utf8Of(args[++i]);
            return true;
        };
        std::string v;
        if (a == L"--help" || a == L"-h") {
            *out += JournalLogHelp();
            return 0;
        } else if (a == L"--json") json = true;
        else if (a == L"--csv") csv = true;
        else if (a == L"--entries") entriesOnly = true;
        else if (a == L"--raw") raw = true;
        else if (a == L"--rollback-plan") plan = true;
        else if (a == L"--overwrite") overwrite = true;
        else if (a == L"--out") {
            if (i + 1 >= args.size()) return bad("--out needs a file");
            planOut = args[++i];
        } else if (a == L"--journal") {
            if (i + 1 >= args.size()) return bad("--journal needs a folder");
            folder = args[++i];
        } else if (a == L"--last") {
            if (!val(&v) || v.empty() || v.find_first_not_of("0123456789") != std::string::npos || v == "0") return bad("--last needs a number of ops (1 or more)");
            f.last = static_cast<size_t>(std::stoull(v));
        } else if (a == L"--since" || a == L"--until") {
            if (!val(&v)) return bad(Utf8Of(a) + " needs a time");
            std::string t;
            bool dateOnly = false;
            if (!ParseTime(v, &t, &dateOnly)) return bad(Utf8Of(a) + ": not a time: " + v + " (2026-11-27, \"2026-11-27 15:30\", 2026-11-27T15:30:00Z)");
            if (a == L"--since") f.since = t;
            else f.until = dateOnly ? AddDay(t) : t;
        } else if (a == L"--form" || a == L"--edid" || a == L"--plugin" || a == L"--type" || a == L"--op" || a == L"--field" || a == L"--cause" || a == L"--op-id" || a == L"--batch") {
            if (!val(&v)) return bad(Utf8Of(a) + " needs a value");
            if (a == L"--form") f.forms.push_back(v);
            else if (a == L"--edid") f.edids.push_back(v);
            else if (a == L"--plugin") f.plugins.push_back(v);
            else if (a == L"--type") f.types.push_back(v);
            else if (a == L"--op") f.ops.push_back(v);
            else if (a == L"--field") f.fields.push_back(v);
            else if (a == L"--op-id") f.opIds.push_back(v);
            else if (a == L"--batch") f.batches.push_back(v);
            else {
                if (Lower(v) != "asked" && Lower(v) != "ripple") return bad("--cause is asked or ripple");
                f.causes.push_back(v);
            }
        } else {
            return bad("unknown option " + Utf8Of(a));
        }
    }
    if (static_cast<int>(json) + static_cast<int>(csv) + static_cast<int>(plan) > 1) return bad("--json, --csv and --rollback-plan are one output each");
    if (folder.empty()) return bad("no journal folder (give --journal, or set SKQEEDIT_JOURNAL or LOCALAPPDATA)");

    std::vector<Group> all;
    std::vector<std::string> skipped;
    std::string rerr;
    if (!ReadGroups(folder, &all, &rerr, &skipped)) {
        *err += "log: " + rerr + "\n";
        return 1;
    }
    for (const std::string& s : skipped) *err += "log: " + s + "\n";
    // the selected ops, in the order they were written
    std::vector<size_t> pick;
    for (size_t i = 0; i < all.size(); ++i) {
        if (!HeaderMatches(all[i], f)) continue;
        if (f.EntryFilters()) {
            bool any = false;
            for (const Value& e : all[i].entries) any = any || EntryMatches(e, f);
            if (!any) continue;
        }
        pick.push_back(i);
    }
    if (f.last && pick.size() > f.last) pick.erase(pick.begin(), pick.end() - static_cast<std::ptrdiff_t>(f.last));
    if (pick.empty()) {
        *err += "log: no op in the journal matches\n";
        if (json && !entriesOnly) *out += "[]\n";
        return 1;
    }
    auto shown = [&](const Group& g) {
        std::vector<const Value*> v;
        for (const Value& e : g.entries)
            if (!f.EntryFilters() || EntryMatches(e, f)) v.push_back(&e);
        return v;
    };

    if (plan) {
        std::set<std::string> outputs;
        for (size_t i : pick) outputs.insert(Lower(StrOf(all[i].header, "output")));
        if (outputs.size() > 1) {
            std::string list;
            for (const std::string& o : outputs) list += (list.empty() ? "" : ", ") + o;
            return bad("the selected ops wrote " + std::to_string(outputs.size()) + " different files (" + list + "): a plan restores one file; narrow with --plugin, --op-id or --batch");
        }
        Value ops = Value::List();
        for (auto it = pick.rbegin(); it != pick.rend(); ++it) ops.Items().push_back(PlanOpOf(all[*it]));
        std::string text = "[";
        for (size_t i = 0; i < ops.Items().size(); ++i) text += std::string(i ? "," : "") + "\n  " + JsonOf(ops.Items()[i]);
        text += "\n]\n";
        if (planOut.empty()) {
            *out += text;
        } else {
            std::error_code ec;
            if (InGameFolder(planOut)) return bad(kGameFolderRefusal);
            if (fs::exists(planOut, ec) && !overwrite) return bad("refused: " + Utf8Of(planOut) + " exists (--overwrite to replace it)");
            std::ofstream o(fs::path(planOut), std::ios::binary | std::ios::trunc);
            o.write(text.data(), static_cast<std::streamsize>(text.size()));
            if (!o) return bad("cannot write " + Utf8Of(planOut));
            *err += "log: rollback plan of " + std::to_string(ops.Items().size()) + " op(s), last first, written to " + Utf8Of(planOut) +
                    "; it is not applied. Run it on " + StrOf(all[pick.front()].header, "output") + ".\n";
        }
        return 0;
    }

    if (json) {
        std::string text = "[";
        bool first = true;
        for (size_t i : pick) {
            const Group& g = all[i];
            if (entriesOnly) {
                for (const Value* e : shown(g)) {
                    Value row = Value::Map();
                    row.Set("op_id", Value::Str(StrOf(g.header, "op_id")));
                    row.Set("time", Value::Str(StrOf(g.header, "time")));
                    row.Set("op_name", Value::Str(StrOf(g.header, "op_name")));
                    row.Set("plugin", Value::Str(StrOf(g.header, "plugin")));
                    for (const auto& [k, v] : e->Members())
                        if (k != "line" && k != "op_id") row.Set(k, v);
                    text += std::string(first ? "\n  " : ",\n  ") + JsonOf(row);
                    first = false;
                }
            } else {
                Value one = Value::Map();
                one.Set("op", g.header);
                Value es = Value::List();
                for (const Value* e : shown(g)) es.Items().push_back(*e);
                one.Set("entries", es);
                text += std::string(first ? "\n  " : ",\n  ") + JsonOf(one);
                first = false;
            }
        }
        *out += text + "\n]\n";
        return 0;
    }

    if (csv) {
        if (entriesOnly) {
            *out += "op_id,time,op,plugin,kind,change,form,type,edid,field,before,after,cause,why\n";
            for (size_t i : pick) {
                const Group& g = all[i];
                for (const Value* e : shown(g)) {
                    auto js = [&](const char* k) {
                        const Value* x = e->Find(k);
                        if (!x) return std::string();
                        if (x->IsString()) return x->AsString();
                        return x->IsNull() ? std::string() : JsonOf(*x);
                    };
                    std::string before = js("before"), after = js("after");
                    if (before.empty()) before = js("before_hex");
                    if (after.empty()) after = js("after_hex");
                    *out += CsvField(StrOf(g.header, "op_id")) + "," + CsvField(StrOf(g.header, "time")) + "," + CsvField(StrOf(g.header, "op_name")) + "," +
                            CsvField(StrOf(g.header, "plugin")) + "," + CsvField(js("kind")) + "," + CsvField(js("change")) + "," + CsvField(js("form")) + "," +
                            CsvField(js("type")) + "," + CsvField(js("edid")) + "," + CsvField(js("field")) + "," + CsvField(before) + "," + CsvField(after) + "," +
                            CsvField(js("cause")) + "," + CsvField(js("why")) + "\n";
                }
            }
        } else {
            *out += "op_id,time,op,plugin,how,batch,seq,entries,asked,ripple,input,output,input_sha256,output_sha256\n";
            for (size_t i : pick) {
                const Value& h = all[i].header;
                *out += CsvField(StrOf(h, "op_id")) + "," + CsvField(StrOf(h, "time")) + "," + CsvField(StrOf(h, "op_name")) + "," + CsvField(StrOf(h, "plugin")) + "," +
                        CsvField(StrOf(h, "how")) + "," + CsvField(StrOf(h, "batch")) + "," + CsvField(StrOf(h, "seq")) + "," + CsvField(StrOf(h, "entries")) + "," +
                        CsvField(StrOf(h, "asked")) + "," + CsvField(StrOf(h, "ripple")) + "," + CsvField(StrOf(h, "input")) + "," + CsvField(StrOf(h, "output")) + "," +
                        CsvField(StrOf(h, "input_sha256")) + "," + CsvField(StrOf(h, "output_sha256")) + "\n";
            }
        }
        return 0;
    }

    // text
    for (size_t i : pick) {
        const Group& g = all[i];
        const Value& h = g.header;
        if (entriesOnly) {
            for (const Value* e : shown(g)) *out += StrOf(h, "op_id") + " " + EntryLine(*e, raw).substr(2) + "\n";
            continue;
        }
        *out += "op " + StrOf(h, "op_id") + "  " + LocalText(StrOf(h, "time")) + "  " + StrOf(h, "op_name") + "  [" + StrOf(h, "how") + "]  batch " + StrOf(h, "batch") + " #" +
                StrOf(h, "seq") + "\n";
        *out += "  plugin " + StrOf(h, "plugin") + ": " + StrOf(h, "input") + "  ->  " + StrOf(h, "output") + "\n";
        *out += "  op " + JsonOf(*h.Find("op")) + "\n";
        *out += "  " + StrOf(h, "entries") + " entr" + (StrOf(h, "entries") == "1" ? "y" : "ies") + ": " + StrOf(h, "asked") + " asked, " + StrOf(h, "ripple") + " ripple";
        if (f.EntryFilters()) *out += " (showing " + std::to_string(shown(g).size()) + ")";
        *out += "\n";
        if (const Value* w = h.Find("warnings"))
            for (const Value& x : w->Items()) *out += "  warning: " + x.AsString() + "\n";
        for (const Value* e : shown(g)) *out += EntryLine(*e, raw) + "\n";
        *out += "\n";
    }
    return 0;
}

}  // namespace skqe::edit
