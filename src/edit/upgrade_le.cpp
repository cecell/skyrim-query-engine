#include "edit/upgrade_le.h"

#include <windows.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <set>
#include <unordered_map>
#include <unordered_set>

#include "edit/ops.h"
#include "pattern_engine.h"
#include "plugin.h"

namespace skqe::edit {
namespace {

constexpr uint16_t kSeFormVersion = 44;
constexpr float kSeHedrVersion = 1.71f;
constexpr size_t kMaxExamples = 5;

uint32_t U32(const uint8_t* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}
uint16_t U16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }
void PutU32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}
void PutU16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
}
float F32(const uint8_t* p) {
    float f;
    std::memcpy(&f, p, 4);
    return f;
}
void PutF32(uint8_t* p, float f) { std::memcpy(p, &f, 4); }
void AppendF32(Bytes* b, float f) {
    uint8_t t[4];
    PutF32(t, f);
    b->insert(b->end(), t, t + 4);
}
void AppendU32(Bytes* b, uint32_t v) {
    uint8_t t[4];
    PutU32(t, v);
    b->insert(b->end(), t, t + 4);
}

bool SigIs(const Sig& s, const char* t) { return std::memcmp(s.data(), t, 4) == 0; }

std::string Lower(std::string s) {
    for (char& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string Hex6(uint32_t v) {
    char b[8];
    snprintf(b, sizeof(b), "%06X", v & 0xFFFFFF);
    return b;
}

std::string Narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}
std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

bool IsPlacedType(const std::string& t) {
    return t == "REFR" || t == "ACHR" || t == "PMIS" || t == "PARW" || t == "PGRE" || t == "PBEA" || t == "PFLA" ||
           t == "PCON" || t == "PBAR" || t == "PHZD";
}

// Group types whose label is a FormID.
bool GroupLabelIsForm(uint32_t type) { return type == 1 || type == 6 || type == 7 || type == 8 || type == 9 || type == 10; }

// A record's subrecords, editable; unchanged ones keep viewing the input.
struct Body {
    Bytes storage;
    std::deque<Bytes> added;
    std::vector<SubView> subs;
    bool changed = false;

    std::string Sig(size_t i) const { return SigText(subs[i].sig); }
    Bytes Copy(size_t i) const { return Bytes(subs[i].data, subs[i].data + subs[i].size); }
    void Set(size_t i, Bytes b) {
        added.push_back(std::move(b));
        subs[i].data = added.back().data();
        subs[i].size = added.back().size();
        subs[i].viaXxxx = subs[i].size > 0xFFFF;
        subs[i].sizeField = subs[i].viaXxxx ? 0 : static_cast<uint16_t>(subs[i].size);
        changed = true;
    }
    void Rename(size_t i, const char* sig) {
        std::memcpy(subs[i].sig.data(), sig, 4);
        changed = true;
    }
    void Insert(size_t i, const char* sig, Bytes b) {
        added.push_back(std::move(b));
        SubView s;
        std::memcpy(s.sig.data(), sig, 4);
        s.data = added.back().data();
        s.size = added.back().size();
        s.viaXxxx = s.size > 0xFFFF;
        s.sizeField = s.viaXxxx ? 0 : static_cast<uint16_t>(s.size);
        subs.insert(subs.begin() + static_cast<std::ptrdiff_t>(i), s);
        changed = true;
    }
    void Erase(size_t i) {
        subs.erase(subs.begin() + static_cast<std::ptrdiff_t>(i));
        changed = true;
    }
    size_t Find(const char* sig, size_t from = 0) const {
        for (size_t i = from; i < subs.size(); ++i)
            if (SigIs(subs[i].sig, sig)) return i;
        return SIZE_MAX;
    }
};

// Traces every subrecord with the running context the decoder keeps.
std::vector<std::vector<TraceLeaf>> TraceAll(const std::string& rt, uint16_t formVersion, bool localized,
                                             const std::vector<SubView>& subs, const PatternCatalog& cat,
                                             std::vector<bool>* decoded) {
    std::vector<std::vector<TraceLeaf>> out(subs.size());
    decoded->assign(subs.size(), false);
    DecodeContext ctx;
    ctx.rt = rt;
    ctx.formVersion = formVersion;
    ctx.localized = localized;
    int64_t lastEpft = 0;
    for (size_t i = 0; i < subs.size(); ++i) {
        const SubView& s = subs[i];
        std::string fs = SigText(s.sig);
        if (rt == "PERK") {
            if (fs == "PRKE") lastEpft = 0;
            else if (fs == "EPFT" && s.size) lastEpft = s.data[0];
            ctx.epft = lastEpft;
        }
        if (rt == "GMST" && fs == "EDID" && s.size) ctx.edidPrefix = std::string(1, static_cast<char>(tolower(s.data[0])));
        if (rt == "PACK" && fs == "ANAM") {
            ctx.lastAnam.assign(reinterpret_cast<const char*>(s.data), strnlen(reinterpret_cast<const char*>(s.data), s.size));
        }
        const Pattern* pat = cat.Find(rt, fs);
        if (!pat) continue;
        ctx.fsig = fs;
        try {
            TraceSubrecord(*pat, s.data, s.size, ctx, &out[i]);
            (*decoded)[i] = true;
        } catch (const std::exception&) {
            out[i].clear();
        }
    }
    return out;
}

// The masters as the Creation Kit loads them: each master's own masters first.
class Masters {
public:
    bool Load(const std::wstring& dir, const std::vector<std::string>& masters, const PatternCatalog& cat,
              std::vector<std::string>* warnings) {
        std::error_code ec;
        for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
            std::string n = Narrow(e.path().filename().wstring());
            fileCase_[Lower(n)] = n;
        }
        if (ec) {
            warnings->push_back("cannot list " + Narrow(dir) + ": masters not loaded");
            return false;
        }
        std::set<std::string> visiting;
        bool ok = true;
        std::function<void(const std::string&)> add = [&](const std::string& name) {
            std::string low = Lower(name);
            if (index_.count(low) || visiting.count(low)) return;
            visiting.insert(low);
            auto fc = fileCase_.find(low);
            if (fc == fileCase_.end()) {
                warnings->push_back("master " + name + " is not in " + Narrow(dir) + ": rules that need it skipped");
                ok = false;
                return;
            }
            std::string err;
            auto p = Plugin::Open((std::filesystem::path(dir) / Widen(fc->second)).wstring(), cat, &err, "english");
            if (!p) {
                warnings->push_back("master " + name + ": " + err);
                ok = false;
                return;
            }
            for (const auto& m : p->mastersUtf8()) add(m);
            Loaded l;
            l.name = fc->second;
            for (const auto& m : p->mastersUtf8()) l.mastersLower.push_back(Lower(m));
            l.plugin = std::move(p);
            index_[low] = order_.size();
            order_.push_back(std::move(l));
        };
        for (const auto& m : masters) add(m);
        return ok;
    }

    bool Has(const std::string& name) const { return index_.count(Lower(name)) != 0; }
    size_t Count() const { return order_.size(); }
    std::string FileCase(const std::string& name) const {
        auto it = fileCase_.find(Lower(name));
        return it == fileCase_.end() ? name : it->second;
    }
    std::vector<std::string> MastersOf(const std::string& name) const {
        auto it = index_.find(Lower(name));
        if (it == index_.end()) return {};
        return order_[it->second].plugin->mastersUtf8();
    }

    struct Hit {
        const Plugin* plugin = nullptr;
        const Record* record = nullptr;
    };
    // The last loaded copy of a form, by its owner's name and object ID.
    bool Winner(const std::string& owner, uint32_t id, Hit* hit) const {
        std::string low = Lower(owner);
        for (size_t k = order_.size(); k-- > 0;) {
            const Loaded& l = order_[k];
            uint32_t idx = UINT32_MAX;
            if (Lower(l.name) == low) {
                idx = static_cast<uint32_t>(l.mastersLower.size());
            } else {
                for (size_t m = 0; m < l.mastersLower.size(); ++m)
                    if (l.mastersLower[m] == low) idx = static_cast<uint32_t>(m);
            }
            if (idx == UINT32_MAX) continue;
            if (const Record* r = l.plugin->Find(idx << 24 | (id & 0xFFFFFF))) {
                hit->plugin = l.plugin.get();
                hit->record = r;
                return true;
            }
        }
        return false;
    }

private:
    struct Loaded {
        std::string name;
        std::vector<std::string> mastersLower;
        std::unique_ptr<Plugin> plugin;
    };
    std::vector<Loaded> order_;
    std::map<std::string, size_t> index_;
    std::map<std::string, std::string> fileCase_;
};

