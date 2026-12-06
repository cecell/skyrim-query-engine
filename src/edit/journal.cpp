#include "edit/journal.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <functional>
#include <filesystem>
#include <map>
#include <random>
#include <set>
#include <unordered_map>
#include <unordered_set>

#include "edit/counts.h"
#include "edit/env_names.h"
#include "edit/eslify.h"
#include "edit/field_model.h"
#include "edit/record_body.h"
#include "pattern_engine.h"
#include "string_tables.h"

namespace skqe::edit {

JournalSettings& JournalConfig() {
    static JournalSettings s;
    return s;
}

namespace {

std::string HexOf(const uint8_t* p, size_t n) {
    static const char kHex[] = "0123456789ABCDEF";
    std::string s;
    s.reserve(n * 2);
    for (size_t i = 0; i < n; ++i) {
        s.push_back(kHex[p[i] >> 4]);
        s.push_back(kHex[p[i] & 15]);
    }
    return s;
}

std::string Lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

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

std::string AbsolutePath(const std::wstring& p) {
    if (p.empty()) return {};
    std::error_code ec;
    std::filesystem::path a = std::filesystem::absolute(std::filesystem::path(p), ec);
    return Utf8Of(ec ? p : a.wstring());
}

uint32_t U32At(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

std::string Hex8(uint32_t v) {
    char b[16];
    snprintf(b, sizeof(b), "%08X", v);
    return b;
}

std::string KeyOf(uint32_t stored, const std::vector<std::string>& masters, const std::string& self) {
    const uint32_t h = stored >> 24;
    char b[16];
    snprintf(b, sizeof(b), ":%06X", stored & 0xFFFFFF);
    return (h < masters.size() ? masters[h] : self) + b;
}

}  // namespace

bool JournalFieldsOverlap(const std::string& a, const std::string& b) {
    auto norm = [](std::string x) {
        x = [&] {
            std::string l;
            for (char c : x) l.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
            return l;
        }();
        if (x.size() >= 7 && x.compare(4, 4, "[0].") == 0) x.erase(4, 3);
        return x;
    };
    const std::string x = norm(a), y = norm(b);
    if (x == y) return true;
    auto pre = [](const std::string& p, const std::string& q) { return p.size() > q.size() && p.compare(0, q.size(), q) == 0 && (p[q.size()] == '.' || p[q.size()] == '['); };
    return pre(x, y) || pre(y, x);
}

namespace {

std::string JsonOf(const Value& v) {
    std::string s;
    WriteJson(v, &s);
    return s;
}

// ---- ids and time ---------------------------------------------------------------------------------------------------

std::string IsoUtcNow(bool compact) {
    SYSTEMTIME t;
    GetSystemTime(&t);
    char b[48];
    if (compact) snprintf(b, sizeof(b), "%04d%02d%02dT%02d%02d%02d%03dZ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    else snprintf(b, sizeof(b), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    return b;
}

std::string NewId(const char* prefix) {
    static std::atomic<unsigned> counter{0};
    std::random_device rd;
    char b[96];
    snprintf(b, sizeof(b), "%s%s-%lu-%u-%04x", prefix, IsoUtcNow(true).c_str(), GetCurrentProcessId(), ++counter, rd() & 0xFFFF);
    return b;
}

}  // namespace

std::string JournalBatchId() {
    static const std::string id = NewId("b");
    return id;
}

std::string JournalNewId() { return NewId("o"); }

// ---- the entry lines of a group --------------------------------------------------------------------------------------------

JournalSpool::~JournalSpool() {
    Close();
    if (!file.empty()) DeleteFileW(file.c_str());
    if (!blob.empty() && !keep) DeleteFileW(blob.c_str());
}

// Past a few MB the lines go to a temp file: a whole-plugin op makes millions of them.
void JournalSpool::Append(const std::string& line) {
    ++count;
    bytes += line.size();
    mem += line;
    if (mem.size() < (4u << 20)) return;
    if (!handle) {
        wchar_t dir[MAX_PATH + 2], name[MAX_PATH + 2];
        if (!GetTempPathW(MAX_PATH, dir) || !GetTempFileNameW(dir, L"skj", 0, name)) return;
        HANDLE h = CreateFileW(name, GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_TEMPORARY, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            DeleteFileW(name);
            return;  // stays in memory
        }
        file = name;
        handle = h;
    }
    DWORD wrote = 0;
    size_t at = 0;
    while (at < mem.size()) {
        if (!WriteFile(handle, mem.data() + at, static_cast<DWORD>(std::min<size_t>(mem.size() - at, 1u << 24)), &wrote, nullptr) || !wrote) return;  // stays in memory
        at += wrote;
    }
    mem.clear();
}

// The rest of the lines go to the file too (when one was made): it holds them all, and is closed.
void JournalSpool::Close() {
    if (!handle) return;
    DWORD wrote = 0;
    size_t at = 0;
    while (at < mem.size()) {
        if (!WriteFile(handle, mem.data() + at, static_cast<DWORD>(std::min<size_t>(mem.size() - at, 1u << 24)), &wrote, nullptr) || !wrote) break;
        at += wrote;
    }
    mem.clear();
    CloseHandle(handle);
    handle = nullptr;
}

void JournalGroupAdd(JournalGroup* g, const Value& entry) {
    Value line = Value::Map();
    line.Set("line", Value::Str("entry"));
    line.Set("op_id", Value::Str(g->opId));
    line.Set("n", Value::Int(static_cast<int64_t>(g->body->count + 1)));
    for (const auto& [k, v] : entry.Members()) line.Set(k, v);
    std::string text;
    WriteJson(line, &text);
    text.push_back('\n');
    g->body->Append(text);
}

std::string JournalSha256(const uint8_t* p, size_t n) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE h = nullptr;
    std::string out;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0 && BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0) == 0) {
        bool ok = true;
        for (size_t at = 0; at < n && ok; at += (1u << 28)) {
            const ULONG part = static_cast<ULONG>(std::min<size_t>(n - at, 1u << 28));
            ok = BCryptHashData(h, const_cast<PUCHAR>(p + at), part, 0) == 0;
        }
        uint8_t d[32];
        if (ok && BCryptFinishHash(h, d, 32, 0) == 0) out = HexOf(d, 32);
    }
    if (h) BCryptDestroyHash(h);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    return out;
}

std::wstring JournalFolder() {
    const JournalSettings& s = JournalConfig();
    if (!s.folder.empty()) return s.folder;
    wchar_t buf[2048];
    DWORD n = SkqeWEnv(L"SKQE_W_JOURNAL", buf, 2048);
    if (n && n < 2048) return buf;
    n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, 2048);
    if (n && n < 2048) {
        // %LOCALAPPDATA%\skqe-w\journal; a journal kept under the old name (skqeedit\journal) is used as it is while there is no new folder:
        // the user's data is never moved.
        const std::filesystem::path base(buf);
        std::error_code ec;
        const std::filesystem::path fresh = base / L"skqe-w" / L"journal", old = base / L"skqeedit" / L"journal";
        if (!std::filesystem::exists(fresh, ec) && std::filesystem::exists(old, ec)) return old.wstring();
        return fresh.wstring();
    }
    return {};
}

