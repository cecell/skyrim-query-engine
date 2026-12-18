#include "patch_decisions.h"
#include "side_files.h"

#include "platform/platform.h"
#include "platform/sqlite_open.h"
#include "platform/fs.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <stdexcept>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include "bash_tags.h"
#include "plugin_skip.h"
#include "record_diff.h"
#include "sqlite3.h"

namespace skqe::decisions {

namespace fs = std::filesystem;
using recdiff::Dump;
using recdiff::Pick;
using recdiff::SameValue;
using recdiff::SameValues;
using recdiff::SigMap;

namespace {

std::string Lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::wstring LowerW(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}
bool IEquals(const std::string& a, const std::string& b) { return Lower(a) == Lower(b); }

std::wstring Widen1252(const std::string& s) {
    return platform::From1252(s);
}
std::string Narrow(const std::wstring& w) {
    return platform::ToUtf8(w);
}

bool FileExists(const std::wstring& p) { return platform::IsFile(p); }

bool SameBytes(const std::wstring& a, const std::wstring& b) {
    std::error_code ec;
    const auto sa = skqe::pfs::file_size(a, ec);
    if (ec) return false;
    const auto sb = skqe::pfs::file_size(b, ec);
    if (ec || sa != sb) return false;
    std::ifstream fa(skqe::platform::ResolveCase(a), std::ios::binary), fb(skqe::platform::ResolveCase(b), std::ios::binary);
    if (!fa || !fb) return false;
    std::vector<char> x(1 << 20), y(1 << 20);
    while (fa && fb) {
        fa.read(x.data(), static_cast<std::streamsize>(x.size()));
        fb.read(y.data(), static_cast<std::streamsize>(y.size()));
        if (fa.gcount() != fb.gcount() || memcmp(x.data(), y.data(), static_cast<size_t>(fa.gcount())) != 0) return false;
        if (fa.gcount() == 0) break;
    }
    return true;
}

const std::set<std::string>& RefTypes() {
    static const std::set<std::string> s = {"REFR", "ACHR", "PGRE", "PMIS", "PBEA", "PFLA", "PCON", "PBAR", "PARW", "PHZD"};
    return s;
}

uint64_t Fnv1a(const std::string& s) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : s) h = (h ^ c) * 1099511628211ull;
    return h;
}

std::string JsonOf(const Value& v) {
    std::string s;
    WriteJson(v, &s);
    return s;
}

// A value's text: the one value, several values as a list, "(absent)" for none.
std::string TextOfValues(const std::vector<Value>& v) {
    if (v.empty()) return "(absent)";
    if (v.size() == 1) return Dump(v[0]);
    return Dump(Value::List(v));
}

bool IsHexBlock(const std::string& s) {
    if (s.size() < 16 || (s.size() & 1)) return false;
    for (unsigned char c : s)
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'))) return false;
    return true;
}

bool IsNumber(const Value& v) { return v.kind() == Value::Kind::Int || v.kind() == Value::Kind::Float || v.kind() == Value::Kind::Bool; }

bool NumericList(const Value& v) {
    if (v.kind() != Value::Kind::List || v.Items().empty()) return false;
    for (const auto& i : v.Items())
        if (!IsNumber(i)) return false;
    return true;
}

bool FlagsPath(const std::string& path) {
    if (path == recdiff::kHeaderFlags) return true;
    const size_t dot = path.rfind('.');
    if (dot == std::string::npos) return false;
    return Lower(path.substr(dot + 1)).find("flags") != std::string::npos;
}

// Cuts a text at max bytes (not inside a UTF-8 character) and marks the cut.
std::string Cut(const std::string& s, size_t max) {
    if (s.size() <= max) return s;
    size_t n = max;
    while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
    return s.substr(0, n) + "...";
}

bool IsFormIdStr(const std::string& s) {
    const size_t c = s.rfind(':');
    if (c == std::string::npos || c == 0 || s.size() != c + 7) return false;
    for (size_t i = c + 1; i < s.size(); ++i)
        if (!std::isxdigit(static_cast<unsigned char>(s[i]))) return false;
    return true;
}

// A text the plugin's string tables could not give (a localized string that was not read).
bool HasUnknown(const Value& v) {
    switch (v.kind()) {
        case Value::Kind::String: return v.AsString().rfind("[LSTRING:0x", 0) == 0;
        case Value::Kind::List:
            for (const auto& i : v.Items())
                if (HasUnknown(i)) return true;
            return false;
        case Value::Kind::Map:
            for (const auto& m : v.Members())
                if (HasUnknown(m.second)) return true;
            return false;
        default: return false;
    }
}

// An array of elements to compare position by position: a list of numbers, repeated values, or a block of bytes (hex text).
struct ElemView {
    const std::vector<Value>* items = nullptr;
    const std::string* hex = nullptr;
    size_t size() const { return items ? items->size() : hex ? hex->size() / 2 : 0; }
};
bool ElemEq(const ElemView& a, size_t i, const ElemView& b, size_t j) {
    if (a.hex) return a.hex->compare(2 * i, 2, *b.hex, 2 * j, 2) == 0;
    return SameValue((*a.items)[i], (*b.items)[j]);
}

// A list field's entries as a multiset: the entry texts in order, and how many times each text occurs. Each occurrence of a repeated
// subrecord is one entry, and so is a single occurrence that is a value of several parts (an inventory entry [item, count]); only an
// array of FormIDs (KWDA) is taken apart into its items.
using Counts = std::unordered_map<std::string, int>;
struct EntryList {
    std::vector<Value> items;
    std::vector<std::string> dumps;
    Counts count;
    size_t total = 0;
};
EntryList EntriesOf(const std::vector<Value>& v) {
    EntryList e;
    if (v.size() == 1 && v[0].kind() == Value::Kind::List) {
        bool ids = true;
        for (const auto& i : v[0].Items()) ids = ids && i.IsString() && IsFormIdStr(i.AsString());
        if (ids) e.items = v[0].Items();  // an array of FormIDs, or an empty array
        else e.items = v;
    } else {
        e.items = v;
    }
    e.dumps.reserve(e.items.size());
    for (const auto& i : e.items) {
        e.dumps.push_back(Dump(i));
        ++e.count[e.dumps.back()];
    }
    e.total = e.dumps.size();
    return e;
}
int CountOf(const Counts& c, const std::string& d) {
    auto it = c.find(d);
    return it == c.end() ? 0 : it->second;
}

struct CopyInfo {
    std::string name;
    bool beth = false;
    size_t master = 0;  // index in the plugin's master list
    const Plugin* pl = nullptr;
    const Record* rec = nullptr;
};

// A field is a list when some source holds it more than once, or once as an array of FormIDs or of structures. A lone tuple of mixed
// values (an inventory entry [item, count]) is one value, unless the subrecord repeats (the caller says so).
bool IsListLikeValues(const std::vector<std::vector<Value>>& vals) {
    for (const auto& v : vals) {
        if (v.size() > 1) return true;
        if (v.size() != 1 || v[0].kind() != Value::Kind::List || NumericList(v[0])) continue;
        bool maps = true, ids = true;
        for (const auto& i : v[0].Items()) {
            maps = maps && i.kind() == Value::Kind::Map;
            ids = ids && i.IsString() && IsFormIdStr(i.AsString());
        }
        if (maps || ids) return true;  // (an empty array is both)
    }
    return false;
}

bool IsOwn(const std::string& cls) {
    return cls == "new_value" || cls == "added" || cls == "removed" || cls == "new_entries" || cls == "removed_entries" || cls == "merged_plus_new" ||
           cls == "reordered";
}
// A row the record class and the rule statistics leave out.
bool IsDerived(const std::string& cls) { return cls == "count_of_list" || cls == "unknown_text" || cls == "unused_field"; }

// A field the catalog names unused (padding: its last part starts with "unused"); a resave rewrites it, nobody decides it.
bool IsUnusedPath(const std::string& path) {
    size_t b = path.find_last_of(".@");
    b = b == std::string::npos ? 0 : b + 1;
    return path.compare(b, 6, "unused") == 0;
}

// The subrecords that hold the length of a list.
bool KnownCountSig(const std::string& sig) { return sig == "LLCT" || sig == "KSIZ" || sig == "COCT" || sig == "SPCT" || sig == "PRKZ"; }

// How many entries a subrecord holds in a record: its occurrences, or the items of one array of FormIDs.
size_t EntryCount(const SigMap& m, const std::string& sig) {
    auto it = m.find(sig);
    if (it == m.end()) return 0;
    return EntriesOf(it->second).items.size();
}

// Judges the fields of one record: the patch's SigMap and each copy's. Copies are in load order; the patch is the last map.
class RecordJudge {
public:
    // `multi` says whether a subrecord repeats (the catalog's word); `order` gives the patch record's subrecords in file order.
    RecordJudge(const Options& opt, const std::vector<CopyInfo>& copies, const std::vector<const SigMap*>& maps, int vanilla, int defining, int base,
                std::function<bool(const std::string&)> multi, std::function<const std::vector<std::string>&()> order)
        : opt_(opt), copies_(copies), maps_(maps), n_(static_cast<int>(copies.size())), V_(vanilla), D_(defining), B_(base), multi_(std::move(multi)),
          order_(std::move(order)) {}