// One raw subrecord of a master's record.
bool MasterSub(const Masters::Hit& h, const char* sig, Bytes* out) {
    std::vector<Plugin::RawSub> subs;
    if (!h.plugin->RawSubrecords(*h.record, &subs)) return false;
    for (auto& s : subs) {
        if (s.sig == sig) {
            *out = std::move(s.bytes);
            return true;
        }
    }
    return false;
}

struct Upgrader {
    Document& doc;
    const PatternCatalog& cat;
    const FieldOrder& order;
    const LeUpgradeOptions& opt;
    LeUpgradeResult& res;

    std::vector<std::string> masters;
    uint32_t self = 0;
    bool localized = false;
    std::unordered_set<uint32_t> present;  // stored FormIDs of records in the file (after the index fix)
    Masters mastersLoaded;
    bool haveMasters = false;
    std::set<uint32_t> dropped;  // stored FormIDs dropped

    Upgrader(Document& d, const PatternCatalog& c, const FieldOrder& o, const LeUpgradeOptions& op, LeUpgradeResult& r)
        : doc(d), cat(c), order(o), opt(op), res(r) {}

    void Did(const char* rule, const std::string& form) {
        LeUpgradeRule& r = res.applied[rule];
        ++r.count;
        if (r.examples.size() < kMaxExamples) r.examples.push_back(form);
    }
    void NotDone(const char* rule, const std::string& form) {
        LeUpgradeRule& r = res.notDone[rule];
        ++r.count;
        if (r.examples.size() < kMaxExamples) r.examples.push_back(form);
    }

    std::string OwnerOf(uint32_t stored) const {
        uint32_t h = stored >> 24;
        return h < masters.size() ? masters[h] : doc.name();
    }
    std::string FormKey(uint32_t stored) const { return OwnerOf(stored) + ":" + Hex6(stored); }

    // The index fix: a FormID whose index is past the master list is the plugin's own.
    uint32_t FixIndex(uint32_t v) const {
        if (v == 0) return v;
        return (v >> 24) > self ? (self << 24 | (v & 0xFFFFFF)) : v;
    }

    // The master owning this FormID is loaded, so the masters can answer for it.
    bool Knows(uint32_t stored) const { return haveMasters && mastersLoaded.Has(OwnerOf(stored)); }

    bool Exists(uint32_t stored) const {
        if (stored == 0) return true;
        if (present.count(stored)) return true;
        if ((stored >> 24) >= self) return false;
        if (!Knows(stored)) return true;  // can't tell
        Masters::Hit h;
        return mastersLoaded.Winner(OwnerOf(stored), stored, &h);
    }

    // --- placement of a new subrecord --------------------------------------

    int Rank(const std::string& rt, const Sig& s) const {
        const auto* o = order.Of(rt);
        if (!o) return INT_MAX;
        int best = INT_MAX;
        for (const auto& e : *o)
            if (e.sig == s) best = std::min(best, e.position);
        return best;
    }
    size_t PlaceOf(const std::string& rt, const Body& b, const char* sig) const {
        Sig s;
        std::memcpy(s.data(), sig, 4);
        int r = Rank(rt, s);
        if (r == INT_MAX) return b.subs.size();
        for (size_t i = b.subs.size(); i-- > 0;) {
            int ri = Rank(rt, b.subs[i].sig);
            if (ri != INT_MAX && ri < r) return i + 1;
        }
        return 0;
    }

    // --- the rules ---------------------------------------------------------

    // Bytes the SE format leaves unused, or where the Creation Kit writes
    // leftover memory: written as zero.
    struct ZeroRule {
        const char* rt;  // "*" any type, "@" placed references
        const char* sig;
        std::vector<std::pair<size_t, size_t>> ranges;  // inclusive
        const char* rule;
    };
    static const std::vector<ZeroRule>& ZeroRules() {
        static const std::vector<ZeroRule> k = {
            {"*", "CTDA", {{1, 3}, {10, 11}}, "unused_zeroed"},
            {"@", "XESP", {{5, 7}}, "unused_zeroed"},
            {"NPC_", "PRKR", {{5, 7}}, "unused_zeroed"},
            {"NPC_", "AIDT", {{7, 7}}, "unused_zeroed"},
            {"@", "XNDP", {{6, 7}}, "unused_zeroed"},
            {"@", "XLIG", {{17, 19}}, "unused_zeroed"},
            {"@", "XLOC", {{1, 3}, {9, 11}}, "unused_zeroed"},
            {"INFO", "TRDT", {{13, 15}, {21, 23}}, "unused_zeroed"},
            {"MGEF", "DATA", {{22, 23}}, "unused_zeroed"},
            {"WEAP", "DNAM", {{1, 3}, {14, 15}}, "unused_zeroed"},
            {"EFSH", "DATA", {{1, 3}, {398, 399}}, "unused_zeroed"},
            {"PACK", "PSDT", {{5, 7}}, "unused_zeroed"},
            {"PACK", "PFO2", {{13, 15}}, "unused_zeroed"},
            {"*", "DEST", {{6, 7}}, "unused_zeroed"},
            {"LAND", "VTXT", {}, ""},  // handled by its own rule
            // Leftover memory in a Creation Kit save: zero here.
            {"CELL", "XCLC", {{9, 11}}, "leftover_zeroed"},
            {"NPC_", "DNAM", {{42, 43}, {49, 51}}, "leftover_zeroed"},
            {"LAND", "VHGT", {{1093, 1095}}, "leftover_zeroed"},
            {"LAND", "ATXT", {{5, 5}}, "leftover_zeroed"},
            {"LAND", "BTXT", {{5, 5}}, "leftover_zeroed"},
        };
        return k;
    }