namespace {

// ---- decoding a record's subrecords ---------------------------------------------------------------------------------

struct Decoded {
    bool has = false, decoded = false;
    Value value;
    std::vector<TraceLeaf> leaves;
};

std::vector<Decoded> DecodeSubs(const std::string& rt, uint16_t formVersion, bool localized, const std::vector<SubView>& subs, const PatternCatalog& cat) {
    std::vector<Decoded> out(subs.size());
    RecordContext rc(rt, formVersion, localized);
    for (size_t i = 0; i < subs.size(); ++i) {
        const SubView& s = subs[i];
        const std::string fs = SigText(s.sig);
        const DecodeContext& ctx = rc.Next(fs, s.data, s.size);
        const Pattern* pat = cat.Find(rt, fs);
        if (!pat) continue;
        out[i].has = true;
        try {
            out[i].value = TraceSubrecord(*pat, s.data, s.size, ctx, &out[i].leaves);
            out[i].decoded = true;
        } catch (const std::exception&) {
            out[i].leaves.clear();
        }
    }
    return out;
}

bool SubEq(const SubView& a, const SubView& b) {
    return a.sig == b.sig && a.size == b.size && (a.size == 0 || std::memcmp(a.data, b.data, a.size) == 0);
}

struct SubEdit {
    enum Kind { Changed, Added, Removed } kind;
    size_t a = 0, b = 0;  // index in the before / after list
};

// The edits that turn list A into list B: common ends trimmed, the middle by longest common subsequence (positionally when
// it is too big for one), then a removed and an added subrecord of one signature in the same run are one changed one.
std::vector<SubEdit> DiffSubs(const std::vector<SubView>& A, const std::vector<SubView>& B) {
    std::vector<SubEdit> out;
    size_t pre = 0;
    while (pre < A.size() && pre < B.size() && SubEq(A[pre], B[pre])) ++pre;
    size_t suf = 0;
    while (suf < A.size() - pre && suf < B.size() - pre && SubEq(A[A.size() - 1 - suf], B[B.size() - 1 - suf])) ++suf;
    const size_t n = A.size() - pre - suf, m = B.size() - pre - suf;
    struct Step {
        char k;  // = same, - removed, + added
        size_t a, b;
    };
    std::vector<Step> steps;
    if (n * m <= 4000000) {
        std::vector<uint32_t> dp((n + 1) * (m + 1), 0);
        auto at = [&](size_t i, size_t j) -> uint32_t& { return dp[i * (m + 1) + j]; };
        for (size_t i = n; i-- > 0;)
            for (size_t j = m; j-- > 0;) at(i, j) = SubEq(A[pre + i], B[pre + j]) ? at(i + 1, j + 1) + 1 : std::max(at(i + 1, j), at(i, j + 1));
        size_t i = 0, j = 0;
        while (i < n || j < m) {
            if (i < n && j < m && SubEq(A[pre + i], B[pre + j])) {
                steps.push_back({'=', pre + i, pre + j});
                ++i, ++j;
            } else if (j < m && (i == n || at(i, j + 1) >= at(i + 1, j))) {
                steps.push_back({'+', 0, pre + j});
                ++j;
            } else {
                steps.push_back({'-', pre + i, 0});
                ++i;
            }
        }
    } else {
        for (size_t i = 0; i < std::min(n, m); ++i) {
            if (SubEq(A[pre + i], B[pre + i])) steps.push_back({'=', pre + i, pre + i});
            else {
                steps.push_back({'-', pre + i, 0});
                steps.push_back({'+', 0, pre + i});
            }
        }
        for (size_t i = m; i < n; ++i) steps.push_back({'-', pre + i, 0});
        for (size_t j = n; j < m; ++j) steps.push_back({'+', 0, pre + j});
    }
    for (size_t k = 0; k < steps.size();) {
        if (steps[k].k == '=') {
            ++k;
            continue;
        }
        std::vector<size_t> dels, adds;
        while (k < steps.size() && steps[k].k != '=') {
            (steps[k].k == '-' ? dels : adds).push_back(steps[k].k == '-' ? steps[k].a : steps[k].b);
            ++k;
        }
        std::vector<bool> used(adds.size(), false);
        for (size_t d : dels) {
            bool paired = false;
            for (size_t x = 0; x < adds.size() && !paired; ++x) {
                if (!used[x] && A[d].sig == B[adds[x]].sig) {
                    used[x] = paired = true;
                    out.push_back({SubEdit::Changed, d, adds[x]});
                }
            }
            if (!paired) out.push_back({SubEdit::Removed, d, 0});
        }
        for (size_t x = 0; x < adds.size(); ++x)
            if (!used[x]) out.push_back({SubEdit::Added, 0, adds[x]});
    }
    return out;
}

size_t OccurrenceOf(const std::vector<SubView>& v, size_t i) {
    size_t k = 0;
    for (size_t j = 0; j < i; ++j)
        if (v[j].sig == v[i].sig) ++k;
    return k;
}

size_t CountSig(const std::vector<SubView>& v, const Sig& s) {
    size_t k = 0;
    for (const SubView& x : v) k += x.sig == s;
    return k;
}

std::string EditorIdOf(const Node& rec) {
    Bytes scratch;
    const uint8_t* body = nullptr;
    size_t size = 0;
    if (rec.isGroup || !Document::PlainBody(rec, &scratch, &body, &size)) return {};
    ParsedBody pb = ParseBody(body, size);
    for (const SubView& s : pb.subs)
        if (SigText(s.sig) == "EDID") {
            size_t n = 0;
            while (n < s.size && s.data[n]) ++n;
            return std::string(reinterpret_cast<const char*>(s.data), n);
        }
    return {};
}

// A leaf that holds how many entries a list has (counts.h): it follows its list, the op did not set it.
bool IsCountField(const std::string& rt, const std::string& sig, const std::string& path) {
    if (path == "#count") return true;
    if (path.empty())
        for (const CountedList& c : kCounted)
            if (sig == c.count && CountAppliesTo(c.rt, rt)) return true;
    for (const CountInField& c : kCountedInField)
        if (rt == c.rt && sig == c.holder && path == c.field) return true;
    return DerivedLeafOf(rt, sig, path) != nullptr;
}

// ---- classification -------------------------------------------------------------------------------------------------

struct Cls {
    bool asked = true;
    std::string why;
};

const std::set<std::string> kMasterOps = {"add-master", "remove-master", "clean-masters", "sort-masters"};
const std::set<std::string> kRenumberOps = {"apply-map", "compact-light", "renumber", "change-formid"};
const std::set<std::string> kRecordOps = {"add-record", "copy-as-override", "delete-record", "copy-as-new", "duplicate", "change-formid", "remove-override",
                                          "move-record", "move-ref", "undelete-refs", "set-flags", "set-form-version", "restore"};

// More records changed than the setting allows: the entries are made again, record by record.
struct TooBig {};

// The signatures of a record's subrecords, each once, in order.
std::vector<std::string> SigsOfBody(const Node& rec) {
    std::vector<std::string> out;
    Bytes scratch;
    const uint8_t* body = nullptr;
    size_t size = 0;
    if (rec.isGroup || !Document::PlainBody(rec, &scratch, &body, &size)) return out;
    ParsedBody pb = ParseBody(body, size);
    for (const SubView& s : pb.subs) {
        const std::string t = SigText(s.sig);
        if (std::find(out.begin(), out.end(), t) == out.end()) out.push_back(t);
    }
    return out;
}

size_t RecordsIn(const Node& n) {
    if (!n.isGroup) return 1;
    size_t k = 0;
    for (const NodePtr& c : n.children) k += RecordsIn(*c);
    return k;
}

Value StrList(const std::vector<std::string>& v) {
    Value l = Value::List();
    for (const std::string& s : v) l.Items().push_back(Value::Str(s));
    return l;
}

struct Builder {
    const JournalCapture& cap;
    const PatternCatalog& cat;
    JournalGroup& grp;
    const bool coarse;  // record level: no decoded values, no bytes
    std::string self, opName, opField, opSig;
    std::set<std::string> named;  // lower-case form keys the op names
    bool hasTargets = false;
    size_t changedRecords = 0, asked = 0, ripple = 0, entries = 0;
    // what the op reported, by form (lower case): a whole-plugin op reports a change for every record, and every record asks
    std::unordered_map<std::string, std::vector<const Change*>> changesBy;
    bool Reported(const std::string& lowerForm) const { return changesBy.count(lowerForm) != 0; }
    // records that left one place and came into another (by FormID): their contents are compared when the run is over
    std::unordered_map<uint32_t, const Node*> removedRecs, addedRecs;