    // False when the patch and every copy agree on the field (nothing was decided: no row).
    bool Judge(const std::string& path, bool multi, FieldRow* out) const {
        const int n = n_, P = n_, W = n_ - 1;
        const bool whole = path.find_first_of(".[@") == std::string::npos;
        std::vector<std::vector<Value>> vals(static_cast<size_t>(n) + 1);
        for (int s = 0; s <= n; ++s) {
            vals[s] = Pick(*maps_[s], path);
            if (whole) bashtags::SortIfSetLike(path, &vals[s]);  // the order of a set-like list is no change
        }
        // Equal values are one group (the comparison is the diff's: floats within 2 ULP are the same).
        std::vector<int> g(static_cast<size_t>(n) + 1, -1);
        std::vector<int> reps;
        for (int s = 0; s <= n; ++s) {
            for (size_t k = 0; k < reps.size() && g[s] < 0; ++k)
                if (SameValues(vals[s], vals[reps[k]])) g[s] = static_cast<int>(k);
            if (g[s] < 0) {
                g[s] = static_cast<int>(reps.size());
                reps.push_back(s);
            }
        }
        if (reps.size() == 1) return false;
        bool unknown = false;
        for (const auto& v : vals)
            for (const auto& x : v) unknown = unknown || HasUnknown(x);

        std::vector<std::string> gtext(reps.size());
        std::vector<char> gdone(reps.size(), 0);
        auto text = [&](int grp) -> const std::string& {
            if (!gdone[grp]) gtext[grp] = TextOfValues(vals[reps[grp]]), gdone[grp] = 1;
            return gtext[grp];
        };

        FieldRow row;
        row.field = path;
        {
            // Only the copies from the base on are edits; the ones before it (a Bethesda copy a later Bethesda copy replaced) are history.
            std::set<int> d;
            for (int i = B_; i < n; ++i) d.insert(g[i]);
            row.nDistinct = static_cast<int>(d.size());
            row.conflict = d.size() > 1;
        }
        // Contested: a copy other than the winner changed the field from the base and the winner does not hold its value.
        for (int i = B_ + 1; i < n - 1; ++i)
            if (g[i] != g[B_] && g[i] != g[W]) row.contested = true;

        auto fillValues = [&]() {
            const size_t mx = opt_.maxValueBytes;
            const std::string& pt = text(g[P]);
            row.valueLen = pt.size();
            row.valueHash = Fnv1a(pt);
            row.patch = Cut(pt, mx);
            row.winner = Cut(text(g[W]), mx);
            if (V_ >= 0) row.vanilla = Cut(text(g[V_]), mx);
            if (D_ >= 0) row.defining = Cut(text(g[D_]), mx);
            Value mj = Value::Map();
            for (int i = 0; i < n; ++i) {
                std::string label;
                if (g[i] == g[W]) label = "=winner";
                else if (V_ >= 0 && g[i] == g[V_]) label = "=vanilla";
                else if (D_ >= 0 && g[i] == g[D_]) label = "=defining";
                else if (g[i] == g[P]) label = "=patch";
                else label = Cut(text(g[i]), mx);
                mj.Set(copies_[i].name, Value::Str(label));
            }
            row.mastersJson = JsonOf(mj);
        };

        // Unread text and derived counts are not judged.
        if (unknown) {
            row.cls = "unknown_text";
            fillValues();
            *out = std::move(row);
            return true;
        }
        if (IsUnusedPath(path)) {
            row.cls = "unused_field";
            fillValues();
            *out = std::move(row);
            return true;
        }
        if (whole && IsCountOfList(path, vals)) {
            row.cls = "count_of_list";
            fillValues();
            *out = std::move(row);
            return true;
        }

        // The candidate rules. The copies that count are the ones after the base copy in load order.
        row.rWinner = g[P] == g[W];
        row.rBase = g[P] == g[B_];
        int lc = B_;
        for (int i = n - 1; i > B_; --i)
            if (g[i] != g[B_]) {
                lc = i;
                break;
            }
        row.rLastChange = g[P] == g[lc];
        row.rMerge = row.rLastChange;

        const bool listLike = whole && (multi || IsListLike(vals));
        std::vector<EntryList> ent;
        auto entries = [&]() -> std::vector<EntryList>& {
            if (ent.empty()) {
                ent.reserve(static_cast<size_t>(n) + 1);
                for (int s = 0; s <= n; ++s) ent.push_back(EntriesOf(vals[s]));
            }
            return ent;
        };
        const bool flagsField = FlagsPath(path) && AllSingleInt(vals);
        if (listLike) {
            std::vector<EntryList>& all = entries();
            row.rMerge = ExpectedMerge(all) == all[P].count;
        } else if (flagsField) {
            uint64_t b = static_cast<uint64_t>(vals[B_][0].AsInt()), setAny = 0, clearAny = 0;
            for (int i = B_ + 1; i < n; ++i) {
                const uint64_t c = static_cast<uint64_t>(vals[i][0].AsInt());
                setAny |= c & ~b;
                clearAny |= b & ~c;
            }
            row.rMerge = static_cast<uint64_t>(vals[P][0].AsInt()) == ((b | setAny) & ~clearAny);
        }

        // The class. A copy is a source only when its value differs from the base's: a patch that goes back to the base value reverted.
        if (g[P] == g[W]) {
            row.cls = "kept_winner";
            row.source = copies_[W].name;
            row.sources = {row.source};
        } else if (g[P] == g[B_]) {
            row.cls = V_ >= 0 ? "reverted_vanilla" : "kept_defining";
            row.source = copies_[B_].name;
            row.sources = {row.source};
        } else {
            int took = -1;
            for (int i = n - 2; i >= 0 && took < 0; --i)
                if (!copies_[i].beth && g[i] == g[P]) took = i;
            int beth = -1;
            for (int i = n - 1; i >= 0 && beth < 0 && took < 0; --i)
                if (copies_[i].beth && g[i] == g[P]) beth = i;
            if (took >= 0) {
                row.cls = "took_master";
                row.source = copies_[took].name;
                row.sources = {row.source};
            } else if (beth >= 0) {
                row.cls = "took_bethesda";
                row.source = copies_[beth].name;
                row.sources = {row.source};
            } else {
                Structural(whole, listLike, flagsField, vals, entries, &row);
            }
        }
        fillValues();
        *out = std::move(row);
        return true;
    }

private:
    static bool AllSingleInt(const std::vector<std::vector<Value>>& vals) {
        for (const auto& v : vals)
            if (v.size() != 1 || v[0].kind() != Value::Kind::Int) return false;
        return true;
    }
    static bool IsListLike(const std::vector<std::vector<Value>>& vals) { return IsListLikeValues(vals); }

    // A number that is the length of a list in the same record: the known count subrecords, or a whole-subrecord number that is the entry
    // count of the list that follows it in the record (a repeated subrecord, or an array of FormIDs, with two or more entries in some copy)
    // in the patch and in every copy, the count varying between them. An optional single value that happens to be 0 or 1 is no count.
    bool IsCountOfList(const std::string& path, const std::vector<std::vector<Value>>& vals) const {
        if (path.size() != 4 || !AllSingleInt(vals)) return false;
        if (KnownCountSig(path)) return true;
        const std::vector<std::string>& order = order_();
        size_t at = 0;
        while (at < order.size() && order[at] != path) ++at;
        if (at + 1 >= order.size()) return false;
        const std::string& list = order[at + 1];
        if (list[0] == '<') return false;
        bool shape = multi_(list);
        size_t most = 0;
        for (const SigMap* m : maps_) {
            most = std::max(most, EntryCount(*m, list));
            auto it = m->find(list);
            if (!shape && it != m->end() && it->second.size() == 1 && it->second[0].kind() == Value::Kind::List && !it->second[0].Items().empty()) {
                bool ids = true;
                for (const auto& i : it->second[0].Items()) ids = ids && i.IsString() && IsFormIdStr(i.AsString());
                shape = ids;
            }
        }
        if (!shape || most < 2) return false;
        bool varies = false;
        size_t first = 0;
        for (size_t s = 0; s < maps_.size(); ++s) {
            const size_t c = EntryCount(*maps_[s], list);
            if (static_cast<int64_t>(c) != vals[s][0].AsInt()) return false;
            if (s == 0) first = c;
            else if (c != first) varies = true;
        }
        return varies;
    }

    // The multiset a merge of the copies after the base copy gives: base entries minus those a copy removed, plus those a copy added.
    Counts ExpectedMerge(const std::vector<EntryList>& ent) const {
        const EntryList& B = ent[B_];
        Counts rem, add;
        for (int i = B_ + 1; i < n_; ++i) {
            for (const auto& e : B.count) {
                const int c = CountOf(ent[i].count, e.first);
                if (e.second > c) rem[e.first] = std::max(rem[e.first], e.second - c);
            }
            for (const auto& e : ent[i].count) {
                const int b = CountOf(B.count, e.first);
                if (e.second > b) add[e.first] = std::max(add[e.first], e.second - b);
            }
        }
        Counts r;
        for (const auto& e : B.count) {
            const int v = std::max(0, e.second - CountOf(rem, e.first)) + CountOf(add, e.first);
            if (v > 0) r[e.first] = v;
        }
        for (const auto& e : add)
            if (!B.count.count(e.first)) r[e.first] = e.second;
        return r;
    }