    void ZeroBytes(Body& b, size_t i, const std::string& rt, const std::string& form) {
        std::string fs = b.Sig(i);
        for (const ZeroRule& z : ZeroRules()) {
            if (fs != z.sig || z.ranges.empty()) continue;
            bool typeOk = std::strcmp(z.rt, "*") == 0 || (std::strcmp(z.rt, "@") == 0 ? IsPlacedType(rt) : rt == z.rt);
            if (!typeOk) continue;
            const SubView& s = b.subs[i];
            bool any = false;
            for (auto [a, e] : z.ranges)
                for (size_t k = a; k <= e && k < s.size; ++k) any = any || s.data[k] != 0;
            if (!any) continue;
            Bytes c = b.Copy(i);
            for (auto [a, e] : z.ranges)
                for (size_t k = a; k <= e && k < c.size(); ++k) c[k] = 0;
            b.Set(i, std::move(c));
            Did(z.rule, form + " " + fs);
        }
        // GetVMQuestVariable (629): parameter 2 holds a pointer slot, written
        // as leftover memory.
        if (fs == "CTDA" && b.subs[i].size >= 20 && U16(b.subs[i].data + 8) == 629 && U32(b.subs[i].data + 16) != 0) {
            Bytes c = b.Copy(i);
            PutU32(c.data() + 16, 0);
            b.Set(i, std::move(c));
            Did("leftover_zeroed", form + " CTDA 629");
        }
    }

    // FormIDs with an index past the master list, in the record's fields.
    void FixIndexes(Body& b, const std::vector<std::vector<TraceLeaf>>& traces, const std::string& form) {
        for (size_t i = 0; i < b.subs.size(); ++i) {
            Bytes c;
            for (const TraceLeaf& l : traces[i]) {
                if (!l.pattern || !LeafIsFormId(*l.pattern) || l.size != 4) continue;
                uint32_t v = U32(b.subs[i].data + l.offset);
                uint32_t f = FixIndex(v);
                if (f == v) continue;
                if (c.empty()) c = b.Copy(i);
                PutU32(c.data() + l.offset, f);
            }
            if (!c.empty()) {
                b.Set(i, std::move(c));
                Did("formid_index_past_masters", form + " " + b.Sig(i));
            }
        }
    }

    // A length-prefixed text leaf: u16 length, then that many bytes.
    static bool IsWString(const TraceLeaf& l, const uint8_t* data) {
        return l.value.IsString() && l.size >= 2 && U16(data + l.offset) == l.size - 2;
    }

    // VMAD: trailing NULs dropped from script and property names (not from text values).
    void VmadNames(Body& b, size_t i, const std::vector<TraceLeaf>& leaves, const std::string& form) {
        const SubView& s = b.subs[i];
        std::map<std::string, std::string> byPath;
        for (const TraceLeaf& l : leaves)
            if (l.value.IsString()) byPath[l.path] = l.value.AsString();
        auto isTextValue = [&](const std::string& path) {
            for (size_t k = path.find("[3]"); k != std::string::npos; k = path.find("[3]", k + 1)) {
                auto it = byPath.find(path.substr(0, k) + "[1]");
                if (it != byPath.end() && it->second.find("String") != std::string::npos) return true;
            }
            return false;
        };
        std::vector<std::pair<size_t, size_t>> cuts;  // offset of the u16, NULs to drop
        for (const TraceLeaf& l : leaves) {
            if (!IsWString(l, s.data)) continue;
            size_t n = l.size - 2, t = 0;
            while (t < n && s.data[l.offset + 2 + n - 1 - t] == 0) ++t;
            if (!t || isTextValue(l.path)) continue;
            cuts.push_back({l.offset, t});
        }
        if (cuts.empty()) return;
        std::sort(cuts.begin(), cuts.end());
        Bytes out;
        size_t pos = 0;
        for (auto [off, t] : cuts) {
            out.insert(out.end(), s.data + pos, s.data + off);
            uint16_t len = U16(s.data + off);
            uint8_t lb[2];
            PutU16(lb, static_cast<uint16_t>(len - t));
            out.insert(out.end(), lb, lb + 2);
            out.insert(out.end(), s.data + off + 2, s.data + off + 2 + (len - t));
            pos = off + 2 + len;
        }
        out.insert(out.end(), s.data + pos, s.data + s.size);
        b.Set(i, std::move(out));
        Did("vmad_name_nul_dropped", form);
    }

    void ReverseRepeated(Body& b, const char* sig, const std::string& form) {
        std::vector<size_t> at;
        for (size_t i = 0; i < b.subs.size(); ++i)
            if (SigIs(b.subs[i].sig, sig)) at.push_back(i);
        if (at.size() < 2) return;
        std::vector<SubView> v;
        for (size_t i : at) v.push_back(b.subs[i]);
        bool same = true;
        for (size_t k = 0; k < v.size(); ++k) {
            const SubView& x = v[k];
            const SubView& y = v[v.size() - 1 - k];
            same = same && x.size == y.size && (x.size == 0 || std::memcmp(x.data, y.data, x.size) == 0);
        }
        if (same) return;
        std::reverse(v.begin(), v.end());
        for (size_t k = 0; k < at.size(); ++k) b.subs[at[k]] = v[k];
        b.changed = true;
        Did("list_reversed", form + " " + sig);
    }

    void ReverseItems(Body& b, size_t i, size_t width, const std::string& form) {
        const SubView& s = b.subs[i];
        size_t n = s.size / width;
        if (n < 2 || s.size % width) return;
        Bytes c(s.size);
        for (size_t k = 0; k < n; ++k) std::memcpy(c.data() + k * width, s.data + (n - 1 - k) * width, width);
        if (std::memcmp(c.data(), s.data, s.size) == 0) return;
        std::string fs = b.Sig(i);
        b.Set(i, std::move(c));
        Did("list_reversed", form + " " + fs);
    }

    // REGN: the region data entries (RDAT and what follows each) in reverse order.
    void ReverseRegionData(Body& b, const std::string& form) {
        size_t first = b.Find("RDAT");
        if (first == SIZE_MAX) return;
        std::vector<std::vector<SubView>> entries;
        for (size_t i = first; i < b.subs.size(); ++i) {
            if (SigIs(b.subs[i].sig, "RDAT") || entries.empty()) entries.emplace_back();
            entries.back().push_back(b.subs[i]);
        }
        if (entries.size() < 2) return;
        std::reverse(entries.begin(), entries.end());
        std::vector<SubView> subs(b.subs.begin(), b.subs.begin() + static_cast<std::ptrdiff_t>(first));
        for (auto& e : entries) subs.insert(subs.end(), e.begin(), e.end());
        b.subs = std::move(subs);
        b.changed = true;
        Did("list_reversed", form + " RDAT");
    }