    Builder(const JournalCapture& c, const PatternCatalog& k, const std::string& selfName, JournalGroup& g, bool coarseMode)
        : cap(c), cat(k), grp(g), coarse(coarseMode), self(selfName) {
        auto str = [&](const char* key) {
            const Value* v = cap.op.Find(key);
            return v && v->IsString() ? v->AsString() : std::string();
        };
        opName = str("op");
        opField = str("field");
        opSig = str("sig");
        if (!str("form").empty()) named.insert(Lower(str("form")));
        if (!cap.newForm.empty()) named.insert(Lower(cap.newForm));
        hasTargets = !named.empty() || !cap.changes.empty();
        for (const Change& c : cap.changes) changesBy[Lower(c.form)].push_back(&c);
    }

    void Emit(Value e) {
        const Value* c = e.Find("cause");
        if (c) (c->AsString() == "asked" ? asked : ripple)++;
        ++entries;
        JournalGroupAdd(&grp, e);
    }

    // Records changed so far; past the setting the entries are made again at record level.
    void Count(size_t n) {
        changedRecords += n;
        if (!coarse && changedRecords > JournalConfig().recordLevelAbove) throw TooBig{};
    }

    Cls Classify(const std::string& form, const std::string& field, const std::string& sig, const std::string& leafKind, bool recordLevel, bool isTes4) const {
        const std::string lf = Lower(form);
        // a rollback is what it was asked to be, all of it
        if (opName == "restore") return {true, ""};
        for (const Ripple& r : cap.ripples)
            if (Lower(r.form) == lf && JournalFieldsOverlap(r.field, field)) return {false, r.why};
        if (isTes4) {
            const bool setHeader = opName == "set-header";
            if (sig == "MAST" || sig == "DATA") return kMasterOps.count(opName) || setHeader ? Cls{true, ""} : Cls{false, "master list changed by " + opName};
            if (sig == "ONAM") return opName == "rebuild-onam" ? Cls{true, ""} : Cls{false, "ONAM kept in sync"};
            if (field == "HEDR.num_records") return opName == "refresh-header" ? Cls{true, ""} : Cls{false, "header record count (HEDR) kept in sync"};
            if (sig == "INCC") return opName == "refresh-header" ? Cls{true, ""} : Cls{false, "interior cell count (INCC) kept in sync"};
            if (field == "HEDR.next_object_id")
                return setHeader || opName == "refresh-header" || opName == "compact-light" || opName == "renumber"
                           ? Cls{true, ""}
                           : Cls{false, "next object ID follows the records added"};
            if (kMasterOps.count(opName) && field == "record.formid") return {false, "master list changed by " + opName};
            if (setHeader || opName == "localize" || opName == "delocalize" || opName == "upgrade-le" || opName == "set-flags" || opName == "set-form-version")
                return {true, ""};
            if (auto it = changesBy.find("tes4"); it != changesBy.end())
                for (const Change* c : it->second)
                    if (c->field.empty() || JournalFieldsOverlap(c->field, field)) return {true, ""};
            return {false, "side effect of " + opName};
        }
        // what follows from something else comes before what an op reported for the whole record
        const bool follows = leafKind == "count" || (kMasterOps.count(opName) && (leafKind == "formid" || field == "record.formid")) ||
                             (kRenumberOps.count(opName) && leafKind == "formid");
        if (auto it = changesBy.find(lf); it != changesBy.end()) {
            for (const Change* cp : it->second) {
                const Change& c = *cp;
                if (c.what == "unchanged") continue;
                if (!c.field.empty() && !field.empty() && JournalFieldsOverlap(c.field, field)) return {true, ""};
                if ((c.field.empty() || field.empty()) && !follows) return {true, ""};
            }
        }
        if (named.count(lf)) {
            if (!opField.empty() && !field.empty() && JournalFieldsOverlap(opField, field)) return {true, ""};
            if (!opSig.empty() && field.compare(0, opSig.size(), opSig) == 0) return {true, ""};
        }
        if (kRenumberOps.count(opName) && field == "record.formid") return {true, ""};
        if (leafKind == "count") return {false, "count kept in sync with its list"};
        if (kMasterOps.count(opName) && (leafKind == "formid" || field == "record.formid")) return {false, "FormIDs follow the master list"};
        if (kRenumberOps.count(opName) && leafKind == "formid") return {false, "reference follows the renumbering"};
        if (recordLevel && named.count(lf) && kRecordOps.count(opName)) return {true, ""};
        if (!hasTargets) return {true, ""};
        return {false, "side effect of " + opName};
    }

    // A record that came or went with its group (or moved): asked only when the op names it.
    Cls ClassifyWithin(const std::string& form, bool added) const {
        if (opName == "restore") return {true, ""};
        const std::string lf = Lower(form);
        if (named.count(lf) || Reported(lf)) return {true, ""};
        if (!hasTargets) return {true, ""};
        return {false, std::string("inside a group that ") + (added ? "came" : "went")};
    }

    // ---- entry makers ---------------------------------------------------------------------------------------------------

    struct Rec {
        std::string form, type, edid, id;
        bool tes4 = false;
    };

    Rec InfoOf(const Node& n, const std::vector<std::string>& masters, bool tes4) const {
        Rec r;
        r.tes4 = tes4;
        r.type = SigText(n.sig());
        r.edid = EditorIdOf(n);
        r.id = tes4 ? std::string("TES4") : Hex8(n.formId());
        r.form = tes4 ? std::string("TES4") : KeyOf(n.formId(), masters, self);
        return r;
    }

    Value Entry(const char* kind, const Rec& r) const {
        Value e = Value::Map();
        e.Set("kind", Value::Str(kind));
        e.Set("form", Value::Str(r.form));
        e.Set("id", Value::Str(r.id));
        e.Set("type", Value::Str(r.type));
        e.Set("edid", Value::Str(r.edid));
        return e;
    }

    static void Cause(Value* e, const Cls& c) {
        e->Set("cause", Value::Str(c.asked ? "asked" : "ripple"));
        if (!c.why.empty()) e->Set("why", Value::Str(c.why));
    }

    static Value Parent(const std::vector<std::string>& chain) { return StrList(chain); }

    // ---- the tree -------------------------------------------------------------------------------------------------------

    static std::string GroupKey(const Node& g) {
        char b[48];
        snprintf(b, sizeof(b), "%u:%08X", g.groupType(), g.groupLabel());
        return b;
    }
    static std::string NodeKey(const Node& n) {
        char b[48];
        if (n.isGroup) snprintf(b, sizeof(b), "g:%u:%08X", n.groupType(), n.groupLabel());
        else snprintf(b, sizeof(b), "r:%08X", n.formId());
        return b;
    }

    void CollectForms(const Node& n, const std::vector<std::string>& masters, Value* forms, size_t* count) const {
        for (const NodePtr& c : n.children) {
            if (c->isGroup) {
                CollectForms(*c, masters, forms, count);
            } else {
                if (*count < 20) forms->Items().push_back(Value::Str(KeyOf(c->formId(), masters, self)));
                ++*count;
            }
        }
    }

    // A record that came or went: an entry of its own (no bytes when it is inside a group: the group has them).
    void WithinRecord(const Node& rec, bool added, const std::string& groupKey) {
        const auto& masters = added ? cap.mastersAfter : cap.mastersBefore;
        Rec r = InfoOf(rec, masters, false);
        Value e = Entry("record", r);
        e.Set("change", Value::Str(added ? "added" : "removed"));
        e.Set("within", Value::Str(groupKey));
        e.Set("subs", StrList(SigsOfBody(rec)));
        Cause(&e, ClassifyWithin(r.form, added));
        Emit(std::move(e));
        if (!coarse) (added ? addedRecs : removedRecs)[rec.formId()] = &rec;
    }

    void ListWithin(const Node& g, bool added, const std::string& groupKey) {
        for (const NodePtr& c : g.children) {
            if (c->isGroup) ListWithin(*c, added, groupKey);
            else WithinRecord(*c, added, groupKey);
        }
    }