    template <class EntriesFn>
    void Structural(bool whole, bool listLike, bool flagsField, const std::vector<std::vector<Value>>& vals, EntriesFn& entries, FieldRow* row) const {
        const int n = n_, P = n_;
        const int bi = B_;
        auto name = [&](int i) { return copies_[i].name; };
        auto finish = [&](const std::string& cls, const std::vector<std::string>& sources, const Value* detail) {
            row->cls = cls;
            row->sources = sources;
            row->source.clear();
            for (size_t i = 0; i < sources.size(); ++i) row->source += (i ? "+" : "") + sources[i];
            if (detail) row->detailJson = JsonOf(*detail);
        };
        bool anyCopy = false;
        for (int i = 0; i < n; ++i) anyCopy = anyCopy || !vals[i].empty();

        // Arrays compared position by position. Positions where every source agrees say nothing; at the others an element equal to the
        // base's is the base's, else the last copy with the element supplied it. Two or more suppliers (the base counts) make a merge.
        {
            std::vector<ElemView> views(static_cast<size_t>(n) + 1);
            bool ok = true, hex = false, items = false;
            for (int s = 0; s <= n && ok; ++s) {
                const auto& v = vals[s];
                if (v.size() == 1 && NumericList(v[0])) views[s].items = &v[0].Items(), items = true;
                else if (v.size() == 1 && v[0].IsString() && IsHexBlock(v[0].AsString())) views[s].hex = &v[0].AsString(), hex = true;
                else if (!whole && v.size() > 1) views[s].items = &v, items = true;
                else ok = false;
            }
            if (ok && hex != items) {
                bool same = true;
                for (int s = 1; s <= n; ++s) same = same && views[s].size() == views[0].size();
                if (same && views[0].size() > 0) {
                    std::map<std::string, size_t> share;
                    bool bad = false, baseUsed = false;
                    std::set<int> contrib;
                    for (size_t k = 0; k < views[P].size() && !bad; ++k) {
                        bool agree = true;
                        for (int s = 0; s < n && agree; ++s) agree = ElemEq(views[s], k, views[P], k);
                        if (agree) continue;
                        if (ElemEq(views[bi], k, views[P], k)) {
                            ++share["base"];
                            baseUsed = true;
                            continue;
                        }
                        int from = -1;
                        for (int i = n - 1; i >= 0 && from < 0; --i)
                            if (ElemEq(views[i], k, views[P], k)) from = i;
                        if (from < 0) {
                            bad = true;
                            break;
                        }
                        ++share[name(from)];
                        contrib.insert(from);
                    }
                    if (!bad && contrib.size() + (baseUsed ? 1 : 0) >= 2) {
                        Value d = Value::Map();
                        for (const auto& e : share) d.Set(e.first, Value::Int(static_cast<int64_t>(e.second)));
                        std::set<std::string> src;
                        for (int c : contrib) src.insert(name(c));
                        if (baseUsed) src.insert(name(bi));
                        finish("elementwise_merge", {src.begin(), src.end()}, &d);
                        return;
                    }
                }
                finish("new_value", {}, nullptr);
                return;
            }
        }

        if (listLike) {
            std::vector<EntryList>& ent = entries();
            const EntryList& EP = ent[P];
            // The most any copy holds of each entry; P's entries beyond that are new.
            Counts maxC;
            for (int i = 0; i < n; ++i)
                for (const auto& e : ent[i].count) maxC[e.first] = std::max(maxC[e.first], e.second);
            size_t nNew = 0;
            Counts comp;  // P's entries some copy has
            for (const auto& e : EP.count) {
                const int have = std::min(e.second, CountOf(maxC, e.first));
                if (have > 0) comp[e.first] = have;
                nNew += static_cast<size_t>(e.second - have);
            }
            // The copies that hold every entry of P that some copy has.
            std::vector<int> holders;
            for (int i = 0; i < n; ++i) {
                bool all = true;
                for (const auto& e : comp)
                    if (CountOf(ent[i].count, e.first) < e.second) {
                        all = false;
                        break;
                    }
                if (all) holders.push_back(i);
            }
            const EntryList& B = ent[bi];
            auto label = [&](const std::string& d) -> std::string {
                if (CountOf(B.count, d) > 0) return "base";
                for (int i = n - 1; i >= 0; --i)
                    if (CountOf(ent[i].count, d) > 0) return name(i);
                return "new";
            };
            auto detail = [&](std::vector<std::string>* srcs) {
                Value d = Value::Map();
                Value list = Value::List();
                std::map<std::string, int64_t> counts;
                size_t shown = 0, more = 0;
                std::unordered_set<std::string> seen;
                auto add = [&](const std::string& dump, const std::string& lab) {
                    ++counts[lab];
                    if (shown < opt_.maxDetailEntries) {
                        list.Items().push_back(Value::List({Value::Str(Cut(dump, 80)), Value::Str(lab)}));
                        ++shown;
                    } else {
                        ++more;
                    }
                };
                for (const auto& dump : EP.dumps)
                    if (seen.insert(dump).second) add(dump, label(dump));
                for (int i = 0; i < n; ++i)
                    for (const auto& dump : ent[i].dumps)
                        if (!EP.count.count(dump) && seen.insert(dump).second) add(dump, "removed");
                d.Set("entries", std::move(list));
                d.Set("more", Value::Int(static_cast<int64_t>(more)));
                Value c = Value::Map();
                for (const auto& e : counts) c.Set(e.first, Value::Int(e.second));
                d.Set("counts", std::move(c));
                if (srcs)
                    for (const auto& e : counts)
                        if (e.first != "base" && e.first != "new" && e.first != "removed") srcs->push_back(e.first);
                return d;
            };
            // Two or more copies after the base changed the list and P is what a merge of them gives (with or without entries nobody has):
            // a merge, even when one copy happens to hold all of P's entries.
            {
                int changers = 0;
                std::set<std::string> changing;
                for (int i = bi + 1; i < n; ++i)
                    if (ent[i].count != B.count) ++changers, changing.insert(name(i));
                if (changers >= 2) {
                    const Counts merged = ExpectedMerge(ent);
                    if ((nNew == 0 && merged == EP.count) || (nNew > 0 && merged == comp)) {
                        std::vector<std::string> srcs;
                        Value d = detail(&srcs);
                        changing.insert(srcs.begin(), srcs.end());
                        finish(nNew == 0 ? "merged_union" : "merged_plus_new", {changing.begin(), changing.end()}, &d);
                        return;
                    }
                }
            }
            if (!holders.empty()) {
                if (nNew == 0) {
                    bool sameSet = false;
                    for (int h : holders) sameSet = sameSet || ent[h].total == EP.total;
                    if (sameSet) {
                        finish("reordered", {}, nullptr);  // the same entries as a copy has, in another order
                    } else {
                        Value d = detail(nullptr);
                        finish("removed_entries", {}, &d);
                    }
                } else {
                    Value d = detail(nullptr);
                    finish("new_entries", {}, &d);
                }
                return;
            }
            // Entries from several copies.
            std::vector<std::string> srcs;
            Value d = detail(&srcs);
            if (nNew) {
                finish("merged_plus_new", srcs, &d);
                return;
            }
            // A union keeps the base entries no copy removed and every entry a copy added, and nothing else.
            finish(ExpectedMerge(ent) == EP.count ? "merged_union" : "merged_partial", srcs, &d);
            return;
        }

        if (flagsField) {
            const uint64_t pv = static_cast<uint64_t>(vals[P][0].AsInt());
            const uint64_t bv = static_cast<uint64_t>(vals[bi][0].AsInt());
            std::map<std::string, int64_t> share;
            std::set<int> contrib;
            bool ok = true, baseUsed = false;
            for (int b = 0; b < 64 && ok; ++b) {
                const uint64_t m = 1ull << b;
                bool differs = (pv & m) != (bv & m);
                for (int i = 0; i < n && !differs; ++i) differs = (static_cast<uint64_t>(vals[i][0].AsInt()) & m) != (bv & m);
                if (!differs) continue;
                if ((pv & m) == (bv & m)) {
                    ++share["base"];
                    baseUsed = true;
                    continue;
                }
                int from = -1;
                for (int i = n - 1; i >= 0 && from < 0; --i)
                    if ((static_cast<uint64_t>(vals[i][0].AsInt()) & m) == (pv & m)) from = i;
                if (from < 0) {
                    ok = false;
                    break;
                }
                ++share[name(from)];
                contrib.insert(from);
            }
            if (ok && contrib.size() + (baseUsed ? 1 : 0) >= 2) {
                Value d = Value::Map();
                for (const auto& e : share) d.Set(e.first, Value::Int(e.second));
                std::set<std::string> src;
                for (int c : contrib) src.insert(name(c));
                if (baseUsed) src.insert(name(bi));
                finish("flag_merge", {src.begin(), src.end()}, &d);
                return;
            }
            finish("new_value", {}, nullptr);
            return;
        }
        if (vals[P].empty() && anyCopy) finish("removed", {}, nullptr);
        else if (!vals[P].empty() && !anyCopy) finish("added", {}, nullptr);
        else finish("new_value", {}, nullptr);
    }

    const Options& opt_;
    const std::vector<CopyInfo>& copies_;
    const std::vector<const SigMap*>& maps_;
    int n_, V_, D_, B_;
    std::function<bool(const std::string&)> multi_;
    std::function<const std::vector<std::string>&()> order_;
};

bool Position(const SigMap& m, double* pos, double* rot) {
    auto it = m.find("DATA");
    if (it == m.end() || it->second.empty() || it->second[0].kind() != Value::Kind::Map) return false;
    const Value& d = it->second[0];
    static const char* kp[3] = {"pos_x", "pos_y", "pos_z"};
    static const char* kr[3] = {"rot_x", "rot_y", "rot_z"};
    for (int i = 0; i < 3; ++i) {
        const Value* a = d.Find(kp[i]);
        const Value* b = d.Find(kr[i]);
        if (!a || !b) return false;
        pos[i] = a->kind() == Value::Kind::Int ? static_cast<double>(a->AsInt()) : a->AsFloat();
        rot[i] = b->kind() == Value::Kind::Int ? static_cast<double>(b->AsInt()) : b->AsFloat();
    }
    return true;
}

bool Disabled(const SigMap& m) {
    auto p = Pick(m, "XESP.parent_ref");
    auto f = Pick(m, "XESP.flags");
    return !p.empty() && p[0].IsString() && p[0].AsString() == "skyrim.esm:000014" && !f.empty() && (f[0].kind() == Value::Kind::Int) && (f[0].AsInt() & 1);
}