    void Lists(Body& b, const std::string& rt, const std::string& form) {
        if (opt.keepOrder) return;
        if (rt == "CELL") {
            size_t i = b.Find("XCLR");
            if (i != SIZE_MAX) ReverseItems(b, i, 4, form);
        }
        if (rt == "HDPT") ReverseRepeated(b, "HNAM", form);
        if (rt == "MGEF") ReverseRepeated(b, "ESCE", form);
        if (IsPlacedType(rt)) {
            ReverseRepeated(b, "XAPR", form);
            ReverseRepeated(b, "XLRM", form);
        }
        if (rt == "REGN") {
            for (size_t i = 0; i < b.subs.size(); ++i)
                if (SigIs(b.subs[i].sig, "RPLD")) ReverseItems(b, i, 8, form);
            ReverseRegionData(b, form);
        }
    }

    // SE layouts and new SE fields.
    void Layouts(Body& b, const std::string& rt, Node* hdr, const std::string& form) {
        for (size_t i = 0; i < b.subs.size(); ++i) {
            const SubView& s = b.subs[i];
            std::string fs = b.Sig(i);
            if (fs == "BODT" && (rt == "ARMO" || rt == "ARMA" || rt == "RACE")) {
                if (s.size != 12) {
                    res.warnings.push_back(form + ": BODT of " + std::to_string(s.size) + " bytes left as it is");
                    continue;
                }
                Bytes c(8);
                std::memcpy(c.data(), s.data, 4);
                std::memcpy(c.data() + 4, s.data + 8, 4);
                bool nonPlayable = (s.data[4] & 0x10) != 0;
                b.Set(i, std::move(c));
                b.Rename(i, "BOD2");
                Did("bodt_to_bod2", form);
                if (nonPlayable && rt == "ARMO" && !(hdr->flags() & 0x4)) {
                    SetU32(hdr, 8, hdr->flags() | 0x4);
                    Did("armo_non_playable_flag", form);
                }
            } else if (rt == "WEAP" && fs == "CRDT" && s.size == 16) {
                Bytes c(24, 0);
                std::memcpy(c.data(), s.data, 2);       // damage
                std::memcpy(c.data() + 4, s.data + 4, 4);  // multiplier
                c[8] = s.data[8];                       // flags
                std::memcpy(c.data() + 16, s.data + 12, 4);  // critical effect
                b.Set(i, std::move(c));
                Did("weap_crdt_24", form);
            } else if (rt == "STAT" && fs == "DNAM" && s.size == 8) {
                Bytes c = b.Copy(i);
                AppendU32(&c, 0);
                b.Set(i, std::move(c));
                Did("stat_dnam_12", form);
            } else if (rt == "WRLD" && fs == "MNAM" && s.size == 16) {
                Bytes c = b.Copy(i);
                AppendF32(&c, 50000.0f);
                AppendF32(&c, 80000.0f);
                AppendF32(&c, 50.0f);
                b.Set(i, std::move(c));
                Did("wrld_mnam_camera", form);
            } else if (rt == "AMMO" && fs == "DATA" && s.size == 16) {
                Bytes c = b.Copy(i);
                AppendF32(&c, 0.1f);
                b.Set(i, std::move(c));
                Did("ammo_data_weight", form);
            } else if (rt == "WATR" && fs == "DNAM" && s.size == 228) {
                Bytes c = b.Copy(i);
                AppendF32(&c, 1.0f);
                b.Set(i, std::move(c));
                Did("watr_dnam_flowmap_scale", form);
            } else if (rt == "BOOK" && fs == "DATA" && s.size >= 2 && s.data[1] == 0xFF) {
                Bytes c = b.Copy(i);
                c[1] = 0;
                b.Set(i, std::move(c));
                Did("book_type_255_to_0", form);
            } else if (rt == "DIAL" && fs == "DATA" && s.size >= 4 && U16(s.data + 2) >= 20) {
                Bytes c = b.Copy(i);
                PutU16(c.data() + 2, static_cast<uint16_t>(U16(s.data + 2) + 6));
                b.Set(i, std::move(c));
                Did("dial_subtype_renumbered", form);
            }
        }
        auto addIfMissing = [&](const char* sig, Bytes value, const char* rule) {
            // A deleted override holds no fields: none are added to it.
            if ((hdr->flags() & kFlagDeleted) || b.Find(sig) != SIZE_MAX) return;
            b.Insert(PlaceOf(rt, b, sig), sig, std::move(value));
            Did(rule, form);
        };
        if (rt == "MGEF") addIfMissing("SNDD", {}, "mgef_sndd_added");
        if (rt == "WTHR") addIfMissing("HNAM", Bytes(16, 0), "wthr_hnam_added");
        if (rt == "LTEX") addIfMissing("INAM", Bytes(4, 0), "ltex_inam_added");
        if (rt == "WATR") addIfMissing("NAM5", Bytes{0}, "watr_nam5_added");
        if (rt == "ENCH") {
            Bytes enit;
            AppendU32(&enit, 0xFFFFFFFF);  // cost
            AppendU32(&enit, 0);           // flags
            AppendU32(&enit, 3);           // cast type
            AppendU32(&enit, 0xFFFFFFFF);  // amount
            AppendU32(&enit, 5);           // delivery
            AppendU32(&enit, 6);           // type
            AppendF32(&enit, 0.0f);        // charge time
            AppendU32(&enit, 0);           // base enchantment
            AppendU32(&enit, 0);           // worn restrictions
            addIfMissing("ENIT", std::move(enit), "ench_enit_added");
        }
    }

    // Values the SE format reads another way.
    void Values(Body& b, const std::string& rt, const std::string& form) {
        for (size_t i = 0; i < b.subs.size(); ++i) {
            const SubView& s = b.subs[i];
            std::string fs = b.Sig(i);
            if (IsPlacedType(rt) && fs == "DATA" && s.size >= 24 && F32(s.data + 20) < 0.0f) {
                Bytes c = b.Copy(i);
                PutF32(c.data() + 20, F32(s.data + 20) + 6.2831855f);
                b.Set(i, std::move(c));
                Did("rotation_z_positive", form);
            } else if (IsPlacedType(rt) && fs == "XPRM" && s.size >= 32 && U32(s.data + 28) == 3 &&
                       F32(s.data + 4) == 0.0f) {
                // A portal box with no depth gets a depth of 1.
                Bytes c = b.Copy(i);
                PutF32(c.data() + 4, 1.0f);
                b.Set(i, std::move(c));
                Did("xprm_zero_y_to_1", form);
            } else if (rt == "CLFM" && fs == "EDID" && std::memchr(s.data, '#', s.size)) {
                Bytes c;
                for (size_t k = 0; k < s.size; ++k)
                    if (s.data[k] != '#') c.push_back(s.data[k]);
                b.Set(i, std::move(c));
                Did("clfm_edid_hash_dropped", form);
            } else if (rt == "LAND" && fs == "VTXT") {
                Bytes c;
                bool changedHere = false;
                size_t n = s.size / 8;
                for (size_t k = 0; k < n; ++k) {
                    const uint8_t* e = s.data + k * 8;
                    float x = F32(e + 4);
                    int q = static_cast<int>(x * 255.0f);
                    if (q == 0) {
                        changedHere = true;
                        continue;
                    }
                    float y = static_cast<float>(q) / 255.0f;
                    uint8_t ent[8] = {e[0], e[1], 0, 0};
                    PutF32(ent + 4, y);
                    changedHere = changedHere || std::memcmp(ent, e, 8) != 0;
                    c.insert(c.end(), ent, ent + 8);
                }
                c.insert(c.end(), s.data + n * 8, s.data + s.size);
                if (!changedHere) continue;
                if (c.empty()) {
                    b.Erase(i);
                    --i;
                } else {
                    b.Set(i, std::move(c));
                }
                Did("land_vtxt_opacity_steps", form);
            }
        }
    }

