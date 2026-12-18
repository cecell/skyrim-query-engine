// skqe-w log: reads the journal (journal.h) back: filters, text / JSON / CSV, and the rollback plan.
#include "platform/platform.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <unordered_map>

#include "edit/eslify.h"
#include "edit/journal.h"
#include "side_files.h"

namespace skqe::edit {
namespace {

namespace fs = std::filesystem;

std::string Utf8Of(const std::wstring& w) {
    return skqe::platform::ToUtf8(w);
}

std::wstring WideOf(const std::string& s) {
    return skqe::platform::FromUtf8(s);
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

bool BoolOf(const Value& v, const char* key) {
    const Value* x = v.Find(key);
    return x && x->kind() == Value::Kind::Bool && x->AsBool();
}

struct Group {
    Value header;
    std::vector<Value> entries;  // parsed only for the groups the op filters let through
    bool keep = false;
    bool skipEntries = false;  // a plan of a record-level op restores its snapshot: its entries are not read
    size_t lines = 0;      // entry lines seen
    bool ended = false;    // its commit line was read
    int64_t committed = -1;  // the entry count its commit line names
    bool torn = false;     // no commit line, or fewer entries than it names: a write was cut short
};

struct Filters {
    std::vector<std::string> forms, edids, plugins, types, ops, fields, causes, opIds, batches, statuses, codes;
    size_t last = 0;
    bool planMode = false;
    std::string since, until;  // UTC, as the journal writes times: compared as text
    mutable std::map<std::string, std::string> linkCanon;  // LinkCanon's cache, for this run
    bool EntryFilters() const { return !forms.empty() || !edids.empty() || !types.empty() || !fields.empty() || !causes.empty(); }
};

bool AnyEq(const std::vector<std::string>& want, const std::string& have) {
    if (want.empty()) return true;
    for (const std::string& w : want)
        if (Lower(w) == Lower(have)) return true;
    return false;
}

// A group's status: saved (also a group from before the field existed), refused or save_refused.
std::string StatusOf(const Value& h) {
    const std::string s = StrOf(h, "status");
    return s.empty() ? "saved" : s;
}
bool IsRefused(const Value& h) { return StatusOf(h) != "saved"; }

bool HasSeparator(const std::string& s) { return s.find_first_of("\\/") != std::string::npos; }

std::string NameOf(const std::string& path) {
    const size_t k = path.find_last_of("\\/");
    return k == std::string::npos ? path : path.substr(k + 1);
}

// A path as one spelling: made absolute against the current folder, normalised, lower case. Entries are compared with each other by
// this (the paths as they were written), so where a link points today never merges two files the journal kept apart.
std::string Canon(const std::string& p) {
    std::error_code ec;
    fs::path a = fs::absolute(fs::path(WideOf(p)), ec);
    return Lower(Utf8Of((ec ? fs::path(WideOf(p)) : a).lexically_normal().wstring()));
}

// The same with symbolic links resolved (KernelPath; on Windows that is GetFullPathName, so Canon's spelling), for matching a path the
// user gives (--plugin) against the journal's: on Linux and macOS the current folder is the physical one (getcwd), so `./x.esp` in a
// folder reached through a link (macOS's /var -> /private/var) names what the journal wrote under the link. It resolves the links as
// they are now: a link switched since the entry was written can make an entry match the file the link names today (only this filter
// is affected). Cached per path for one run of the command.
std::string LinkCanon(const std::string& p, std::map<std::string, std::string>* cache) {
    auto it = cache->find(p);
    if (it != cache->end()) return it->second;
    const std::wstring w = p.empty() ? std::wstring() : skqe::platform::KernelPath(WideOf(p));
    std::error_code ec;
    fs::path a = fs::absolute(fs::path(w.empty() ? WideOf(p) : w), ec);
    std::string c = Lower(Utf8Of((ec ? fs::path(WideOf(p)) : a).lexically_normal().wstring()));
    cache->emplace(p, c);
    return c;
}

bool SamePath(const std::string& a, const std::string& b) { return !a.empty() && !b.empty() && Canon(a) == Canon(b); }

// The files of a header that a bare name names (input, output, or the plugin the ops ran on, which is the input's name).
void FilesNamed(const Value& h, const std::string& name, std::set<std::string>* out) {
    const std::string n = Lower(name);
    if (Lower(NameOf(StrOf(h, "input"))) == n || Lower(StrOf(h, "plugin")) == n) out->insert(Canon(StrOf(h, "input")));
    if (Lower(NameOf(StrOf(h, "output"))) == n) out->insert(Canon(StrOf(h, "output")));
}

bool HeaderMatches(const Value& h, const Filters& f) {
    if (!f.opIds.empty() && !AnyEq(f.opIds, StrOf(h, "op_id"))) return false;
    if (!f.batches.empty() && !AnyEq(f.batches, StrOf(h, "batch"))) return false;
    if (!f.ops.empty() && !AnyEq(f.ops, StrOf(h, "op_name"))) return false;
    if (!f.codes.empty() && !AnyEq(f.codes, StrOf(h, "code"))) return false;
    if (!f.statuses.empty()) {
        // "refused" is both kinds of refusal; "save_refused" only the refused saves
        const std::string have = StatusOf(h);
        bool any = false;
        for (const std::string& w : f.statuses) any = any || Lower(w) == have || (Lower(w) == "refused" && have == "save_refused");
        if (!any) return false;
    }
    if (!f.plugins.empty()) {
        bool any = false;
        for (const std::string& p : f.plugins) {
            if (HasSeparator(p)) {
                // As written, or (Linux, macOS) the same once links are resolved.
                auto same = [&](const std::string& j) {
                    return SamePath(p, j) || (!p.empty() && !j.empty() && LinkCanon(p, &f.linkCanon) == LinkCanon(j, &f.linkCanon));
                };
                any = any || same(StrOf(h, "output")) || same(StrOf(h, "input"));
            } else {
                std::set<std::string> files;
                FilesNamed(h, p, &files);
                any = any || !files.empty();
            }
        }
        if (!any) return false;
    }
    const std::string t = StrOf(h, "time");
    if (!f.since.empty() && t < f.since) return false;
    if (!f.until.empty() && t >= f.until) return false;
    return true;
}

bool FormMatches(const std::string& want, const std::string& have, const Value& header) {
    if (Lower(want) == Lower(have)) return true;
    // the same form under the output's own name: the ops ran on one file name and wrote another
    const size_t a = want.rfind(':'), b = have.rfind(':');
    if (a == std::string::npos || b == std::string::npos || Lower(want.substr(a)) != Lower(have.substr(b))) return false;
    const std::string wo = Lower(want.substr(0, a)), ho = Lower(have.substr(0, b));
    const std::string plugin = Lower(StrOf(header, "plugin")), outName = Lower(StrOf(header, "output_name"));
    return (wo == outName && ho == plugin) || (wo == plugin && ho == outName);
}

bool EntryMatches(const Value& e, const Value& header, const Filters& f) {
    if (!f.forms.empty()) {
        bool any = false;
        for (const std::string& w : f.forms) {
            if (FormMatches(w, StrOf(e, "form"), header)) any = true;
            if (const Value* l = e.Find("forms"))
                for (const Value& x : l->Items()) any = any || (x.IsString() && FormMatches(w, x.AsString(), header));
        }
        if (!any) return false;
    }
    if (!f.edids.empty() && !AnyEq(f.edids, StrOf(e, "edid"))) return false;
    if (!f.types.empty() && !AnyEq(f.types, StrOf(e, "type"))) return false;
    if (!f.causes.empty() && !AnyEq(f.causes, StrOf(e, "cause"))) return false;
    if (!f.fields.empty()) {
        const std::string field = StrOf(e, "field");
        bool any = false;
        for (const std::string& w : f.fields) {
            any = any || (!field.empty() && JournalFieldsOverlap(w, field));
            // a record that came or went with its group: the signatures it holds
            if (const Value* subs = e.Find("subs"))
                for (const Value& s : subs->Items()) any = any || (s.IsString() && w.size() == 4 && Lower(w) == Lower(s.AsString()));
        }
        if (!any) return false;
    }
    return true;
}

// ---- times ----------------------------------------------------------------------------------------------------------------

// "2026-11-27", "2026-11-27 15:30[:05[.25]]", "2026-11-27T15:30:00Z" ("Z": UTC; else local time). Out: UTC in the journal's form.
// A date alone for --until is the start of the next day (local midnight, so a day of 23 or 25 hours is right).
bool ParseTime(const std::string& textIn, bool until, std::string* out) {
    std::string t = textIn;
    bool utc = false;
    if (!t.empty() && (t.back() == 'Z' || t.back() == 'z')) {
        utc = true;
        t.pop_back();
    }
    int Y = 0, M = 0, D = 0, h = 0, m = 0, s = 0, ms = 0, n = 0;
    if (sscanf(t.c_str(), "%d-%d-%d%n", &Y, &M, &D, &n) < 3) return false;
    bool dateOnly = true;
    size_t at = static_cast<size_t>(n);
    if (at < t.size()) {
        if (t[at] != 'T' && t[at] != ' ' && t[at] != 't') return false;
        ++at;
        dateOnly = false;
        int nn = 0;
        if (sscanf(t.c_str() + at, "%d:%d%n", &h, &m, &nn) < 2) return false;
        at += static_cast<size_t>(nn);
        if (at < t.size() && t[at] == ':') {
            if (sscanf(t.c_str() + at, ":%d%n", &s, &nn) < 1) return false;
            at += static_cast<size_t>(nn);
            if (at < t.size() && t[at] == '.') {
                size_t k = at + 1;
                int digits = 0, v = 0;
                while (k < t.size() && std::isdigit(static_cast<unsigned char>(t[k]))) {
                    if (digits < 3) v = v * 10 + (t[k] - '0'), ++digits;
                    ++k;
                }
                if (k == at + 1) return false;
                while (digits++ < 3) v *= 10;  // ".5" is 500 ms
                ms = v;
                at = k;
            }
        }
        if (at != t.size()) return false;  // trailing text
    }
    if (M < 1 || M > 12 || D < 1 || D > 31 || h > 23 || m > 59 || s > 59) return false;
    {
        // a day the month does not have (2026-02-31) is no date: mktime would roll it into March
        static const int kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
        const bool leap = (Y % 4 == 0 && Y % 100 != 0) || Y % 400 == 0;
        if (D > kDays[M - 1] + (M == 2 && leap ? 1 : 0)) return false;
    }
    std::tm tmv{};
    tmv.tm_year = Y - 1900, tmv.tm_mon = M - 1, tmv.tm_mday = D, tmv.tm_hour = h, tmv.tm_min = m, tmv.tm_sec = s;
    tmv.tm_isdst = -1;
    if (dateOnly && until) ++tmv.tm_mday;  // the next calendar day, in the zone the date is in (the day is normalised below)
    time_t at2;
    if (utc) {
        at2 = skqe::platform::TimeFromUtc(&tmv);
    } else {
        at2 = mktime(&tmv);
    }
    if (at2 == static_cast<time_t>(-1)) return false;
    std::tm u{};
    if (!skqe::platform::UtcTime(at2, &u)) return false;
    char b[48];
    snprintf(b, sizeof(b), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", u.tm_year + 1900, u.tm_mon + 1, u.tm_mday, u.tm_hour, u.tm_min, u.tm_sec, ms);
    *out = b;
    return true;
}

// A journal time as local time, for the text view.
std::string LocalText(const std::string& utcIso) {
    int Y = 0, M = 0, D = 0, h = 0, m = 0, s = 0, ms = 0;
    if (sscanf(utcIso.c_str(), "%d-%d-%dT%d:%d:%d.%d", &Y, &M, &D, &h, &m, &s, &ms) < 6) return utcIso;
    std::tm u{};
    u.tm_year = Y - 1900, u.tm_mon = M - 1, u.tm_mday = D, u.tm_hour = h, u.tm_min = m, u.tm_sec = s;
    const time_t t = skqe::platform::TimeFromUtc(&u);
    std::tm l{};
    if (t == static_cast<time_t>(-1) || !skqe::platform::LocalTime(t, &l)) return utcIso;
    char b[64];
    snprintf(b, sizeof(b), "%04d-%02d-%02d %02d:%02d:%02d.%03d", l.tm_year + 1900, l.tm_mon + 1, l.tm_mday, l.tm_hour, l.tm_min, l.tm_sec, ms);
    return std::string(b) + " (local)";
}

// ---- reading --------------------------------------------------------------------------------------------------------------

// The op id of an entry or end line, without parsing it: the writer puts "line" and "op_id" first.
bool QuickId(const std::string& line, const char* prefix, std::string* id) {
    const size_t pl = std::strlen(prefix);
    if (line.compare(0, pl, prefix) != 0) return false;
    const size_t q = line.find('"', pl);
    if (q == std::string::npos) return false;
    *id = line.substr(pl, q - pl);
    return true;
}

bool ReadGroups(const std::wstring& folder, const Filters& f, std::vector<Group>* out, std::string* err, std::vector<std::string>* skipped) {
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
    std::unordered_map<std::string, size_t> byId;
    for (const fs::path& file : files) {
        std::ifstream in(file, std::ios::binary);
        std::string line;
        size_t lineNo = 0;
        size_t open = SIZE_MAX;  // the group whose commit line has not come
        while (std::getline(in, line)) {
            ++lineNo;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty()) continue;
            std::string id;
            if (QuickId(line, "{\"line\":\"entry\",\"op_id\":\"", &id)) {
                auto it = byId.find(id);
                if (it == byId.end()) continue;  // the lines of a group whose header is lost
                Group& g = out->at(it->second);
                ++g.lines;
                if (g.keep && !g.skipEntries) {
                    Value v;
                    std::string perr;
                    if (ParseJson(line, &v, &perr) && v.kind() == Value::Kind::Map) g.entries.push_back(std::move(v));
                    else g.torn = true;
                }
                continue;
            }
            Value v;
            std::string perr;
            if (!ParseJson(line, &v, &perr) || v.kind() != Value::Kind::Map) {
                if (skipped) skipped->push_back(Utf8Of(file.filename().wstring()) + " line " + std::to_string(lineNo) + ": not JSON (a write cut short), skipped");
                if (open != SIZE_MAX) out->at(open).torn = true;
                continue;
            }
            const std::string kind = StrOf(v, "line");
            id = StrOf(v, "op_id");
            if (kind == "op") {
                if (open != SIZE_MAX) out->at(open).torn = true;  // the next header came before the commit line
                Group g;
                g.keep = HeaderMatches(v, f);
                g.skipEntries = f.planMode && !f.EntryFilters() && StrOf(v, "mode") == "records";
                g.header = std::move(v);
                byId[id] = out->size();
                open = out->size();
                out->push_back(std::move(g));
            } else if (kind == "end") {
                auto it = byId.find(id);
                if (it == byId.end()) continue;
                Group& g = out->at(it->second);
                g.ended = true;
                const Value* n = v.Find("entries");
                g.committed = n && n->kind() == Value::Kind::Int ? n->AsInt() : -1;
                if (open == it->second) open = SIZE_MAX;
            }
        }
    }
    for (Group& g : *out) {
        const Value* n = g.header.Find("entries");
        const int64_t declared = n && n->kind() == Value::Kind::Int ? n->AsInt() : -1;
        if (!g.ended || declared != static_cast<int64_t>(g.lines) || g.committed != declared) g.torn = true;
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

std::string ListText(const Value* v) {
    std::string s;
    if (!v) return s;
    for (const Value& x : v->Items()) s += (s.empty() ? "" : ",") + (x.IsString() ? x.AsString() : JsonOf(x));
    return s;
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
        if (BoolOf(e, "moved")) s += "  (the record moved)";
    } else if (kind == "sub") {
        s += who() + "  subrecord " + StrOf(e, "field") + " " + StrOf(e, "change") + why;
        if (raw) s += "\n        before " + Short(StrOf(e, "before_hex"), 400) + "\n        after  " + Short(StrOf(e, "after_hex"), 400);
    } else if (kind == "record") {
        s += who() + "  record " + StrOf(e, "change");
        if (!ListText(e.Find("subs")).empty()) s += " [" + ListText(e.Find("subs")) + "]";
        if (e.Find("within")) s += " with its group";
        s += why;
        if (raw && !StrOf(e, "before_hex").empty()) s += "\n        before " + Short(StrOf(e, "before_hex"), 400);
    } else if (kind == "group") {
        s += "group " + StrOf(e, "key") + " " + StrOf(e, "change");
        if (StrOf(e, "change") != "header") {
            s += " (" + StrOf(e, "records") + " record(s)";
            if (const Value* forms = e.Find("forms")) {
                size_t k = 0;
                for (const Value& x : forms->Items()) s += (k++ ? ", " : ": ") + x.AsString();
            }
            s += ")";
        }
        s += why;
    } else if (kind == "order") {
        s += "group " + ListText(e.Find("parent")) + ": " + StrOf(e, "records") + " children in another order" + why;
    } else if (kind == "masters") {
        s += "masters: " + JsonOf(*e.Find("before")) + " -> " + JsonOf(*e.Find("after")) + why;
    } else if (kind == "string") {
        s += "string " + StrOf(e, "language") + " " + StrOf(e, "table") + " " + StrOf(e, "string_id") + ": " + Short(ValueText(e.Find("before"))) + " -> " +
             Short(ValueText(e.Find("after"))) + why + "  (not restorable)";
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

// One journaled op as a restore op. `snapshotFolder`: where the snapshots are (the journal folder). *why: it cannot be.
bool PlanOpOf(const Group& g, const std::wstring& snapshotFolder, bool force, Value* out, std::string* why) {
    Value op = Value::Map();
    op.Set("op", Value::Str("restore"));
    std::vector<std::string> notes;
    bool strings = false;
    for (const Value& e : g.entries) strings = strings || StrOf(e, "kind") == "string";
    if (strings) notes.push_back("string table entries changed by this op are not restored (the tables are files beside the plugin)");
    const std::string head = "rolls back " + StrOf(g.header, "op_id") + " (" + StrOf(g.header, "op_name") + " at " + StrOf(g.header, "time") + ") of " +
                             StrOf(g.header, "output") + ", which held SHA-256 " + StrOf(g.header, "output_sha256") + " after it";
    Value actions = Value::List();
    if (!StrOf(g.header, "snapshot").empty()) {
        // an op that changed many records: its snapshot of the file as it was
        const std::string rel = StrOf(g.header, "snapshot");
        op.Set("snapshot", Value::Str(Utf8Of((fs::path(snapshotFolder) / fs::u8path(rel)).wstring())));
        op.Set("snapshot_sha256", Value::Str(StrOf(g.header, "snapshot_sha256")));
    } else if (!StrOf(g.header, "snapshot_error").empty() || StrOf(g.header, "mode") == "records") {
        *why = StrOf(g.header, "op_id") + ": a record-level group without a snapshot (" + StrOf(g.header, "snapshot_error") + "): it cannot be rolled back";
        return false;
    } else {
        // records put back whole (the bytes from before the op), then what the op added goes, then what it removed comes back,
        // then the order and the group headers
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
            if (!StrOf(e, "before_id").empty()) a.Set("before_id", Value::Str(StrOf(e, "before_id")));
            if (!StrOf(e, "after_sha256").empty()) a.Set("expect_sha256", Value::Str(StrOf(e, "after_sha256")));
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
            if (!StrOf(e, "after_sha256").empty()) a.Set("expect_sha256", Value::Str(StrOf(e, "after_sha256")));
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
        for (const Value& e : g.entries) {
            if (StrOf(e, "kind") != "order") continue;
            const Value* before = e.Find("before");
            if (!before) {
                notes.push_back("an order of children is not restored (the journal holds no list of it)");
                continue;
            }
            Value a = Value::Map();
            a.Set("do", Value::Str("set-order"));
            if (const Value* p = e.Find("parent")) a.Set("parent", *p);
            a.Set("keys", *before);
            if (const Value* after = e.Find("after")) a.Set("expect_keys", *after);
            actions.Items().push_back(std::move(a));
        }
        // group headers, the deepest first (a parent is found by its label until its own header is put back)
        std::vector<const Value*> headers;
        for (const Value& e : g.entries)
            if (StrOf(e, "kind") == "group" && StrOf(e, "change") == "header" && !StrOf(e, "before_hex").empty()) headers.push_back(&e);
        std::stable_sort(headers.begin(), headers.end(), [](const Value* x, const Value* y) {
            return (x->Find("parent") ? x->Find("parent")->Items().size() : 0) > (y->Find("parent") ? y->Find("parent")->Items().size() : 0);
        });
        for (const Value* e : headers) {
            Value a = Value::Map();
            a.Set("do", Value::Str("set-group-header"));
            if (const Value* p = e->Find("parent")) a.Set("parent", *p);
            a.Set("key", Value::Str(StrOf(*e, "key")));
            a.Set("hex", Value::Str(StrOf(*e, "before_hex")));
            a.Set("expect_hex", Value::Str(StrOf(*e, "after_hex")));
            actions.Items().push_back(std::move(a));
        }
        if (actions.Items().empty() && strings) {
            *why = StrOf(g.header, "op_id") + ": only string tables changed, and they cannot be restored from the journal: no plan for it";
            return false;
        }
        op.Set("actions", std::move(actions));
    }
    std::string note = head + "; the input of that op had SHA-256 " + StrOf(g.header, "input_sha256") + " (the file as it was before the ops of its call).";
    for (const std::string& n : notes) note += " " + n + ".";
    op.Set("note", Value::Str(note));
    op.Set("journal_op_id", Value::Str(StrOf(g.header, "op_id")));
    if (strings) {
        Value nr = Value::List();
        nr.Items().push_back(Value::Str("string tables"));
        op.Set("not_restored", nr);
    }
    if (force) op.Set("force", Value::Bool(true));
    *out = std::move(op);
    return true;
}

}  // namespace

const char* JournalLogHelp() {
    return R"(skqe-w log [filters] [output]      what the ops saved so far changed, from the journal

The journal: every op that changed a plugin is written once its save succeeded (not a successful dry run), one group per op: the op as given, the files with SHA-256, and one entry per changed value: form, type, editor ID, field (as set
takes it), the value before and after, "cause" asked (the field the op named) or ripple (anything else it changed: a count
kept in sync, a reference cleared, ONAM, header counts, FormIDs renumbered...) and the raw bytes of every changed subrecord and
record. Entries are computed by comparing the bytes before and after the op, so a ripple an op never reported is still there.
An op that changes more than 2000 records (--journal-records N) is kept record by record (which subrecords changed, asked or
ripple) with a compressed snapshot of the file before it, in <journal>\blobs.
A refused op is journaled too, as a group of its own: status "refused", its code and message, the op as given, the input with
SHA-256, "dry_run":true when the call was a dry run, and "not_saved": the ops of the call applied before it (a call stops at
its first refusal and saves nothing). A refused save is one with status "save_refused" and every op of the call in not_saved.
They have no entries (nothing changed) and no output; log shows them with REFUSED, JSON and CSV have status and code, and
--rollback-plan ignores them (nothing to undo). A group from before the status field was added reads as saved.
Files: JSON Lines, one per month, in %LOCALAPPDATA%\skqe-w\journal (or SKQE_W_JOURNAL, or --journal <folder>). Every
skqe-w command that saves takes --journal <folder> and --no-journal. Every group ends with a commit line: one without it
(a crash in the middle of the write) is listed as TORN, and never planned.

Filters (combinable: all of them must hold; a filter given twice takes either value):
  --last N              only the last N ops (after the other filters)
  --since T  --until T  a time range: 2026-11-27, "2026-11-27 15:30", 2026-11-27T15:30:00.5Z (no Z: local time; a date alone
                        for --until takes the whole day). Times are shown in local time
  --op set              the op's name           --op-id ID     one op        --batch ID   the ops of one call
  --plugin X.esp        the plugin: a path (relative to the current folder, or absolute) of its input or output, or a bare
                        name; a name that names files in more than one folder is refused, with the paths listed
  --form Owner.esm:XXXXXX   --edid X   --type NPC_   --field DATA.value (DATA matches DATA.value too; a record that came or
                        went with its group has the signatures it holds)
  --cause asked|ripple
  --status refused|saved   a refused op or save, or one that was saved (refused also takes save_refused; save_refused alone
                        takes the refused saves)
  --code bad_value      the refusal code of a refused op (linked_subrecord, readback, ...); a refused save has save_refused
An op is listed when it passes the op filters and has an entry passing the entry filters (form, edid, type, field, cause); with
entry filters only the entries that pass are shown.

Output:
  (default)             text, grouped by op: its header, then its entries
  --json                the groups as a JSON list: {"op":{header},"entries":[..]}
  --csv                 one row per op
  --entries             one row per entry (with --json: a list of entries, with their op's id, time and name)
  --raw                 text: the bytes of subrecords and records too
  --rollback-plan [--out F [--overwrite]] [--force]
                        an `apply` ops file that puts back the before bytes of the selected ops, last first: one `restore` op
                        per journaled op (changed records back whole, added ones removed, removed ones inserted again, the
                        order of children and group headers back; or the snapshot of an op that changed many records). It is
                        never applied by itself: run it by hand: skqe-w apply <the output> --ops plan.json --out <restored>.
                        It is refused unless the output file is the one the last selected op wrote (SHA-256), the selected ops
                        are the latest of that file in the journal with no other op between them, none is torn, and they
                        wrote one file. The plan carries the SHA-256s too: `apply` refuses a file that is not as the journal
                        left it. --force (and "force":true in an op) makes each of these a warning.
Exit 0 when something was found, 1 when nothing was, 2 for a usage problem.
)";
}

int JournalLogCommand(const std::vector<std::wstring>& args, std::string* out, std::string* err) {
    Filters f;
    bool json = false, csv = false, entriesOnly = false, raw = false, plan = false, overwrite = false, force = false;
    std::wstring folder = JournalFolder(), planOut;
    auto bad = [&](const std::string& m) {
        *err += "log: " + m + " (skqe-w log --help)\n";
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
        else if (a == L"--force") force = true;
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
            if (!ParseTime(v, a == L"--until", &t)) return bad(Utf8Of(a) + ": not a time: " + v + " (2026-11-27, \"2026-11-27 15:30\", 2026-11-27T15:30:00Z)");
            (a == L"--since" ? f.since : f.until) = t;
        } else if (a == L"--form" || a == L"--edid" || a == L"--plugin" || a == L"--type" || a == L"--op" || a == L"--field" || a == L"--cause" || a == L"--op-id" || a == L"--batch" || a == L"--status" || a == L"--code") {
            if (!val(&v)) return bad(Utf8Of(a) + " needs a value");
            if (a == L"--form") f.forms.push_back(v);
            else if (a == L"--edid") f.edids.push_back(v);
            else if (a == L"--plugin") f.plugins.push_back(v);
            else if (a == L"--type") f.types.push_back(v);
            else if (a == L"--op") f.ops.push_back(v);
            else if (a == L"--field") f.fields.push_back(v);
            else if (a == L"--op-id") f.opIds.push_back(v);
            else if (a == L"--batch") f.batches.push_back(v);
            else if (a == L"--code") f.codes.push_back(v);
            else if (a == L"--status") {
                if (Lower(v) != "refused" && Lower(v) != "saved" && Lower(v) != "save_refused") return bad("--status is refused, saved or save_refused");
                f.statuses.push_back(v);
            }
            else {
                if (Lower(v) != "asked" && Lower(v) != "ripple") return bad("--cause is asked or ripple");
                f.causes.push_back(v);
            }
        } else {
            return bad("unknown option " + Utf8Of(a));
        }
    }
    if (static_cast<int>(json) + static_cast<int>(csv) + static_cast<int>(plan) > 1) return bad("--json, --csv and --rollback-plan are one output each");
    if (folder.empty()) return bad("no journal folder (give --journal, or set SKQE_W_JOURNAL or LOCALAPPDATA)");

    std::vector<Group> all;
    std::vector<std::string> skipped;
    std::string rerr;
    f.planMode = plan;
    if (!ReadGroups(folder, f, &all, &rerr, &skipped)) {
        *err += "log: " + rerr + "\n";
        return 1;
    }
    for (const std::string& s : skipped) *err += "log: " + s + "\n";
    // a bare plugin name that names files in more than one folder is not a choice
    for (const std::string& p : f.plugins) {
        if (HasSeparator(p)) continue;
        std::set<std::string> files;
        for (const Group& g : all) FilesNamed(g.header, p, &files);
        if (files.size() > 1) {
            std::string list;
            for (const std::string& x : files) list += "\n  " + x;
            return bad("--plugin " + p + " names files in more than one folder (" + std::to_string(files.size()) + "); give the path of the one meant:" + list);
        }
    }
    // the selected ops, in the order they were written
    std::vector<size_t> pick;
    for (size_t i = 0; i < all.size(); ++i) {
        const Group& g = all[i];
        if (!g.keep) continue;
        if (f.EntryFilters()) {
            bool any = false;
            for (const Value& e : g.entries) any = any || EntryMatches(e, g.header, f);
            if (!any) continue;
        }
        pick.push_back(i);
    }
    if (f.last && pick.size() > f.last) pick.erase(pick.begin(), pick.end() - static_cast<std::ptrdiff_t>(f.last));
    // A rollback plan has nothing to undo for a refused op or save: they are left out (after --last, so it counts what was asked for).
    size_t refusedSelected = 0;
    if (plan) {
        std::vector<size_t> kept;
        for (size_t i : pick) {
            if (IsRefused(all[i].header)) ++refusedSelected;
            else kept.push_back(i);
        }
        if (refusedSelected && kept.empty()) {
            *err += "log: only refused groups were selected (" + std::to_string(refusedSelected) + "): a refused op or save changed nothing, so there is nothing to roll back\n";
            return 1;
        }
        if (refusedSelected) *err += "log: " + std::to_string(refusedSelected) + " refused group(s) left out of the plan (they changed nothing)\n";
        pick = std::move(kept);
    }
    size_t tornSelected = 0;
    for (size_t i : pick) tornSelected += all[i].torn;
    if (tornSelected) {
        std::string ids;
        for (size_t i : pick)
            if (all[i].torn) ids += (ids.empty() ? "" : ", ") + StrOf(all[i].header, "op_id");
        *err += "log: " + std::to_string(tornSelected) + " torn group(s) (a write was cut short: no commit line, or fewer entries than it names): " + ids + "\n";
    }
    if (pick.empty()) {
        *err += "log: no op in the journal matches\n";
        if (json && !entriesOnly) *out += "[]\n";
        return 1;
    }
    auto shown = [&](const Group& g) {
        std::vector<const Value*> v;
        for (const Value& e : g.entries)
            if (!f.EntryFilters() || EntryMatches(e, g.header, f)) v.push_back(&e);
        return v;
    };
    auto headerOf = [&](const Group& g) {
        Value h = g.header;
        if (g.torn) h.Set("torn", Value::Bool(true));
        if (!h.Find("status")) h.Set("status", Value::Str("saved"));
        return h;
    };

    if (plan) {
        if (tornSelected) return bad("a torn group cannot be rolled back (its entries are not all in the journal)");
        std::set<std::string> outputs;
        for (size_t i : pick) outputs.insert(Canon(StrOf(all[i].header, "output")));
        if (outputs.size() > 1) {
            std::string list;
            for (const std::string& o : outputs) list += (list.empty() ? "" : ", ") + o;
            return bad("the selected ops wrote " + std::to_string(outputs.size()) + " different files (" + list + "): a plan restores one file; narrow with --plugin, --op-id or --batch");
        }
        const std::string output = StrOf(all[pick.front()].header, "output");
        const size_t first = pick.front(), lastIdx = pick.back();
        std::vector<std::string> warnings;
        auto refuse = [&](const std::string& why) -> bool {
            if (force) {
                warnings.push_back(why + " (forced)");
                return false;
            }
            *err += "log: " + why + " (--force plans it anyway; skqe-w log --help)\n";
            return true;
        };
        // the ops selected are the latest of that file in the journal, with none of its other ops between them
        std::set<size_t> selected(pick.begin(), pick.end());
        for (size_t i = 0; i < all.size(); ++i) {
            if (selected.count(i) || !SamePath(StrOf(all[i].header, "output"), output)) continue;
            if (i > lastIdx) {
                if (refuse("not the latest ops of " + output + ": op " + StrOf(all[i].header, "op_id") + " (" + StrOf(all[i].header, "op_name") + " at " +
                           StrOf(all[i].header, "time") + ") wrote that file after them; a plan restores the file as its last selected op left it, so it would undo that op too, "
                           "or fail: select the latest ops of the file"))
                    return 2;
                break;
            }
            if (i > first) {
                if (refuse("the ops selected are not one run of " + output + ": op " + StrOf(all[i].header, "op_id") + " (" + StrOf(all[i].header, "op_name") + ") wrote it between them")) return 2;
                break;
            }
        }
        // the file on disk is the one the last selected op wrote
        const std::string wantSha = StrOf(all[lastIdx].header, "output_sha256");
        std::string haveSha;
        if (!FileSha256(WideOf(output), &haveSha)) {
            if (refuse("cannot read " + output + " to check it against the journal")) return 2;
        } else if (Lower(haveSha) != Lower(wantSha)) {
            if (refuse(output + " is not as the journal left it (its SHA-256 is " + haveSha + ", the last selected op left " + wantSha + "): a plan restores the file its ops wrote, and only that"))
                return 2;
        }
        Value ops = Value::List();
        for (auto it = pick.rbegin(); it != pick.rend(); ++it) {
            Value op;
            std::string why;
            if (!PlanOpOf(all[*it], folder, force, &op, &why)) return bad(why);
            ops.Items().push_back(std::move(op));
        }
        if (!ops.Items().empty()) {
            // the file it is run on, and the file it makes
            Value& firstOp = ops.Items().front();
            if (!wantSha.empty()) firstOp.Set("expect_sha256", Value::Str(wantSha));
            Value& lastOp = ops.Items().back();
            const Group& earliest = all[first];
            if (StrOf(earliest.header, "seq") == "1" && !StrOf(earliest.header, "input_sha256").empty()) lastOp.Set("result_sha256", Value::Str(StrOf(earliest.header, "input_sha256")));
        }
        for (const std::string& w : warnings) *err += "log: warning: " + w + "\n";
        std::string text = "[";
        for (size_t i = 0; i < ops.Items().size(); ++i) text += std::string(i ? "," : "") + "\n  " + JsonOf(ops.Items()[i]);
        text += "\n]\n";
        for (size_t i : pick) {
            bool any = false;
            for (const Value& e : all[i].entries) any = any || StrOf(e, "kind") == "string";
            if (any) *err += "log: warning: string table entries changed by " + StrOf(all[i].header, "op_id") + " are not restored by the plan\n";
        }
        if (planOut.empty()) {
            *out += text;
        } else {
            std::error_code ec;
            if (InGameFolder(planOut)) return bad(kGameFolderRefusal);
            if (std::string why; !MayWriteReport(planOut, {output.empty() ? std::wstring() : platform::FromUtf8(output.c_str())}, &why))
                return bad("refused: " + why);
            if (fs::exists(planOut, ec) && !overwrite) return bad("refused: " + Utf8Of(planOut) + " exists (--overwrite to replace it)");
            std::ofstream o(skqe::platform::FsPath(planOut), std::ios::binary | std::ios::trunc);
            o.write(text.data(), static_cast<std::streamsize>(text.size()));
            if (!o) return bad("cannot write " + Utf8Of(planOut));
            *err += "log: rollback plan of " + std::to_string(ops.Items().size()) + " op(s), last first, written to " + Utf8Of(planOut) +
                    "; it is not applied. Run it on " + output + ".\n";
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
                one.Set("op", headerOf(g));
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
            *out += "op_id,time,op,plugin,how,batch,seq,entries,asked,ripple,input,output,input_sha256,output_sha256,torn,status,code,dry_run,message\n";
            for (size_t i : pick) {
                const Value& h = all[i].header;
                *out += CsvField(StrOf(h, "op_id")) + "," + CsvField(StrOf(h, "time")) + "," + CsvField(StrOf(h, "op_name")) + "," + CsvField(StrOf(h, "plugin")) + "," +
                        CsvField(StrOf(h, "how")) + "," + CsvField(StrOf(h, "batch")) + "," + CsvField(StrOf(h, "seq")) + "," + CsvField(StrOf(h, "entries")) + "," +
                        CsvField(StrOf(h, "asked")) + "," + CsvField(StrOf(h, "ripple")) + "," + CsvField(StrOf(h, "input")) + "," + CsvField(StrOf(h, "output")) + "," +
                        CsvField(StrOf(h, "input_sha256")) + "," + CsvField(StrOf(h, "output_sha256")) + "," + (all[i].torn ? "torn" : "") + "," + CsvField(StatusOf(h)) + "," + CsvField(StrOf(h, "code")) + "," +
                        (BoolOf(h, "dry_run") ? "dry_run" : "") + "," + CsvField(StrOf(h, "message")) + "\n";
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
                StrOf(h, "seq") + (g.torn ? "  [TORN]" : "") + "\n";
        if (IsRefused(h)) {
            *out = out->substr(0, out->size() - 1) + "  [" + (StatusOf(h) == "save_refused" ? "SAVE REFUSED" : "REFUSED") + " " + StrOf(h, "code") + "]" +
                   (BoolOf(h, "dry_run") ? "  (dry run)" : "") + "\n";
            *out += "  plugin " + StrOf(h, "plugin") + ": " + StrOf(h, "input") + "\n";
            *out += "  op " + Short(JsonOf(*h.Find("op")), 300) + "\n";
            *out += "  refused (" + StrOf(h, "code") + "): " + StrOf(h, "message") + "\n";
            if (const Value* ns = h.Find("not_saved"); ns && !ns->Items().empty()) {
                std::string names;
                for (const Value& x : ns->Items()) names += (names.empty() ? "" : ", ") + StrOf(x, "op");
                *out += "  not saved: " + std::to_string(ns->Items().size()) + " other op(s) of the call (" + Short(names, 200) + ")\n";
            }
            *out += "\n";
            continue;
        }
        *out += "  plugin " + StrOf(h, "plugin") + ": " + StrOf(h, "input") + "  ->  " + StrOf(h, "output") + "\n";
        *out += "  op " + Short(JsonOf(*h.Find("op")), 300) + "\n";
        *out += "  " + StrOf(h, "entries") + " entr" + (StrOf(h, "entries") == "1" ? "y" : "ies") + ": " + StrOf(h, "asked") + " asked, " + StrOf(h, "ripple") + " ripple";
        if (StrOf(h, "mode") == "records") *out += "  (record level: a snapshot of the file before it is in the journal's blobs folder)";
        if (g.torn) *out += "  (" + std::to_string(g.lines) + " in the file: a write was cut short)";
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
