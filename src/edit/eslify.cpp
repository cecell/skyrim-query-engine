#include "edit/eslify.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>

#include "plugin.h"

namespace skqe::edit {
namespace {

std::string Lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string Hex8(uint32_t v) {
    char b[16];
    snprintf(b, sizeof b, "%08X", v);
    return b;
}

std::string Hex6(uint32_t v) {
    char b[16];
    snprintf(b, sizeof b, "%06X", v & 0xFFFFFF);
    return b;
}

std::wstring Wide(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n - 1 : 0), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

uint32_t Crc32Update(uint32_t c, const uint8_t* p, size_t n) {
    static uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t v = i;
            for (int k = 0; k < 8; ++k) v = v & 1 ? 0xEDB88320u ^ (v >> 1) : v >> 1;
            table[i] = v;
        }
        ready = true;
    }
    c = ~c;
    for (size_t i = 0; i < n; ++i) c = table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return ~c;
}

// A plugin's master names (UTF-8), index by index.
bool IsMaster(const std::vector<std::string>& masters, const std::string& name, int* index) {
    for (size_t i = 0; i < masters.size(); ++i)
        if (Lower(masters[i]) == Lower(name)) {
            *index = static_cast<int>(i);
            return true;
        }
    return false;
}

}  // namespace

bool StampFile(const std::wstring& path, FileStamp* out) {
    std::ifstream in(std::filesystem::path(path), std::ios::binary);
    if (!in) return false;
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE h = nullptr;
    bool haveHash = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0 &&
                    BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0) == 0;
    uint32_t crc = 0;
    uint64_t size = 0;
    std::vector<char> buf(1 << 20);
    while (in) {
        in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const std::streamsize got = in.gcount();
        if (got <= 0) break;
        crc = Crc32Update(crc, reinterpret_cast<const uint8_t*>(buf.data()), static_cast<size_t>(got));
        if (haveHash) BCryptHashData(h, reinterpret_cast<PUCHAR>(buf.data()), static_cast<ULONG>(got), 0);
        size += static_cast<uint64_t>(got);
    }
    std::string sha;
    if (haveHash) {
        uint8_t d[32];
        if (BCryptFinishHash(h, d, 32, 0) == 0) {
            char two[4];
            for (uint8_t b : d) {
                snprintf(two, sizeof two, "%02X", b);
                sha += two;
            }
        }
    }
    if (h) BCryptDestroyHash(h);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    if (sha.empty()) return false;
    out->size = size;
    out->crc32 = Hex8(crc);
    out->sha256 = sha;
    return true;
}

bool OwnIdsOf(const std::wstring& path, const PatternCatalog& catalog, std::unordered_set<uint32_t>* own, size_t* badMasterIndex,
              std::string* error) {
    auto pl = Plugin::Open(path, catalog, error);
    if (!pl) return false;
    const uint32_t self = static_cast<uint32_t>(pl->masters().size());
    *badMasterIndex = 0;
    for (size_t i = 1; i < pl->records().size(); ++i) {
        const uint32_t f = pl->records()[i].formId;
        if ((f >> 24) > self) ++*badMasterIndex;
        else if ((f >> 24) == self) own->insert(f & 0xFFFFFF);
    }
    return true;
}