double Dist(const double* a, const double* b) {
    return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
}
// Positions are floats: the difference that is jitter grows with the size of the coordinates.
double PosTol(const double* a, const double* b) {
    double m = 0;
    for (int i = 0; i < 3; ++i) m = std::max(m, std::max(std::fabs(a[i]), std::fabs(b[i])));
    return 0.01 + 1e-6 * m;
}
// The largest difference of the three rotation angles, each taken modulo a full turn.
double AngleDelta(const double* a, const double* b) {
    const double tp = 6.283185307179586;
    double m = 0;
    for (int i = 0; i < 3; ++i) {
        const double d = std::fmod(std::fabs(a[i] - b[i]), tp);
        m = std::max(m, std::min(d, tp - d));
    }
    return m;
}

}  // namespace

namespace testing {
bool IsListLike(const std::vector<std::vector<Value>>& valuesPerSource) { return IsListLikeValues(valuesPerSource); }
}  // namespace testing

// ---- the scanner --------------------------------------------------------------------------------------------------------

struct Scanner::Impl {
    const PatternCatalog& cat;
    Options opt;
    std::shared_ptr<profile::MasterCache> masters;
    std::set<std::string> ambiguous;
    std::map<std::wstring, bool> sameCache;

    std::map<std::string, size_t> ccc;  // Skyrim.ccc: Creation Club plugin names, lower case, with their place in the file

    Impl(const PatternCatalog& c, Options o) : cat(c), opt(std::move(o)) {
        masters = opt.masterCache ? opt.masterCache : std::make_shared<profile::MasterCache>(cat, opt.masterCacheBytes);
        if (!opt.cccPath.empty()) {
            std::ifstream f(skqe::platform::ResolveCase(opt.cccPath));
            std::string line;
            while (std::getline(f, line)) {
                while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
                if (!line.empty()) ccc.emplace(Lower(line), ccc.size());
            }
        }
    }

    // One of the 80 Bethesda plugins (by name), or a Creation Club plugin the Skyrim.ccc lists.
    bool IsBethesda(const std::string& name) const { return profile::IsBethesdaPlugin(name) || ccc.count(Lower(name)) > 0; }

    // The file a master name stands for: the plugin's own folder first, then the data folders; two different files of one name are
    // reported ambiguous (the first is used).
    bool Locate(const std::string& rawName, const std::wstring& ownDir, std::wstring* path, std::string* note) {
        if (rawName.find_first_of("\\/:") != std::string::npos || rawName.find("..") != std::string::npos) {
            *note += (note->empty() ? "" : "; ") + std::string("master name with a path: not looked for");
            return false;
        }
        const std::wstring w = Widen1252(rawName);
        std::vector<std::wstring> cands;
        std::set<std::wstring> seen;
        auto tryDir = [&](const std::wstring& dir) {
            if (dir.empty()) return;
            std::wstring p = dir;
            if (p.back() != L'\\' && p.back() != L'/') p += platform::kSep;
            p += w;
            if (FileExists(p) && seen.insert(LowerW(fs::path(p).lexically_normal().wstring())).second) cands.push_back(p);
        };
        tryDir(ownDir);
        for (const auto& d : opt.dataDirs) tryDir(d);
        if (cands.empty()) return false;
        *path = cands[0];
        for (size_t i = 1; i < cands.size(); ++i) {
            std::error_code ec;
            const std::wstring key = LowerW(cands[0]) + L"|" + LowerW(cands[i]) + L"|" + std::to_wstring(static_cast<unsigned long long>(skqe::pfs::file_size(cands[0], ec))) + L"|" +
                                     std::to_wstring(static_cast<unsigned long long>(skqe::pfs::file_size(cands[i], ec))) + L"|" +
                                     std::to_wstring(static_cast<long long>(skqe::pfs::last_write_time(cands[0], ec).time_since_epoch().count())) + L"|" +
                                     std::to_wstring(static_cast<long long>(skqe::pfs::last_write_time(cands[i], ec).time_since_epoch().count()));
            auto it = sameCache.find(key);
            if (it == sameCache.end()) it = sameCache.emplace(key, SameBytes(cands[0], cands[i])).first;
            if (!it->second) {
                const std::string n = rawName + ": " + Narrow(cands[0]) + " (used) and " + Narrow(cands[i]) + " differ";
                *note += (note->empty() ? "" : "; ") + n;
                ambiguous.insert(n);
            }
        }
        return true;
    }
};

Scanner::Scanner(const PatternCatalog& c, Options o) : impl_(new Impl(c, std::move(o))) {}
Scanner::~Scanner() = default;

std::vector<std::string> Scanner::TakeAmbiguous() {
    std::vector<std::string> out(impl_->ambiguous.begin(), impl_->ambiguous.end());
    impl_->ambiguous.clear();
    return out;
}