    void NodeEntry(const Node& n, bool added, const std::vector<std::string>& chain, size_t at) {
        const auto& masters = added ? cap.mastersAfter : cap.mastersBefore;
        const size_t inside = RecordsIn(n);
        Count(inside);
        Value e;
        Cls cls;
        if (n.isGroup) {
            Rec r;
            r.type = "GRUP";
            e = Entry("group", r);
            Value forms = Value::List();
            size_t count = 0;
            if (!coarse) {
                CollectForms(n, masters, &forms, &count);
                e.Set("forms", forms);
            }
            e.Set("records", Value::Int(static_cast<int64_t>(inside)));
            cls = {false, std::string("group ") + (added ? "added" : "removed") + " with its records"};
            if (!hasTargets || opName == "restore") cls = {true, ""};
        } else {
            Rec r = InfoOf(n, masters, false);
            e = Entry("record", r);
            e.Set("subs", StrList(SigsOfBody(n)));
            cls = Classify(r.form, "", "", "", true, false);
        }
        e.Set("key", Value::Str(NodeKey(n)));
        e.Set("change", Value::Str(added ? "added" : "removed"));
        e.Set("parent", Parent(chain));
        e.Set("at", Value::Int(static_cast<int64_t>(at)));
        if (!coarse) {
            Bytes bytes;
            std::string err;
            if (Document::NodeBytes(n, &bytes, &err)) {
                if (added) {
                    e.Set("size", Value::Int(static_cast<int64_t>(bytes.size())));
                    e.Set("after_sha256", Value::Str(JournalSha256(bytes.data(), bytes.size())));
                } else {
                    e.Set("before_hex", Value::Str(HexOf(bytes.data(), bytes.size())));
                }
            }
        }
        if (n.isGroup) {
            // asked when the op names (or reports) a record inside it
            std::vector<std::string> forms;
            std::function<void(const Node&)> walk = [&](const Node& g) {
                for (const NodePtr& c : g.children) {
                    if (c->isGroup) walk(*c);
                    else forms.push_back(Lower(KeyOf(c->formId(), masters, self)));
                }
            };
            walk(n);
            for (const std::string& f : forms) {
                if (named.count(f) || Reported(f)) {
                    cls = {true, ""};
                    break;
                }
            }
        }
        Cause(&e, cls);
        const std::string key = NodeKey(n);
        Emit(std::move(e));
        // the records inside a group that came or went: an entry each, so a form, a type, a field finds them
        if (n.isGroup) ListWithin(n, added, key);
        else if (!coarse) (added ? addedRecs : removedRecs)[n.formId()] = &n;
    }

    // The group header's own bytes (label, stamp, unknown): the size is rewritten by every save and is not compared.
    void GroupHeader(const Node& a, const Node& b, const std::vector<std::string>& chain) {
        if (std::memcmp(a.header.data() + 8, b.header.data() + 8, kHeaderSize - 8) == 0) return;
        Rec r;
        r.type = "GRUP";
        Value e = Entry("group", r);
        e.Set("change", Value::Str("header"));
        e.Set("key", Value::Str(NodeKey(b)));
        e.Set("parent", Parent(chain));
        if (!coarse) {
            e.Set("before_hex", Value::Str(HexOf(a.header.data(), kHeaderSize)));
            e.Set("after_hex", Value::Str(HexOf(b.header.data(), kHeaderSize)));
        }
        Cause(&e, opName == "restore" || !hasTargets ? Cls{true, ""} : Cls{false, "group header (label, stamp) follows its records"});
        Emit(std::move(e));
    }

    // The children of a group in another order than before.
    void Reordered(const Node& A, const Node& B, const std::vector<std::string>& chain) {
        Rec r;
        r.type = "GRUP";
        Value e = Entry("order", r);
        e.Set("parent", Parent(chain));
        e.Set("records", Value::Int(static_cast<int64_t>(B.children.size())));
        if (!coarse) {
            std::vector<std::string> before, after;
            for (const NodePtr& c : A.children) before.push_back(NodeKey(*c));
            for (const NodePtr& c : B.children) after.push_back(NodeKey(*c));
            e.Set("before", StrList(before));
            e.Set("after", StrList(after));
        }
        Cause(&e, kRecordOps.count(opName) || !hasTargets ? Cls{true, ""} : Cls{false, "children reordered by " + opName});
        Emit(std::move(e));
    }

    void DiffGroup(const Node& A, const Node& B, std::vector<std::string>* chain, bool root = false) {
        if (&A == &B) return;
        std::unordered_set<const Node*> inA, inB;
        for (const NodePtr& c : A.children) inA.insert(c.get());
        for (const NodePtr& c : B.children) inB.insert(c.get());
        std::vector<size_t> ua, ub;
        for (size_t i = 0; i < A.children.size(); ++i)
            if (!inB.count(A.children[i].get())) ua.push_back(i);
        for (size_t j = 0; j < B.children.size(); ++j)
            if (!inA.count(B.children[j].get())) ub.push_back(j);
        std::multimap<std::string, size_t> byKey;
        for (size_t i : ua) byKey.emplace(NodeKey(*A.children[i]), i);
        std::vector<std::pair<size_t, size_t>> pairs;
        std::vector<size_t> unmatchedB;
        std::set<size_t> pairedA;
        for (size_t j : ub) {
            auto it = byKey.find(NodeKey(*B.children[j]));
            if (it != byKey.end()) {
                pairs.emplace_back(it->second, j);
                pairedA.insert(it->second);
                byKey.erase(it);
            } else {
                unmatchedB.push_back(j);
            }
        }
        std::vector<size_t> unmatchedA;
        for (size_t i : ua)
            if (!pairedA.count(i)) unmatchedA.push_back(i);
        // A record whose FormID changed, or a group whose label did (a renumbering), is the node at the same place.
        {
            std::set<size_t> leftB(unmatchedB.begin(), unmatchedB.end());
            std::vector<size_t> restA;
            for (size_t i : unmatchedA) {
                const bool same = i < B.children.size() && leftB.count(i) && A.children[i]->isGroup == B.children[i]->isGroup &&
                                  (!A.children[i]->isGroup || A.children[i]->groupType() == B.children[i]->groupType());
                if (same) {
                    pairs.emplace_back(i, i);
                    leftB.erase(i);
                } else {
                    restA.push_back(i);
                }
            }
            unmatchedA = restA;
            unmatchedB.assign(leftB.begin(), leftB.end());
        }
        std::sort(pairs.begin(), pairs.end(), [](const auto& x, const auto& y) { return x.second < y.second; });
        // the order of the children that are in both lists
        if (A.children.size() > 1) {
            std::unordered_map<const Node*, size_t> posB;
            for (size_t j = 0; j < B.children.size(); ++j) posB[B.children[j].get()] = j;
            std::unordered_map<size_t, size_t> pairOf;
            for (const auto& [i, j] : pairs) pairOf[i] = j;
            std::vector<size_t> seq;
            for (size_t i = 0; i < A.children.size(); ++i) {
                auto it = posB.find(A.children[i].get());
                if (it != posB.end()) {
                    seq.push_back(it->second);
                } else {
                    auto p = pairOf.find(i);
                    if (p != pairOf.end()) seq.push_back(p->second);
                }
            }
            if (!std::is_sorted(seq.begin(), seq.end())) Reordered(A, B, *chain);
        }
        for (const auto& [i, j] : pairs) {
            const Node& a = *A.children[i];
            const Node& b = *B.children[j];
            if (a.isGroup) {
                GroupHeader(a, b, *chain);
                chain->push_back(GroupKey(b));
                DiffGroup(a, b, chain);
                chain->pop_back();
            } else if (root && i == 0 && j == 0) {
                RecordChanged(a, b, true, false);  // the first child of the root is the header
            } else if (coarse) {
                RecordCoarse(a, b);
            } else {
                RecordChanged(a, b, false, false);
            }
        }
        for (size_t i : unmatchedA) NodeEntry(*A.children[i], false, *chain, i);
        for (size_t j : unmatchedB) NodeEntry(*B.children[j], true, *chain, j);
    }

    // ---- a changed record -----------------------------------------------------------------------------------------------

    void HeaderValue(std::vector<Value>* out, const Rec& r, const char* field, const Value& before, const Value& after, const std::string& form) {
        Value e = Entry("value", r);
        e.Set("field", Value::Str(field));
        e.Set("before", before);
        e.Set("after", after);
        Cause(&e, Classify(form, field, "", "", true, r.tes4));
        out->push_back(std::move(e));
    }