    // Fields the SE Creation Kit doesn't write: empty, zero, or null.
    void EmptyFields(Body& b, const std::string& rt, const std::string& form) {
        static const std::set<std::pair<std::string, std::string>> kNullForm = {
            {"ARMO", "ETYP"}, {"ARMO", "BAMT"}, {"ARMO", "BIDS"}, {"ARMO", "TNAM"}, {"ARMO", "YNAM"}, {"ARMO", "ZNAM"},
            {"ARMO", "EITM"}, {"WEAP", "CNAM"}, {"WEAP", "SNAM"}, {"WEAP", "UNAM"}, {"PERK", "NNAM"}};
        for (size_t i = 0; i < b.subs.size(); ++i) {
            const SubView& s = b.subs[i];
            std::string fs = b.Sig(i);
            bool drop = false;
            if (kNullForm.count({rt, fs}) && s.size == 4 && U32(s.data) == 0) drop = true;
            if (rt == "WEAP" && fs == "NNAM" && (s.size == 0 || (s.size == 1 && s.data[0] == 0))) drop = true;
            if (rt == "CELL" && fs == "EDID" && (s.size == 0 || (s.size == 1 && s.data[0] == 0))) drop = true;
            if (rt == "NPC_" && fs == "SPCT" && s.size == 4 && U32(s.data) == 0 && b.Find("SPLO") == SIZE_MAX) drop = true;
            if (rt == "MGEF" && fs == "KSIZ" && s.size == 4 && U32(s.data) == 0) {
                size_t k = b.Find("KWDA");
                if (k == SIZE_MAX || b.subs[k].size == 0) {
                    if (k != SIZE_MAX) {
                        b.Erase(k);
                        if (k < i) --i;
                    }
                    drop = true;
                }
            }
            if (drop) {
                b.Erase(i);
                --i;
                Did("empty_field_dropped", form + " " + fs);
                continue;
            }
            if (fs == "DESC" && !localized && s.size == 4 && U32(s.data) == 0) {
                b.Set(i, Bytes{0});
                Did("desc_string_id_to_empty_text", form);
            }
        }
    }

    // --- records -----------------------------------------------------------

    // Why a record would be dropped by the Creation Kit; empty if kept.
    std::string DropReason(const Node& n, const std::string& rt, uint32_t id, const Body* b, uint32_t world) {
        bool own = (id >> 24) >= self;
        if (own && (n.flags() & kFlagDeleted)) return "deleted_own_record";
        if (IsPlacedType(rt) && b) {
            size_t k = b->Find("NAME");
            if (k != SIZE_MAX && b->subs[k].size == 4) {
                uint32_t base = FixIndex(U32(b->subs[k].data));
                if (present.count(base)) {
                    // in this plugin (its own, or injected into a master's ID space)
                } else if ((base >> 24) >= self) {
                    if (base && !present.count(base)) return "reference_base_missing";
                } else if (base && Knows(base)) {
                    Masters::Hit h;
                    if (!mastersLoaded.Winner(OwnerOf(base), base, &h)) return "reference_base_missing";
                    if (h.record->flags & kFlagDeleted) return "reference_base_deleted";
                }
            }
        }
        if (!own && Knows(id)) {
            Masters::Hit h;
            if (mastersLoaded.Winner(OwnerOf(id), id, &h) && h.record->type != rt) return "override_of_other_type";
        }
        if (rt == "LAND" && world && (Knows(world) || present.count(world))) {
            if (WorldUsesParentLand(world)) return "land_in_world_using_parent_land";
        }
        return {};
    }

    std::map<uint32_t, bool> worldCache;
    bool WorldUsesParentLand(uint32_t world) {
        auto it = worldCache.find(world);
        if (it != worldCache.end()) return it->second;
        Bytes wnam, pnam;
        bool found = false;
        if (const auto* paths = doc.Find(world)) {
            const Node* n = doc.At(paths->front());
            Bytes scratch;
            const uint8_t* body;
            size_t size;
            if (n && Document::PlainBody(*n, &scratch, &body, &size)) {
                ParsedBody p = ParseBody(body, size);
                for (const SubView& s : p.subs) {
                    if (SigIs(s.sig, "WNAM")) wnam.assign(s.data, s.data + s.size);
                    if (SigIs(s.sig, "PNAM")) pnam.assign(s.data, s.data + s.size);
                }
                found = true;
            }
        }
        if (!found && (world >> 24) < self) {
            Masters::Hit h;
            if (mastersLoaded.Winner(OwnerOf(world), world, &h)) {
                MasterSub(h, "WNAM", &wnam);
                MasterSub(h, "PNAM", &pnam);
            }
        }
        bool uses = wnam.size() == 4 && U32(wnam.data()) != 0 && pnam.size() >= 1 && (pnam[0] & 1);
        worldCache[world] = uses;
        return uses;
    }

    void MasterRules(Body& b, const std::string& rt, uint32_t id, const std::string& form) {
        bool override = (id >> 24) < self;
        if (rt == "QUST") {
            size_t i = b.Find("DNAM");
            if (i != SIZE_MAX && b.subs[i].size >= 4) {
                bool inMaster = false, known = true;
                if (override) {
                    if (Knows(id)) {
                        Masters::Hit h;
                        inMaster = mastersLoaded.Winner(OwnerOf(id), id, &h) && h.record->type == "QUST";
                    } else {
                        // Without its master the byte would be a guess: left as it is.
                        known = false;
                        NotDone("qust_override_not_checked_against_masters", form);
                    }
                }
                uint8_t want = inMaster ? 0x41 : 0xFF;
                if (known && b.subs[i].data[3] != want) {
                    Bytes c = b.Copy(i);
                    c[3] = want;
                    b.Set(i, std::move(c));
                    Did(inMaster ? "qust_version_override_65" : "qust_version_new_255", form);
                }
            }
        }
        if (rt == "NPC_" && override) {
            size_t i = b.Find("ACBS");
            if (i != SIZE_MAX && b.subs[i].size >= 4) {
                if (!Knows(id)) {
                    NotDone("npc_preset_flag_not_checked", form);
                } else {
                    Masters::Hit h;
                    Bytes acbs;
                    if (mastersLoaded.Winner(OwnerOf(id), id, &h) && h.record->type == "NPC_" && MasterSub(h, "ACBS", &acbs) &&
                        acbs.size() >= 4 && (acbs[0] & 0x4) && !(b.subs[i].data[0] & 0x4)) {
                        Bytes c = b.Copy(i);
                        c[0] |= 0x4;
                        b.Set(i, std::move(c));
                        Did("npc_chargen_preset_flag_from_master", form);
                    }
                }
            }
        }
    }