bool Scanner::Run(const std::wstring& path, PluginResult* out, std::string* error, const BatchSink* sink) {
    const auto t0 = std::chrono::steady_clock::now();
    *out = PluginResult();
    out->path = path;
    const size_t slash = path.find_last_of(L"\\/");
    const std::wstring ownDir = slash == std::wstring::npos ? L"" : path.substr(0, slash + 1);
    out->name = Narrow(path.substr(slash == std::wstring::npos ? 0 : slash + 1));
    Impl& I = *impl_;
    auto fail = [&](const std::string& e) {
        out->status = "error";
        out->reason = e;
        *error = e;
        return false;
    };
    std::string err;
    std::unique_ptr<Plugin> self = Plugin::Open(path, I.cat, &err);
    if (!self) return fail(err);
    const Plugin& P = *self;

    // The skip rules: the Bethesda plugins and a Bashed Patch are never subjects; a description with tags is scanned (this is not tag detection).
    const profile::SkipInfo si = profile::ClassifyPlugin(path, I.cat, false);
    if (si.reason == "bethesda plugin" || si.reason == "bashed patch") {
        out->status = "skipped";
        out->reason = si.reason;
        return true;
    }
    out->descTags = si.reason == "tags in description";

    const auto& rawMasters = P.masters();
    const auto names = P.mastersUtf8();
    const size_t M = rawMasters.size();
    std::vector<std::shared_ptr<const Plugin>> mp(M);
    for (size_t i = 0; i < M; ++i) {
        MasterInfo mi;
        mi.name = names[i];
        mi.bethesda = I.IsBethesda(names[i]);
        if (!mi.bethesda) ++out->modMasters;
        std::wstring mpath;
        if (I.Locate(rawMasters[i], ownDir, &mpath, &mi.note)) {
            std::string e2;
            mp[i] = I.masters->Get(mpath, &e2);
            mi.found = mp[i] != nullptr;
            if (!mp[i]) mi.note += (mi.note.empty() ? "" : "; ") + e2;
        }
        out->masters.push_back(std::move(mi));
    }
    if (!I.opt.all && out->modMasters < 2) {
        out->status = "not_subject";
        out->reason = "fewer than two mod masters";
        return true;
    }
    out->status = "ok";

    // idxIn[j][i]: the FormID index master j uses for the owner the plugin knows as master i (-1: j does not know it).
    std::vector<std::vector<int>> idxIn(M, std::vector<int>(M, -1));
    for (size_t j = 0; j < M; ++j) {
        if (!mp[j]) continue;
        const auto& jm = mp[j]->masters();
        for (size_t i = 0; i < M; ++i) {
            if (IEquals(rawMasters[i], mp[j]->name())) idxIn[j][i] = static_cast<int>(jm.size());
            else
                for (size_t k = 0; k < jm.size(); ++k)
                    if (IEquals(rawMasters[i], jm[k])) {
                        idxIn[j][i] = static_cast<int>(k);
                        break;
                    }
        }
    }
    // The masters in load order (the last one that has a record wins). The Bethesda masters come first whatever the load order or the master
    // list says: the five base masters in their fixed order, then the Creation Club plugins in Skyrim.ccc order (those it does not list after
    // them, by load order). A mod master the load order does not name keeps its master list place relative to the mods it names: it sorts
    // right after the last named mod before it (the first place, when none is).
    std::vector<size_t> byLoad(M);
    {
        static const char* const kBase[5] = {"skyrim.esm", "update.esm", "dawnguard.esm", "hearthfires.esm", "dragonborn.esm"};
        std::map<std::string, size_t> rank;
        for (size_t k = 0; k < I.opt.loadOrder.size(); ++k) rank.emplace(Lower(I.opt.loadOrder[k]), k + 1);
        std::vector<std::pair<int, double>> key(M);
        double prev = 0;
        for (size_t k = 0; k < M; ++k) {
            const std::string l = Lower(names[k]);
            auto it = rank.find(l);
            int base = -1;
            for (int j = 0; j < 5; ++j)
                if (l == kBase[j]) base = j;
            if (base >= 0) {
                key[k] = {0, static_cast<double>(base)};
            } else if (I.IsBethesda(names[k])) {
                auto ci = I.ccc.find(l);
                key[k] = {1, ci != I.ccc.end() ? static_cast<double>(ci->second) : 1e6 + (it != rank.end() ? static_cast<double>(it->second) : static_cast<double>(k))};
            } else if (it != rank.end()) {
                prev = static_cast<double>(it->second);
                key[k] = {2, prev};
            } else {
                key[k] = {2, prev > 0 ? prev + 0.5 : 0};
            }
            byLoad[k] = k;
        }
        std::stable_sort(byLoad.begin(), byLoad.end(), [&](size_t a2, size_t b2) { return key[a2] < key[b2]; });
    }

    std::vector<bool> ownerSeen(M, false);
    const auto& recs = P.records();
    size_t pushed = 0;
    auto push = [&](RecordRow&& rr) {
        out->rows.push_back(std::move(rr));
        if (I.opt.failAfterRecords && ++pushed >= I.opt.failAfterRecords) throw std::runtime_error("scan stopped (test hook)");
        if (sink && I.opt.batchRecords && out->rows.size() >= I.opt.batchRecords) {
            (*sink)(*out);
            out->rows.clear();
        }
    };
    for (size_t ri = 1; ri < recs.size(); ++ri) {
        const Record& r = recs[ri];
        ++out->records;
        const size_t idx = r.formId >> 24;
        if (idx >= M) continue;
        ++out->overrides;
        RecordRow rr;
        rr.formKey = Lower(P.FormKey(r.formId));
        rr.type = r.type;
        if (r.flags & 0x20) {
            rr.status = "ok";
            rr.recordClass = "deleted";
            ++out->scanned;
            push(std::move(rr));
            continue;
        }
        if (!mp[idx]) {
            rr.status = "unresolved_owner";
            push(std::move(rr));
            continue;
        }
        // The copies, in load order.
        std::vector<CopyInfo> copies;
        size_t lastFoundPos = 0;
        std::vector<size_t> missingPos;
        for (size_t oi = 0; oi < M; ++oi) {
            const size_t j = byLoad[oi];
            if (!mp[j]) {
                if (j != idx) missingPos.push_back(oi);
                continue;
            }
            if (idxIn[j][idx] < 0) continue;
            if (const Record* c = mp[j]->Find((static_cast<uint32_t>(idxIn[j][idx]) << 24) | (r.formId & 0xFFFFFF))) {
                CopyInfo ci;
                ci.name = names[j];
                ci.beth = out->masters[j].bethesda;
                ci.master = j;
                ci.pl = mp[j].get();
                ci.rec = c;
                copies.push_back(std::move(ci));
                lastFoundPos = oi;
            }
        }
        if (copies.empty()) {
            rr.status = missingPos.empty() ? "injected" : "base_unknown_missing";
            push(std::move(rr));
            continue;
        }
        // A missing master that loads after the last copy found may have supplied the record: nothing is decided. One that loads earlier
        // may have held a copy too: the decisions are written, marked incomplete.
        bool missingAfter = false;
        for (size_t p : missingPos) missingAfter = missingAfter || p > lastFoundPos;
        if (missingAfter) {
            rr.status = "base_unknown_missing";
            push(std::move(rr));
            continue;
        }
        bool amb = false;
        for (const auto& c : copies) amb = amb || !out->masters[c.master].note.empty();
        if (amb) {
            rr.status = "base_unknown_ambiguous";
            push(std::move(rr));
            continue;
        }
        int V = -1, D = -1;
        for (int i = 0; i < static_cast<int>(copies.size()); ++i) {
            if (copies[i].beth) V = i;
            if (copies[i].master == idx) D = i;
        }
        // The owner has no such record, another master does: the record is injected by that master; its defining copy does not exist.
        if (D < 0) {
            rr.status = "injected_by_master";
            push(std::move(rr));
            continue;
        }
        const bool incomplete = !missingPos.empty();
        // Decode the patch and each copy once.
        const int n = static_cast<int>(copies.size());
        std::vector<SigMap> decoded(static_cast<size_t>(n) + 1);
        bool readable = recdiff::Decode(P, r, &decoded[n]);
        for (int i = 0; i < n && readable; ++i) readable = recdiff::Decode(*copies[i].pl, *copies[i].rec, &decoded[i]);
        if (!readable) {
            rr.status = "unreadable";
            push(std::move(rr));
            continue;
        }
        std::vector<const SigMap*> maps(static_cast<size_t>(n) + 1);
        for (int i = 0; i <= n; ++i) maps[i] = &decoded[i];
        rr.status = incomplete ? "copies_incomplete" : "ok";
        if (auto e = decoded[n].find("EDID"); e != decoded[n].end() && !e->second.empty() && e->second[0].IsString()) rr.edid = e->second[0].AsString();

        const int B = V >= 0 ? V : D;
        const int W = n - 1;
        rr.nCopies = n;
        {
            Value cj = Value::List();
            for (const auto& c : copies) cj.Items().push_back(Value::Str(c.name));
            rr.copiesJson = JsonOf(cj);
        }
        rr.winner = copies[W].name;
        rr.defining = copies[D].name;
        if (!out->masters[idx].bethesda) ownerSeen[idx] = true;

        // The fields: those the patch and some copy disagree on. A field under a repeated subrecord, or inside a list of structures, is the
        // whole subrecord: a list is judged as one list whatever its length in each copy.
        std::vector<std::vector<std::string>> chg(static_cast<size_t>(n));
        std::set<std::string> uni;
        for (int i = 0; i < n; ++i) {
            chg[i] = recdiff::ChangedFields(decoded[n], decoded[i]);
            for (const auto& p : chg[i]) {
                const size_t dot = p.find('.');
                if (p[0] == '<' || dot == std::string::npos) {
                    uni.insert(p);
                    continue;
                }
                const std::string sig = p.substr(0, 4);
                bool list = I.cat.IsMulti(r.type, sig);
                for (const SigMap* m : maps) {
                    auto it = m->find(sig);
                    if (it == m->end()) continue;
                    if (it->second.size() > 1) list = true;
                    if (it->second.size() == 1 && it->second[0].kind() == Value::Kind::List && !it->second[0].Items().empty() &&
                        it->second[0].Items()[0].kind() == Value::Kind::Map)
                        list = true;
                }
                uni.insert(list ? sig : p);
            }
        }
        // A plain structure can show at two levels (XESP when a copy lacks it, XESP.flags where two copies have it): the whole one wins.
        for (auto it = uni.begin(); it != uni.end();) {
            bool covered = false;
            for (size_t d = it->find('.'); d != std::string::npos && !covered; d = it->find('.', d + 1)) covered = uni.count(it->substr(0, d)) > 0;
            it = covered ? uni.erase(it) : std::next(it);
        }
        rr.nFields = static_cast<int>(chg[W].size());
        std::vector<std::string> sigOrder;
        bool haveOrder = false;
        const std::function<const std::vector<std::string>&()> order = [&]() -> const std::vector<std::string>& {
            if (!haveOrder) {
                haveOrder = true;
                std::vector<Plugin::RawSub> subs;
                if (P.RawSubrecords(r, &subs))
                    for (const auto& sub : subs)
                        if (sigOrder.empty() || sigOrder.back() != sub.sig) sigOrder.push_back(sub.sig);
            }
            return sigOrder;
        };
        RecordJudge judge(I.opt, copies, maps, V, D, B, [&](const std::string& sig) { return I.cat.IsMulti(r.type, sig); }, order);
        rr.fields.reserve(uni.size());
        for (const auto& path2 : uni) {
            FieldRow f;
            const bool multi = path2[0] != '<' && path2.find('.') == std::string::npos && I.cat.IsMulti(r.type, path2.substr(0, 4));
            if (judge.Judge(path2, multi, &f)) {
                f.incomplete = incomplete;
                rr.fields.push_back(std::move(f));
            }
        }
        {
            std::set<std::string> allSigs, changedSigs;
            for (const auto& m : maps)
                for (const auto& e : *m)
                    if (e.first != recdiff::kHeaderFlags32) allSigs.insert(e.first);
            for (const auto& f : rr.fields) changedSigs.insert(f.field[0] == '<' ? f.field : f.field.substr(0, 4));
            rr.nSame = static_cast<int>(allSigs.size() - std::min(allSigs.size(), changedSigs.size()));
        }

        // The record: its sources, and its class. Derived counts and unread text are left out.
        std::map<std::string, int> srcCount;
        int own = 0, winnerKept = 0;
        std::set<std::string> distinct;
        for (const auto& f : rr.fields) {
            if (f.conflict) ++rr.nConflict;
            if (f.contested) ++rr.nContested;
            if (IsDerived(f.cls)) continue;
            if (IsOwn(f.cls)) {
                ++own;
                ++srcCount["(own)"];
            } else if (f.cls == "kept_winner") {
                ++winnerKept;
                ++srcCount[f.source];
            } else {
                for (const auto& s : f.sources) {
                    ++srcCount[s];
                    distinct.insert(s);
                }
            }
        }
        {
            Value sj = Value::Map();
            for (const auto& e : srcCount) sj.Set(e.first, Value::Int(e.second));
            rr.sourcesJson = JsonOf(sj);
        }
        bool equalsVanilla = V >= 0 && V != W && chg[V].empty(), equalsOther = false;
        for (int i = 0; i < n - 1 && !equalsOther; ++i) equalsOther = i != V && chg[i].empty();
        if (chg[W].empty()) rr.recordClass = "identical_winner";
        else if (equalsVanilla) rr.recordClass = "forward_vanilla";
        else if (equalsOther) rr.recordClass = "forward_master";
        else if (own > 0 && distinct.empty() && winnerKept == 0) rr.recordClass = "own_edit";
        else if (own > 0 && distinct.empty()) rr.recordClass = "own_edit";
        else if (own > 0 && distinct.size() + (winnerKept ? 1 : 0) < 2) rr.recordClass = "partial";
        else if (distinct.size() + (winnerKept ? 1 : 0) >= 2) rr.recordClass = "mixed";
        else if (distinct.empty()) rr.recordClass = "identical_winner";  // only derived counts differ from the winner
        else if (V >= 0 && *distinct.begin() == copies[V].name) rr.recordClass = "forward_vanilla";  // one source and no own values
        else rr.recordClass = "forward_master";

        if (RefTypes().count(r.type)) {
            double pp[3], pr[3], wp[3], wr[3], bp[3], br[3];
            const bool havePos = Position(decoded[n], pp, pr);
            const bool haveW = havePos && Position(decoded[W], wp, wr);
            const bool haveB = havePos && Position(decoded[B], bp, br);
            if (haveW) {
                rr.posDelta = Dist(pp, wp);
                rr.rotDelta = AngleDelta(pr, wr);
            }
            if (haveB) rr.posDeltaBase = Dist(pp, bp);
            bool disabled = (r.flags & 0x800u) && !(copies[W].rec->flags & 0x800u);
            if (!disabled && Disabled(decoded[n]) && !Disabled(decoded[W])) disabled = true;
            if (!disabled && havePos && pp[2] <= -30000.0 && !(haveW && wp[2] <= -30000.0)) disabled = true;
            if (disabled) {
                rr.recordClass = "disabled";
            } else if (haveW && (*rr.posDelta > PosTol(pp, wp) || *rr.rotDelta > 1e-4)) {
                // The placement is a master's own when some other copy has this position and rotation.
                bool asMaster = false;
                for (int i = 0; i < n - 1 && !asMaster; ++i) {
                    double cp[3], cr[3];
                    asMaster = Position(decoded[i], cp, cr) && Dist(pp, cp) <= PosTol(pp, cp) && AngleDelta(pr, cr) <= 1e-4;
                }
                rr.recordClass = asMaster ? "moved_as_master" : "moved";
            }
        }
        ++out->scanned;
        push(std::move(rr));
    }
    for (size_t i = 0; i < M; ++i)
        if (ownerSeen[i]) ++out->ownerMods;
    out->patchLike = out->ownerMods >= 2;
    out->seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return true;
}