    static Value HexValue(uint32_t v) {
        char b[16];
        snprintf(b, sizeof(b), "0x%08X", v);
        return Value::Str(b);
    }

    // The signatures whose subrecords differ (by count or bytes), cheaply: no subrecord diff, no decode.
    static std::vector<std::string> ChangedSigs(const std::vector<SubView>& A, const std::vector<SubView>& B) {
        std::map<std::string, std::vector<const SubView*>> ma, mb;
        for (const SubView& s : A) ma[SigText(s.sig)].push_back(&s);
        for (const SubView& s : B) mb[SigText(s.sig)].push_back(&s);
        std::set<std::string> all;
        for (const auto& [k, v] : ma) all.insert(k);
        for (const auto& [k, v] : mb) all.insert(k);
        std::vector<std::string> out;
        for (const std::string& k : all) {
            const auto& x = ma[k];
            const auto& y = mb[k];
            bool same = x.size() == y.size();
            for (size_t i = 0; same && i < x.size(); ++i) same = SubEq(*x[i], *y[i]);
            if (!same) out.push_back(k);
        }
        return out;
    }

    // Record level (a whole-plugin op): which part of the record changed, and why.
    void RecordCoarse(const Node& a, const Node& b) {
        std::vector<std::string> header;
        if (a.flags() != b.flags()) header.push_back("flags");
        if (a.formId() != b.formId()) header.push_back("formid");
        if (a.U32At(16) != b.U32At(16)) header.push_back("vc_info");
        if (a.formVersion() != b.formVersion()) header.push_back("form_version");
        if (a.U16At(22) != b.U16At(22)) header.push_back("unknown");
        Bytes sa, sb;
        const uint8_t *pa = nullptr, *pb = nullptr;
        size_t na = 0, nb = 0;
        const bool okA = Document::PlainBody(a, &sa, &pa, &na), okB = Document::PlainBody(b, &sb, &pb, &nb);
        std::vector<std::string> subs;
        if (!okA || !okB) {
            subs.push_back("BODY");
        } else if (na != nb || (na && std::memcmp(pa, pb, na) != 0)) {
            ParsedBody PA = ParseBody(pa, na), PB = ParseBody(pb, nb);
            if (PA.issue != BodyIssue::None || PB.issue != BodyIssue::None) subs.push_back("BODY");
            else subs = ChangedSigs(PA.subs, PB.subs);
        }
        if (header.empty() && subs.empty()) return;
        const Rec r = InfoOf(b, cap.mastersAfter, false);
        Value e = Entry("record", r);
        e.Set("change", Value::Str("changed"));
        e.Set("key", Value::Str(NodeKey(b)));
        e.Set("subs", StrList(subs));
        if (!header.empty()) e.Set("header", StrList(header));
        const bool idChanged = a.formId() != b.formId();
        Cls cls;
        if (kRenumberOps.count(opName) && idChanged) cls = {true, ""};
        else if (kRenumberOps.count(opName)) cls = {false, "reference follows the renumbering"};
        else if (kMasterOps.count(opName)) cls = {false, "FormIDs follow the master list"};
        else cls = Classify(r.form, "", subs.empty() ? std::string() : subs[0], "", true, false);
        Cause(&e, cls);
        Emit(std::move(e));
    }

    // A changed record, in detail. valuesOnly: the record moved (its removal and addition have their entries): the changes
    // inside it only.
    void RecordChanged(const Node& a, const Node& b, bool tes4, bool valuesOnly) {
        const Rec r = InfoOf(b, cap.mastersAfter, tes4);
        std::vector<Value> mine;
        std::vector<std::string> sigs;
        bool changed = false;
        if (a.flags() != b.flags()) {
            HeaderValue(&mine, r, "record.flags", HexValue(a.flags()), HexValue(b.flags()), r.form);
            changed = true;
        }
        if (a.formId() != b.formId()) {
            HeaderValue(&mine, r, "record.formid", HexValue(a.formId()), HexValue(b.formId()), r.form);
            changed = true;
        }
        if (a.U32At(16) != b.U32At(16)) {
            HeaderValue(&mine, r, "record.vc_info", HexValue(a.U32At(16)), HexValue(b.U32At(16)), r.form);
            changed = true;
        }
        if (a.formVersion() != b.formVersion()) {
            HeaderValue(&mine, r, "record.form_version", Value::Int(a.formVersion()), Value::Int(b.formVersion()), r.form);
            changed = true;
        }
        if (a.U16At(22) != b.U16At(22)) {
            HeaderValue(&mine, r, "record.unknown", Value::Int(a.U16At(22)), Value::Int(b.U16At(22)), r.form);
            changed = true;
        }
        Bytes sa, sb;
        const uint8_t *pa = nullptr, *pb = nullptr;
        size_t na = 0, nb = 0;
        const bool okA = Document::PlainBody(a, &sa, &pa, &na), okB = Document::PlainBody(b, &sb, &pb, &nb);
        const bool bodyEq = okA && okB && na == nb && (na == 0 || std::memcmp(pa, pb, na) == 0);
        if (!okA || !okB) {
            changed = true;  // a body that will not inflate: the record as a whole is what changed
        } else if (!bodyEq) {
            changed = true;
            ParsedBody PA = ParseBody(pa, na), PB = ParseBody(pb, nb);
            if (PA.issue != BodyIssue::None || PB.issue != BodyIssue::None) {
                Value e = Entry("sub", r);
                e.Set("change", Value::Str("changed"));
                e.Set("sig", Value::Str("BODY"));
                e.Set("field", Value::Str("BODY"));
                e.Set("before_hex", Value::Str(HexOf(pa, na)));
                e.Set("after_hex", Value::Str(HexOf(pb, nb)));
                Cause(&e, Classify(r.form, "BODY", "BODY", "", false, tes4));
                mine.push_back(std::move(e));
                sigs.push_back("BODY");
            } else {
                SubChanges(r, a, b, PA.subs, PB.subs, tes4, &mine, &sigs);
            }
        }
        if (!changed) return;
        if (!tes4 && !valuesOnly) Count(1);
        if (!valuesOnly) {
            Value e = Entry("record", r);
            e.Set("change", Value::Str("changed"));
            e.Set("key", Value::Str(NodeKey(b)));
            e.Set("before_id", Value::Str(tes4 ? std::string("TES4") : Hex8(a.formId())));
            e.Set("subs", StrList(sigs));
            Bytes bytes;
            std::string err;
            if (Document::NodeBytes(a, &bytes, &err)) e.Set("before_hex", Value::Str(HexOf(bytes.data(), bytes.size())));
            if (Document::NodeBytes(b, &bytes, &err)) e.Set("after_sha256", Value::Str(JournalSha256(bytes.data(), bytes.size())));
            // asked when any change inside it is
            Cls cls{false, ""};
            for (const Value& m : mine) {
                const Value* c = m.Find("cause");
                if (c && c->AsString() == "asked") cls.asked = true, cls.why.clear();
                else if (!cls.asked && cls.why.empty()) {
                    const Value* w = m.Find("why");
                    if (w) cls.why = w->AsString();
                }
            }
            if (mine.empty()) cls = Classify(r.form, "", "", "", true, tes4);
            Cause(&e, cls);
            Emit(std::move(e));
        }
        for (Value& m : mine) {
            if (valuesOnly) m.Set("moved", Value::Bool(true));
            Emit(std::move(m));
        }
    }