// Every record of a plugin that the renumbering touches: overrides of renumbered records, records whose decoded
// FormIDs point at one, and, as a safety net for subrecords the decoder could not decode, records whose undecoded
// bytes hold an old FormID at any offset. `self`: the plugin is the target: "the master" is its own index, so its
// own records count as overrides and its references to its own records as references.
bool AnalyseDependent(const std::wstring& path, const std::string& name, const std::string& target,
                      const std::unordered_map<uint32_t, uint32_t>& oldToNew, const PatternCatalog& catalog, bool self,
                      const std::unordered_set<uint32_t>* masterOwn, DependentAnalysis* out, std::string* error) {
    auto pl = Plugin::Open(path, catalog, error);
    if (!pl) return false;
    const std::vector<std::string> masters = pl->mastersUtf8();
    int idx = self ? static_cast<int>(masters.size()) : -1, skyrim = -1;
    if (!self) IsMaster(masters, target, &idx);
    IsMaster(masters, "Skyrim.esm", &skyrim);
    if (idx < 0) {
        *error = target + " is not a master of " + name;
        return false;
    }
    *out = DependentAnalysis{};
    out->plugin = name;
    out->masterIndex = idx;
    out->hedr = pl->info().version;
    std::unordered_set<uint32_t> oldRaw;
    for (const auto& [o, n] : oldToNew) oldRaw.insert((static_cast<uint32_t>(idx) << 24) | o);

    // IDs this plugin defines under the target's index answer references to themselves.
    std::unordered_set<uint32_t> definedHere;
    for (size_t i = 1; i < pl->records().size(); ++i) {
        const Record& r = pl->records()[i];
        if (static_cast<int>(r.formId >> 24) != idx) continue;
        definedHere.insert(r.formId & 0xFFFFFF);
        if (!self && masterOwn && !masterOwn->count(r.formId & 0xFFFFFF)) {
            ++out->injectedCount;
            if (out->injected.size() < 20) out->injected.push_back(r.type + " " + Hex6(r.formId));
        }
    }
    uint32_t currentForm = 0;
    int refs = 0;
    Plugin::FormIdMap cb = [&](uint32_t fid, const std::string& fieldPath) -> Value {
        const uint32_t hi = fid >> 24, obj = fid & 0xFFFFFF;
        if (static_cast<int>(hi) == idx) {
            auto it = oldToNew.find(obj);
            if (it != oldToNew.end()) {
                ++refs;
                if (it->second < 0x800) ++out->lowWrites;
            } else if (masterOwn && !masterOwn->count(obj) && !definedHere.count(obj)) {
                ++out->missingRefs;
                if (out->missingExamples.size() < 5) out->missingExamples.push_back(Hex8(currentForm) + " " + fieldPath + " = " + Hex8(fid));
            }
        }
        return Value();
    };
    std::vector<uint8_t> scratch;
    const auto& recs = pl->records();
    for (size_t i = 1; i < recs.size(); ++i) {  // [0] = TES4
        const Record& r = recs[i];
        currentForm = r.formId;
        RecordVisit pr;
        pr.formId = r.formId;
        const uint32_t hi = r.formId >> 24, obj = r.formId & 0xFFFFFF;
        if (static_cast<int>(hi) == idx) {
            auto it = oldToNew.find(obj);
            if (it != oldToNew.end()) {
                pr.isOverride = true;
                if (it->second < 0x800) ++out->lowWrites;
            }
        }
        refs = 0;
        std::vector<Field> fields = pl->Fields(r, &cb);
        pr.refs = refs;
        // Raw-byte hits count only inside subrecords the decoder could NOT decode: in a decoded one every FormID
        // field went through `cb`, so 4 bytes that merely look like an old FormID (navmesh triangles, cell data) are
        // a coincidence. Subrecords are walked the way Fields walks them and paired with its fields by position.
        const uint8_t* body = nullptr;
        size_t size = 0;
        int decodedHits = 0;
        if (pl->Body(r, &scratch, &body, &size)) {
            uint32_t big = 0;
            bool haveBig = false;
            size_t fi = 0;
            for (size_t q = 0; q + 6 <= size;) {
                std::string sig(reinterpret_cast<const char*>(body + q), 4);
                size_t len = static_cast<uint16_t>(body[q + 4] | (body[q + 5] << 8));
                q += 6;
                if (haveBig) {
                    len = big;
                    haveBig = false;
                }
                if (q + len > size) break;
                const uint8_t* data = body + q;
                q += len;
                if (sig == "XXXX" && len >= 4) {
                    memcpy(&big, data, 4);
                    haveBig = true;
                    continue;
                }
                const bool decoded = fi < fields.size() && fields[fi].sig == sig && fields[fi].decoded;
                ++fi;
                for (size_t k = 0; k + 4 <= len; ++k) {
                    uint32_t v;
                    memcpy(&v, data + k, 4);
                    if (!oldRaw.count(v)) continue;
                    if (decoded) ++decodedHits;
                    else ++pr.raw;
                }
            }
        }
        if (decodedHits && !pr.isOverride && !pr.refs && !pr.raw) ++out->lookalikes;
        if (pr.isOverride || pr.refs || pr.raw) out->visit.push_back(pr);
    }
    for (const auto& r : out->visit) {
        out->expected += r.refs + (r.isOverride ? 1 : 0);
        out->overrides += r.isOverride;
        if (!r.isOverride && !r.refs) ++out->rawOnly;
    }
    return true;
}