// ---- the database -------------------------------------------------------------------------------------------------------

namespace {
const char* TablesSql() {
    return R"(
CREATE TABLE IF NOT EXISTS plugins(id INTEGER PRIMARY KEY, slice TEXT, name TEXT, path TEXT, mod_masters INTEGER, masters_json TEXT,
  patch_like INTEGER, owner_mods INTEGER, desc_tags INTEGER, records INTEGER, overrides INTEGER, scanned_records INTEGER, status TEXT, error TEXT);
CREATE TABLE IF NOT EXISTS records(id INTEGER PRIMARY KEY, plugin_id INTEGER, form_key TEXT, type TEXT, edid TEXT, status TEXT, record_class TEXT,
  n_copies INTEGER, copies_json TEXT, winner TEXT, defining TEXT, n_fields INTEGER, n_conflict INTEGER, n_contested INTEGER, n_same INTEGER,
  sources_json TEXT, pos_delta REAL, pos_delta_base REAL, rot_delta REAL);
CREATE TABLE IF NOT EXISTS decisions(id INTEGER PRIMARY KEY, record_id INTEGER, plugin_id INTEGER, type TEXT, field TEXT, class TEXT, source TEXT,
  conflict INTEGER, contested INTEGER, incomplete INTEGER, n_distinct INTEGER, r_winner INTEGER, r_last_change INTEGER, r_merge INTEGER, r_base INTEGER,
  vanilla TEXT, defining TEXT, winner TEXT, masters_json TEXT, patch TEXT, value_len INTEGER, value_hash TEXT, detail_json TEXT);
CREATE TABLE IF NOT EXISTS meta(key TEXT, value TEXT);
)";
}
const char* IndexesSql() {
    return R"(
CREATE INDEX IF NOT EXISTS decisions_type_field ON decisions(type, field);
CREATE INDEX IF NOT EXISTS decisions_class ON decisions(class);
CREATE INDEX IF NOT EXISTS records_plugin ON records(plugin_id);
)";
}
}  // namespace

const char* SchemaSql() {
    static const std::string all = std::string(TablesSql()) + IndexesSql();
    return all.c_str();
}