    // List entries (a subrecord repeated in the record, led by a FormID) pointing at an own form that
    // doesn't exist.
    void MissingOwnEntries(Body& b, const std::vector<std::vector<TraceLeaf>>& traces, const std::string& form) {
        std::map<std::string, int> occurs;
        for (const SubView& s : b.subs) ++occurs[SigText(s.sig)];
        std::vector<size_t> drop;
        for (size_t i = 0; i < b.subs.size() && i < traces.size(); ++i) {
            const SubView& s = b.subs[i];
            if (occurs[SigText(s.sig)] < 2 || (s.size != 4 && s.size != 8)) continue;
            bool lead = false;
            for (const TraceLeaf& l : traces[i]) lead = lead || (l.offset == 0 && l.size == 4 && l.pattern && LeafIsFormId(*l.pattern));
            if (!lead) continue;
            uint32_t f = FixIndex(U32(s.data));
            if (f == 0 || (f >> 24) < self || present.count(f)) continue;
            drop.push_back(i);
        }
        for (size_t k = drop.size(); k-- > 0;) {
            std::string fs = b.Sig(drop[k]);
            if (opt.ckDrops) {
                b.Erase(drop[k]);
                Did("list_entry_missing_form_dropped", form + " " + fs);
            } else {
                NotDone("list_entry_missing_form", form + " " + fs);
            }
        }
    }

    // LAND: SE draws five alpha layers per quadrant; the alpha of a sixth (layer index 5 and up) goes, its
    // ATXT stays.
    void LandLayersPastFive(Body& b, const std::string& form) {
        for (size_t i = 0; i + 1 < b.subs.size(); ++i) {
            if (!SigIs(b.subs[i].sig, "ATXT") || b.subs[i].size < 8 || !SigIs(b.subs[i + 1].sig, "VTXT")) continue;
            if (U16(b.subs[i].data + 6) < 5) continue;
            if (opt.ckDrops) {
                b.Erase(i + 1);
                Did("land_alpha_layer_past_5_dropped", form);
            } else {
                NotDone("land_alpha_layer_past_5", form);
            }
        }
    }

    // Reported only: what the Creation Kit refreshes from loaded masters or rebuilds.
    void ReportOnly(const Body& b, const std::string& rt, const std::string& form) {
        auto has = [&](const char* sig) {
            size_t i = b.Find(sig);
            return i != SIZE_MAX && b.subs[i].size >= 4 && U32(b.subs[i].data) != 0;
        };
        if (rt == "WEAP" && has("CNAM")) NotDone("template_refresh_weap_cnam", form);
        if (rt == "ARMO" && has("TNAM")) NotDone("template_refresh_armo_tnam", form);
        if (rt == "NPC_" && has("TPLT")) NotDone("template_refresh_npc_tplt", form);
        if (rt == "NAVI") NotDone("navi_rebuilt_from_load_order", form);
        if (rt == "NAVM") NotDone("navm_grid_recomputed", form);
        if (rt == "DOBJ") NotDone("dobj_rewritten_to_se_list", form);
        if (rt == "LCTN") NotDone("lctn_lists_rewritten_against_master", form);
    }

    // REFR.XPTL (LE room portal data): an SE Creation Kit save never writes it.
    void PortalData(Body& b, const std::string& rt, const std::string& form) {
        if (!IsPlacedType(rt)) return;
        for (size_t i = b.Find("XPTL"); i != SIZE_MAX; i = b.Find("XPTL")) {
            if (!opt.ckDrops) {
                NotDone("refr_xptl", form);
                return;
            }
            b.Erase(i);
            Did("refr_xptl_dropped", form);
        }
    }

    NodePtr Record(const NodePtr& np, uint32_t world, bool* drop) {
        const Node& n = *np;
        *drop = false;
        std::string rt = SigText(n.sig());
        uint32_t oldId = n.formId();
        uint32_t id = FixIndex(oldId);
        std::string form = FormKey(id);
        uint16_t fv = n.formVersion();

        auto c = std::make_shared<Node>(n);
        c->span = nullptr;
        c->spanSize = 0;
        if (id != oldId) {
            SetU32(c.get(), 12, id);
            Did("formid_index_past_masters", form + " record");
        }
        Body b;
        Bytes scratch;
        const uint8_t* body;
        size_t size;
        bool parsed = false;
        if (Document::PlainBody(n, &scratch, &body, &size)) {
            b.storage.assign(body, body + size);
            ParsedBody p = ParseBody(b.storage.data(), b.storage.size());
            if (p.issue == BodyIssue::None) {
                b.subs = std::move(p.subs);
                parsed = true;
            }
        }
        const bool converted = fv < kSeFormVersion;
        std::string why = DropReason(n, rt, id, converted && parsed ? &b : nullptr, world);
        if (!why.empty()) {
            if (opt.ckDrops) {
                Did(why.c_str(), form);
                *drop = true;
                return nullptr;
            }
            NotDone(why.c_str(), form);
        }
        // Form 44 tells the game to read the SE layout: it is written only on records whose layout is converted
        // here (or needs no change). The rest keep their form version (FormID indexes are still fixed).
        const char* keep = nullptr;
        if (converted) {
            if (!parsed) keep = "form_version_kept_body_unreadable";
            else if (fv < 40) keep = "form_version_kept_older_than_40";
            else if (BodtNotConvertible(b, rt)) keep = "form_version_kept_bodt_not_12_bytes";
        }
        if (!converted || keep) {
            if (keep) NotDone(keep, form + " " + rt);
            if (!parsed) return id == oldId ? np : c;
            std::vector<bool> decoded;
            auto traces = TraceAll(rt, fv, localized, b.subs, cat, &decoded);
            FixIndexes(b, traces, form);
            if (!b.changed) return id == oldId ? np : c;
            SetBody(c.get(), b);
            return c;
        }
        c->header[20] = static_cast<uint8_t>(kSeFormVersion);
        c->header[21] = 0;
        Did("form_version_44", form);

        std::vector<bool> decoded;
        auto traces = TraceAll(rt, fv, localized, b.subs, cat, &decoded);
        FixIndexes(b, traces, form);
        for (size_t i = 0; i < b.subs.size(); ++i)
            if (SigIs(b.subs[i].sig, "VMAD")) VmadNames(b, i, traces[i], form);
        for (size_t i = 0; i < b.subs.size(); ++i) ZeroBytes(b, i, rt, form);
        MissingOwnEntries(b, traces, form);
        if (rt == "LAND") LandLayersPastFive(b, form);
        Layouts(b, rt, c.get(), form);
        Values(b, rt, form);
        EmptyFields(b, rt, form);
        MasterRules(b, rt, id, form);
        Lists(b, rt, form);
        ReportOnly(b, rt, form);
        PortalData(b, rt, form);

        if (b.changed) SetBody(c.get(), b);
        return c;
    }

    static void SetBody(Node* c, const Body& b) {
        auto plain = std::make_shared<Bytes>();
        EmitBody(b.subs, plain.get());
        c->plain = plain;
        c->stored = nullptr;
        c->storedSize = 0;
        c->owned.reset();
    }