// ---- verify -------------------------------------------------------------------------------------------------------

namespace {

void Canon(Value* v) {
    if (v->kind() == Value::Kind::List) {
        for (auto& it : v->Items()) Canon(&it);
        std::sort(v->Items().begin(), v->Items().end(), [](const Value& a, const Value& b) {
            std::string x, y;
            WriteJson(a, &x);
            WriteJson(b, &y);
            return x < y;
        });
    } else if (v->kind() == Value::Kind::Map) {
        for (auto& m : const_cast<std::vector<Value::Member>&>(v->Members())) Canon(&m.second);
    }
}

// The record's fields as sorted "SIG=json" strings; FormIDs pointing at the target (index idx) shown as M:<object>,
// old objects mapped to new when `mapOld` (the original).
std::vector<std::string> Shape(const Plugin& pl, const Record& r, int idx, const std::unordered_map<uint32_t, uint32_t>& oldToNew, bool mapOld) {
    Plugin::FormIdMap cb = [&](uint32_t fid, const std::string&) -> Value {
        const uint32_t hi = fid >> 24;
        uint32_t obj = fid & 0xFFFFFF;
        if (static_cast<int>(hi) == idx) {
            if (mapOld) {
                auto it = oldToNew.find(obj);
                if (it != oldToNew.end()) obj = it->second;
            }
            return Value::Str("M:" + Hex6(obj));
        }
        return Value::Str(Hex8(fid));
    };
    std::vector<std::string> out;
    for (auto& f : pl.Fields(r, &cb)) {
        Canon(&f.value);
        std::string j;
        WriteJson(f.value, &j);
        out.push_back(f.sig + "=" + j);
    }
    std::sort(out.begin(), out.end());
    return out;
}

// Every byte that differs between the original `o` and the compacted `s` lies in a 4-byte window where the original
// holds an old FormID and the compacted copy its new one (same length): a FormID renumbered in a field the decoder
// reads as plain data. Any other change is rejected.
bool OnlyFormIdSwaps(const uint8_t* o, size_t on, const uint8_t* s, size_t sn, const std::unordered_map<uint32_t, uint32_t>& rawMap) {
    if (on != sn) return false;
    size_t i = 0;
    while (i < on) {
        if (o[i] == s[i]) {
            ++i;
            continue;
        }
        bool ok = false;
        for (size_t j = i >= 3 ? i - 3 : 0; j <= i && j + 4 <= on && !ok; ++j) {
            uint32_t a, b;
            memcpy(&a, o + j, 4);
            memcpy(&b, s + j, 4);
            auto it = rawMap.find(a);
            if (it != rawMap.end() && it->second == b) {
                ok = true;
                i = j + 4;
            }
        }
        if (!ok) return false;
    }
    return true;
}

bool SameBytes(const Plugin& a, const Record& ra, const Plugin& b, const Record& rb) {
    if ((ra.flags & ~0x40000u) != (rb.flags & ~0x40000u) || ra.formVersion != rb.formVersion) return false;
    std::vector<uint8_t> sa, sb;
    const uint8_t *pa = nullptr, *pb = nullptr;
    size_t na = 0, nb = 0;
    if (!a.Body(ra, &sa, &pa, &na) || !b.Body(rb, &sb, &pb, &nb)) return false;
    return na == nb && (na == 0 || memcmp(pa, pb, na) == 0);
}

std::string StrOf(const Value& v, const char* key) {
    const Value* x = v.Find(key);
    return x && x->kind() == Value::Kind::String ? x->AsString() : std::string();
}

int64_t IntOf(const Value& v, const char* key, int64_t dflt = 0) {
    const Value* x = v.Find(key);
    int64_t n = 0;
    return x && x->ToInt(&n) ? n : dflt;
}

bool BoolOfKey(const Value& v, const char* key, bool dflt) {
    const Value* x = v.Find(key);
    return x && x->kind() == Value::Kind::Bool ? x->AsBool() : dflt;
}

uint32_t ParseHex(const std::string& s) { return static_cast<uint32_t>(strtoul(s.c_str(), nullptr, 16)); }

}  // namespace