    void SubChanges(const Rec& r, const Node& a, const Node& b, const std::vector<SubView>& A, const std::vector<SubView>& B, bool tes4, std::vector<Value>* out,
                    std::vector<std::string>* sigs) {
        const std::vector<SubEdit> edits = DiffSubs(A, B);
        if (edits.empty()) return;
        const bool loc = cap.localizedAfter;
        const auto trA = DecodeSubs(SigText(a.sig()), a.formVersion(), cap.localizedBefore, A, cat);
        const auto trB = DecodeSubs(SigText(b.sig()), b.formVersion(), loc, B, cat);
        const std::string rt = SigText(b.sig());
        for (const SubEdit& ed : edits) {
            const SubView& s = ed.kind == SubEdit::Added ? B[ed.b] : A[ed.a];
            const std::string sig = SigText(s.sig);
            if (std::find(sigs->begin(), sigs->end(), sig) == sigs->end()) sigs->push_back(sig);
            const size_t occ = ed.kind == SubEdit::Added ? OccurrenceOf(B, ed.b) : OccurrenceOf(A, ed.a);
            const bool multi = (ed.kind == SubEdit::Added ? CountSig(B, s.sig) : std::max(CountSig(A, s.sig), CountSig(B, s.sig))) > 1;
            const std::string base = multi ? sig + "[" + std::to_string(occ) + "]" : sig;
            Value sub = Entry("sub", r);
            sub.Set("change", Value::Str(ed.kind == SubEdit::Changed ? "changed" : ed.kind == SubEdit::Added ? "added" : "removed"));
            sub.Set("sig", Value::Str(sig));
            sub.Set("field", Value::Str(base));
            sub.Set("occurrence", Value::Int(static_cast<int64_t>(occ)));
            if (ed.kind != SubEdit::Added) sub.Set("index_before", Value::Int(static_cast<int64_t>(ed.a)));
            if (ed.kind != SubEdit::Removed) sub.Set("index_after", Value::Int(static_cast<int64_t>(ed.b)));
            if (ed.kind != SubEdit::Added) sub.Set("before_hex", Value::Str(HexOf(A[ed.a].data, A[ed.a].size)));
            if (ed.kind != SubEdit::Removed) sub.Set("after_hex", Value::Str(HexOf(B[ed.b].data, B[ed.b].size)));
            std::vector<Value> values;
            if (ed.kind == SubEdit::Changed) {
                const Decoded& da = trA[ed.a];
                const Decoded& db = trB[ed.b];
                if (da.decoded && db.decoded) {
                    std::map<std::string, const TraceLeaf*> before, after;
                    for (const TraceLeaf& l : da.leaves) before[l.path] = &l;
                    for (const TraceLeaf& l : db.leaves) after[l.path] = &l;
                    auto one = [&](const std::string& path, const TraceLeaf* x, const TraceLeaf* y) {
                        if (x && y && JsonOf(x->value) == JsonOf(y->value)) return;
                        const TraceLeaf* any = y ? y : x;
                        std::string kind;
                        if (any->pattern) kind = SpecOfPattern(rt, sig, path, any->pattern).kind;
                        if (!any->pattern || IsCountField(rt, sig, path)) kind = "count";
                        const std::string field = FieldText(base, path);
                        Value e = Entry("value", r);
                        e.Set("field", Value::Str(field));
                        e.Set("before", x ? x->value : Value());
                        e.Set("after", y ? y->value : Value());
                        Cause(&e, Classify(r.form, field, sig, kind, false, tes4));
                        values.push_back(std::move(e));
                    };
                    for (const TraceLeaf& l : db.leaves) {
                        auto it = before.find(l.path);
                        one(l.path, it == before.end() ? nullptr : it->second, &l);
                    }
                    for (const TraceLeaf& l : da.leaves)
                        if (!after.count(l.path)) one(l.path, &l, nullptr);
                }
            } else {
                const Decoded& d = ed.kind == SubEdit::Added ? trB[ed.b] : trA[ed.a];
                Value e = Entry("value", r);
                e.Set("field", Value::Str(base));
                Value v = d.decoded ? d.value : Value::Str(HexOf(s.data, s.size));
                e.Set("before", ed.kind == SubEdit::Removed ? v : Value());
                e.Set("after", ed.kind == SubEdit::Added ? v : Value());
                Cause(&e, Classify(r.form, base, sig, IsCountField(rt, sig, d.leaves.size() == 1 ? d.leaves[0].path : std::string("?")) ? "count" : "", false, tes4));
                values.push_back(std::move(e));
            }
            Cls subCls{false, ""};
            if (ed.kind == SubEdit::Changed && !values.empty()) {
                for (const Value& v : values) {
                    if (v.Find("cause")->AsString() == "asked") subCls = {true, ""};
                    else if (!subCls.asked && subCls.why.empty() && v.Find("why")) subCls.why = v.Find("why")->AsString();
                }
            } else {
                subCls = Classify(r.form, base, sig, IsCountField(rt, sig, "") ? "count" : "", false, tes4);
                if (!values.empty()) {
                    const Value* c = values[0].Find("cause");
                    if (c) subCls.asked = c->AsString() == "asked", subCls.why = values[0].Find("why") ? values[0].Find("why")->AsString() : std::string();
                }
            }
            Cause(&sub, subCls);
            out->push_back(std::move(sub));
            for (Value& v : values) out->push_back(std::move(v));
        }
    }

    // ---- strings, masters -----------------------------------------------------------------------------------------------

    void StringChanges() {
        std::set<std::string> langs;
        for (const auto& [l, t] : cap.stringsBefore) langs.insert(l);
        for (const auto& [l, t] : cap.stringsAfter) langs.insert(l);
        static const char* const kTable[3] = {"STRINGS", "DLSTRINGS", "ILSTRINGS"};
        for (const std::string& lang : langs) {
            auto ia = cap.stringsBefore.find(lang), ib = cap.stringsAfter.find(lang);
            const LanguageTables* ta = ia == cap.stringsBefore.end() ? nullptr : ia->second.get();
            const LanguageTables* tb = ib == cap.stringsAfter.end() ? nullptr : ib->second.get();
            if (ta == tb) continue;
            for (int c = 0; c < 3; ++c) {
                std::set<uint32_t> ids;
                if (ta)
                    for (const auto& [id, s] : ta->raw[c]) ids.insert(id);
                if (tb)
                    for (const auto& [id, s] : tb->raw[c]) ids.insert(id);
                for (uint32_t id : ids) {
                    const std::string* x = ta && ta->raw[c].count(id) ? &ta->raw[c].at(id) : nullptr;
                    const std::string* y = tb && tb->raw[c].count(id) ? &tb->raw[c].at(id) : nullptr;
                    if (x && y && *x == *y) continue;
                    auto text = [](const std::string* s) { return s ? Value::Str(TextToUtf8(reinterpret_cast<const uint8_t*>(s->data()), s->size())) : Value(); };
                    Value e = Value::Map();
                    e.Set("kind", Value::Str("string"));
                    e.Set("language", Value::Str(lang));
                    e.Set("table", Value::Str(kTable[c]));
                    e.Set("string_id", Value::Str(Hex8(id)));
                    e.Set("before", text(x));
                    e.Set("after", text(y));
                    e.Set("restorable", Value::Bool(false));
                    Cause(&e, hasTargets ? Cls{false, "string table entry of a changed text field"} : Cls{true, ""});
                    Emit(std::move(e));
                }
            }
        }
    }

    void MastersChange() {
        if (cap.mastersBefore == cap.mastersAfter) return;
        Value e = Value::Map();
        e.Set("kind", Value::Str("masters"));
        e.Set("form", Value::Str("TES4"));
        e.Set("type", Value::Str("TES4"));
        e.Set("before", StrList(cap.mastersBefore));
        e.Set("after", StrList(cap.mastersAfter));
        Cause(&e, kMasterOps.count(opName) || opName == "set-header" || opName == "restore" ? Cls{true, ""} : Cls{false, "master list changed by " + opName});
        Emit(std::move(e));
    }

    void Run() {
        const Node& A = *cap.before;
        const Node& B = *cap.after;
        if (&A != &B) {
            MastersChange();
            std::vector<std::string> chain;
            DiffGroup(A, B, &chain, true);
            // a record that left one group and came into another: what changed inside it
            if (!coarse) {
                for (const auto& [id, gone] : removedRecs) {
                    auto it = addedRecs.find(id);
                    if (it != addedRecs.end() && gone != it->second) RecordChanged(*gone, *it->second, false, true);
                }
            }
        }
        StringChanges();
    }
};

}  // namespace

// ---- groups ---------------------------------------------------------------------------------------------------------------

