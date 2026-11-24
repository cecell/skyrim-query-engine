#include "patch_decisions.h"

#include <windows.h>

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
    if (s.empty()) return {};
    int n = MultiByteToWideChar(1252, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(1252, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}
std::string Narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

bool FileExists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

bool SameBytes(const std::wstring& a, const std::wstring& b) {
    std::error_code ec;
    const auto sa = fs::file_size(a, ec);
    if (ec) return false;
    const auto sb = fs::file_size(b, ec);
    if (ec || sa != sb) return false;
    std::ifstream fa(a, std::ios::binary), fb(b, std::ios::binary);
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

std::string Cut(const std::string& s, size_t max) { return s.size() > max ? s.substr(0, max) + "..." : s; }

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

// A list field's entries: the entry texts (the whole entry, as written), and the set of them.
struct EntryList {
    std::vector<Value> items;
    std::vector<std::string> dumps;
    std::unordered_set<std::string> set;
};
EntryList EntriesOf(const std::vector<Value>& v) {
    EntryList e;
    if (v.size() == 1 && v[0].kind() == Value::Kind::List) e.items = v[0].Items();
    else e.items = v;
    e.dumps.reserve(e.items.size());
    for (const auto& i : e.items) {
        e.dumps.push_back(Dump(i));
        e.set.insert(e.dumps.back());
    }
    return e;
}

struct CopyInfo {
    std::string name;
    bool beth = false;
    size_t master = 0;  // index in the plugin's master list
    const Plugin* pl = nullptr;
    const Record* rec = nullptr;
};

bool IsOwn(const std::string& cls) {
    return cls == "new_value" || cls == "added" || cls == "removed" || cls == "new_entries" || cls == "removed_entries" || cls == "merged_plus_new";
}

// Judges the fields of one record: the patch's SigMap and each copy's.
class RecordJudge {
public:
    RecordJudge(const Options& opt, const std::vector<CopyInfo>& copies, const std::vector<const SigMap*>& maps, int vanilla, int defining, int base)
        : opt_(opt), copies_(copies), maps_(maps), n_(static_cast<int>(copies.size())), V_(vanilla), D_(defining), B_(base) {}

    FieldRow Judge(const std::string& path) const {
        const int n = n_, P = n_, W = n_ - 1;
        const bool whole = path.find_first_of(".[@") == std::string::npos;
        std::vector<std::vector<Value>> vals(static_cast<size_t>(n) + 1);
        for (int s = 0; s <= n; ++s) {
            vals[s] = Pick(*maps_[s], path);
            if (whole) bashtags::SortIfSetLike(path, &vals[s]);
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
        std::vector<std::string> gtext(reps.size());
        std::vector<char> gdone(reps.size(), 0);
        auto text = [&](int grp) -> const std::string& {
            if (!gdone[grp]) gtext[grp] = TextOfValues(vals[reps[grp]]), gdone[grp] = 1;
            return gtext[grp];
        };

        FieldRow row;
        row.field = path;
        {
            std::set<int> d;
            for (int i = 0; i < n; ++i) d.insert(g[i]);
            row.nDistinct = static_cast<int>(d.size());
            row.conflict = d.size() > 1;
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

        const bool listLike = whole && IsListLike(vals);
        // Entries of the list fields, computed once when needed.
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
            row.rMerge = ListMerge(entries());
        } else if (flagsField) {
            uint64_t b = static_cast<uint64_t>(vals[B_][0].AsInt()), setAny = 0, clearAny = 0;
            for (int i = B_ + 1; i < n; ++i) {
                const uint64_t c = static_cast<uint64_t>(vals[i][0].AsInt());
                setAny |= c & ~b;
                clearAny |= b & ~c;
            }
            row.rMerge = static_cast<uint64_t>(vals[P][0].AsInt()) == ((b | setAny) & ~clearAny);
        }

        // ---- the class
        if (g[P] == g[W]) {
            row.cls = "kept_winner";
            row.source = copies_[W].name;
            row.sources = {copies_[W].name};
        } else if (D_ >= 0 && !copies_[D_].beth && g[P] == g[D_]) {
            row.cls = "kept_defining";
            row.source = copies_[D_].name;
            row.sources = {row.source};
        } else {
            int took = -1;
            for (int i = n - 2; i >= 0 && took < 0; --i)
                if (!copies_[i].beth && g[i] == g[P]) took = i;
            if (took >= 0) {
                row.cls = "took_master";
                row.source = copies_[took].name;
                row.sources = {row.source};
            } else if (V_ >= 0 && g[P] == g[V_]) {
                row.cls = "reverted_vanilla";
                row.source = copies_[V_].name;
                row.sources = {row.source};
            } else {
                int beth = -1;
                for (int i = n - 1; i >= 0 && beth < 0; --i)
                    if (copies_[i].beth && g[i] == g[P]) beth = i;
                if (beth >= 0) {
                    row.cls = "took_bethesda";
                    row.source = copies_[beth].name;
                    row.sources = {row.source};
                } else {
                    Structural(path, whole, listLike, flagsField, vals, g, entries, &row);
                }
            }
        }

        // ---- the values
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
        return row;
    }

private:
    static bool AllSingleInt(const std::vector<std::vector<Value>>& vals) {
        for (const auto& v : vals)
            if (v.size() != 1 || v[0].kind() != Value::Kind::Int) return false;
        return true;
    }
    static bool IsListLike(const std::vector<std::vector<Value>>& vals) {
        bool any = false;
        for (const auto& v : vals) {
            if (v.size() > 1) return true;
            if (v.size() == 1 && v[0].kind() == Value::Kind::List && !NumericList(v[0])) any = true;
        }
        return any;
    }

    // r_merge of a list: base entries, plus entries the copies after the base added, minus entries they removed (as sets). When every list
    // holds each entry key once, a key a copy changed takes that copy's entry (the last one's).
    bool ListMerge(std::vector<EntryList>& ent) const {
        const int n = n_, P = n_;
        const EntryList& B = ent[B_];
        bool unique = true;
        auto keysUnique = [&](const EntryList& e) {
            std::unordered_set<std::string> k;
            for (const auto& i : e.items)
                if (!k.insert(bashtags::EntryKey(i)).second) return false;
            return true;
        };
        if (n - 1 > B_) {
            unique = keysUnique(B);
            for (int i = B_ + 1; i < n && unique; ++i) unique = keysUnique(ent[i]);
        }
        std::unordered_set<std::string> result;
        if (unique) {
            std::map<std::string, std::string> byKey;
            for (size_t k = 0; k < B.items.size(); ++k) byKey[bashtags::EntryKey(B.items[k])] = B.dumps[k];
            for (int i = B_ + 1; i < n; ++i) {
                const EntryList& E = ent[i];
                std::unordered_set<std::string> keys;
                for (size_t k = 0; k < E.items.size(); ++k) keys.insert(bashtags::EntryKey(E.items[k]));
                for (const auto& bi : B.items) {
                    const std::string bk = bashtags::EntryKey(bi);
                    if (!keys.count(bk)) byKey.erase(bk);  // a base entry this copy dropped
                }
                for (size_t k = 0; k < E.items.size(); ++k)
                    if (!B.set.count(E.dumps[k])) byKey[bashtags::EntryKey(E.items[k])] = E.dumps[k];
            }
            for (const auto& e : byKey) result.insert(e.second);
        } else {
            std::unordered_set<std::string> removed, added;
            for (int i = B_ + 1; i < n; ++i) {
                for (const auto& d : B.dumps)
                    if (!ent[i].set.count(d)) removed.insert(d);
                for (const auto& d : ent[i].dumps)
                    if (!B.set.count(d)) added.insert(d);
            }
            for (const auto& d : B.dumps)
                if (!removed.count(d)) result.insert(d);
            for (const auto& d : added) result.insert(d);
        }
        return result == ent[P].set;
    }

    template <class EntriesFn>
    void Structural(const std::string& path, bool whole, bool listLike, bool flagsField, const std::vector<std::vector<Value>>& vals,
                    const std::vector<int>& g, EntriesFn& entries, FieldRow* row) const {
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

        // Arrays compared position by position.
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
                    size_t bad = 0;
                    std::set<int> contrib;
                    for (size_t k = 0; k < views[P].size(); ++k) {
                        if (ElemEq(views[bi], k, views[P], k)) {
                            ++share["base"];
                            continue;
                        }
                        int from = -1;
                        for (int i = n - 1; i >= 0 && from < 0; --i)
                            if (ElemEq(views[i], k, views[P], k)) from = i;
                        if (from < 0) {
                            ++bad;
                            break;
                        }
                        ++share[name(from)];
                        contrib.insert(from);
                    }
                    if (!bad && contrib.size() >= 2) {
                        Value d = Value::Map();
                        for (const auto& e : share) d.Set(e.first, Value::Int(static_cast<int64_t>(e.second)));
                        std::vector<std::string> src;
                        for (int c : contrib) src.push_back(name(c));
                        finish("elementwise_merge", src, &d);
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
            std::unordered_set<std::string> anySet;
            for (int i = 0; i < n; ++i) anySet.insert(ent[i].set.begin(), ent[i].set.end());
            size_t nNew = 0;
            std::unordered_set<std::string> comp;
            for (const auto& d : EP.set) {
                if (anySet.count(d)) comp.insert(d);
                else ++nNew;
            }
            // The copies that hold every entry of P that some copy has.
            std::vector<int> holders;
            for (int i = 0; i < n; ++i) {
                bool all = true;
                for (const auto& d : comp)
                    if (!ent[i].set.count(d)) {
                        all = false;
                        break;
                    }
                if (all) holders.push_back(i);
            }
            const EntryList& B = ent[bi];
            // Labels of the entries, for the detail.
            auto label = [&](const std::string& d) -> std::string {
                if (B.set.count(d)) return "base";
                for (int i = n - 1; i >= 0; --i)
                    if (ent[i].set.count(d)) return name(i);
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
                        if (!EP.set.count(dump) && seen.insert(dump).second) add(dump, "removed");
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
            if (!holders.empty()) {
                if (nNew == 0) {
                    bool sameSet = false;
                    for (int h : holders) sameSet = sameSet || ent[h].set.size() == EP.set.size();
                    if (sameSet) {
                        finish("new_value", {}, nullptr);  // the same entries in another order (or listed another number of times)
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
            bool keepAll = true;
            for (const auto& x : B.set)
                if (!EP.set.count(x)) {
                    keepAll = false;
                    break;
                }
            for (int i = 0; i < n && keepAll; ++i) {
                if (i == bi) continue;
                for (const auto& x : ent[i].dumps)
                    if (!B.set.count(x) && !EP.set.count(x)) {
                        keepAll = false;
                        break;
                    }
            }
            finish(keepAll ? "merged_union" : "merged_partial", srcs, &d);
            return;
        }

        if (flagsField) {
            const uint64_t pv = static_cast<uint64_t>(vals[P][0].AsInt());
            std::map<std::string, int64_t> share;
            std::set<int> contrib;
            bool ok = true;
            for (int b = 0; b < 64 && ok; ++b) {
                const uint64_t m = 1ull << b;
                bool differs = (pv & m) != (static_cast<uint64_t>(vals[bi][0].AsInt()) & m);
                for (int i = 0; i < n && !differs; ++i) differs = (static_cast<uint64_t>(vals[i][0].AsInt()) & m) != (static_cast<uint64_t>(vals[bi][0].AsInt()) & m);
                if (!differs) continue;
                if ((pv & m) == (static_cast<uint64_t>(vals[bi][0].AsInt()) & m)) {
                    ++share["base"];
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
            if (ok && contrib.size() >= 2) {
                Value d = Value::Map();
                for (const auto& e : share) d.Set(e.first, Value::Int(e.second));
                std::vector<std::string> src;
                for (int c : contrib) src.push_back(name(c));
                finish("flag_merge", src, &d);
                return;
            }
            finish("new_value", {}, nullptr);
            return;
        }
        (void)path;
        if (vals[P].empty() && anyCopy) finish("removed", {}, nullptr);
        else if (!vals[P].empty() && !anyCopy) finish("added", {}, nullptr);
        else finish("new_value", {}, nullptr);
        (void)g;
    }

    const Options& opt_;
    const std::vector<CopyInfo>& copies_;
    const std::vector<const SigMap*>& maps_;
    int n_, V_, D_, B_;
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

}  // namespace

// ---- the scanner --------------------------------------------------------------------------------------------------------

struct Scanner::Impl {
    const PatternCatalog& cat;
    Options opt;
    std::shared_ptr<profile::MasterCache> masters;
    std::set<std::string> ambiguous;
    std::map<std::wstring, bool> sameCache;

    Impl(const PatternCatalog& c, Options o) : cat(c), opt(std::move(o)) {
        masters = opt.masterCache ? opt.masterCache : std::make_shared<profile::MasterCache>(cat, opt.masterCacheBytes);
    }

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
            if (p.back() != L'\\' && p.back() != L'/') p += L'\\';
            p += w;
            if (FileExists(p) && seen.insert(LowerW(fs::path(p).lexically_normal().wstring())).second) cands.push_back(p);
        };
        tryDir(ownDir);
        for (const auto& d : opt.dataDirs) tryDir(d);
        if (cands.empty()) return false;
        *path = cands[0];
        for (size_t i = 1; i < cands.size(); ++i) {
            std::error_code ec;
            const std::wstring key = LowerW(cands[0]) + L"|" + LowerW(cands[i]) + L"|" + std::to_wstring(fs::file_size(cands[0], ec)) + L"|" +
                                     std::to_wstring(fs::file_size(cands[i], ec)) + L"|" +
                                     std::to_wstring(fs::last_write_time(cands[0], ec).time_since_epoch().count()) + L"|" +
                                     std::to_wstring(fs::last_write_time(cands[i], ec).time_since_epoch().count());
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

bool Scanner::Run(const std::wstring& path, PluginResult* out, std::string* error) {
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
        mi.bethesda = profile::IsBethesdaPlugin(names[i]);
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
    // The masters in load order (the last one that has a record wins); a master the load order does not name loads first.
    std::vector<size_t> byLoad(M);
    {
        std::map<std::string, size_t> rank;
        for (size_t k = 0; k < I.opt.loadOrder.size(); ++k) rank.emplace(Lower(I.opt.loadOrder[k]), k + 1);
        std::vector<size_t> key(M, 0);
        for (size_t k = 0; k < M; ++k) {
            auto it = rank.find(Lower(names[k]));
            key[k] = it == rank.end() ? 0 : it->second;
            byLoad[k] = k;
        }
        std::stable_sort(byLoad.begin(), byLoad.end(), [&](size_t a, size_t b) { return key[a] < key[b]; });
    }

    std::vector<bool> ownerSeen(M, false);
    const auto& recs = P.records();
    for (size_t ri = 1; ri < recs.size(); ++ri) {
        const Record& r = recs[ri];
        ++out->records;
        const size_t idx = r.formId >> 24;
        if (idx >= M) continue;
        ++out->overrides;
        RecordRow rr;
        {
            std::string k = P.FormKey(r.formId);
            rr.formKey = Lower(k);
        }
        rr.type = r.type;
        if (r.flags & 0x20) {
            rr.status = "ok";
            rr.recordClass = "deleted";
            out->rows.push_back(std::move(rr));
            ++out->scanned;
            continue;
        }
        if (!mp[idx]) {
            rr.status = "unresolved_owner";
            out->rows.push_back(std::move(rr));
            continue;
        }
        // The copies, in load order.
        std::vector<CopyInfo> copies;
        bool anyMissing = false;
        size_t lastFoundPos = 0;
        std::vector<size_t> missingPos;
        for (size_t oi = 0; oi < M; ++oi) {
            const size_t j = byLoad[oi];
            if (!mp[j]) {
                if (j != idx) anyMissing = true, missingPos.push_back(oi);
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
            rr.status = anyMissing ? "base_unknown_missing" : "injected";
            out->rows.push_back(std::move(rr));
            continue;
        }
        bool missingAfter = false;
        for (size_t p : missingPos) missingAfter = missingAfter || p > lastFoundPos;
        if (missingAfter) {
            rr.status = "base_unknown_missing";
            out->rows.push_back(std::move(rr));
            continue;
        }
        bool amb = false;
        for (const auto& c : copies) amb = amb || !out->masters[c.master].note.empty();
        if (amb) {
            rr.status = "base_unknown_ambiguous";
            out->rows.push_back(std::move(rr));
            continue;
        }
        // Decode the patch and each copy once.
        const int n = static_cast<int>(copies.size());
        std::vector<SigMap> decoded(static_cast<size_t>(n) + 1);
        bool readable = recdiff::Decode(P, r, &decoded[n]);
        for (int i = 0; i < n && readable; ++i) readable = recdiff::Decode(*copies[i].pl, *copies[i].rec, &decoded[i]);
        if (!readable) {
            rr.status = "unreadable";
            out->rows.push_back(std::move(rr));
            continue;
        }
        std::vector<const SigMap*> maps(static_cast<size_t>(n) + 1);
        for (int i = 0; i <= n; ++i) maps[i] = &decoded[i];
        rr.status = "ok";
        if (auto e = decoded[n].find("EDID"); e != decoded[n].end() && !e->second.empty() && e->second[0].IsString()) rr.edid = e->second[0].AsString();

        int V = -1, D = -1;
        for (int i = 0; i < n; ++i) {
            if (copies[i].beth) V = i;
            if (copies[i].master == idx) D = i;
        }
        const int B = V >= 0 ? V : D >= 0 ? D : 0;
        const int W = n - 1;
        rr.nCopies = n;
        {
            Value cj = Value::List();
            for (const auto& c : copies) cj.Items().push_back(Value::Str(c.name));
            rr.copiesJson = JsonOf(cj);
        }
        rr.winner = copies[W].name;
        if (D >= 0) rr.defining = copies[D].name;
        if (!out->masters[idx].bethesda) ownerSeen[idx] = true;

        // The fields: those the patch and some copy disagree on.
        std::vector<std::vector<std::string>> chg(static_cast<size_t>(n));
        std::set<std::string> uni;
        for (int i = 0; i < n; ++i) {
            chg[i] = recdiff::ChangedFields(decoded[n], decoded[i]);
            uni.insert(chg[i].begin(), chg[i].end());
        }
        rr.nFields = static_cast<int>(chg[W].size());
        {
            std::set<std::string> allSigs, changedSigs;
            for (const auto& m : maps)
                for (const auto& e : *m)
                    if (e.first != recdiff::kHeaderFlags32) allSigs.insert(e.first);
            for (const auto& p : uni) changedSigs.insert(p[0] == '<' ? p : p.substr(0, 4));
            rr.nSame = static_cast<int>(allSigs.size() - std::min(allSigs.size(), changedSigs.size()));
        }
        RecordJudge judge(I.opt, copies, maps, V, D, B);
        rr.fields.reserve(uni.size());
        for (const auto& path2 : uni) rr.fields.push_back(judge.Judge(path2));

        // The record: its sources, and its class.
        std::map<std::string, int> srcCount;
        int own = 0, fromSource = 0, winnerKept = 0;
        std::set<std::string> distinct;
        for (const auto& f : rr.fields) {
            if (f.conflict) ++rr.nConflict;
            if (IsOwn(f.cls)) {
                ++own;
                ++srcCount["(own)"];
            } else if (f.cls == "kept_winner") {
                ++winnerKept;
                ++srcCount[f.source];
            } else {
                ++fromSource;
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
        bool equalsOther = false;
        for (int i = 0; i < n - 1 && !equalsOther; ++i) equalsOther = chg[i].empty();
        if (chg[W].empty()) rr.recordClass = "identical_winner";
        else if (equalsOther) rr.recordClass = "forward_master";
        else if (own > 0 && fromSource == 0) rr.recordClass = "own_edit";
        else if (distinct.size() + (winnerKept ? 1 : 0) >= 2) rr.recordClass = "mixed";
        else if (own > 0) rr.recordClass = "partial";
        else rr.recordClass = "mixed";

        if (RefTypes().count(r.type)) {
            double pp[3], pr[3], wp[3], wr[3], bp[3], br[3];
            const bool havePos = Position(decoded[n], pp, pr);
            const bool haveW = havePos && Position(decoded[W], wp, wr);
            const bool haveB = havePos && Position(decoded[B], bp, br);
            auto dist = [](const double* a, const double* b) {
                return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
            };
            if (haveW) {
                rr.posDelta = dist(pp, wp);
                double m = 0;
                for (int i = 0; i < 3; ++i) m = std::max(m, std::fabs(pr[i] - wr[i]));
                rr.rotDelta = m;
            }
            if (haveB) rr.posDeltaBase = dist(pp, bp);
            const Record* wrec = copies[W].rec;
            bool disabled = (r.flags & 0x800u) && !(wrec->flags & 0x800u);
            if (!disabled && Disabled(decoded[n]) && !Disabled(decoded[W])) disabled = true;
            if (!disabled && havePos && pp[2] <= -30000.0 && !(haveW && wp[2] <= -30000.0)) disabled = true;
            if (disabled) rr.recordClass = "disabled";
            else if ((rr.posDelta && *rr.posDelta > 0.01) || (rr.rotDelta && *rr.rotDelta > 1e-4)) rr.recordClass = "moved";
        }
        ++out->scanned;
        out->rows.push_back(std::move(rr));
    }
    for (size_t i = 0; i < M; ++i)
        if (ownerSeen[i]) ++out->ownerMods;
    out->patchLike = out->ownerMods >= 2;
    out->seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return true;
}


// ---- the database -------------------------------------------------------------------------------------------------------

const char* SchemaSql() {
    return R"(
CREATE TABLE IF NOT EXISTS plugins(id INTEGER PRIMARY KEY, slice TEXT, name TEXT, path TEXT, mod_masters INTEGER, masters_json TEXT,
  patch_like INTEGER, owner_mods INTEGER, desc_tags INTEGER, records INTEGER, overrides INTEGER, scanned_records INTEGER, status TEXT, error TEXT);
CREATE TABLE IF NOT EXISTS records(id INTEGER PRIMARY KEY, plugin_id INTEGER, form_key TEXT, type TEXT, edid TEXT, status TEXT, record_class TEXT,
  n_copies INTEGER, copies_json TEXT, winner TEXT, defining TEXT, n_fields INTEGER, n_conflict INTEGER, n_same INTEGER, sources_json TEXT,
  pos_delta REAL, pos_delta_base REAL, rot_delta REAL);
CREATE TABLE IF NOT EXISTS decisions(id INTEGER PRIMARY KEY, record_id INTEGER, plugin_id INTEGER, type TEXT, field TEXT, class TEXT, source TEXT,
  conflict INTEGER, n_distinct INTEGER, r_winner INTEGER, r_last_change INTEGER, r_merge INTEGER, r_base INTEGER, vanilla TEXT, defining TEXT,
  winner TEXT, masters_json TEXT, patch TEXT, value_len INTEGER, value_hash TEXT, detail_json TEXT);
CREATE TABLE IF NOT EXISTS meta(key TEXT, value TEXT);
CREATE INDEX IF NOT EXISTS decisions_type_field ON decisions(type, field);
CREATE INDEX IF NOT EXISTS decisions_class ON decisions(class);
CREATE INDEX IF NOT EXISTS records_plugin ON records(plugin_id);
)";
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
        if (fs::exists(path, ec) && !append) {
            *error = Narrow(path) + " exists (use --append to add to it)";
            return false;
        }
        if (sqlite3_open16(path.c_str(), &db_) != SQLITE_OK) {
            *error = "cannot open " + Narrow(path) + ": " + (db_ ? sqlite3_errmsg(db_) : "out of memory");
            return false;
        }
        sqlite3_exec(db_, "PRAGMA journal_mode=MEMORY; PRAGMA synchronous=OFF;", nullptr, nullptr, nullptr);
        char* msg = nullptr;
        if (sqlite3_exec(db_, SchemaSql(), nullptr, nullptr, &msg) != SQLITE_OK) {
            *error = std::string("schema: ") + (msg ? msg : "?");
            sqlite3_free(msg);
            return false;
        }
        if (!plugin_.Prepare(db_, "INSERT INTO plugins(slice,name,path,mod_masters,masters_json,patch_like,owner_mods,desc_tags,records,overrides,scanned_records,status,error) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?)") ||
            !record_.Prepare(db_, "INSERT INTO records(plugin_id,form_key,type,edid,status,record_class,n_copies,copies_json,winner,defining,n_fields,n_conflict,n_same,sources_json,pos_delta,pos_delta_base,rot_delta) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)") ||
            !decision_.Prepare(db_, "INSERT INTO decisions(record_id,plugin_id,type,field,class,source,conflict,n_distinct,r_winner,r_last_change,r_merge,r_base,vanilla,defining,winner,masters_json,patch,value_len,value_hash,detail_json) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)")) {
            *error = std::string("prepare: ") + sqlite3_errmsg(db_);
            return false;
        }
        return true;
    }
    void Close() {
        plugin_.Reset();
        record_.Reset();
        decision_.Reset();
        if (db_) sqlite3_close(db_);
        db_ = nullptr;
    }
    bool Meta(const std::string& k, const std::string& v) {
        Stmt s;
        if (!s.Prepare(db_, "INSERT INTO meta(key,value) VALUES(?,?)")) return false;
        s.Text(1, k);
        s.Text(2, v);
        return s.Run();
    }
    // One transaction for one plugin.
    bool Write(const std::string& slice, const PluginResult& p, std::string* error) {
        if (sqlite3_exec(db_, "BEGIN", nullptr, nullptr, nullptr) != SQLITE_OK) {
            *error = sqlite3_errmsg(db_);
            return false;
        }
        bool ok = true;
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
        const int64_t pid = sqlite3_last_insert_rowid(db_);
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
            record_.Int(13, r.nSame);
            record_.Text(14, r.sourcesJson);
            record_.Real(15, r.posDelta);
            record_.Real(16, r.posDeltaBase);
            record_.Real(17, r.rotDelta);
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
                decision_.Int(8, f.nDistinct);
                decision_.Int(9, f.rWinner);
                decision_.Int(10, f.rLastChange);
                decision_.Int(11, f.rMerge);
                decision_.Int(12, f.rBase);
                decision_.Text(13, f.vanilla);
                decision_.Text(14, f.defining);
                decision_.Text(15, f.winner);
                decision_.Text(16, f.mastersJson);
                decision_.Text(17, f.patch);
                decision_.Int(18, static_cast<int64_t>(f.valueLen));
                decision_.Text(19, Hex16(f.valueHash));
                decision_.Text(20, f.detailJson);
                ok = decision_.Run();
            }
        }
        if (!ok) *error = sqlite3_errmsg(db_);
        sqlite3_exec(db_, ok ? "COMMIT" : "ROLLBACK", nullptr, nullptr, nullptr);
        return ok;
    }

private:
    sqlite3* db_ = nullptr;
    Stmt plugin_, record_, decision_;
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
            std::wstring key = LowerW(fs::absolute(f, ec).lexically_normal().wstring());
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
        gmtime_s(&tmv, &now);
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
            const auto sz = fs::file_size(files[i], ec);
            if (!ec) sizes[i] = static_cast<uint64_t>(sz);
            schedule[i] = i;
        }
        std::stable_sort(schedule.begin(), schedule.end(), [&](size_t a, size_t b) { return sizes[a] > sizes[b]; });
    }

    std::mutex mu;
    std::condition_variable cvWriter, cvWorkers;
    std::deque<std::unique_ptr<PluginResult>> queue;
    uint64_t pendingBytes = 0;
    bool producersDone = false;
    std::atomic<size_t> cursor{0};
    std::set<std::string> ambiguous;

    std::thread writer([&] {
        std::string dberr;
        bool dbOk = true;
        for (;;) {
            std::unique_ptr<PluginResult> p;
            uint64_t bytes = 0;
            {
                std::unique_lock<std::mutex> lock(mu);
                cvWriter.wait(lock, [&] { return !queue.empty() || producersDone; });
                if (queue.empty()) return;
                p = std::move(queue.front());
                queue.pop_front();
                bytes = EstimateBytes(*p);
            }
            if (dbOk && !db.Write(opt.slice, *p, &dberr)) {
                dbOk = false;
                std::lock_guard<std::mutex> lock(mu);
                result->error = "database: " + dberr;
            }
            {
                std::lock_guard<std::mutex> lock(mu);
                pendingBytes -= std::min<uint64_t>(pendingBytes, bytes);
                if (p->status == "ok") ++result->scanned, result->records += p->scanned;
                else if (p->status == "skipped") ++result->skipped;
                else if (p->status == "not_subject") ++result->notSubject;
                for (const auto& r : p->rows) result->fields += r.fields.size();
            }
            cvWorkers.notify_all();
        }
    });

    auto work = [&] {
        Scanner scanner(catalog, shared);
        for (;;) {
            const size_t k = cursor.fetch_add(1);
            if (k >= schedule.size()) break;
            const size_t i = schedule[k];
            auto p = std::make_unique<PluginResult>();
            std::string e;
            bool good = false;
            try {
                good = scanner.Run(files[i], p.get(), &e);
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
            }
            const uint64_t bytes = EstimateBytes(*p);
            std::unique_lock<std::mutex> lock(mu);
            if (!good) {
                ++result->failed;
                result->errors.push_back(Narrow(files[i]) + ": " + e);
            }
            // Wait for the writer when much is waiting for it (never when nothing is: a plugin bigger than the bound still goes in).
            cvWorkers.wait(lock, [&] { return pendingBytes <= opt.maxPendingBytes || queue.empty(); });
            pendingBytes += bytes;
            queue.push_back(std::move(p));
            cvWriter.notify_one();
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
                                     "merged_plus_new", "removed_entries", "new_entries", "elementwise_merge", "flag_merge", "removed", "added", "new_value"};
const char* const kRecordClasses[] = {"deleted", "disabled", "moved", "identical_winner", "forward_master", "mixed", "own_edit", "partial"};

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

bool WriteSummaries(const std::wstring& dbPath, const std::wstring& dir, std::string* error) {
    std::error_code ec;
    fs::create_directories(dir, ec);
    sqlite3* db = nullptr;
    if (sqlite3_open16(dbPath.c_str(), &db) != SQLITE_OK) {
        *error = "cannot open " + Narrow(dbPath);
        if (db) sqlite3_close(db);
        return false;
    }
    struct Closer {
        sqlite3* d;
        ~Closer() { sqlite3_close(d); }
    } closer{db};
    auto out = [&](const wchar_t* name) { return std::ofstream(fs::path(dir) / name, std::ios::binary); };
    std::vector<Row> rows;
    {
        auto f = out(L"class_by_type.csv");
        if (!f) {
            *error = "cannot write into " + Narrow(dir);
            return false;
        }
        WriteRow(f, {"kind", "type", "class", "count"});
        if (!Query(db, "SELECT 'record', type, record_class, count(*) FROM records WHERE status='ok' GROUP BY type, record_class ORDER BY type, 4 DESC", &rows, error)) return false;
        if (!Query(db, "SELECT 'field', type, class, count(*) FROM decisions GROUP BY type, class ORDER BY type, 4 DESC", &rows, error)) return false;
        for (const auto& r : rows) WriteRow(f, r);
    }
    {
        auto f = out(L"field_rules.csv");
        Row head = {"type", "field", "rows", "conflict_rows"};
        for (const char* c : kFieldClasses) head.push_back(c);
        for (const char* r : {"share_r_winner", "share_r_last_change", "share_r_merge", "share_r_base", "best_rule", "best_share"}) head.push_back(r);
        WriteRow(f, head);
        rows.clear();
        if (!Query(db, "SELECT type, field, count(*), sum(conflict)" + ClassSums() +
                           ", sum(r_winner), sum(r_last_change), sum(r_merge), sum(r_base) FROM decisions GROUP BY type, field ORDER BY type, 3 DESC",
                   &rows, error))
            return false;
        const size_t nc = sizeof(kFieldClasses) / sizeof(kFieldClasses[0]);
        for (const auto& r : rows) {
            Row o(r.begin(), r.begin() + static_cast<std::ptrdiff_t>(4 + nc));
            RuleColumns(r, 4 + nc, std::atof(r[2].c_str()), &o);
            WriteRow(f, o);
        }
    }
    {
        auto f = out(L"rules_by_class.csv");
        WriteRow(f, {"type", "class", "rows", "share_r_winner", "share_r_last_change", "share_r_merge", "share_r_base", "best_rule", "best_share"});
        rows.clear();
        if (!Query(db, "SELECT type, class, count(*), sum(r_winner), sum(r_last_change), sum(r_merge), sum(r_base) FROM decisions GROUP BY type, class ORDER BY type, 3 DESC", &rows, error))
            return false;
        for (const auto& r : rows) {
            Row o = {r[0], r[1], r[2]};
            RuleColumns(r, 3, std::atof(r[2].c_str()), &o);
            WriteRow(f, o);
        }
    }
    {
        auto f = out(L"plugin_summary.csv");
        Row head = {"plugin", "slice", "status", "patch_like", "desc_tags", "records", "overrides", "scanned_records"};
        for (const char* c : kRecordClasses) head.push_back(c);
        head.push_back("not_ok");
        WriteRow(f, head);
        std::string sums;
        for (const char* c : kRecordClasses) sums += std::string(", coalesce(sum(r.record_class='") + c + "' AND r.status='ok'),0)";
        rows.clear();
        if (!Query(db, "SELECT p.name, p.slice, p.status, p.patch_like, p.desc_tags, p.records, p.overrides, p.scanned_records" + sums +
                           ", coalesce(sum(r.status<>'ok'),0) FROM plugins p LEFT JOIN records r ON r.plugin_id=p.id GROUP BY p.id ORDER BY p.name",
                   &rows, error))
            return false;
        for (const auto& r : rows) WriteRow(f, r);
    }
    return true;
}

}  // namespace skqe::decisions