namespace {

struct Stmt {
    sqlite3_stmt* s = nullptr;
    Stmt() = default;
    Stmt(const Stmt&) = delete;
    Stmt& operator=(const Stmt&) = delete;
    ~Stmt() { Reset(); }
    void Reset() {
        if (s) sqlite3_finalize(s);
        s = nullptr;
    }
    bool Prepare(sqlite3* db, const char* sql) { return sqlite3_prepare_v2(db, sql, -1, &s, nullptr) == SQLITE_OK; }
    void Text(int i, const std::string& v) { sqlite3_bind_text(s, i, v.data(), static_cast<int>(v.size()), SQLITE_TRANSIENT); }
    void Text(int i, const std::optional<std::string>& v) {
        if (v) Text(i, *v);
        else sqlite3_bind_null(s, i);
    }
    void Int(int i, int64_t v) { sqlite3_bind_int64(s, i, v); }
    void Real(int i, const std::optional<double>& v) {
        if (v) sqlite3_bind_double(s, i, *v);
        else sqlite3_bind_null(s, i);
    }
    bool Run() {
        const int rc = sqlite3_step(s);
        sqlite3_reset(s);
        sqlite3_clear_bindings(s);
        return rc == SQLITE_DONE || rc == SQLITE_ROW;
    }
};

std::string Hex16(uint64_t v) {
    char b[24];
    snprintf(b, sizeof(b), "%016llx", static_cast<unsigned long long>(v));
    return b;
}

size_t EstimateBytes(const PluginResult& p) {
    size_t n = 512 + p.path.size() * 2;
    for (const auto& r : p.rows) {
        n += 400 + r.formKey.size() + r.edid.size() + r.copiesJson.size() + r.sourcesJson.size();
        for (const auto& f : r.fields)
            n += 300 + f.field.size() + f.patch.size() + f.winner.size() + f.mastersJson.size() + f.detailJson.size() +
                 (f.vanilla ? f.vanilla->size() : 0) + (f.defining ? f.defining->size() : 0);
    }
    return n;
}

// Owns the SQLite connection; used by one thread at a time.
class Db {
public:
    ~Db() { Close(); }
    bool Open(const std::wstring& path, bool append, std::string* error) {
        std::error_code ec;
        if (skqe::pfs::exists(path, ec) && !append) {
            *error = Narrow(path) + " exists (use --append to add to it)";
            return false;
        }
        if (skqe::SqliteOpen16(path, &db_) != SQLITE_OK) {
            *error = "cannot open " + Narrow(path) + ": " + (db_ ? sqlite3_errmsg(db_) : "out of memory");
            return false;
        }
        sqlite3_busy_timeout(db_, 60000);  // another run appending to the same file: wait for it
        sqlite3_exec(db_, "PRAGMA journal_mode=MEMORY; PRAGMA synchronous=OFF;", nullptr, nullptr, nullptr);
        char* msg = nullptr;
        if (sqlite3_exec(db_, TablesSql(), nullptr, nullptr, &msg) != SQLITE_OK) {
            *error = std::string("schema: ") + (msg ? msg : "?");
            sqlite3_free(msg);
            return false;
        }
        if (!plugin_.Prepare(db_, "INSERT INTO plugins(slice,name,path,mod_masters,masters_json,patch_like,owner_mods,desc_tags,records,overrides,scanned_records,status,error) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?)") ||
            !pluginEnd_.Prepare(db_, "UPDATE plugins SET patch_like=?, owner_mods=?, records=?, overrides=?, scanned_records=?, status=?, error=? WHERE id=?") ||
            !record_.Prepare(db_, "INSERT INTO records(plugin_id,form_key,type,edid,status,record_class,n_copies,copies_json,winner,defining,n_fields,n_conflict,n_contested,n_same,sources_json,pos_delta,pos_delta_base,rot_delta) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)") ||
            !decision_.Prepare(db_, "INSERT INTO decisions(record_id,plugin_id,type,field,class,source,conflict,contested,incomplete,n_distinct,r_winner,r_last_change,r_merge,r_base,vanilla,defining,winner,masters_json,patch,value_len,value_hash,detail_json) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)")) {
            *error = std::string("prepare: ") + sqlite3_errmsg(db_);
            return false;
        }
        return true;
    }
    void Close() {
        plugin_.Reset();
        pluginEnd_.Reset();
        record_.Reset();
        decision_.Reset();
        if (db_) sqlite3_close(db_);
        db_ = nullptr;
    }
    // After the bulk inserts: building an index once is much cheaper than keeping it while rows go in.
    bool CreateIndexes(std::string* error) {
        char* msg = nullptr;
        if (sqlite3_exec(db_, IndexesSql(), nullptr, nullptr, &msg) != SQLITE_OK) {
            *error = std::string("indexes: ") + (msg ? msg : "?");
            sqlite3_free(msg);
            return false;
        }
        return true;
    }
    bool Meta(const std::string& k, const std::string& v) {
        Stmt s;
        if (!s.Prepare(db_, "INSERT INTO meta(key,value) VALUES(?,?)")) return false;
        s.Text(1, k);
        s.Text(2, v);
        return s.Run();
    }
    // One transaction for one batch of a plugin's records. The first batch inserts the plugin's row (*pluginId 0); the last one (`final`)
    // brings its counts and status up to date.
    bool Write(const std::string& slice, const PluginResult& p, int64_t* pluginId, bool final, std::string* error) {
        if (sqlite3_exec(db_, "BEGIN", nullptr, nullptr, nullptr) != SQLITE_OK) {
            *error = sqlite3_errmsg(db_);
            return false;
        }
        bool ok = true;
        if (!*pluginId) {
            Value mj = Value::List();
            for (const auto& m : p.masters) {
                Value e = Value::Map();
                e.Set("name", Value::Str(m.name));
                e.Set("kind", Value::Str(m.bethesda ? "bethesda" : "mod"));
                e.Set("found", Value::Int(m.found ? 1 : 0));
                if (!m.note.empty()) e.Set("note", Value::Str(m.note));
                mj.Items().push_back(std::move(e));
            }
            plugin_.Text(1, slice);
            plugin_.Text(2, p.name);
            plugin_.Text(3, Narrow(p.path));
            plugin_.Int(4, p.modMasters);
            plugin_.Text(5, JsonOf(mj));
            plugin_.Int(6, p.patchLike);
            plugin_.Int(7, p.ownerMods);
            plugin_.Int(8, p.descTags);
            plugin_.Int(9, p.records);
            plugin_.Int(10, p.overrides);
            plugin_.Int(11, p.scanned);
            plugin_.Text(12, p.status);
            plugin_.Text(13, p.reason);
            ok = plugin_.Run();
            *pluginId = sqlite3_last_insert_rowid(db_);
        }
        const int64_t pid = *pluginId;
        for (const auto& r : p.rows) {
            if (!ok) break;
            record_.Int(1, pid);
            record_.Text(2, r.formKey);
            record_.Text(3, r.type);
            record_.Text(4, r.edid);
            record_.Text(5, r.status);
            record_.Text(6, r.recordClass);
            record_.Int(7, r.nCopies);
            record_.Text(8, r.copiesJson);
            record_.Text(9, r.winner);
            record_.Text(10, r.defining);
            record_.Int(11, r.nFields);
            record_.Int(12, r.nConflict);
            record_.Int(13, r.nContested);
            record_.Int(14, r.nSame);
            record_.Text(15, r.sourcesJson);
            record_.Real(16, r.posDelta);
            record_.Real(17, r.posDeltaBase);
            record_.Real(18, r.rotDelta);
            ok = record_.Run();
            const int64_t rid = sqlite3_last_insert_rowid(db_);
            for (const auto& f : r.fields) {
                if (!ok) break;
                decision_.Int(1, rid);
                decision_.Int(2, pid);
                decision_.Text(3, r.type);
                decision_.Text(4, f.field);
                decision_.Text(5, f.cls);
                decision_.Text(6, f.source);
                decision_.Int(7, f.conflict);
                decision_.Int(8, f.contested);
                decision_.Int(9, f.incomplete);
                decision_.Int(10, f.nDistinct);
                decision_.Int(11, f.rWinner);
                decision_.Int(12, f.rLastChange);
                decision_.Int(13, f.rMerge);
                decision_.Int(14, f.rBase);
                decision_.Text(15, f.vanilla);
                decision_.Text(16, f.defining);
                decision_.Text(17, f.winner);
                decision_.Text(18, f.mastersJson);
                decision_.Text(19, f.patch);
                decision_.Int(20, static_cast<int64_t>(f.valueLen));
                decision_.Text(21, Hex16(f.valueHash));
                decision_.Text(22, f.detailJson);
                ok = decision_.Run();
            }
        }
        if (ok && final && p.status == "error") {
            // The scan failed after some batches went in: nothing of this plugin stays.
            char sql[160];
            snprintf(sql, sizeof(sql), "DELETE FROM decisions WHERE plugin_id=%lld; DELETE FROM records WHERE plugin_id=%lld;", static_cast<long long>(pid),
                     static_cast<long long>(pid));
            ok = sqlite3_exec(db_, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
        }
        if (ok && final) {
            pluginEnd_.Int(1, p.patchLike);
            pluginEnd_.Int(2, p.ownerMods);
            pluginEnd_.Int(3, p.records);
            pluginEnd_.Int(4, p.overrides);
            pluginEnd_.Int(5, p.scanned);
            pluginEnd_.Text(6, p.status);
            pluginEnd_.Text(7, p.reason);
            pluginEnd_.Int(8, pid);
            ok = pluginEnd_.Run();
        }
        if (!ok) *error = sqlite3_errmsg(db_);
        sqlite3_exec(db_, ok ? "COMMIT" : "ROLLBACK", nullptr, nullptr, nullptr);
        return ok;
    }

private:
    sqlite3* db_ = nullptr;
    Stmt plugin_, pluginEnd_, record_, decision_;
};

struct Job {
    size_t key = 0;
    std::unique_ptr<PluginResult> p;
    bool final = false;
};

}  // namespace

bool RunScan(const PatternCatalog& catalog, const RunOptions& opt, const std::vector<std::wstring>& filesIn, RunResult* result) {
    *result = RunResult();
    // The same file once (by path).
    std::vector<std::wstring> files;
    {
        std::set<std::wstring> seen;
        for (const auto& f : filesIn) {
            std::error_code ec;
            std::wstring key = LowerW(skqe::pfs::absolute(f, ec).lexically_normal().wstring());
            if (seen.insert(key).second) files.push_back(f);
        }
    }
    Db db;
    if (!db.Open(opt.db, opt.append, &result->error)) return false;
    {
        std::string lo;
        for (const auto& n : opt.scan.loadOrder) lo += Lower(n) + "\n";
        db.Meta("command", opt.commandLine);
        db.Meta("build", std::string(__DATE__) + " " + __TIME__);
        char tb[40];
        time_t now = time(nullptr);
        struct tm tmv;
        platform::UtcTime(now, &tmv);
        strftime(tb, sizeof(tb), "%Y-%m-%d %H:%M:%SZ", &tmv);
        db.Meta("date", tb);
        db.Meta("load_order_hash", opt.scan.loadOrder.empty() ? "none" : Hex16(Fnv1a(lo)));
        db.Meta("slice", opt.slice);
        db.Meta("max_value_bytes", std::to_string(opt.scan.maxValueBytes));
    }
    unsigned threads = opt.threads;
    if (!threads) threads = std::min(16u, std::max(1u, std::thread::hardware_concurrency()));
    threads = std::max(1u, std::min<unsigned>(threads, static_cast<unsigned>(std::max<size_t>(1, files.size()))));

    Options shared = opt.scan;
    if (!shared.masterCache) shared.masterCache = std::make_shared<profile::MasterCache>(catalog, opt.scan.masterCacheBytes);

    std::vector<size_t> schedule(files.size());
    {
        std::vector<uint64_t> sizes(files.size(), 0);
        for (size_t i = 0; i < files.size(); ++i) {
            std::error_code ec;
            const auto sz = skqe::pfs::file_size(files[i], ec);
            if (!ec) sizes[i] = static_cast<uint64_t>(sz);
            schedule[i] = i;
        }
        std::stable_sort(schedule.begin(), schedule.end(), [&](size_t a, size_t b) { return sizes[a] > sizes[b]; });
    }

    std::mutex mu;
    std::condition_variable cvWriter, cvWorkers;
    std::deque<Job> queue;
    uint64_t pendingBytes = 0;
    bool producersDone = false;
    std::atomic<size_t> cursor{0};
    std::set<std::string> ambiguous;

    std::thread writer([&] {
        std::string dberr;
        bool dbOk = true;
        std::map<size_t, int64_t> pluginIds;
        std::map<size_t, uint64_t> fieldsOf;  // fields written so far, per plugin
        for (;;) {
            Job job;
            uint64_t bytes = 0;
            {
                std::unique_lock<std::mutex> lock(mu);
                cvWriter.wait(lock, [&] { return !queue.empty() || producersDone; });
                if (queue.empty()) return;
                job = std::move(queue.front());
                queue.pop_front();
                bytes = EstimateBytes(*job.p);
            }
            const bool wrote = dbOk && db.Write(opt.slice, *job.p, &pluginIds[job.key], job.final, &dberr);
            {
                std::lock_guard<std::mutex> lock(mu);
                pendingBytes -= std::min<uint64_t>(pendingBytes, bytes);
                if (dbOk && !wrote) {
                    dbOk = false;
                    result->error = "database: " + dberr;
                }
                if (wrote) {
                    for (const auto& r : job.p->rows) result->fields += r.fields.size(), fieldsOf[job.key] += r.fields.size();
                    if (job.final && job.p->status == "error") {
                        result->fields -= fieldsOf[job.key];  // its rows were deleted
                    } else if (job.final) {
                        if (job.p->status == "ok") ++result->scanned, result->records += job.p->scanned;
                        else if (job.p->status == "skipped") ++result->skipped;
                        else if (job.p->status == "not_subject") ++result->notSubject;
                    }
                }
            }
            if (job.final) pluginIds.erase(job.key), fieldsOf.erase(job.key);
            cvWorkers.notify_all();
        }
    });

    // Hands a job to the writer; waits while much is waiting for it (never when nothing is: a batch bigger than the bound still goes in).
    auto submit = [&](Job&& j) {
        const uint64_t bytes = EstimateBytes(*j.p);
        std::unique_lock<std::mutex> lock(mu);
        cvWorkers.wait(lock, [&] { return pendingBytes <= opt.maxPendingBytes || queue.empty(); });
        pendingBytes += bytes;
        queue.push_back(std::move(j));
        cvWriter.notify_one();
    };

    auto work = [&] {
        Scanner scanner(catalog, shared);
        for (;;) {
            const size_t k = cursor.fetch_add(1);
            if (k >= schedule.size()) break;
            const size_t i = schedule[k];
            auto p = std::make_unique<PluginResult>();
            std::string e;
            bool good = false;
            const BatchSink sink = [&](PluginResult& part) {
                std::vector<RecordRow> rows = std::move(part.rows);
                part.rows.clear();
                Job j;
                j.key = i;
                j.p = std::make_unique<PluginResult>(part);
                j.p->rows = std::move(rows);
                submit(std::move(j));
            };
            try {
                good = scanner.Run(files[i], p.get(), &e, &sink);
            } catch (const std::exception& ex) {
                e = ex.what();
            } catch (...) {
                e = "unknown error";
            }
            if (!good) {
                p->path = files[i];
                p->name = Narrow(fs::path(files[i]).filename().wstring());
                p->status = "error";
                p->reason = e;
                p->rows.clear();
                std::lock_guard<std::mutex> lock(mu);
                ++result->failed;
                result->errors.push_back(Narrow(files[i]) + ": " + e);
            }
            Job j;
            j.key = i;
            j.p = std::move(p);
            j.final = true;
            submit(std::move(j));
        }
        std::lock_guard<std::mutex> lock(mu);
        for (const auto& a : scanner.TakeAmbiguous()) ambiguous.insert(a);
    };
    std::vector<std::thread> pool;
    for (unsigned t = 1; t < threads; ++t) pool.emplace_back(work);
    work();
    for (auto& t : pool) t.join();
    {
        std::lock_guard<std::mutex> lock(mu);
        producersDone = true;
    }
    cvWriter.notify_all();
    writer.join();
    result->ambiguous.assign(ambiguous.begin(), ambiguous.end());
    std::string ierr;
    if (result->error.empty() && !db.CreateIndexes(&ierr)) result->error = ierr;
    db.Close();
    return result->error.empty();
}

// ---- the summaries ------------------------------------------------------------------------------------------------------

namespace {

std::string CsvCell(const std::string& s) {
    if (s.find_first_of(",\"\r\n") == std::string::npos) return s;
    std::string o = "\"";
    for (char c : s) {
        if (c == '"') o += '"';
        o += c;
    }
    return o + "\"";
}

const char* const kFieldClasses[] = {"kept_winner", "took_master", "reverted_vanilla", "kept_defining", "took_bethesda", "merged_union", "merged_partial",
                                     "merged_plus_new", "removed_entries", "new_entries", "reordered", "elementwise_merge", "flag_merge", "removed", "added",
                                     "new_value"};
const char* const kRecordClasses[] = {"deleted", "disabled", "moved", "moved_as_master", "identical_winner", "forward_vanilla", "forward_master", "mixed",
                                      "own_edit", "partial"};
// The rows the rule statistics leave out: derived counts and unread text.
const char* const kJudged = " class NOT IN ('count_of_list','unknown_text','unused_field') AND plugin_id IN (SELECT id FROM plugins WHERE status='ok') ";

using Row = std::vector<std::string>;

bool Query(sqlite3* db, const std::string& sql, std::vector<Row>* rows, std::string* error) {
    sqlite3_stmt* s = nullptr;
    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &s, nullptr) != SQLITE_OK) {
        *error = std::string(sqlite3_errmsg(db)) + " in " + sql;
        return false;
    }
    const int cols = sqlite3_column_count(s);
    while (sqlite3_step(s) == SQLITE_ROW) {
        Row r;
        for (int i = 0; i < cols; ++i) {
            const unsigned char* t = sqlite3_column_text(s, i);
            r.push_back(t ? reinterpret_cast<const char*>(t) : "");
        }
        rows->push_back(std::move(r));
    }
    sqlite3_finalize(s);
    return true;
}