namespace {

std::string FileNameOf(const std::wstring& p) { return Utf8Of(std::filesystem::path(p).filename().wstring()); }

// A restore op carries the bytes it puts back: the entries of its group have them as well, so the header keeps their size only.
void ElideHex(Value* v) {
    if (v->kind() == Value::Kind::List) {
        for (Value& x : v->Items()) ElideHex(&x);
    } else if (v->kind() == Value::Kind::Map) {
        Value m = Value::Map();
        for (const auto& [k, x] : v->Members()) {
            Value y = x;
            if (k == "hex" && y.IsString() && y.AsString().size() > 64) y = Value::Str("(" + std::to_string(y.AsString().size() / 2) + " bytes)");
            else ElideHex(&y);
            m.Set(k, y);
        }
        *v = m;
    }
}

// The snapshot of the file as it was before an op: [u64 size][zlib stream] in <journal>\blobs\<op_id>.zlib.
bool MakeSnapshot(const Editor& ed, const JournalCapture& cap, const std::string& opId, JournalGroup* g, std::string* why) {
    const Document& doc = ed.document();
    const std::wstring folder = JournalFolder();
    if (folder.empty()) {
        *why = "no journal folder";
        return false;
    }
    std::error_code ec;
    const std::filesystem::path blobs = std::filesystem::path(folder) / L"blobs";
    std::filesystem::create_directories(blobs, ec);
    const std::filesystem::path file = blobs / WideOf(opId + ".zlib");
    Bytes own;
    const uint8_t* data = doc.input();
    size_t size = doc.inputSize();
    if (cap.before != ed.OriginalRoot()) {
        std::string err;
        if (!doc.SerializeRoot(*cap.before, &own, &err)) {
            *why = "cannot write the file as it was before the op: " + err;
            return false;
        }
        data = own.data();
        size = own.size();
    }
    Bytes z;
    if (!ZlibDeflateWith(data, size, &z, 1, 8, 0)) {
        *why = "cannot compress the snapshot";
        return false;
    }
    Bytes out;
    const uint64_t n = size;
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<uint8_t>(n >> (8 * i)));
    out.insert(out.end(), z.begin(), z.end());
    HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        *why = "cannot write " + Utf8Of(file.wstring());
        return false;
    }
    size_t at = 0;
    bool ok = true;
    while (at < out.size() && ok) {
        DWORD wrote = 0;
        ok = WriteFile(h, out.data() + at, static_cast<DWORD>(std::min<size_t>(out.size() - at, 1u << 24)), &wrote, nullptr) && wrote;
        at += wrote;
    }
    ok = ok && FlushFileBuffers(h);
    CloseHandle(h);
    if (!ok) {
        DeleteFileW(file.c_str());
        *why = "cannot write " + Utf8Of(file.wstring());
        return false;
    }
    g->body->blob = file.wstring();
    g->header.Set("snapshot", Value::Str("blobs/" + opId + ".zlib"));
    g->header.Set("snapshot_sha256", Value::Str(JournalSha256(data, size)));
    g->header.Set("snapshot_bytes", Value::Int(static_cast<int64_t>(size)));
    return true;
}

}  // namespace

std::vector<JournalGroup> BuildJournalGroups(const Editor& ed, const JournalSaveInfo& info, std::string* warning) {
    std::vector<JournalGroup> out;
    const std::vector<const JournalCapture*> pending = ed.JournalPending();
    if (pending.empty()) return out;
    const JournalSettings& cfg = JournalConfig();
    const Document& doc = ed.document();
    const std::string inputSha = info.inputSha.empty() ? JournalSha256(doc.input(), doc.inputSize()) : info.inputSha;
    const std::string self = doc.name();
    size_t seq = 0;
    for (const JournalCapture* cap : pending) {
        JournalGroup g;
        g.opId = cap->opId.empty() ? JournalNewId() : cap->opId;
        size_t asked = 0, ripple = 0, entries = 0;
        bool coarse = false;
        {
            JournalGroup g1;
            g1.opId = g.opId;
            bool tooBig = false;
            try {
                Builder b(*cap, *ed.editData().catalog, self, g1, false);
                b.Run();
                asked = b.asked, ripple = b.ripple, entries = b.entries;
            } catch (const TooBig&) {
                tooBig = true;
            }
            if (!tooBig) {
                g.body = g1.body;
            } else {
                coarse = true;
                JournalGroup g2;
                g2.opId = g.opId;
                Builder b(*cap, *ed.editData().catalog, self, g2, true);
                b.Run();
                asked = b.asked, ripple = b.ripple, entries = b.entries;
                g.body = g2.body;
            }
        }
        Value h = Value::Map();
        h.Set("line", Value::Str("op"));
        h.Set("op_id", Value::Str(g.opId));
        h.Set("status", Value::Str("saved"));
        h.Set("batch", Value::Str(JournalBatchId()));
        h.Set("seq", Value::Int(static_cast<int64_t>(++seq)));
        h.Set("time", Value::Str(IsoUtcNow(false)));
        h.Set("skqe_w", Value::Str(cfg.version));
        h.Set("commit", Value::Str(cfg.commit));
        h.Set("how", Value::Str(info.how));
        const Value* name = cap->op.Find("op");
        h.Set("op_name", Value::Str(name && name->IsString() ? name->AsString() : std::string()));
        {
            Value opCopy = cap->op;
            if (name && name->IsString() && name->AsString() == "restore") ElideHex(&opCopy);
            h.Set("op", opCopy);
        }
        h.Set("plugin", Value::Str(self));
        h.Set("input", Value::Str(AbsolutePath(info.input)));
        h.Set("input_sha256", Value::Str(inputSha));
        h.Set("output", Value::Str(AbsolutePath(info.output)));
        h.Set("output_name", Value::Str(FileNameOf(info.output)));
        h.Set("output_sha256", Value::Str(info.outputSha));
        h.Set("entries", Value::Int(static_cast<int64_t>(entries)));
        h.Set("asked", Value::Int(static_cast<int64_t>(asked)));
        h.Set("ripple", Value::Int(static_cast<int64_t>(ripple)));
        if (coarse) h.Set("mode", Value::Str("records"));
        Value w = Value::List();
        for (const std::string& s : cap->warnings) w.Items().push_back(Value::Str(s));
        h.Set("warnings", w);
        g.header = std::move(h);
        if (coarse) {
            std::string why;
            if (!MakeSnapshot(ed, *cap, g.opId, &g, &why)) {
                g.header.Set("snapshot_error", Value::Str(why));
                if (warning) *warning += (warning->empty() ? "" : "; ") + std::string("op ") + g.opId + ": no snapshot for its rollback (" + why + ")";
            }
        }
        out.push_back(std::move(g));
    }
    return out;
}

void SetJournalOutput(JournalGroup* g, const std::wstring& output) {
    g->header.Set("output", Value::Str(AbsolutePath(output)));
    g->header.Set("output_name", Value::Str(FileNameOf(output)));
}

namespace {

// A file's folder, made if need be.
bool MakeFolder(const std::filesystem::path& p) {
    std::error_code ec;
    std::filesystem::create_directories(p, ec);
    return std::filesystem::is_directory(p, ec);
}

// The month's file for a group (by its UTC time).
std::wstring MonthFile(const std::wstring& folder, const std::string& time) {
    const std::string month = time.size() >= 7 ? time.substr(0, 7) : std::string("0000-00");
    return (std::filesystem::path(folder) / WideOf("journal-" + month + ".jsonl")).wstring();
}

std::string LastError(const char* what) { return std::string(what) + " (error " + std::to_string(GetLastError()) + ")"; }

bool WriteAll(HANDLE f, const char* p, size_t n) {
    size_t at = 0;
    while (at < n) {
        DWORD wrote = 0;
        if (!WriteFile(f, p + at, static_cast<DWORD>(std::min<size_t>(n - at, 1u << 24)), &wrote, nullptr) || !wrote) return false;
        at += wrote;
    }
    return true;
}

}  // namespace