    // A BODT the SE layout can't be made from (it is converted only from its 12-byte form).
    static bool BodtNotConvertible(const Body& b, const std::string& rt) {
        if (rt != "ARMO" && rt != "ARMA" && rt != "RACE") return false;
        for (size_t i = 0; i < b.subs.size(); ++i)
            if (SigIs(b.subs[i].sig, "BODT") && b.subs[i].size != 12) return true;
        return false;
    }

    // A group's children; null for a group left empty by drops.
    NodePtr Group(const NodePtr& g, uint32_t world) {
        uint32_t type = g->groupType();
        uint32_t label = g->groupLabel();
        if (type == 1) world = FixIndex(label);
        auto c = std::make_shared<Node>(*g);
        c->span = nullptr;
        c->spanSize = 0;
        if (GroupLabelIsForm(type)) SetU32(c.get(), 8, FixIndex(label));
        c->children.clear();
        bool skipChildrenOf = false;
        uint32_t droppedParent = 0;
        for (const NodePtr& k : g->children) {
            if (k->isGroup) {
                // The children of a dropped record go with it.
                if (skipChildrenOf && GroupLabelIsForm(k->groupType()) && FixIndex(k->groupLabel()) == droppedParent) {
                    Did("children_of_dropped_record", FormKey(droppedParent));
                    continue;
                }
                NodePtr kg = Group(k, world);
                if (kg) c->children.push_back(kg);
                else Did("empty_group_dropped", FormKey(FixIndex(k->groupLabel())));
                continue;
            }
            bool drop = false;
            NodePtr r = Record(k, world, &drop);
            skipChildrenOf = drop;
            if (drop) {
                droppedParent = FixIndex(k->formId());
                dropped.insert(droppedParent);
                continue;
            }
            c->children.push_back(r);
        }
        // Groups stay as they were, also when drops empty them: an empty children group holds no data, and
        // which empty ones the Creation Kit writes depends on its own state.
        return c;
    }

    bool Header(std::string* error) {
        const Node& t = *doc.tes4();
        Body b;
        Bytes scratch;
        const uint8_t* body;
        size_t size;
        if (!Document::PlainBody(t, &scratch, &body, &size)) {
            *error = "the header will not inflate";
            return false;
        }
        b.storage.assign(body, body + size);
        ParsedBody p = ParseBody(b.storage.data(), b.storage.size());
        if (p.issue != BodyIssue::None) {
            *error = "the header can't be split into subrecords";
            return false;
        }
        b.subs = std::move(p.subs);
        size_t h = b.Find("HEDR");
        if (h == SIZE_MAX || b.subs[h].size < 12) {
            *error = "no usable HEDR";
            return false;
        }
        Bytes hedr = b.Copy(h);
        PutF32(hedr.data(), kSeHedrVersion);
        // Next object ID: kept, raised past the highest own object ID. The counter is the low 24 bits and the high
        // byte is kept as found (the add-record rule); it never passes FFFFFF.
        const uint32_t nextStored = U32(hedr.data() + 8);
        uint32_t next = nextStored & 0xFFFFFF, top = 0;
        bool anyOwn = false;
        for (const auto& [fid, paths] : doc.Index()) {
            if ((FixIndex(fid) >> 24) == self && !dropped.count(FixIndex(fid))) {
                top = std::max(top, fid & 0xFFFFFF);
                anyOwn = true;
            }
        }
        if (anyOwn && top >= next) {
            PutU32(hedr.data() + 8, (nextStored & 0xFF000000u) | std::min<uint32_t>(top + 1, 0xFFFFFF));
            Did("next_object_id_raised", doc.name());
        }
        b.Set(h, std::move(hedr));
        Did("hedr_version_1_71", doc.name());
        // Every MAST with an 8-byte zero DATA; names in their file's case.
        for (size_t i = 0; i < b.subs.size(); ++i) {
            if (!SigIs(b.subs[i].sig, "MAST")) continue;
            if (haveMasters) {
                std::string name(reinterpret_cast<const char*>(b.subs[i].data), strnlen(reinterpret_cast<const char*>(b.subs[i].data), b.subs[i].size));
                std::string fc = mastersLoaded.FileCase(name);
                if (fc != name) {
                    Bytes nb(fc.begin(), fc.end());
                    nb.push_back(0);
                    b.Set(i, std::move(nb));
                    Did("master_name_file_case", name + " -> " + fc);
                }
            }
            if (i + 1 < b.subs.size() && SigIs(b.subs[i + 1].sig, "DATA")) {
                const SubView& d = b.subs[i + 1];
                bool zero = d.size == 8;
                for (size_t k = 0; zero && k < 8; ++k) zero = d.data[k] == 0;
                if (!zero) {
                    b.Set(i + 1, Bytes(8, 0));
                    Did("master_data_zeroed", doc.name());
                }
            } else {
                b.Insert(i + 1, "DATA", Bytes(8, 0));
                Did("master_data_added", doc.name());
            }
            // A second DATA after a master's own one belongs to nothing.
            while (i + 2 < b.subs.size() && SigIs(b.subs[i + 2].sig, "DATA")) {
                b.Erase(i + 2);
                Did("header_stray_data_dropped", doc.name());
            }
        }
        for (const char* sig : {"CNAM", "SNAM"}) {
            size_t i = b.Find(sig);
            if (i != SIZE_MAX && b.subs[i].size > 0 && b.subs[i].data[b.subs[i].size - 1] != 0) {
                Bytes c = b.Copy(i);
                c.push_back(0);
                b.Set(i, std::move(c));
                Did("header_text_nul_added", std::string(doc.name()) + " " + sig);
            }
        }
        // ONAM: indexes past the master list fixed as everywhere; forms dropped leave it.
        size_t o = b.Find("ONAM");
        if (o != SIZE_MAX) {
            Bytes c;
            bool fixed = false;
            for (size_t k = 0; k + 4 <= b.subs[o].size; k += 4) {
                uint32_t v = U32(b.subs[o].data + k);
                uint32_t f = FixIndex(v);
                fixed = fixed || f != v;
                if (!dropped.count(f)) AppendU32(&c, f);
            }
            for (size_t k = b.subs[o].size - b.subs[o].size % 4; k < b.subs[o].size; ++k) c.push_back(b.subs[o].data[k]);
            if (fixed || c.size() != b.subs[o].size) {
                b.Set(o, std::move(c));
                if (fixed) Did("formid_index_past_masters", doc.name() + " ONAM");
            }
        }
        auto c = std::make_shared<Node>(t);
        c->span = nullptr;
        c->spanSize = 0;
        c->header[20] = static_cast<uint8_t>(kSeFormVersion);
        c->header[21] = 0;
        auto plain = std::make_shared<Bytes>();
        EmitBody(b.subs, plain.get());
        c->plain = plain;
        c->stored = nullptr;
        c->storedSize = 0;
        c->owned.reset();
        tes4 = c;
        return true;
    }
    NodePtr tes4;