std::string Share(double num, double rows) {
    char b[32];
    snprintf(b, sizeof(b), "%.4f", rows > 0 ? num / rows : 0.0);
    return b;
}

void WriteRow(std::ofstream& f, const Row& r) {
    for (size_t i = 0; i < r.size(); ++i) f << (i ? "," : "") << CsvCell(r[i]);
    f << "\r\n";
}

// ", sum(class='a'), ..." for every field class.
std::string ClassSums() {
    std::string s;
    for (const char* c : kFieldClasses) s += std::string(", sum(class='") + c + "')";
    return s;
}

// The four rule sums of a row (starting at column `at`) as shares of `n`, then the best rule and its share.
void RuleColumns(const Row& r, size_t at, double n, Row* o) {
    static const char* const rules[4] = {"r_winner", "r_last_change", "r_merge", "r_base"};
    size_t best = 0;
    double bestV = -1;
    for (size_t k = 0; k < 4; ++k) {
        const double v = std::atof(r[at + k].c_str());
        o->push_back(Share(v, n));
        if (v > bestV) bestV = v, best = k;
    }
    o->push_back(rules[best]);
    o->push_back(Share(bestV, n));
}

}  // namespace

namespace {

struct SummaryHeads {
    Row classes, rules, byClass, plugins;
};

SummaryHeads MakeSummaryHeads() {
    SummaryHeads h;
    h.classes = {"kind", "type", "class", "count", "contested"};
    h.rules = {"type", "field", "rows", "conflict_rows", "contested_rows"};
    for (const char* c : kFieldClasses) h.rules.push_back(c);
    for (const char* r : {"share_r_winner", "share_r_last_change", "share_r_merge", "share_r_base", "best_rule", "best_share"}) h.rules.push_back(r);
    h.byClass = {"type", "class", "rows", "share_r_winner", "share_r_last_change", "share_r_merge", "share_r_base", "best_rule", "best_share"};
    h.plugins = {"plugin", "slice", "status", "patch_like", "desc_tags", "records", "overrides", "scanned_records"};
    for (const char* c : kRecordClasses) h.plugins.push_back(c);
    h.plugins.push_back("not_ok");
    return h;
}

}  // namespace

bool CanWriteSummaries(const std::wstring& dir, std::string* error) {
    const SummaryHeads h = MakeSummaryHeads();
    auto line = [](const Row& head) {
        std::string l;
        for (size_t i = 0; i < head.size(); ++i) l += (i ? "," : "") + CsvCell(head[i]);
        return l;
    };
    return MayWriteTables({{(fs::path(dir) / L"class_by_type.csv").wstring(), line(h.classes)},
                           {(fs::path(dir) / L"field_rules.csv").wstring(), line(h.rules)},
                           {(fs::path(dir) / L"rules_by_class.csv").wstring(), line(h.byClass)},
                           {(fs::path(dir) / L"plugin_summary.csv").wstring(), line(h.plugins)}},
                          error);
}

bool WriteSummaries(const std::wstring& dbPath, const std::wstring& dir, std::string* error) {
    std::error_code ec;
    skqe::pfs::create_directories(dir, ec);
    sqlite3* db = nullptr;
    if (skqe::SqliteOpen16(dbPath, &db) != SQLITE_OK) {
        *error = "cannot open " + Narrow(dbPath);
        if (db) sqlite3_close(db);
        return false;
    }
    struct Closer {
        sqlite3* d;
        ~Closer() { sqlite3_close(d); }
    } closer{db};
    // Every table is checked before any is opened (a refusal leaves the folder as it was); the run checked it up front, too.
    if (!CanWriteSummaries(dir, error)) return false;
    const SummaryHeads heads = MakeSummaryHeads();
    const Row &classHead = heads.classes, &ruleHead = heads.rules, &byClassHead = heads.byClass, &summaryHead = heads.plugins;
    std::string refused;
    auto out = [&](const wchar_t* name, const Row& head) {
        std::ofstream f(fs::path(dir) / name, std::ios::binary);
        if (f) WriteRow(f, head);
        return f;
    };
    std::vector<Row> rows;
    {
        auto f = out(L"class_by_type.csv", classHead);
        if (!f) {
            *error = refused.empty() ? "cannot write into " + Narrow(dir) : refused;
            return false;
        }
        if (!Query(db, "SELECT 'record', type, record_class, count(*), coalesce(sum(n_contested>0),0) FROM records WHERE status IN ('ok','copies_incomplete') AND plugin_id IN (SELECT id FROM plugins WHERE status='ok') GROUP BY type, record_class ORDER BY type, 4 DESC", &rows, error)) return false;
        if (!Query(db, "SELECT 'field', type, class, count(*), sum(contested) FROM decisions WHERE plugin_id IN (SELECT id FROM plugins WHERE status='ok') GROUP BY type, class ORDER BY type, 4 DESC", &rows, error)) return false;
        for (const auto& r : rows) WriteRow(f, r);
    }
    {
        auto f = out(L"field_rules.csv", ruleHead);
        if (!f) {
            *error = refused.empty() ? "cannot write into " + Narrow(dir) : refused;
            return false;
        }
        rows.clear();
        if (!Query(db, "SELECT type, field, count(*), sum(conflict), sum(contested)" + ClassSums() +
                           ", sum(r_winner), sum(r_last_change), sum(r_merge), sum(r_base) FROM decisions WHERE" + kJudged + "GROUP BY type, field ORDER BY type, 3 DESC",
                   &rows, error))
            return false;
        const size_t nc = sizeof(kFieldClasses) / sizeof(kFieldClasses[0]);
        for (const auto& r : rows) {
            Row o(r.begin(), r.begin() + static_cast<std::ptrdiff_t>(5 + nc));
            RuleColumns(r, 5 + nc, std::atof(r[2].c_str()), &o);
            WriteRow(f, o);
        }
    }
    {
        auto f = out(L"rules_by_class.csv", byClassHead);
        if (!f) {
            *error = refused.empty() ? "cannot write into " + Narrow(dir) : refused;
            return false;
        }
        rows.clear();
        if (!Query(db, "SELECT type, class, count(*), sum(r_winner), sum(r_last_change), sum(r_merge), sum(r_base) FROM decisions WHERE" + std::string(kJudged) + "GROUP BY type, class ORDER BY type, 3 DESC", &rows, error))
            return false;
        for (const auto& r : rows) {
            Row o = {r[0], r[1], r[2]};
            RuleColumns(r, 3, std::atof(r[2].c_str()), &o);
            WriteRow(f, o);
        }
    }
    {
        auto f = out(L"plugin_summary.csv", summaryHead);
        if (!f) {
            *error = refused.empty() ? "cannot write into " + Narrow(dir) : refused;
            return false;
        }
        std::string sums;
        for (const char* c : kRecordClasses) sums += std::string(", coalesce(sum(r.record_class='") + c + "' AND r.status IN ('ok','copies_incomplete')),0)";
        rows.clear();
        if (!Query(db, "SELECT p.name, p.slice, p.status, p.patch_like, p.desc_tags, p.records, p.overrides, p.scanned_records" + sums +
                           ", coalesce(sum(r.status NOT IN ('ok','copies_incomplete')),0) FROM plugins p LEFT JOIN records r ON r.plugin_id=p.id GROUP BY p.id ORDER BY p.name",
                   &rows, error))
            return false;
        for (const auto& r : rows) WriteRow(f, r);
    }
    return true;
}

}  // namespace skqe::decisions