VerifyReport VerifyCompacted(const Value& plan, const MapDocument& map, const std::wstring& compactedDir, const PatternCatalog& catalog) {
    VerifyReport rep;
    auto FAIL = [&](const std::string& s) { rep.lines.push_back("FAIL  " + s); ++rep.fails; };
    auto WARN = [&](const std::string& s) { rep.lines.push_back("WARN  " + s); ++rep.warns; };
    auto OK = [&](const std::string& s) { rep.lines.push_back("ok    " + s); };
    auto NOTE = [&](const std::string& s) { rep.lines.push_back("note  " + s); };

    const std::wstring data = Wide(StrOf(plan, "data"));
    const std::filesystem::path compacted(compactedDir);
    if (!BoolOfKey(plan, "eligible", false)) {
        FAIL("the plan says the plugin is not eligible: there is nothing to verify");
        return rep;
    }
    std::unordered_map<uint32_t, uint32_t> oldToNew;
    for (const auto& r : map.rows)
        if (r.placed && r.oldId != r.newId) oldToNew[r.oldId] = r.newId;  // the records that move
    std::unordered_map<uint32_t, uint32_t> newToOld;
    for (const auto& [o, n] : oldToNew) newToOld[n] = o;

    // The stamps: the originals in Data are the ones the plan was made from.
    std::map<std::string, const Value*> stampOf;
    if (const Value* st = plan.Find("stamps"))
        for (const Value& s : st->Items()) stampOf[Lower(StrOf(s, "plugin"))] = &s;

    struct Item {
        std::string name;
        int masterIndex;
        bool isTarget, active;
        const Value* records;
    };
    std::vector<Item> items;
    const Value* target = plan.Find("target");
    const std::string targetName = target ? StrOf(*target, "plugin") : std::string();
    if (!target || targetName.empty()) {
        FAIL("the plan has no target");
        return rep;
    }
    {
        Item t{targetName, static_cast<int>(IntOf(*target, "own_index")), true, true, target->Find("records")};
        items.push_back(t);
    }
    if (const Value* deps = plan.Find("dependents"))
        for (const Value& d : deps->Items()) {
            const std::string status = StrOf(d, "status");
            if (status != "update") {
                if (status == "anomalous")
                    NOTE(StrOf(d, "plugin") + ": anomalous patch, not updated (the plan's report lists it); not checked");
                continue;
            }
            items.push_back({StrOf(d, "plugin"), static_cast<int>(IntOf(d, "master_index")), false, BoolOfKey(d, "active", true), d.Find("records")});
        }

    for (const Item& it : items) {
        const std::string& name = it.name;
        const std::filesystem::path savedPath = compacted / Wide(name);
        std::error_code ec;
        if (!std::filesystem::exists(savedPath, ec)) {
            if (it.active) FAIL(name + ": not in the compacted folder");
            else WARN(name + ": not in the compacted folder (not active in the load order, so a run with it may have left it out)");
            continue;
        }
        // The original must be what the plan stamped.
        if (auto st = stampOf.find(Lower(name)); st != stampOf.end()) {
            FileStamp now;
            if (!StampFile(data + L"\\" + Wide(name), &now)) {
                FAIL(name + ": cannot read the original in Data");
                continue;
            }
            if (now.size != static_cast<uint64_t>(IntOf(*st->second, "size")) || now.crc32 != StrOf(*st->second, "crc32") ||
                now.sha256 != StrOf(*st->second, "sha256")) {
                FAIL(name + ": the original in Data changed since the plan was made (size, CRC32 or SHA-256 differ from the stamp)");
                continue;
            }
        } else {
            WARN(name + ": the plan holds no stamp for it");
        }
        std::string err;
        auto saved = Plugin::Open(savedPath.wstring(), catalog, &err);
        auto orig = Plugin::Open(data + L"\\" + Wide(name), catalog, &err);
        if (!saved || !orig) {
            FAIL(name + ": cannot open (" + err + ")");
            continue;
        }
        const int before = rep.fails;
        const int idx = it.masterIndex;
        if (saved->masters() != orig->masters()) FAIL(name + ": its master list changed");
        {
            const PluginHeader& a = orig->info();
            const PluginHeader& b = saved->info();
            if (a.version != b.version) FAIL(name + ": its HEDR version changed");
            if (it.isTarget) {
                const bool wantEsl = BoolOfKey(*target, "esl_flag", false);
                if (wantEsl && !(b.flags & 0x200)) FAIL(name + ": the ESL flag is not set");
                if (!wantEsl && (b.flags & 0x200)) FAIL(name + ": the ESL flag is set, the plan did not set it (.esl file)");
                if ((a.flags & ~0x200u) != (b.flags & ~0x200u)) FAIL(name + ": header flags other than ESL changed");
                const uint32_t want = ParseHex(StrOf(*target, "next_object_id"));
                if ((b.nextObjectId & 0xFFFFFF) != want) FAIL(name + ": next object ID is " + Hex6(b.nextObjectId) + ", planned " + Hex6(want));
                if ((a.nextObjectId >> 24) != (b.nextObjectId >> 24)) FAIL(name + ": the top byte of the next object ID changed");
            } else {
                if (a.flags != b.flags) FAIL(name + ": its header flags changed");
                if (a.nextObjectId != b.nextObjectId) FAIL(name + ": its next object ID changed (" + Hex6(a.nextObjectId) + " -> " + Hex6(b.nextObjectId) + ")");
            }
            if (a.author != b.author || a.description != b.description) FAIL(name + ": its author or description changed");
        }
        std::unordered_map<uint32_t, const Value*> planned;  // raw FormID -> [form, override, refs, raw]
        if (it.records)
            for (const Value& r : it.records->Items())
                if (r.kind() == Value::Kind::List && !r.Items().empty()) planned[ParseHex(r.Items()[0].AsString())] = &r;
        std::unordered_map<uint32_t, const Record*> savedBy;
        for (size_t i = 1; i < saved->records().size(); ++i) savedBy[saved->records()[i].formId] = &saved->records()[i];
        std::unordered_set<uint32_t> oldRaw, newRaw;
        std::unordered_map<uint32_t, uint32_t> rawMap;
        for (const auto& [o, n] : oldToNew) {
            oldRaw.insert((static_cast<uint32_t>(idx) << 24) | o);
            newRaw.insert((static_cast<uint32_t>(idx) << 24) | n);
            rawMap[(static_cast<uint32_t>(idx) << 24) | o] = (static_cast<uint32_t>(idx) << 24) | n;
        }
        size_t unchanged = 0, renumbered = 0, listed = 0;
        std::unordered_set<uint32_t> matched;
        std::vector<uint8_t> scratch;
        int shown = 0;
        auto fail = [&](const std::string& s) {
            if (shown++ < 25) FAIL(s);
            else ++rep.fails;
        };
        for (size_t i = 1; i < orig->records().size(); ++i) {
            const Record& o = orig->records()[i];
            auto pit = planned.find(o.formId);
            uint32_t want = o.formId;
            const bool isOverride = pit != planned.end() && pit->second->Items().size() > 1 &&
                                    pit->second->Items()[1].AsInt() != 0;
            if (isOverride) {
                auto m = oldToNew.find(o.formId & 0xFFFFFF);
                if (m != oldToNew.end()) want = (o.formId & 0xFF000000u) | m->second;
            }
            auto sit = savedBy.find(want);
            if (sit == savedBy.end()) {
                fail(name + ": record " + Hex8(o.formId) + " (" + o.type + ") is missing" + (want != o.formId ? " (expected at " + Hex8(want) + ")" : ""));
                continue;
            }
            matched.insert(want);
            const Record& s = *sit->second;
            // The WRLD / CELL / DIAL it sits in: the original parent, renumbered when it is an old ID.
            uint32_t wantParent = o.parent;
            if (static_cast<int>(o.parent >> 24) == idx) {
                auto m = oldToNew.find(o.parent & 0xFFFFFF);
                if (m != oldToNew.end()) wantParent = (o.parent & 0xFF000000u) | m->second;
            }
            if (s.parent != wantParent) {
                fail(name + ": record " + Hex8(o.formId) + " (" + o.type + ") sits under " + Hex8(s.parent) + ", expected " + Hex8(wantParent));
                continue;
            }
            if (s.type != o.type) {
                fail(name + ": record " + Hex8(o.formId) + " is a " + o.type + ", at " + Hex8(want) + " there is a " + s.type);
                continue;
            }
            if (pit == planned.end()) {
                if (SameBytes(*orig, o, *saved, s)) ++unchanged;
                else fail(name + ": record " + Hex8(o.formId) + " (" + o.type + ") changed but the plan did not list it");
                continue;
            }
            ++listed;
            if (want != o.formId) ++renumbered;
            const uint8_t *ob = nullptr, *body = nullptr;
            size_t on = 0, n = 0;
            std::vector<uint8_t> scratchO;
            const bool haveO = orig->Body(o, &scratchO, &ob, &on);
            const bool haveS = saved->Body(s, &scratch, &body, &n);
            int left = 0;
            if (haveS)
                for (size_t k = 0; k + 4 <= n; ++k) {
                    uint32_t v;
                    memcpy(&v, body + k, 4);
                    if (oldRaw.count(v) && !newRaw.count(v)) ++left;
                }
            const std::string rec = name + ": record " + Hex8(o.formId) + " (" + o.type + ")";
            // A decoded FormID field still pointing at an old ID is never accepted.
            int decodedLeft = 0;
            Plugin::FormIdMap leftCb = [&](uint32_t fid, const std::string&) -> Value {
                const uint32_t obj = fid & 0xFFFFFF;
                if (static_cast<int>(fid >> 24) == idx && oldToNew.count(obj) && !newToOld.count(obj)) ++decodedLeft;
                return Value();
            };
            saved->Fields(s, &leftCb);
            if (decodedLeft) {
                fail(rec + ": " + std::to_string(decodedLeft) + " FormID field(s) still point at an old ID");
            } else if (Shape(*orig, o, idx, oldToNew, true) == Shape(*saved, s, idx, oldToNew, false)) {
                if (left)
                    WARN(rec + ": " + std::to_string(left) + " value(s) that look like an old FormID are left in data the decoder reads as non-FormID "
                         "(a coincidence in e.g. navmesh triangles): expected");
            } else if (haveO && haveS && OnlyFormIdSwaps(ob, on, body, n, rawMap)) {
                WARN(rec + ": renumbered value(s) in a field the decoder reads as plain data: accepted, every changed byte is an old->new FormID swap");
            } else {
                fail(rec + " does not decode to the planned values (old IDs mapped to new)");
            }
        }
        for (const auto& [fid, rec] : savedBy)
            if (!matched.count(fid)) fail(name + ": record " + Hex8(fid) + " (" + rec->type + ") was added");
        if (shown > 25) FAIL(name + ": " + std::to_string(shown - 25) + " more problem(s) not listed");
        if (rep.fails == before)
            OK(name + ": " + std::to_string(listed) + " listed record(s) correct (" + std::to_string(renumbered) + " renumbered), " +
               std::to_string(unchanged) + " other record(s) untouched" +
               (it.isTarget ? ", ESL flag " + std::string(BoolOfKey(*target, "esl_flag", false) ? "set" : "not set (.esl)") + ", next object ID " + StrOf(*target, "next_object_id") : std::string()));
    }
    return rep;
}

// ---- JSON ---------------------------------------------------------------------------------------------------------

std::string PrettyJson(const Value& v) {
    std::string out;
    if (v.kind() != Value::Kind::Map) {
        WriteJson(v, &out);
        return out + "\n";
    }
    out = "{\n";
    const auto& members = v.Members();
    for (size_t i = 0; i < members.size(); ++i) {
        std::string key;
        WriteJson(Value::Str(members[i].first), &key);
        out += "  " + key + ": ";
        const Value& m = members[i].second;
        if (m.kind() == Value::Kind::List && !m.Items().empty()) {
            out += "[\n";
            for (size_t k = 0; k < m.Items().size(); ++k) {
                std::string item;
                WriteJson(m.Items()[k], &item);
                out += "    " + item + (k + 1 < m.Items().size() ? ",\n" : "\n");
            }
            out += "  ]";
        } else {
            WriteJson(m, &out);
        }
        out += i + 1 < members.size() ? ",\n" : "\n";
    }
    out += "}\n";
    return out;
}

}  // namespace skqe::edit