    // An LE plugin: HEDR 0.94, and at least one record below form 44 (what there is to convert).
    bool IsLe(std::string* error) {
        const Node& t = *doc.tes4();
        Bytes scratch;
        const uint8_t* body;
        size_t size;
        float version = 0;
        bool haveHedr = false;
        if (Document::PlainBody(t, &scratch, &body, &size)) {
            ParsedBody p = ParseBody(body, size);
            for (const SubView& s : p.subs) {
                if (SigIs(s.sig, "HEDR") && s.size >= 12) {
                    version = F32(s.data);
                    haveHedr = true;
                    break;
                }
            }
        }
        if (!haveHedr || !(version >= 0.935f && version < 0.945f)) {
            char vt[32];
            snprintf(vt, sizeof(vt), "%.2f", version);
            *error = haveHedr ? std::string("HEDR version ") + vt + ": upgrade-le converts Skyrim LE plugins (HEDR 0.94) only"
                              : "no usable HEDR: upgrade-le converts Skyrim LE plugins (HEDR 0.94) only";
            return false;
        }
        bool older = false;
        std::function<void(const Node&)> walk = [&](const Node& n) {
            for (const auto& c : n.children) {
                if (older) return;
                if (c->isGroup) walk(*c);
                else if (!SigIs(c->sig(), "TES4") && c->formVersion() < kSeFormVersion) older = true;
            }
        };
        walk(doc.root());
        if (!older) {
            *error = "HEDR 0.94, but every record is at form 44 already: nothing to convert";
            return false;
        }
        return true;
    }

    bool Run(std::string* error) {
        masters = MastersOfDocument(doc);
        self = static_cast<uint32_t>(masters.size());
        localized = (doc.tes4()->flags() & 0x80) != 0;
        if (!IsLe(error)) {
            res.errorCode = "not_le";
            return false;
        }
        // The index fix must not give two records one FormID.
        std::map<uint32_t, uint32_t> fixedFrom;
        for (const auto& [fid, paths] : doc.Index()) {
            auto [it, fresh] = fixedFrom.emplace(FixIndex(fid), fid);
            if (!fresh && it->second != fid) {
                res.errorCode = "duplicate_form";
                char buf[96];
                snprintf(buf, sizeof(buf), "records %08X and %08X would both be %08X", it->second, fid, it->first);
                *error = std::string(buf) + " once FormID indexes past the master list are made the plugin's own";
                return false;
            }
        }
        for (const auto& [fid, paths] : doc.Index()) present.insert(FixIndex(fid));

        if (!opt.dataDir.empty()) {
            bool all = mastersLoaded.Load(opt.dataDir, masters, cat, &res.warnings);
            haveMasters = mastersLoaded.Count() > 0;
            res.mastersLoaded = all;
            if (all) {
                // Masters of masters the plugin doesn't list, in load order.
                std::set<std::string> listed;
                for (const auto& m : masters) listed.insert(Lower(m));
                std::function<void(const std::string&)> need = [&](const std::string& m) {
                    for (const auto& mm : mastersLoaded.MastersOf(m)) {
                        need(mm);
                        if (!listed.count(Lower(mm))) {
                            listed.insert(Lower(mm));
                            res.addMasters.push_back(mastersLoaded.FileCase(mm));
                        }
                    }
                };
                for (const auto& m : masters) need(m);
            }
        } else {
            res.warnings.push_back("no --data: rules that need the masters were skipped");
        }
        if (!res.mastersLoaded) {
            NotDone("masters_not_loaded", doc.name());
        }

        auto root = std::make_shared<Node>(doc.root());
        root->span = nullptr;
        root->spanSize = 0;
        root->children.clear();
        const auto& kids = doc.root().children;
        for (size_t i = 1; i < kids.size(); ++i) {
            NodePtr g = kids[i]->isGroup ? Group(kids[i], 0) : nullptr;
            if (!kids[i]->isGroup) {
                bool drop = false;
                g = Record(kids[i], 0, &drop);
            }
            if (g) root->children.push_back(g);
        }
        if (!Header(error)) return false;
        root->children.insert(root->children.begin(), tes4);
        doc.SetRoot(root);
        // HEDR's count, now that the tree is final.
        Body hb;
        Bytes scratch;
        const uint8_t* body;
        size_t size;
        Document::PlainBody(*doc.tes4(), &scratch, &body, &size);
        hb.storage.assign(body, body + size);
        hb.subs = ParseBody(hb.storage.data(), hb.storage.size()).subs;
        size_t h = hb.Find("HEDR");
        Bytes hedr = hb.Copy(h);
        uint32_t count = doc.CountForHedr();
        if (U32(hedr.data() + 4) != count) {
            PutU32(hedr.data() + 4, count);
            hb.Set(h, std::move(hedr));
            auto t = std::make_shared<Node>(*doc.tes4());
            auto plain = std::make_shared<Bytes>();
            EmitBody(hb.subs, plain.get());
            t->plain = plain;
            NodePtr r2 = doc.Replaced(Path{0}, t);
            doc.SetRootKeepIndex(r2);
            Did("hedr_count_recomputed", doc.name());
        }
        return true;
    }
};

}  // namespace

bool UpgradeLe(Document& doc, const PatternCatalog& catalog, const FieldOrder& order, const LeUpgradeOptions& opt,
               LeUpgradeResult* out, std::string* error) {
    NodePtr before = doc.rootPtr();
    Upgrader u(doc, catalog, order, opt, *out);
    bool ok = false;
    try {
        ok = u.Run(error);
    } catch (const std::exception& e) {
        *error = e.what();
        ok = false;
    }
    if (!ok) doc.SetRoot(before);
    return ok;
}

const char* LeUpgradeRuleHelp() {
    return R"(upgrade-le rules (applied counts are in the result):
  form_version_44, hedr_version_1_71, hedr_count_recomputed, next_object_id_raised,
  master_data_zeroed, master_data_added, header_text_nul_added, master_name_file_case (masters),
  formid_index_past_masters, bodt_to_bod2, armo_non_playable_flag, weap_crdt_24, stat_dnam_12,
  wrld_mnam_camera, ammo_data_weight, watr_dnam_flowmap_scale, mgef_sndd_added, wthr_hnam_added,
  ltex_inam_added, watr_nam5_added, ench_enit_added, book_type_255_to_0, dial_subtype_renumbered,
  qust_version_override_65, qust_version_new_255, rotation_z_positive, xprm_zero_y_to_1,
  land_vtxt_opacity_steps, clfm_edid_hash_dropped, empty_field_dropped, desc_string_id_to_empty_text,
  vmad_name_nul_dropped, unused_zeroed, leftover_zeroed, list_reversed,
  npc_chargen_preset_flag_from_master (masters).
With ck_drops: deleted_own_record, reference_base_missing, reference_base_deleted (masters),
  override_of_other_type (masters), land_in_world_using_parent_land (masters),
  list_entry_missing_form_dropped, land_alpha_layer_past_5_dropped, refr_xptl_dropped.
Listed as not done: form_version_kept_body_unreadable, form_version_kept_older_than_40,
  form_version_kept_bodt_not_12_bytes, qust_override_not_checked_against_masters.)";
}

}  // namespace skqe::edit