std::string WriteJournalGroups(const std::vector<JournalGroup>& groups) {
    if (groups.empty()) return {};
    auto notWritten = [&](size_t from, const std::string& why) {
        std::string ids;
        for (size_t i = from; i < groups.size(); ++i) ids += (ids.empty() ? "" : ", ") + groups[i].opId;
        return why + "; not in the journal: op " + ids;
    };
    const std::wstring folder = JournalFolder();
    if (folder.empty()) return notWritten(0, "the journal was not written: no journal folder (give --journal, or set SKQE_W_JOURNAL or LOCALAPPDATA)");
    if (InGameFolder(folder)) return notWritten(0, std::string("the journal was not written: ") + kGameFolderRefusal);
    if (!MakeFolder(folder)) return notWritten(0, "the journal was not written: cannot make the folder " + Utf8Of(folder));
    // One lock for the folder: a group is appended whole, never between the lines of another's.
    HANDLE lock = CreateFileW((std::filesystem::path(folder) / L"journal.lock").c_str(), GENERIC_READ | GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (lock == INVALID_HANDLE_VALUE) return notWritten(0, "the journal was not written: " + LastError("cannot open its lock file"));
    std::string problem;
    size_t done = 0;
    for (; done < groups.size(); ++done) {
        const JournalGroup& g = groups[done];
        JournalSpool& body = *g.body;
        body.Close();
        Value header = g.header;
        std::string head;
        WriteJson(header, &head);
        head.push_back('\n');
        Value endLine = Value::Map();
        endLine.Set("line", Value::Str("end"));
        endLine.Set("op_id", Value::Str(g.opId));
        endLine.Set("entries", Value::Int(static_cast<int64_t>(body.count)));
        std::string tail;
        WriteJson(endLine, &tail);
        tail.push_back('\n');
        OVERLAPPED ov{};
        bool locked = false;
        for (int tries = 0; tries < 3000 && !locked; ++tries) {
            locked = LockFileEx(lock, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &ov) != 0;
            if (!locked) Sleep(10);
        }
        if (!locked) {
            problem = "the journal was not written: the journal is locked by another process";
            break;
        }
        const Value* t = g.header.Find("time");
        const std::wstring file = MonthFile(folder, t ? t->AsString() : std::string());
        HANDLE f = CreateFileW(file.c_str(), FILE_APPEND_DATA | GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) {
            problem = "the journal was not written: " + LastError(("cannot open " + Utf8Of(file)).c_str());
        } else {
            // A file that does not end with a newline (a write that was cut short) gets one first: the torn line stays one bad
            // line and does not take this group's header with it.
            LARGE_INTEGER size{};
            std::string prefix;
            if (GetFileSizeEx(f, &size) && size.QuadPart > 0) {
                LARGE_INTEGER at;
                at.QuadPart = size.QuadPart - 1;
                char last = '\n';
                DWORD got = 0;
                if (SetFilePointerEx(f, at, nullptr, FILE_BEGIN) && ReadFile(f, &last, 1, &got, nullptr) && got == 1 && last != '\n') prefix = "\n";
            }
            bool ok = true;
            if (body.file.empty()) {
                // small: header, entries and commit line are one buffer
                std::string text = prefix + head + body.mem + tail;
                ok = WriteAll(f, text.data(), text.size());
            } else {
                const std::string first = prefix + head;
                ok = WriteAll(f, first.data(), first.size());
                HANDLE in = CreateFileW(body.file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
                if (in == INVALID_HANDLE_VALUE) {
                    ok = false;
                } else {
                    std::vector<char> buf(1 << 22);
                    for (;;) {
                        DWORD got = 0;
                        if (!ReadFile(in, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr)) {
                            ok = false;
                            break;
                        }
                        if (!got) break;
                        if (!WriteAll(f, buf.data(), got)) {
                            ok = false;
                            break;
                        }
                    }
                    CloseHandle(in);
                }
                ok = ok && WriteAll(f, tail.data(), tail.size());
            }
            if (!ok) problem = "the journal was not written completely: " + LastError(("cannot write " + Utf8Of(file)).c_str());
            else if (!FlushFileBuffers(f)) problem = "the journal was written but not flushed: " + LastError(("cannot flush " + Utf8Of(file)).c_str());
            CloseHandle(f);
        }
        UnlockFileEx(lock, 0, 1, 0, &ov);
        if (!problem.empty()) break;
        body.keep = true;  // written: the snapshot stays
    }
    CloseHandle(lock);
    return problem.empty() ? std::string() : notWritten(done, problem);
}

std::string JournalRefused(const JournalRefusal& r) {
    if (!JournalConfig().enabled) return {};
    try {
        const JournalSettings& cfg = JournalConfig();
        JournalGroup g;
        g.opId = JournalNewId();
        Value h = Value::Map();
        h.Set("line", Value::Str("op"));
        h.Set("op_id", Value::Str(g.opId));
        h.Set("status", Value::Str(r.status));
        h.Set("batch", Value::Str(JournalBatchId()));
        h.Set("seq", Value::Int(static_cast<int64_t>(r.seq ? r.seq : 1)));
        if (r.batchSize) h.Set("batch_size", Value::Int(static_cast<int64_t>(r.batchSize)));
        h.Set("time", Value::Str(IsoUtcNow(false)));
        h.Set("skqe_w", Value::Str(cfg.version));
        h.Set("commit", Value::Str(cfg.commit));
        h.Set("how", Value::Str(r.how));
        if (r.dryRun) h.Set("dry_run", Value::Bool(true));
        Value op = r.op;
        if (r.status == "save_refused") {
            op = Value::Map();
            op.Set("op", Value::Str("save"));
            if (!r.intendedOutput.empty()) op.Set("output", Value::Str(AbsolutePath(r.intendedOutput)));
        }
        const Value* name = op.Find("op");
        const std::string opName = name && name->IsString() ? name->AsString() : std::string();
        h.Set("op_name", Value::Str(opName));
        if (opName == "restore") ElideHex(&op);
        h.Set("op", op);
        h.Set("code", Value::Str(r.code));
        h.Set("message", Value::Str(r.message));
        std::string plugin, sha;
        if (r.editor) {
            plugin = r.editor->document().name();
            sha = JournalSha256(r.editor->document().input(), r.editor->document().inputSize());
        }
        if (plugin.empty()) plugin = FileNameOf(r.input);
        if (sha.empty()) FileSha256(r.input, &sha);
        h.Set("plugin", Value::Str(plugin));
        h.Set("input", Value::Str(AbsolutePath(r.input)));
        h.Set("input_sha256", Value::Str(sha));
        Value ns = Value::List();
        for (const Value& o : r.notSaved) {
            Value copy = o;
            const Value* n = copy.Find("op");
            if (n && n->IsString() && n->AsString() == "restore") ElideHex(&copy);
            ns.Items().push_back(std::move(copy));
        }
        h.Set("not_saved", ns);
        h.Set("entries", Value::Int(0));
        h.Set("asked", Value::Int(0));
        h.Set("ripple", Value::Int(0));
        h.Set("warnings", Value::List());
        g.header = std::move(h);
        return WriteJournalGroups({std::move(g)});
    } catch (const std::exception& ex) {
        return std::string("the journal was not written: ") + ex.what();
    }
}

std::string JournalSaved(Editor& ed, const JournalSaveInfo& infoIn, std::vector<JournalGroup>* defer, std::vector<std::string>* opIds) {
    if (!JournalConfig().enabled) {
        ed.MarkJournaled();
        return {};
    }
    JournalSaveInfo info = infoIn;
    if (info.outputSha.empty()) FileSha256(info.output, &info.outputSha);
    std::vector<JournalGroup> groups;
    std::string warning;
    try {
        groups = BuildJournalGroups(ed, info, &warning);
    } catch (const std::exception& ex) {
        return std::string("the journal was not written: ") + ex.what();
    }
    ed.MarkJournaled();
    if (opIds)
        for (const JournalGroup& g : groups) opIds->push_back(g.opId);
    if (defer) {
        for (JournalGroup& g : groups) defer->push_back(std::move(g));
        return warning;
    }
    const std::string w = WriteJournalGroups(groups);
    return w.empty() ? warning : (warning.empty() ? w : w + "; " + warning);
}

}  // namespace skqe::edit
