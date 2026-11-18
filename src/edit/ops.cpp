#include "edit/ops.h"

#include <windows.h>

#include "plugin.h"
#include "pattern_value.h"

#include <algorithm>
#include <atomic>
#include <climits>
#include <cmath>
#include <cstring>
#include <deque>
#include <fstream>
#include <functional>
#include <set>
#include <unordered_map>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>

namespace skqe::edit {
namespace {

uint32_t U32(const uint8_t* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}
void PutU32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}

std::string Lower(std::string s) {
    for (char& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string Hex6(uint32_t v) {
    char b[16];
    snprintf(b, sizeof(b), "%06X", v & 0xFFFFFF);
    return b;
}

std::string JsonOf(const Value& v) {
    std::string s;
    WriteJson(v, &s);
    return s;
}

std::string JsonText(const std::string& s) { return JsonOf(Value::Str(s)); }

bool SigIs(const Sig& s, const char* t) { return std::memcmp(s.data(), t, 4) == 0; }

bool SigFrom(const Value* v, Sig* out) {
    if (!v || !v->IsString() || v->AsString().size() != 4) return false;
    std::memcpy(out->data(), v->AsString().data(), 4);
    return true;
}

const std::string& StrOr(const Value& op, const char* key, const std::string& dflt) {
    const Value* v = op.Find(key);
    return v && v->IsString() ? v->AsString() : dflt;
}
bool BoolOr(const Value& op, const char* key, bool dflt) {
    const Value* v = op.Find(key);
    return v && v->kind() == Value::Kind::Bool ? v->AsBool() : dflt;
}

bool IsPlacedType(const std::string& t) {
    return t == "REFR" || t == "ACHR" || t == "PMIS" || t == "PARW" || t == "PGRE" || t == "PBEA" || t == "PFLA" ||
           t == "PCON" || t == "PBAR" || t == "PHZD";
}
bool IsCellChildType(const std::string& t) { return IsPlacedType(t) || t == "LAND" || t == "NAVM"; }

// The order of top groups in a plugin, every Bethesda plugin agreeing
// (tools/check_edits.py checks this against the corpus).
const char* const kTopOrder[] = {
    "GMST", "KYWD", "LCRT", "AACT", "TXST", "GLOB", "CLAS", "FACT", "HDPT", "HAIR", "EYES", "RACE", "SOUN", "ASPC",
    "MGEF", "SCPT", "LTEX", "ENCH", "SPEL", "SCRL", "ACTI", "TACT", "ARMO", "BOOK", "CONT", "DOOR", "INGR", "LIGH",
    "MISC", "APPA", "STAT", "SCOL", "MSTT", "PWAT", "GRAS", "TREE", "CLDC", "FLOR", "FURN", "WEAP", "AMMO", "NPC_",
    "LVLN", "KEYM", "ALCH", "IDLM", "COBJ", "PROJ", "HAZD", "SLGM", "LVLI", "WTHR", "CLMT", "SPGD", "RFCT", "REGN",
    "NAVI", "CELL", "WRLD", "DIAL", "QUST", "IDLE", "PACK", "CSTY", "LSCR", "LVSP", "ANIO", "WATR", "EFSH", "EXPL",
    "DEBR", "IMGS", "IMAD", "FLST", "PERK", "BPTD", "ADDN", "AVIF", "CAMS", "CPTH", "VTYP", "MATT", "IPCT", "IPDS",
    "ARMA", "ECZN", "LCTN", "MESG", "RGDL", "DOBJ", "LGTM", "MUSC", "FSTP", "FSTS", "SMBN", "SMQN", "SMEN", "DLBR",
    "MUST", "DLVW", "WOOP", "SHOU", "EQUP", "RELA", "SCEN", "ASTP", "OTFT", "ARTO", "MATO", "MOVT", "SNDR", "DUAL",
    "SNCT", "SOPM", "COLL", "CLFM", "REVB"};

int TopRank(const Sig& s) {
    int i = 0;
    for (const char* t : kTopOrder) {
        if (std::memcmp(t, s.data(), 4) == 0) return i;
        ++i;
    }
    return i;  // unknown types go last
}

// Followers: subrecords that belong right after another one.
struct Follower {
    const char* leader;
    const char* follower;
};
const Follower kFollowers[] = {
    {"CNTO", "COED"}, {"LVLO", "COED"}, {"CTDA", "CIS1"}, {"CTDA", "CIS2"}, {"MODL", "MODT"}, {"MODL", "MODS"},
    {"MOD2", "MO2T"}, {"MOD2", "MO2S"}, {"MOD3", "MO3T"}, {"MOD3", "MO3S"}, {"MOD4", "MO4T"}, {"MOD4", "MO4S"},
    {"MOD5", "MO5T"}, {"MOD5", "MO5S"}, {"DMDL", "DMDT"}, {"DMDL", "DMDS"}, {"XAMT", "XAMC"}, {"XPSN", "XPSC"},
    {"XRGD", "XRGB"}, {"XAPD", "XAPR"}, {"XWCN", "XWCU"}, {"EFID", "EFIT"}, {"ATKD", "ATKE"}};

// A list and the subrecord holding its length.
struct CountedList {
    const char* list;
    const char* count;
    int width;
    bool bytes4;      // count = size / 4 of one subrecord, not occurrences
    bool required;    // the count must exist while the list does
};
const CountedList kCounted[] = {{"KWDA", "KSIZ", 4, true, true},
                                {"CNTO", "COCT", 4, false, true},
                                {"SPLO", "SPCT", 4, false, true},
                                {"LVLO", "LLCT", 1, false, true},
                                {"CTDA", "CITC", 4, false, false}};

struct OwnedBody {
    Bytes storage;  // backing for views parsed from the old body
    std::deque<Bytes> added;
    std::vector<SubView> subs;

    void Replace(size_t i, Bytes bytes) {
        added.push_back(std::move(bytes));
        subs[i].data = added.back().data();
        subs[i].size = added.back().size();
        if (subs[i].size > 0xFFFF) {
            subs[i].viaXxxx = true;
            subs[i].sizeField = 0;
        } else {
            subs[i].viaXxxx = false;
            subs[i].sizeField = static_cast<uint16_t>(subs[i].size);
        }
    }
    void Insert(size_t i, Sig sig, Bytes bytes) {
        added.push_back(std::move(bytes));
        SubView s;
        s.sig = sig;
        s.data = added.back().data();
        s.size = added.back().size();
        if (s.size > 0xFFFF) s.viaXxxx = true;
        else s.sizeField = static_cast<uint16_t>(s.size);
        subs.insert(subs.begin() + i, s);
    }
};

// One subrecord's decode.
struct SubTrace {
    bool hasPattern = false;
    bool decoded = false;
    std::string failure;
    Value value;
    std::vector<TraceLeaf> leaves;
    std::string json;
};

// The same running context Plugin::Fields keeps while it walks a record.
std::vector<SubTrace> TraceSubs(const std::string& rt, uint16_t formVersion, bool localized,
                                const std::vector<SubView>& subs, const PatternCatalog& cat) {
    std::vector<SubTrace> out(subs.size());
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
        out[i].hasPattern = true;
        ctx.fsig = fs;
        try {
            out[i].value = TraceSubrecord(*pat, s.data, s.size, ctx, &out[i].leaves);
            out[i].decoded = true;
            out[i].json = JsonOf(out[i].value);
        } catch (const std::exception& e) {
            out[i].leaves.clear();
            out[i].failure = e.what();
        }
    }
    return out;
}

bool SameBytes(const SubView& a, const SubView& b) {
    return a.sig == b.sig && a.size == b.size && (a.size == 0 || std::memcmp(a.data, b.data, a.size) == 0);
}

// After an edit: every other subrecord has the same bytes and decodes the
// same (a change can reach them through $@EDID0, $@ANAM, $@EPFT), and inside
// the target only the target leaf changed.
bool OnlyTargetChanged(const std::vector<SubView>& beforeSubs, const std::vector<SubTrace>& before,
                       const std::vector<SubView>& afterSubs, const std::vector<SubTrace>& after, size_t target,
                       const std::string& leafPath, std::string* why) {
    if (beforeSubs.size() != afterSubs.size()) {
        *why = "the number of subrecords changed";
        return false;
    }
    for (size_t i = 0; i < beforeSubs.size(); ++i) {
        if (i == target) continue;
        if (!SameBytes(beforeSubs[i], afterSubs[i])) {
            *why = SigText(beforeSubs[i].sig) + " changed bytes";
            return false;
        }
        if (before[i].json != after[i].json) {
            *why = SigText(beforeSubs[i].sig) + " now decodes differently";
            return false;
        }
    }
    const auto& a = before[target].leaves;
    const auto& b = after[target].leaves;
    if (a.size() != b.size()) {
        *why = "the subrecord's layout changed";
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].path != b[i].path) {
            *why = "the subrecord's layout changed at " + a[i].path;
            return false;
        }
        if (a[i].path != leafPath && JsonOf(a[i].value) != JsonOf(b[i].value)) {
            *why = "value " + a[i].path + " changed too";
            return false;
        }
    }
    return true;
}

// A field path: "DATA.damage", "CTDA[2].func_idx", "KWDA[0]", "EDID".
struct FieldPath {
    Sig sig{};
    int occurrence = -1;  // -1 = not given
    std::string inner;
    std::string bracketInner;  // inner, if the bracket turns out to index inside the value
};

bool ParseFieldPath(const std::string& text, FieldPath* out) {
    if (text.size() < 4) return false;
    std::memcpy(out->sig.data(), text.data(), 4);
    size_t q = 4;
    if (q < text.size() && text[q] == '[') {
        size_t close = text.find(']', q);
        if (close == std::string::npos) return false;
        out->occurrence = atoi(text.c_str() + q + 1);
        out->bracketInner = text.substr(q);
        q = close + 1;
    }
    if (q < text.size() && text[q] == '.') ++q;
    out->inner = text.substr(q);
    return true;
}

}  // namespace

// ---- data files --------------------------------------------------------------

namespace {

std::vector<std::vector<std::string>> ParseCsv(const std::string& text) {
    std::vector<std::vector<std::string>> rows(1);
    std::string field;
    bool quoted = false;
    for (size_t i = 0; i < text.size(); ++i) {
        char c = text[i];
        if (quoted) {
            if (c == '"') {
                if (i + 1 < text.size() && text[i + 1] == '"') {
                    field.push_back('"');
                    ++i;
                } else {
                    quoted = false;
                }
            } else {
                field.push_back(c);
            }
        } else if (c == '"') {
            quoted = true;
        } else if (c == ',') {
            rows.back().push_back(std::move(field));
            field.clear();
        } else if (c == '\n') {
            rows.back().push_back(std::move(field));
            field.clear();
            rows.emplace_back();
        } else if (c != '\r') {
            field.push_back(c);
        }
    }
    if (!field.empty() || !rows.back().empty()) rows.back().push_back(std::move(field));
    else rows.pop_back();
    return rows;
}

bool ReadWhole(const std::wstring& path, std::string* out) {
    std::ifstream f(path.c_str(), std::ios::binary);
    if (!f) return false;
    std::stringstream ss;
    ss << f.rdbuf();
    *out = ss.str();
    return true;
}

}  // namespace

bool FieldOrder::Load(const std::string& csvText) {
    auto rows = ParseCsv(csvText);
    if (rows.empty()) return false;
    for (size_t i = 1; i < rows.size(); ++i) {
        if (rows[i].size() < 4 || rows[i][2].size() != 4) continue;
        bool always = rows[i].size() > 4 && rows[i][4] == "1";
        byType_[rows[i][0]].push_back({MakeSig(rows[i][2].c_str()), atoi(rows[i][1].c_str()), rows[i][3] == "extra-list", always});
    }
    return !byType_.empty();
}

const std::vector<FieldOrder::Entry>* FieldOrder::Of(const std::string& t) const {
    auto it = byType_.find(t);
    return it == byType_.end() ? nullptr : &it->second;
}

bool CatalogOpen::Load(const std::string& csvText) {
    auto rows = ParseCsv(csvText);
    for (size_t i = 1; i < rows.size(); ++i) {
        if (rows[i].size() < 5) continue;
        Row r;
        const std::string& off = rows[i][2];
        r.offset = !off.empty() && isdigit(static_cast<unsigned char>(off[0])) ? atoi(off.c_str()) : -1;
        const std::string& sz = rows[i][3];
        r.size = !sz.empty() && isdigit(static_cast<unsigned char>(sz[0])) ? atoi(sz.c_str()) : -1;
        r.correction = rows[i][4];
        byKey_[rows[i][0] + "." + rows[i][1]].push_back(std::move(r));
    }
    return true;
}

std::vector<CatalogOpen::Row> CatalogOpen::Overlapping(const std::string& rt, const std::string& fs, size_t offset,
                                                       size_t size) const {
    std::vector<Row> out;
    for (const std::string& key : {rt + "." + fs, "*." + fs}) {
        auto it = byKey_.find(key);
        if (it == byKey_.end()) continue;
        for (const Row& r : it->second) {
            if (r.offset < 0) {
                out.push_back(r);
                continue;
            }
            size_t a = static_cast<size_t>(r.offset);
            size_t b = r.size < 0 ? SIZE_MAX : a + static_cast<size_t>(std::max(r.size, 1));
            if (a < offset + std::max<size_t>(size, 1) && offset < b) out.push_back(r);
        }
    }
    return out;
}

bool LoadEditData(const std::wstring& folder, const PatternCatalog* catalog, EditData* out, std::string* error) {
    out->catalog = catalog;
    std::string text;
    if (!ReadWhole(folder + L"field_order.csv", &text) || !out->order.Load(text)) {
        *error = "cannot read field_order.csv";
        return false;
    }
    if (ReadWhole(folder + L"catalog_open.csv", &text)) out->open.Load(text);
    return true;
}

// ---- the editor --------------------------------------------------------------

struct Editor::Impl {
    Editor& e;
    Document& doc;
    const PatternCatalog& cat;
    OpResult res;

    explicit Impl(Editor& ed) : e(ed), doc(*ed.doc_), cat(*ed.data_->catalog) {}

    bool Fail(const char* code, std::string message) {
        res.ok = false;
        res.code = code;
        res.message = std::move(message);
        return false;
    }
    void Warn(std::string w) { res.warnings.push_back(std::move(w)); }
    void Changed(const std::string& form, const char* what, const std::string& field, std::string before = {},
                 std::string after = {}) {
        res.changes.push_back({form, what, field, std::move(before), std::move(after)});
    }

    // --- facts -------------------------------------------------------------

    uint32_t SelfIndex() const { return static_cast<uint32_t>(e.masters_.size()); }

    std::string FormKey(uint32_t stored) const {
        uint32_t h = stored >> 24;
        const std::string& owner = h < e.masters_.size() ? e.masters_[h] : doc.name();
        return owner + ":" + Hex6(stored);
    }

    bool IsLightSelf() const {
        const Node& t = *doc.tes4();
        std::string n = Lower(doc.name());
        return (t.flags() & 0x200) != 0 || (n.size() >= 4 && n.compare(n.size() - 4, 4, ".esl") == 0);
    }

    // "Owner.esm:012EB7" or a stored "00012EB7" -> stored FormID in this plugin.
    bool ResolveForm(const std::string& text, uint32_t* out, bool quiet = false) {
        size_t colon = text.rfind(':');
        if (colon == std::string::npos) {
            char* end = nullptr;
            unsigned long v = strtoul(text.c_str(), &end, 16);
            if (text.empty() || *end || text.size() > 8) {
                return quiet ? false : Fail("bad_form", "expected Owner.esm:XXXXXX or eight hex digits, got " + text);
            }
            *out = static_cast<uint32_t>(v);
            return true;
        }
        std::string owner = Lower(text.substr(0, colon));
        char* end = nullptr;
        unsigned long id = strtoul(text.c_str() + colon + 1, &end, 16);
        if (*end || id > 0xFFFFFF) return quiet ? false : Fail("bad_form", "bad object ID in " + text);
        for (size_t i = 0; i < e.masters_.size(); ++i) {
            if (Lower(e.masters_[i]) == owner) {
                *out = static_cast<uint32_t>(i << 24 | id);
                return true;
            }
        }
        if (owner == Lower(doc.name())) {
            *out = SelfIndex() << 24 | static_cast<uint32_t>(id);
            return true;
        }
        return quiet ? false
                     : Fail("master_missing", text.substr(0, colon) + " is not a master of " + doc.name() +
                                                  " (add it with add-master)");
    }

    // The rules on a reference this plugin is about to store.
    bool CheckReference(uint32_t stored) {
        if (stored == 0) return true;
        uint32_t h = stored >> 24, id = stored & 0xFFFFFF;
        const std::string& owner = h < e.masters_.size() ? e.masters_[h] : doc.name();
        std::string low = Lower(owner);
        if (id > 0xFFF && low.size() >= 4 && low.compare(low.size() - 4, 4, ".esl") == 0) {
            return Fail("light_master_range", FormKey(stored) + ": a light master's references are masked to 12 bits");
        }
        if (id < 0x800 && e.version_ < 1.705f && low != "skyrim.esm") {
            return Fail("low_id_needs_171", FormKey(stored) + ": object IDs below 0x800 read as Skyrim.esm in a plugin with HEDR below 1.71");
        }
        return true;
    }

    // --- bodies ------------------------------------------------------------

    bool LoadBody(const Node& n, OwnedBody* b) {
        const uint8_t* body;
        size_t size;
        Bytes scratch;
        if (!Document::PlainBody(n, &scratch, &body, &size)) {
            return Fail("opaque_record", FormKey(n.formId()) + ": the compressed body will not inflate; only raw record bytes can be kept");
        }
        b->storage.assign(body, body + size);
        ParsedBody parsed = ParseBody(b->storage.data(), b->storage.size());
        if (parsed.issue != BodyIssue::None) {
            return Fail("opaque_record", FormKey(n.formId()) + ": the body cannot be split exactly (" + BodyIssueName(parsed.issue) + ")");
        }
        b->subs = std::move(parsed.subs);
        return true;
    }

    NodePtr WithBody(const Node& n, const OwnedBody& b) {
        auto c = std::make_shared<Node>(n);
        c->span = nullptr;
        c->spanSize = 0;
        auto plain = std::make_shared<Bytes>();
        EmitBody(b.subs, plain.get());
        c->plain = plain;
        c->stored = nullptr;
        c->storedSize = 0;
        c->owned.reset();
        return c;
    }

    // Replace a record without moving anything: paths stay valid.
    void PutRecord(const Path& path, NodePtr node) {
        NodePtr root = doc.Replaced(path, std::move(node));
        doc.SetRootKeepIndex(std::move(root));
    }

    bool FindUnique(const std::string& text, const Value& op, Path* path, uint32_t* stored) {
        if (!ResolveForm(text, stored)) return false;
        const std::vector<Path>* found = doc.Find(*stored);
        if (!found) return Fail("not_found", text + " is not in " + doc.name());
        size_t nth = 0;
        if (found->size() > 1) {
            const Value* n = op.Find("nth");
            int64_t i = 0;
            if (!n || !n->ToInt(&i) || i < 0 || static_cast<size_t>(i) >= found->size()) {
                return Fail("duplicate_form", text + " occurs " + std::to_string(found->size()) + " times in this file; give nth");
            }
            nth = static_cast<size_t>(i);
        }
        *path = (*found)[nth];
        return true;
    }

    std::string TypeOf(const Node& n) const { return SigText(n.sig()); }

    // --- header facts ------------------------------------------------------

    bool EditTes4(const std::function<bool(OwnedBody&)>& fn) {
        OwnedBody b;
        if (!LoadBody(*doc.tes4(), &b)) return false;
        if (!fn(b)) return false;
        PutRecord(Path{0}, WithBody(*doc.tes4(), b));
        e.LoadHeaderFacts();
        return true;
    }

    size_t FindSub(const OwnedBody& b, const char* sig) const {
        for (size_t i = 0; i < b.subs.size(); ++i)
            if (SigIs(b.subs[i].sig, sig)) return i;
        return SIZE_MAX;
    }

    // HEDR after a structural edit: count recomputed, next object ID raised.
    bool RefreshHedr(std::optional<uint32_t> newNext = std::nullopt) {
        uint32_t count = doc.CountForHedr();
        return EditTes4([&](OwnedBody& b) {
            size_t i = FindSub(b, "HEDR");
            if (i == SIZE_MAX || b.subs[i].size < 12) return Fail("bad_header", "no usable HEDR");
            Bytes h(b.subs[i].data, b.subs[i].data + b.subs[i].size);
            PutU32(h.data() + 4, count);
            if (newNext) PutU32(h.data() + 8, *newNext);
            b.Replace(i, std::move(h));
            return true;
        });
    }

    uint32_t NextObjectId() {
        OwnedBody b;
        if (!LoadBody(*doc.tes4(), &b)) return 0x800;
        size_t i = FindSub(b, "HEDR");
        if (i == SIZE_MAX || b.subs[i].size < 12) return 0x800;
        return U32(b.subs[i].data + 8);
    }

    bool HasOnam() {
        OwnedBody b;
        return LoadBody(*doc.tes4(), &b) && FindSub(b, "ONAM") != SIZE_MAX;
    }

    // Keeps ONAM true for an override that came or went: only where the plugin
    // already keeps one or is ESM-flagged; the Creation Kit's rule for what
    // belongs in it (temporary placed references, LAND, NAVM); sorted.
    bool SyncOnam(const std::string& type, uint32_t recordFlags, uint32_t stored, bool add) {
        if (stored >> 24 >= SelfIndex()) return true;  // not an override
        bool persistent = (recordFlags & 0x400) != 0;
        bool belongs = type == "LAND" || type == "NAVM" || (IsPlacedType(type) && type != "ACHR" && !persistent);
        if (!belongs) return true;
        if (!HasOnam() && !(doc.tes4()->flags() & 1)) return true;
        return EditTes4([&](OwnedBody& b) {
            size_t i = FindSub(b, "ONAM");
            std::vector<uint32_t> ids;
            if (i != SIZE_MAX) {
                for (size_t k = 0; k + 4 <= b.subs[i].size; k += 4) ids.push_back(U32(b.subs[i].data + k));
            }
            auto it = std::lower_bound(ids.begin(), ids.end(), stored);
            if (add) {
                if (it != ids.end() && *it == stored) return true;
                ids.insert(it, stored);
            } else {
                if (it == ids.end() || *it != stored) return true;
                ids.erase(it);
            }
            Bytes raw(ids.size() * 4);
            for (size_t k = 0; k < ids.size(); ++k) PutU32(raw.data() + k * 4, ids[k]);
            if (i != SIZE_MAX) {
                if (raw.empty()) b.subs.erase(b.subs.begin() + i);
                else b.Replace(i, std::move(raw));
            } else {
                // After the masters, before INTV: the Creation Kit's order.
                size_t at = 0;
                for (size_t k = 0; k < b.subs.size(); ++k) {
                    if (SigIs(b.subs[k].sig, "HEDR") || SigIs(b.subs[k].sig, "CNAM") || SigIs(b.subs[k].sig, "SNAM") ||
                        SigIs(b.subs[k].sig, "MAST") || SigIs(b.subs[k].sig, "DATA")) {
                        at = k + 1;
                    }
                }
                b.Insert(at, MakeSig("ONAM"), std::move(raw));
            }
            return true;
        });
    }

    // --- subrecord placement ------------------------------------------------

    // Where a new subrecord goes: after its leader if it has one; then the
    // Creation Kit's written order; nothing already there moves.
    bool PlaceNew(const std::string& rt, const OwnedBody& b, const Sig& sig, const Value& op, size_t* at) {
        Sig anchor;
        if (SigFrom(op.Find("after"), &anchor)) {
            for (size_t i = b.subs.size(); i-- > 0;) {
                if (b.subs[i].sig == anchor) {
                    *at = i + 1;
                    return true;
                }
            }
            return Fail("not_found", "no " + SigText(anchor) + " to place it after");
        }
        if (SigFrom(op.Find("before"), &anchor)) {
            for (size_t i = 0; i < b.subs.size(); ++i) {
                if (b.subs[i].sig == anchor) {
                    *at = i;
                    return true;
                }
            }
            return Fail("not_found", "no " + SigText(anchor) + " to place it before");
        }
        for (const Follower& f : kFollowers) {
            if (std::memcmp(f.follower, sig.data(), 4) != 0) continue;
            for (size_t i = b.subs.size(); i-- > 0;) {
                if (SigIs(b.subs[i].sig, f.leader)) {
                    size_t j = i + 1;
                    while (j < b.subs.size() && IsFollowerOf(b.subs[j].sig, f.leader)) ++j;
                    *at = j;
                    return true;
                }
            }
        }
        const auto* order = e.data_->order.Of(rt);
        if (!order) return Fail("no_order", rt + " has no known subrecord order; give after or before");
        std::vector<int> mine;
        bool extra = false;
        for (const auto& en : *order) {
            if (en.sig == sig) {
                mine.push_back(en.position);
                extra = extra || en.extraList;
            }
        }
        if (mine.empty()) return Fail("no_order", SigText(sig) + " has no known position in " + rt + "; give after or before");
        if (extra) {
            // The extra-data block keeps input order: new ones go at its end,
            // before the fixed tail of a reference.
            size_t tail = b.subs.size();
            for (size_t i = 0; i < b.subs.size(); ++i) {
                if (rt != "CELL" && (SigIs(b.subs[i].sig, "XLRL") || SigIs(b.subs[i].sig, "XSCL") ||
                                     SigIs(b.subs[i].sig, "ONAM") || SigIs(b.subs[i].sig, "DATA"))) {
                    tail = i;
                    break;
                }
            }
            *at = tail;
            return true;
        }
        if (mine.size() > 1) {
            return Fail("ambiguous_position", SigText(sig) + " appears at several positions in " + rt + "; give after or before");
        }
        int rank = mine[0];
        auto minRank = [&](const Sig& s) {
            int best = INT_MAX;
            for (const auto& en : *order)
                if (en.sig == s) best = std::min(best, en.position);
            return best;
        };
        for (size_t i = b.subs.size(); i-- > 0;) {
            if (minRank(b.subs[i].sig) < rank) {
                *at = i + 1;
                return true;
            }
        }
        *at = 0;
        return true;
    }

    bool IsFollowerOf(const Sig& s, const char* leader) const {
        for (const Follower& f : kFollowers)
            if (std::memcmp(f.leader, leader, 4) == 0 && SigIs(s, f.follower)) return true;
        return false;
    }

    // Keep list lengths true after a list changed.
    bool SyncCounts(const std::string& rt, OwnedBody& b, const Sig& changed) {
        for (const CountedList& c : kCounted) {
            if (!SigIs(changed, c.list)) continue;
            uint64_t n = 0;
            size_t first = SIZE_MAX;
            for (size_t i = 0; i < b.subs.size(); ++i) {
                if (SigIs(b.subs[i].sig, c.list)) {
                    if (first == SIZE_MAX) first = i;
                    n += c.bytes4 ? b.subs[i].size / 4 : 1;
                }
            }
            size_t countAt = FindSub(b, c.count);
            int countSubs = 0;
            for (const SubView& s : b.subs) countSubs += SigIs(s.sig, c.count);
            if (countSubs > 1) {
                Warn(SigText(MakeSig(c.count)) + " occurs several times in this " + rt + ": not updated");
                return true;
            }
            if (n == 0) {
                if (countAt != SIZE_MAX) b.subs.erase(b.subs.begin() + countAt);
                return true;
            }
            Bytes raw(static_cast<size_t>(c.width));
            for (int i = 0; i < c.width; ++i) raw[i] = static_cast<uint8_t>(n >> (8 * i));
            if (countAt != SIZE_MAX) {
                b.Replace(countAt, std::move(raw));
            } else if (c.required) {
                b.Insert(first, MakeSig(c.count), std::move(raw));
            }
        }
        return true;
    }

    // --- localized text ------------------------------------------------------
    //
    // A localized plugin keeps a 4-byte string ID in each text field; the text is
    // in <plugin>_<language>.STRINGS / .DLSTRINGS / .ILSTRINGS, the table the
    // catalog names for the field. Ops read the edited plugin's tables once (loose
    // beside it, else its BSA, else Skyrim - Interface.bsa), change them in
    // memory, and Save writes the changed language's three tables beside the
    // output. Nothing here writes into an archive or the game's Data folder.

    std::map<std::string, LanguageTables*> writable_;  // languages copied for this op
    std::set<std::string> noted_;                      // languages whose write warnings were given

    static std::wstring DirOf(const Document& d) {
        const std::wstring& p = d.path();
        if (p.empty()) return {};
        size_t slash = p.find_last_of(L"\\/");
        return slash == std::wstring::npos ? std::wstring(L".\\") : p.substr(0, slash + 1);
    }
    static std::string BaseOf(const std::string& name) { return name.substr(0, name.find_last_of('.')); }

    static std::string IdText(uint32_t id) {
        char b[24];
        snprintf(b, sizeof(b), "[LSTRING:0x%08X]", id);
        return b;
    }

    // Four bytes that read as printable text: what a text field written inline
    // under the flag looks like when read as an ID ("Heel" = 0x6C656548).
    static bool LooksLikeText(uint32_t id) {
        for (int i = 0; i < 4; ++i) {
            uint8_t c = static_cast<uint8_t>(id >> (8 * i));
            if (c < 0x20 || c > 0x7E) return false;
        }
        return true;
    }

    // Fields no Bethesda plugin has text in, so which table the game reads them
    // from is not confirmed: text is not written to them under the flag unless forced.
    static bool UnconfirmedTable(const std::string& rt, const std::string& fs) {
        static const char* const kFields[] = {"ALCH.DESC", "AMMO.ONAM", "APPA.DESC", "BPTD.DESC", "CLAS.DESC", "MSTT.FULL", "SOPM.FULL"};
        std::string key = rt + "." + fs;
        for (const char* f : kFields)
            if (key == f) return true;
        return false;
    }

    bool LanguageOf(const Value& op, std::string* lang) {
        *lang = Lower(StrOr(op, "language", "english"));
        if (IsGameLanguage(*lang)) return true;
        std::string all;
        for (const char* l : kGameLanguages) all += (all.empty() ? "" : ", ") + std::string(l);
        return Fail("bad_language", "\"" + *lang + "\" is not a language the game has string tables for (" + all + ")");
    }

    // The edited plugin's tables of a language, read on first use.
    const LanguageTables& Tables(const std::string& lang) {
        auto it = e.strings_.find(lang);
        if (it != e.strings_.end()) return *it->second;
        auto t = std::make_shared<LanguageTables>();
        t->language = lang;
        std::wstring dir = DirOf(doc);
        if (!dir.empty()) {
            for (int c = 0; c < 3; ++c) {
                FindStringFile(dir, BaseOf(doc.name()), lang, c, &t->found[c]);
                t->raw[c] = t->found[c].raw;
            }
        }
        e.strings_[lang] = t;
        return *t;
    }

    // The tables of a language to change in this op (a copy: undo keeps the old).
    LanguageTables& Writable(const std::string& lang) {
        auto w = writable_.find(lang);
        if (w != writable_.end()) return *w->second;
        auto fresh = std::make_shared<LanguageTables>(Tables(lang));
        LanguageTables* p = fresh.get();
        e.strings_[lang] = std::move(fresh);
        writable_[lang] = p;
        return *p;
    }

    void PutEntry(const std::string& lang, int c, uint32_t id, const std::string& text) {
        LanguageTables& w = Writable(lang);
        w.raw[c][id] = text;
        w.changed = true;
    }

    // Languages that have any table of this plugin on disk.
    const std::vector<std::string>& LanguagesFound() {
        if (!e.languagesScanned_) {
            e.languagesScanned_ = true;
            std::wstring dir = DirOf(doc);
            if (!dir.empty()) {
                for (const char* l : kGameLanguages) {
                    for (int c = 0; c < 3; ++c) {
                        StringFile f;
                        FindStringFile(dir, BaseOf(doc.name()), l, c, &f);
                        if (f.found) {
                            e.languagesFound_.push_back(l);
                            break;
                        }
                    }
                }
            }
        }
        return e.languagesFound_;
    }

    std::string OtherLanguages(const std::string& lang) {
        std::string others;
        for (const auto& l : LanguagesFound())
            if (l != lang) others += (others.empty() ? "" : ", ") + l;
        return others;
    }

    // Calls fn for each text leaf of every record: under the flag the 4-byte ID
    // leaf, or nullptr when a text subrecord doesn't decode (a 1-byte chunk);
    // without it, the zstring. Records that won't open are skipped unless strict.
    using LstringFn = std::function<bool(const Node& rec, const std::string& rt, const std::vector<SubView>& subs, size_t i,
                                         const TraceLeaf* leaf)>;
    bool ForEachLstring(bool localized, bool strict, const LstringFn& fn) {
        std::function<bool(const Node&)> walk = [&](const Node& n) -> bool {
            for (const auto& child : n.children) {
                if (child->isGroup) {
                    if (!walk(*child)) return false;
                    continue;
                }
                std::string rt = TypeOf(*child);
                if (!cat.HasLstrings(rt)) continue;
                Bytes scratch;
                const uint8_t* body;
                size_t size;
                if (!Document::PlainBody(*child, &scratch, &body, &size)) {
                    if (strict) return Fail("opaque_record", FormKey(child->formId()) + ": the compressed body will not inflate");
                    continue;
                }
                ParsedBody parsed = ParseBody(body, size);
                if (parsed.issue != BodyIssue::None) {
                    if (strict) return Fail("opaque_record", FormKey(child->formId()) + ": the body cannot be split exactly");
                    continue;
                }
                bool anyText = false;
                for (const SubView& s : parsed.subs) anyText = anyText || !cat.LstringClass(rt, SigText(s.sig)).empty();
                if (!anyText) continue;
                auto traces = TraceSubs(rt, child->formVersion(), localized, parsed.subs, cat);
                for (size_t i = 0; i < parsed.subs.size(); ++i) {
                    if (cat.LstringClass(rt, SigText(parsed.subs[i].sig)).empty()) continue;
                    bool found = false;
                    for (const TraceLeaf& l : traces[i].leaves) {
                        if (!l.pattern || LeafTypeName(*l.pattern) != "lstring") continue;
                        found = true;
                        if (!fn(*child, rt, parsed.subs, i, &l)) return false;
                    }
                    if (!found && traces[i].hasPattern && !traces[i].decoded && !fn(*child, rt, parsed.subs, i, nullptr)) return false;
                }
            }
            return true;
        };
        return walk(doc.root());
    }

    // The string IDs the records hold (cached for the tree it was made from).
    const LstringIndex& Index() {
        if (e.indexedRoot_ && e.indexedRoot_ == doc.rootPtr()) return e.index_;
        LstringIndex ix;
        if (e.localized_) {
            ForEachLstring(true, false, [&](const Node&, const std::string& rt, const std::vector<SubView>& subs, size_t i, const TraceLeaf* leaf) {
                const SubView& s = subs[i];
                if (!leaf || leaf->offset + 4 > s.size) return true;
                uint32_t id = U32(s.data + leaf->offset);
                if (!id) return true;
                int c = StringsClassIndex(cat.LstringClass(rt, SigText(s.sig)));
                ++ix.uses[{c, id}];
                ix.any = true;
                if (id != 0xFFFFFFFF) ix.maxId = std::max(ix.maxId, id);
                return true;
            });
        }
        e.index_ = std::move(ix);
        e.indexedRoot_ = doc.rootPtr();
        return e.index_;
    }

    uint32_t UsesOf(int c, uint32_t id) {
        const auto& uses = Index().uses;
        auto it = uses.find({c, id});
        return it == uses.end() ? 0 : it->second;
    }

    // Text fields of the plugin as read that hold no 4-byte string ID under the
    // flag: a subrecord of another size, or four bytes of text that are no ID in
    // the english tables. A Creation Kit save of a localized plugin leaves it so.
    const std::vector<std::string>& InlineDamage() {
        static const std::vector<std::string> kNone;
        if (!e.localized_) return kNone;
        if (!e.damageScanned_) {
            e.damageScanned_ = true;
            std::vector<std::string> out;
            const LanguageTables& t = Tables("english");
            ForEachLstring(true, false, [&](const Node& rec, const std::string& rt, const std::vector<SubView>& subs, size_t i, const TraceLeaf* leaf) {
                const SubView& s = subs[i];
                std::string where = FormKey(rec.formId()) + " " + rt + "." + SigText(s.sig);
                if (!leaf || s.size != 4 || leaf->offset != 0) {
                    out.push_back(where + " is " + std::to_string(s.size) + " byte(s), not a 4-byte string ID");
                    return true;
                }
                uint32_t id = U32(s.data);
                int c = StringsClassIndex(cat.LstringClass(rt, SigText(s.sig)));
                if (id && LooksLikeText(id) && c >= 0 && !t.raw[c].count(id)) {
                    out.push_back(where + " holds \"" + std::string(reinterpret_cast<const char*>(s.data), 4) +
                                  "\": text bytes, no string ID of its table");
                }
                return true;
            });
            e.inlineDamage_ = std::move(out);
        }
        return e.inlineDamage_;
    }

    std::string DamageList(const std::vector<std::string>& d) {
        std::string list;
        for (size_t i = 0; i < d.size() && i < 3; ++i) list += (list.empty() ? "" : "; ") + d[i];
        if (d.size() > 3) list += "; and " + std::to_string(d.size() - 3) + " more";
        return list;
    }

    bool RefuseDamage() {
        const auto& d = InlineDamage();
        return Fail("localized_damage", doc.name() + " is flagged localized but " + std::to_string(d.size()) +
                                            " text field(s) hold text where a string ID belongs (" + DamageList(d) +
                                            "). Text written inline under the flag reads as garbage, as a Creation Kit save of a "
                                            "localized plugin leaves it; text ops are refused");
    }

    // Before any op on a localized plugin: one damaged as above refuses every op;
    // force lets an op that touches no text through.
    bool DamageGate(const Value& op, const std::string& name) {
        if (!e.localized_ || InlineDamage().empty()) return true;
        if (name == "localize" || name == "delocalize" || name == "copy-as-override") return RefuseDamage();
        if (!BoolOr(op, "force", false)) {
            return Fail("localized_damage", doc.name() + " is flagged localized but " + std::to_string(InlineDamage().size()) +
                                                " text field(s) hold text where a string ID belongs (" + DamageList(InlineDamage()) +
                                                "): edits are refused; force makes an edit that touches no text anyway");
        }
        Warn(doc.name() + ": " + std::to_string(InlineDamage().size()) + " text field(s) hold text where a string ID belongs (forced past)");
        return true;
    }

    // The tables of a language can be rewritten: none damaged, no ID listed twice
    // with different text, and found unless the plugin holds no string ID yet.
    bool CheckTablesForWrite(const std::string& lang) {
        const LanguageTables& t = Tables(lang);
        for (int c = 0; c < 3; ++c) {
            const StringFile& f = t.found[c];
            if (!f.damage.empty()) {
                return Fail("strings_damaged", f.Where() + " is damaged (" + f.damage + "): rewriting it would lose text");
            }
            if (!f.conflicts.empty()) {
                return Fail("strings_damaged", f.Where() + " lists string ID " + std::to_string(*f.conflicts.begin()) +
                                                   " twice with different text (which one the game reads is not known): rewriting it would have to pick one");
            }
        }
        if (!t.AnyFound() && !t.changed && Index().any) {
            std::string others = OtherLanguages(lang);
            return Fail("strings_missing", "no " + lang + " string tables were found for " + doc.name() +
                                               (others.empty() ? std::string() : " (found: " + others + ")") +
                                               ": tables written now would hold only the new text, and every other text of the plugin would be lost");
        }
        return true;
    }

    // Warnings about what a table write leaves alone, once per op and language.
    void NoteWrites(const std::string& lang) {
        if (!noted_.insert(lang).second) return;
        const LanguageTables& t = Tables(lang);
        for (int c = 0; c < 3; ++c) {
            if (t.found[c].inBsa) {
                Warn("the " + lang + " string tables were read from " + t.found[c].Where() +
                     ": the loose tables written beside the output hold every entry and hide the archive's");
                break;
            }
        }
        std::string others = OtherLanguages(lang);
        if (!others.empty()) {
            Warn("string tables of " + others + " are not changed (" + lang + " only): a new ID has no text there, an edited entry keeps its old text");
        }
    }

    // A new ID: one above the highest in the language's three tables and in the
    // records (0xFFFFFFFF not counted). Gaps are not reused.
    bool NewStringId(const std::string& lang, uint32_t* out) {
        const LanguageTables& t = Tables(lang);
        uint64_t max = 0;
        for (int c = 0; c < 3; ++c) {
            for (const auto& en : t.raw[c])
                if (en.first != 0xFFFFFFFF) max = std::max<uint64_t>(max, en.first);
        }
        if (e.localized_) max = std::max<uint64_t>(max, Index().maxId);
        if (max + 1 >= 0xFFFFFFFF) return Fail("ids_exhausted", "no string ID is free above " + std::to_string(max));
        *out = static_cast<uint32_t>(max + 1);
        return true;
    }

    // A raw string ID to store in a field of table c: it must have text in that table.
    bool CheckIdInTable(const std::string& lang, int c, uint32_t id, const std::string& fieldText, bool force) {
        const LanguageTables& t = Tables(lang);
        const StringFile& f = t.found[c];
        if (t.raw[c].count(id) && !f.conflicts.count(id)) return true;
        std::string why;
        if (f.conflicts.count(id)) {
            why = "listed twice with different text in " + f.Where();
        } else if (!t.AnyFound() && !t.changed) {
            why = "not checkable: no " + lang + " string tables were found";
        } else {
            std::string other;
            for (int k = 0; k < 3; ++k)
                if (k != c && t.raw[k].count(id)) other = StringsExt(k);
            why = other.empty() ? "in no " + lang + " table"
                                : "only in the " + other + " table, and this field reads the " + std::string(StringsExt(c));
        }
        if (!force) {
            return Fail("string_dangling", fieldText + ": string ID " + std::to_string(id) + " is " + why +
                                               ": the field would read empty in game (force to write it anyway)");
        }
        Warn(fieldText + ": string ID " + std::to_string(id) + " is " + why + " (forced)");
        return true;
    }

    // Text given for a localized field, as table bytes.
    bool CheckNewText(const std::string& text, const std::string& rt, const std::string& fs, const std::string& fieldText, bool force) {
        if (text.empty()) {
            return Fail("empty_text", fieldText + ": empty text under the localized flag: whether such a field is left out, holds ID 0 or an "
                                                  "empty entry is not settled; give 0 (ID 0, empty in game) or use remove-sub");
        }
        if (text.find('\0') != std::string::npos) return Fail("bad_value", fieldText + ": text with a NUL character in it");
        if (UnconfirmedTable(rt, fs) && !force) {
            return Fail("unknown_table", rt + "." + fs + ": no Bethesda plugin shows which table the game reads it from (the catalog says " +
                                             cat.LstringClass(rt, fs) + "); force to write it there");
        }
        return true;
    }

    // A string ID given for a text field: a number or "[LSTRING:0x..]".
    static bool IsStringId(const Value& v) {
        return v.kind() == Value::Kind::Int || (v.IsString() && v.AsString().rfind("[LSTRING:0x", 0) == 0);
    }

    // The value a localized field is set to: a string ID (a number, "[LSTRING:0x..]") or text.
    static bool IdFromValue(const Value& v, uint32_t* id, bool* isId) {
        *isId = false;
        if (v.kind() == Value::Kind::Int) {
            if (v.AsInt() < 0 || v.AsInt() > 0xFFFFFFFFLL) return false;
            *id = static_cast<uint32_t>(v.AsInt());
            *isId = true;
            return true;
        }
        if (v.IsString() && v.AsString().rfind("[LSTRING:0x", 0) == 0) {
            const std::string& s = v.AsString();
            char* end = nullptr;
            unsigned long long n = strtoull(s.c_str() + 11, &end, 16);
            if (s.size() != 20 || end != s.c_str() + 19 || *end != ']') return false;
            *id = static_cast<uint32_t>(n);
            *isId = true;
            return true;
        }
        return v.IsString();
    }

    // The index follows an ID this op stored, so the next text op needn't read the whole plugin again.
    void IndexMoved(bool valid, int c, uint32_t from, uint32_t to) {
        if (!valid) return;
        auto& uses = e.index_.uses;
        if (from) {
            auto it = uses.find({c, from});
            if (it != uses.end() && --it->second == 0) uses.erase(it);
        }
        if (to) {
            ++uses[{c, to}];
            e.index_.any = true;
            if (to != 0xFFFFFFFF) e.index_.maxId = std::max(e.index_.maxId, to);
        }
        e.indexedRoot_ = doc.rootPtr();
    }

    void PutLstringId(const Path& path, const Node& node, OwnedBody& b, size_t target, uint32_t id, int c) {
        uint32_t from = U32(b.subs[target].data);
        bool valid = e.indexedRoot_ && e.indexedRoot_ == doc.rootPtr();
        Bytes v(4);
        PutU32(v.data(), id);
        b.Replace(target, std::move(v));
        PutRecord(path, WithBody(node, b));
        IndexMoved(valid, c, from, id);
    }

    // set on a text field of a localized plugin.
    bool SetLocalized(const Value& op, const std::string& formText, const std::string& fieldText, const std::string& rt,
                      const std::string& fs, const Path& path, const Node& node, OwnedBody& b, size_t target, const TraceLeaf& leaf,
                      const Value& val, bool force) {
        int c = StringsClassIndex(cat.LstringClass(rt, fs));
        if (c < 0) return Fail("unknown_table", rt + "." + fs + ": the catalog names no string table for it");
        std::string lang;
        if (!LanguageOf(op, &lang)) return false;
        if (!InlineDamage().empty()) return RefuseDamage();
        if (b.subs[target].size != 4 || leaf.offset != 0 || leaf.size != 4) {
            return Fail("localized_damage", fieldText + " is " + std::to_string(b.subs[target].size) + " byte(s): no 4-byte string ID");
        }
        uint32_t cur = U32(b.subs[target].data), asked = 0;
        bool isId = false;
        if (!IdFromValue(val, &asked, &isId)) return Fail("bad_value", fieldText + ": give text, or a string ID as a number");
        if (isId) {
            if (asked == cur) {
                Changed(formText, "unchanged", fieldText, JsonText(IdText(cur)), JsonText(IdText(cur)));
                return true;
            }
            if (asked != 0 && !CheckIdInTable(lang, c, asked, fieldText, force)) return false;
            PutLstringId(path, node, b, target, asked, c);
            Changed(formText, "set", fieldText, JsonText(IdText(cur)), JsonText(IdText(asked)));
            return true;
        }
        const std::string& text = val.AsString();
        if (!CheckNewText(text, rt, fs, fieldText, force)) return false;
        if (!CheckTablesForWrite(lang)) return false;
        const std::string& mode = StrOr(op, "string_id", "");
        if (!mode.empty() && mode != "new" && mode != "keep") return Fail("bad_op", "string_id is \"new\" or \"keep\"");
        const LanguageTables& t = Tables(lang);
        bool curOk = cur != 0 && t.raw[c].count(cur) != 0;
        if (curOk && t.raw[c].at(cur) == text) {
            Changed(formText, "unchanged", fieldText, JsonText(text), JsonText(text));
            return true;
        }
        std::string before = curOk ? JsonText(TextToUtf8(reinterpret_cast<const uint8_t*>(t.raw[c].at(cur).data()), t.raw[c].at(cur).size()))
                                   : JsonText(IdText(cur));
        uint32_t uses = curOk ? UsesOf(c, cur) : 0;
        NoteWrites(lang);
        if (curOk && (mode == "keep" || (mode.empty() && uses <= 1))) {
            if (uses > 1) Warn(fieldText + ": string ID " + std::to_string(cur) + " is held by " + std::to_string(uses) + " fields: all of them now read the new text");
            PutEntry(lang, c, cur, text);
            Changed(formText, "set", fieldText, before, JsonText(text));
            return true;
        }
        if (curOk && uses > 1) {
            Warn(fieldText + ": string ID " + std::to_string(cur) + " is shared with " + std::to_string(uses - 1) +
                 " other field(s): this field gets a new ID, the others keep the old text");
        } else if (cur != 0 && !curOk) {
            Warn(fieldText + ": its string ID " + std::to_string(cur) + " had no text in its table: it gets a new ID");
        }
        uint32_t id;
        if (!NewStringId(lang, &id)) return false;
        PutEntry(lang, c, id, text);
        PutLstringId(path, node, b, target, id, c);
        Changed(formText, "set", fieldText, before, JsonText(text));
        Changed(formText, "string-id", fieldText, JsonText(IdText(cur)), JsonText(IdText(id)));
        return true;
    }

    // add-sub of a text field to a localized plugin: the 4 bytes, an entry made for text.
    bool NewLocalizedSub(const Value& op, const std::string& formText, const std::string& rt, const std::string& fs, Bytes* out) {
        int c = StringsClassIndex(cat.LstringClass(rt, fs));
        if (c < 0) return Fail("unknown_table", rt + "." + fs + ": the catalog names no string table for it");
        std::string lang;
        if (!LanguageOf(op, &lang)) return false;
        if (!InlineDamage().empty()) return RefuseDamage();
        bool force = BoolOr(op, "force", false);
        const Value& val = *op.Find("value");
        uint32_t id = 0;
        bool isId = false;
        if (!IdFromValue(val, &id, &isId)) return Fail("bad_value", fs + ": give text, or a string ID as a number");
        if (isId) {
            if (id != 0 && !CheckIdInTable(lang, c, id, fs, force)) return false;
        } else {
            const std::string& text = val.AsString();
            if (!CheckNewText(text, rt, fs, fs, force) || !CheckTablesForWrite(lang)) return false;
            NoteWrites(lang);
            if (!NewStringId(lang, &id)) return false;
            PutEntry(lang, c, id, text);
            Changed(formText, "set", fs, "", JsonText(text));
            Changed(formText, "string-id", fs, "", JsonText(IdText(id)));
        }
        out->assign(4, 0);
        PutU32(out->data(), id);
        return true;
    }

    // New bytes for one text leaf of subrecord s (leaf null: the subrecord doesn't decode).
    using LeafRewrite = std::function<bool(const std::string& rt, const SubView& s, const TraceLeaf* leaf, Bytes* out)>;

    // Rewrites the text leaves of one body in place (new bytes kept in store).
    bool RewriteBody(const std::string& rt, uint16_t formVersion, bool localizedNow, std::vector<SubView>& subs, std::deque<Bytes>& store,
                     const LeafRewrite& fn, bool* any) {
        *any = false;
        bool anyText = false;
        for (const SubView& s : subs) anyText = anyText || !cat.LstringClass(rt, SigText(s.sig)).empty();
        if (!anyText) return true;
        auto traces = TraceSubs(rt, formVersion, localizedNow, subs, cat);
        for (size_t i = 0; i < subs.size(); ++i) {
            SubView& s = subs[i];
            if (cat.LstringClass(rt, SigText(s.sig)).empty()) continue;
            std::vector<const TraceLeaf*> texts;
            for (const TraceLeaf& l : traces[i].leaves)
                if (l.pattern && LeafTypeName(*l.pattern) == "lstring") texts.push_back(&l);
            Bytes out;
            if (texts.empty()) {
                if (traces[i].decoded || !traces[i].hasPattern) continue;
                if (!fn(rt, s, nullptr, &out)) return false;
                continue;
            }
            size_t at = 0;
            for (const TraceLeaf* l : texts) {
                out.insert(out.end(), s.data + at, s.data + l->offset);
                Bytes leafOut;
                if (!fn(rt, s, l, &leafOut)) return false;
                out.insert(out.end(), leafOut.begin(), leafOut.end());
                at = l->offset + l->size;
            }
            out.insert(out.end(), s.data + at, s.data + s.size);
            if (out.size() == s.size && (out.empty() || std::memcmp(out.data(), s.data, out.size()) == 0)) continue;
            store.push_back(std::move(out));
            s.data = store.back().data();
            s.size = store.back().size();
            s.viaXxxx = s.size > 0xFFFF;
            s.sizeField = s.viaXxxx ? 0 : static_cast<uint16_t>(s.size);
            *any = true;
        }
        return true;
    }

    // The same on a record node that is not in the document yet (a copy).
    bool RewriteNode(Node* c, const std::string& rt, bool localizedNow, const LeafRewrite& fn) {
        Bytes scratch;
        const uint8_t* body;
        size_t size;
        if (!Document::PlainBody(*c, &scratch, &body, &size)) return Fail("opaque_record", rt + ": will not inflate");
        ParsedBody parsed = ParseBody(body, size);
        if (parsed.issue != BodyIssue::None) return Fail("opaque_record", rt + ": cannot split the body to convert its text");
        std::deque<Bytes> store;
        bool any = false;
        if (!RewriteBody(rt, c->formVersion(), localizedNow, parsed.subs, store, fn, &any)) return false;
        if (!any) return true;
        auto plain = std::make_shared<Bytes>();
        EmitBody(parsed.subs, plain.get());
        c->plain = plain;
        c->stored = nullptr;
        c->storedSize = 0;
        c->owned.reset();
        return true;
    }

    // Every record of the document with text, rewritten in file order; the tree
    // is rebuilt once. *records: how many changed.
    bool RewriteAllRecords(bool localizedNow, const LeafRewrite& fn, size_t* records) {
        std::vector<const Node*> recs;
        std::function<void(const Node&)> walk = [&](const Node& n) {
            for (const auto& c : n.children) {
                if (c->isGroup) walk(*c);
                else if (cat.HasLstrings(TypeOf(*c))) recs.push_back(c.get());
            }
        };
        walk(doc.root());
        std::unordered_map<const Node*, NodePtr> replaced;
        for (const Node* r : recs) {
            OwnedBody b;
            if (!LoadBody(*r, &b)) return false;
            std::deque<Bytes> store;
            bool any = false;
            if (!RewriteBody(TypeOf(*r), r->formVersion(), localizedNow, b.subs, store, fn, &any)) return false;
            if (!any) continue;
            replaced[r] = WithBody(*r, b);
        }
        *records = replaced.size();
        if (replaced.empty()) return true;
        std::function<NodePtr(const NodePtr&)> rebuild = [&](const NodePtr& n) -> NodePtr {
            if (!n->isGroup) {
                auto it = replaced.find(n.get());
                return it == replaced.end() ? n : it->second;
            }
            bool changed = false;
            std::vector<NodePtr> kids;
            kids.reserve(n->children.size());
            for (const auto& c : n->children) {
                kids.push_back(rebuild(c));
                changed = changed || kids.back() != c;
            }
            if (!changed) return n;
            auto g = std::make_shared<Node>(*n);
            g->span = nullptr;
            g->spanSize = 0;
            g->children = std::move(kids);
            return g;
        };
        auto root = std::make_shared<Node>(doc.root());
        root->span = nullptr;
        for (auto& c : root->children) c = rebuild(c);
        doc.SetRootKeepIndex(root);
        return true;
    }

    bool SetLocalizedFlag(bool on) {
        auto c = std::make_shared<Node>(*doc.tes4());
        c->span = nullptr;
        c->spanSize = 0;
        uint32_t f = on ? c->flags() | 0x80 : c->flags() & ~0x80u;
        SetU32(c.get(), 8, f);
        PutRecord(Path{0}, c);
        e.LoadHeaderFacts();
        return true;
    }

    // Inline text of a plain plugin as table bytes: UTF-8 kept, else read as
    // Windows-1252 and written as UTF-8 (what new text in a table is). The five
    // bytes Windows-1252 leaves undefined are refused rather than guessed at.
    bool InlineToTable(const uint8_t* p, size_t n, const std::string& where, std::string* out) {
        if (!IsValidUtf8(p, n)) {
            for (size_t i = 0; i < n; ++i) {
                uint8_t b = p[i];
                if (b == 0x81 || b == 0x8D || b == 0x8F || b == 0x90 || b == 0x9D) {
                    char hex[8];
                    snprintf(hex, sizeof(hex), "%02X", b);
                    return Fail("bad_text", where + ": byte " + std::string(hex) + " is no character of Windows-1252 and the text is not UTF-8");
                }
            }
        }
        *out = TextToUtf8(p, n);
        if (out->rfind("<ID=", 0) == 0) {
            return Fail("bad_text", where + ": the text starts with an <ID=..> tag (left by the Creation Kit's bReconstructIDTags): not text");
        }
        return true;
    }

    // localize: every text field's inline text into the tables, a new ID each.
    bool OpLocalize(const Value& op) {
        if (e.localized_) return Fail("already_localized", doc.name() + " is already localized");
        std::string lang;
        if (!LanguageOf(op, &lang)) return false;
        bool force = BoolOr(op, "force", false);
        if (DirOf(doc).empty()) return Fail("bad_op", "localize needs the plugin read from a file");
        const LanguageTables& t = Tables(lang);
        for (int c = 0; c < 3; ++c) {
            if (t.found[c].found && !t.found[c].inBsa) {
                return Fail("strings_exist", t.found[c].Where() + " exists: localizing would mix its entries into new tables; move it away first");
            }
        }
        std::string others = OtherLanguages(lang);
        bool fromBsa = t.found[0].inBsa || t.found[1].inBsa || t.found[2].inBsa;
        // Start from empty tables: a BSA's old entries are not mixed in.
        LanguageTables& w = Writable(lang);
        for (int c = 0; c < 3; ++c) w.raw[c].clear();
        w.changed = true;
        size_t fields = 0, empty = 0, records = 0;
        std::vector<std::string> unconfirmed;
        auto fn = [&](const std::string& rt, const SubView& s, const TraceLeaf* leaf, Bytes* out) -> bool {
            std::string fs = SigText(s.sig);
            std::string where = rt + "." + fs;
            if (!leaf) return Fail("not_decodable", where + ": the text subrecord does not decode");
            if (leaf->offset + leaf->size != s.size) return Fail("bad_text", where + ": bytes after the text's terminator would be left after the ID");
            const uint8_t* p = s.data + leaf->offset;
            size_t n = strnlen(reinterpret_cast<const char*>(p), leaf->size);
            int c = StringsClassIndex(cat.LstringClass(rt, fs));
            if (c < 0) return Fail("unknown_table", where + ": the catalog names no string table for it");
            out->assign(4, 0);
            ++fields;
            if (n == 0) {
                ++empty;
                return true;  // ID 0: empty, no entry
            }
            if (UnconfirmedTable(rt, fs)) {
                if (!force) return Fail("unknown_table", where + ": no Bethesda plugin shows which table the game reads it from; force to use the catalog's (" + cat.LstringClass(rt, fs) + ")");
                if (std::find(unconfirmed.begin(), unconfirmed.end(), where) == unconfirmed.end()) unconfirmed.push_back(where);
            }
            std::string text;
            if (!InlineToTable(p, n, where, &text)) return false;
            uint32_t id;
            if (!NewStringId(lang, &id)) return false;
            PutEntry(lang, c, id, text);
            PutU32(out->data(), id);
            return true;
        };
        if (!RewriteAllRecords(false, fn, &records)) return false;
        SetLocalizedFlag(true);
        e.damageScanned_ = false;
        // Read back: every field's ID has its text in its own table.
        size_t checked = 0;
        bool good = true;
        const LanguageTables& now = Tables(lang);
        std::string bad;
        ForEachLstring(true, true, [&](const Node& rec, const std::string& rt, const std::vector<SubView>& subs, size_t i, const TraceLeaf* leaf) {
            const SubView& s = subs[i];
            int c = StringsClassIndex(cat.LstringClass(rt, SigText(s.sig)));
            if (!leaf || s.size != 4 || c < 0 || (U32(s.data) && !now.raw[c].count(U32(s.data)))) {
                good = false;
                if (bad.empty()) bad = FormKey(rec.formId()) + " " + rt + "." + SigText(s.sig);
            }
            ++checked;
            return true;
        });
        if (!good) return Fail("readback", "after localizing, " + bad + " does not read its text back");
        if (fromBsa) Warn("old " + lang + " tables of " + doc.name() + " are in an archive: the loose tables written beside the output hide them");
        if (!others.empty()) Warn("string tables of " + others + " exist for " + doc.name() + ": their IDs do not match the new ones (" + lang + " only)");
        for (const auto& u : unconfirmed) Warn(u + ": written to the catalog's table, which no Bethesda plugin confirms (forced)");
        Changed(doc.name(), "localize", lang, std::to_string(fields) + " text field(s) in " + std::to_string(records) + " record(s)",
                std::to_string(fields - empty) + " string(s), " + std::to_string(empty) + " empty field(s) as ID 0");
        return true;
    }

    // delocalize: every text field's ID becomes its text, inline. All or nothing.
    bool OpDelocalize(const Value& op) {
        if (!e.localized_) return Fail("not_localized", doc.name() + " is not localized");
        std::string lang;
        if (!LanguageOf(op, &lang)) return false;
        bool force = BoolOr(op, "force", false);
        const LanguageTables& t = Tables(lang);
        if (!t.AnyFound() && !t.changed && Index().any && !force) {
            std::string others = OtherLanguages(lang);
            return Fail("strings_missing", "no " + lang + " string tables were found for " + doc.name() +
                                               (others.empty() ? std::string() : " (found: " + others + ")") +
                                               ": nothing was changed (force writes every text field empty)");
        }
        // First every field's text; nothing changes unless all of it is there.
        std::vector<std::string> missing;
        auto missingWhy = [&](int c, uint32_t id) {
            const StringFile& f = t.found[c];
            if (f.conflicts.count(id)) return std::string(" (listed twice with different text in ") + f.Where() + ")";
            if (!f.damage.empty()) return " (" + f.Where() + " is damaged: " + f.damage + ")";
            if (!f.found && !t.changed) return std::string(" (no ") + StringsExt(c) + " table)";
            return std::string();
        };
        size_t fields = 0, records = 0;
        auto fn = [&](const std::string& rt, const SubView& s, const TraceLeaf* leaf, Bytes* out) -> bool {
            std::string where = rt + "." + SigText(s.sig);
            if (!leaf || s.size != 4 || leaf->offset != 0) return Fail("localized_damage", where + " is " + std::to_string(s.size) + " byte(s): no 4-byte string ID");
            int c = StringsClassIndex(cat.LstringClass(rt, SigText(s.sig)));
            if (c < 0) return Fail("unknown_table", where + ": the catalog names no string table for it");
            uint32_t id = U32(s.data);
            ++fields;
            std::string text;
            if (id) {
                auto it = t.raw[c].find(id);
                if (it == t.raw[c].end() || t.found[c].conflicts.count(id)) {
                    missing.push_back(where + " ID " + std::to_string(id) + missingWhy(c, id));
                } else {
                    text = it->second;
                }
            }
            if (text.find('\0') != std::string::npos) return Fail("bad_text", where + ": the text of ID " + std::to_string(id) + " holds a NUL character");
            out->assign(text.begin(), text.end());
            out->push_back(0);
            return true;
        };
        if (!RewriteAllRecords(true, fn, &records)) return false;
        if (!missing.empty()) {
            if (!force) {
                return Fail("string_missing", std::to_string(missing.size()) + " text field(s) have no " + lang + " text: " + DamageList(missing) +
                                                  "; nothing was changed (force writes them empty)");
            }
            Warn(std::to_string(missing.size()) + " text field(s) written empty, no " + lang + " text: " + DamageList(missing));
        }
        SetLocalizedFlag(false);
        Changed(doc.name(), "delocalize", lang, std::to_string(fields) + " text field(s) in " + std::to_string(records) + " record(s)",
                "inline; tables on disk untouched");
        return true;
    }

    // --- set ---------------------------------------------------------------

    // Bytes for a whole new subrecord from an op's "raw" (hex) or "value".
    bool SubBytesFrom(const std::string& rt, const Sig& sig, const Value& op, Bytes* out) {
        if (const Value* raw = op.Find("raw")) {
            if (!raw->IsString() || raw->AsString().size() % 2) return Fail("bad_value", "raw needs hex digits");
            std::string err;
            const std::string& h = raw->AsString();
            for (size_t i = 0; i < h.size(); i += 2) {
                char buf[3] = {h[i], h[i + 1], 0};
                char* end = nullptr;
                long v = strtol(buf, &end, 16);
                if (*end) return Fail("bad_value", "raw needs hex digits");
                out->push_back(static_cast<uint8_t>(v));
            }
            return true;
        }
        const Value* val = op.Find("value");
        if (!val) {
            out->clear();  // a marker with no data
            return true;
        }
        const Pattern* pat = cat.Find(rt, SigText(sig));
        if (!pat) return Fail("no_pattern", rt + "." + SigText(sig) + " has no pattern: give raw bytes");
        Value input = *val;
        if (!ResolveInput(*pat, &input)) return false;
        std::string err;
        if (!PatternIsLeaf(*pat)) return Fail("not_a_leaf", rt + "." + SigText(sig) + " has a structure: give raw bytes");
        if (!EncodeLeaf(*pat, input, nullptr, 0, e.localized_, out, &err)) return Fail("bad_value", err);
        return true;
    }

    // Owner.esm:XXXXXX -> the stored number, for a FormID leaf.
    bool ResolveInput(const Pattern& leaf, Value* input) {
        if (!LeafIsFormId(leaf)) return true;
        if (input->IsString() && input->AsString().rfind("raw:", 0) != 0) {
            uint32_t stored;
            if (input->AsString().find(':') != std::string::npos) {
                if (!ResolveForm(input->AsString(), &stored)) return false;
            } else if (input->AsString().empty()) {
                stored = 0;
            } else if (!ResolveForm(input->AsString(), &stored)) {
                return false;
            }
            *input = Value::Int(stored);
        }
        int64_t v;
        if (input->ToInt(&v) && !CheckReference(static_cast<uint32_t>(v))) return false;
        return true;
    }

    // "QNAM" + "Red" -> "QNAM.Red"; "KWDA" + "[2]" -> "KWDA[2]".
    static std::string JoinField(const std::string& base, const std::string& key) {
        if (!key.empty() && key[0] == '[') return base + key;
        return base + "." + key;
    }

    // Several values of one subrecord in one op: {"Red":198,"Green":176,"Blue":168} or a list by position. Each member
    // is an ordinary set, with every check a single set has; a member that is itself an object (a deeper structure)
    // is expanded the same way, unless it names one value (flags take {"add":[..],"remove":[..]}).
    bool SetEach(const Value& op, const std::string& fieldText, const Value& val) {
        std::vector<std::pair<std::string, const Value*>> parts;
        if (val.kind() == Value::Kind::Map) {
            for (const auto& m : val.Members()) parts.emplace_back(JoinField(fieldText, m.first), &m.second);
        } else {
            for (size_t i = 0; i < val.Items().size(); ++i)
                parts.emplace_back(JoinField(fieldText, "[" + std::to_string(i) + "]"), &val.Items()[i]);
        }
        if (parts.empty()) return Fail("bad_value", fieldText + ": an empty object sets nothing");
        for (const auto& part : parts) {
            Value sub = Value::Map();
            for (const auto& m : op.Members()) {
                if (m.first != "field" && m.first != "value") sub.Set(m.first, m.second);
            }
            sub.Set("field", Value::Str(part.first));
            sub.Set("value", *part.second);
            if (!OpSet(sub)) return false;
        }
        return true;
    }

    bool OpSet(const Value& op) {
        const std::string& formText = StrOr(op, "form", "");
        const std::string& fieldText = StrOr(op, "field", "");
        bool force = BoolOr(op, "force", false);
        Path path;
        uint32_t stored;
        if (!FindUnique(formText, op, &path, &stored)) return false;
        const Node& node = *doc.At(path);
        std::string rt = TypeOf(node);
        OwnedBody b;
        if (!LoadBody(node, &b)) return false;
        FieldPath fp;
        if (!ParseFieldPath(fieldText, &fp)) return Fail("bad_field", "cannot read field path " + fieldText);
        std::vector<size_t> occ;
        for (size_t i = 0; i < b.subs.size(); ++i)
            if (b.subs[i].sig == fp.sig) occ.push_back(i);
        if (occ.empty()) return Fail("not_found", rt + " " + formText + " has no " + SigText(fp.sig) + " (add it with add-sub)");
        std::string sigText = SigText(fp.sig);
        size_t target;
        std::string inner = fp.inner;
        if (fp.occurrence >= 0 && (occ.size() > 1 || cat.IsMulti(rt, sigText))) {
            if (static_cast<size_t>(fp.occurrence) >= occ.size()) return Fail("not_found", fieldText + ": only " + std::to_string(occ.size()) + " of them");
            target = occ[static_cast<size_t>(fp.occurrence)];
        } else if (fp.occurrence >= 0) {
            target = occ[0];
            inner = fp.bracketInner;  // an index into the value
        } else if (occ.size() > 1) {
            return Fail("ambiguous_field", sigText + " occurs " + std::to_string(occ.size()) + " times: use " + sigText + "[n]");
        } else {
            target = occ[0];
        }

        const Value* val = op.Find("value");
        if (const Value* raw = op.Find("raw"); raw && inner.empty()) {
            // Whole subrecord, exact bytes: no catalog involved.
            Bytes bytes;
            if (!SubBytesFrom(rt, fp.sig, op, &bytes)) return false;
            std::string before = JsonText(HexOf(b.subs[target].data, b.subs[target].size));
            std::string after = JsonText(HexOf(bytes.data(), bytes.size()));
            std::vector<SubView> oldSubs = b.subs;
            b.Replace(target, std::move(bytes));
            auto beforeTrace = TraceSubs(rt, node.formVersion(), e.localized_, oldSubs, cat);
            auto afterTrace = TraceSubs(rt, node.formVersion(), e.localized_, b.subs, cat);
            for (size_t i = 0; i < b.subs.size(); ++i) {
                if (i != target && beforeTrace[i].json != afterTrace[i].json) {
                    if (!force) return Fail("layout_dependency", SigText(b.subs[i].sig) + " would decode differently; force to accept");
                    Warn(SigText(b.subs[i].sig) + " now decodes differently");
                }
            }
            if (!afterTrace[target].decoded && afterTrace[target].hasPattern) {
                Warn(fieldText + ": the new bytes do not fit the catalog's pattern");
            }
            if (e.localized_ && !cat.LstringClass(rt, sigText).empty()) {
                bool text = false;
                for (const TraceLeaf& l : afterTrace[target].leaves) text = text || (l.pattern && LeafTypeName(*l.pattern) == "lstring");
                if ((text && b.subs[target].size != 4) || (!afterTrace[target].decoded && afterTrace[target].hasPattern)) {
                    if (!force) return Fail("localized_damage", fieldText + ": under the localized flag a text field holds a 4-byte string ID, not " + std::to_string(b.subs[target].size) + " byte(s) (force to write it anyway)");
                    Warn(fieldText + ": " + std::to_string(b.subs[target].size) + " byte(s) where a 4-byte string ID belongs (forced)");
                }
            }
            PutRecord(path, WithBody(node, b));
            Changed(formText, "set", fieldText, before, after);
            return true;
        }
        if (!val) return Fail("bad_op", "set needs value (or raw for a whole subrecord)");

        auto beforeTrace = TraceSubs(rt, node.formVersion(), e.localized_, b.subs, cat);
        const SubTrace& st = beforeTrace[target];
        if (!st.hasPattern) return Fail("no_pattern", rt + "." + sigText + " has no pattern: use raw");
        if (!st.decoded) return Fail("not_decodable", fieldText + " does not fit its pattern (" + st.failure + "): use raw");
        const TraceLeaf* leaf = nullptr;
        for (const TraceLeaf& l : st.leaves) {
            if (l.path == inner) {
                if (leaf) return Fail("ambiguous_field", fieldText + " matches several values");
                leaf = &l;
            }
        }
        if (!leaf && (val->kind() == Value::Kind::Map || val->kind() == Value::Kind::List)) {
            return SetEach(op, fieldText, *val);
        }
        if (!leaf) {
            std::string names;
            size_t shown = 0;
            for (const TraceLeaf& l : st.leaves) {
                if (!l.pattern) continue;
                if (shown++ < 16) names += (names.empty() ? "" : ", ") + (l.path.empty() ? std::string("(whole)") : l.path);
            }
            return Fail("not_found", "no value at " + fieldText + "; values here: " + names);
        }
        if (!leaf->pattern) return Fail("layout_dependency", fieldText + " is a list's length");
        if (!e.localized_ && LeafTypeName(*leaf->pattern) == "lstring" && IsStringId(*val)) {
            return Fail("bad_value", fieldText + ": " + doc.name() + " is not localized: its text fields hold text, not string IDs");
        }
        if (e.localized_ && LeafTypeName(*leaf->pattern) == "lstring" && !(val->IsString() && val->AsString().rfind("raw:", 0) == 0)) {
            return SetLocalized(op, formText, fieldText, rt, sigText, path, node, b, target, *leaf, *val, force);
        }
        if (leaf->bound && !force) {
            return Fail("layout_dependency", fieldText + ": later values in this subrecord depend on it; use raw on the whole subrecord, or force");
        }
        for (const CatalogOpen::Row& r : e.data_->open.Overlapping(rt, sigText, leaf->offset, leaf->size)) {
            bool layout = r.correction == "SIZE_MISMATCH" || r.correction == "FIELD_SPLIT" ||
                          r.correction == "MISSING_FIELD" || r.correction == "REPEAT_WRONG";
            if (layout && !force) {
                return Fail("catalog_open", fieldText + ": the catalog's layout here is in question (" + r.correction + "); use raw, or force");
            }
            Warn(fieldText + ": open catalog row (" + r.correction + ")");
        }
        Value input = *val;
        if (!ResolveInput(*leaf->pattern, &input)) return false;
        const uint8_t* curBytes = b.subs[target].data + leaf->offset;

        // Asking for what it already shows changes nothing, even where the
        // display rounds (degrees, colours): those bytes stay exact.
        if (ValuesEqual(leaf->value, input)) {
            Changed(formText, "unchanged", fieldText, JsonOf(leaf->value), JsonOf(leaf->value));
            return true;
        }
        Bytes encoded;
        std::string err;
        if (!EncodeLeaf(*leaf->pattern, input, curBytes, leaf->size, e.localized_, &encoded, &err)) {
            return Fail("bad_value", fieldText + ": " + err);
        }
        if (encoded.size() == leaf->size && (encoded.empty() || std::memcmp(encoded.data(), curBytes, encoded.size()) == 0)) {
            Changed(formText, "unchanged", fieldText, JsonOf(leaf->value), JsonOf(leaf->value));
            return true;
        }
        std::string beforeJson = JsonOf(leaf->value);
        std::string leafPath = leaf->path;
        size_t leafOffset = leaf->offset, leafSize = leaf->size;

        Bytes newSub;
        const SubView oldSub = b.subs[target];
        newSub.insert(newSub.end(), oldSub.data, oldSub.data + leafOffset);
        newSub.insert(newSub.end(), encoded.begin(), encoded.end());
        newSub.insert(newSub.end(), oldSub.data + leafOffset + leafSize, oldSub.data + oldSub.size);
        std::vector<SubView> oldSubs = b.subs;
        b.Replace(target, std::move(newSub));

        // The self-check: re-decode everything and compare.
        auto afterTrace = TraceSubs(rt, node.formVersion(), e.localized_, b.subs, cat);
        std::string why;
        if (!afterTrace[target].decoded) return Fail("readback", fieldText + ": the subrecord no longer decodes");
        if (!OnlyTargetChanged(oldSubs, beforeTrace, b.subs, afterTrace, target, leafPath, &why)) {
            if (!force) return Fail("layout_dependency", fieldText + ": " + why + "; use raw on the whole subrecord, or force");
            Warn(fieldText + ": " + why);
        }
        std::string afterJson;
        for (const TraceLeaf& l : afterTrace[target].leaves) {
            if (l.path != leafPath) continue;
            afterJson = JsonOf(l.value);
            if (!ReadsBackAs(l.value, input, *val)) {
                return Fail("readback", fieldText + ": wrote " + JsonOf(*val) + " but it reads back as " + afterJson);
            }
        }
        PutRecord(path, WithBody(node, b));
        Changed(formText, "set", fieldText, beforeJson, afterJson);
        return true;
    }

    static std::string HexOf(const uint8_t* p, size_t n) {
        static const char k[] = "0123456789ABCDEF";
        std::string s;
        for (size_t i = 0; i < n; ++i) {
            s.push_back(k[p[i] >> 4]);
            s.push_back(k[p[i] & 15]);
        }
        return s;
    }

    static bool IsNum(const Value& v) { return v.kind() == Value::Kind::Int || v.kind() == Value::Kind::Float; }
    static double Num(const Value& v) { return v.kind() == Value::Kind::Int ? static_cast<double>(v.AsInt()) : v.AsFloat(); }

    static bool ValuesEqual(const Value& shown, const Value& in) {
        if (IsNum(shown) && IsNum(in)) return Num(shown) == Num(in);
        return shown.kind() == in.kind() && JsonOf(shown) == JsonOf(in);
    }

    // Numbers come back within the stored type's precision; a FormID, enum or
    // flag input is written as asked and shows as its own spelling.
    static bool ReadsBackAs(const Value& shown, const Value& input, const Value& asked) {
        if (input.IsString() && input.AsString().rfind("raw:", 0) == 0) return true;
        if (IsNum(shown) && IsNum(asked)) {
            double a = Num(shown), b = Num(asked);
            double tolerance = std::max(1e-5, std::abs(b) * 1e-5);
            // A *_div100 field holds two decimals, *_div65535 about five.
            return std::abs(a - b) <= std::max(tolerance, 0.0051);
        }
        if (shown.IsString() && asked.IsString()) {
            const std::string& t = asked.AsString();
            bool ascii = std::all_of(t.begin(), t.end(), [](char c) { return static_cast<unsigned char>(c) < 0x80; });
            if (ascii && shown.AsString().rfind("[", 0) != 0 && asked.AsString().find(':') == std::string::npos &&
                t.rfind("0x", 0) != 0) {
                // Text and enum names read back as written, unless a number was given for an enum.
                char* end = nullptr;
                strtod(t.c_str(), &end);
                if (!t.empty() && *end == 0) return true;
                return shown.AsString() == t;
            }
        }
        return true;
    }

    // --- add-sub / remove-sub ----------------------------------------------

    bool OpAddSub(const Value& op) {
        const std::string& formText = StrOr(op, "form", "");
        Sig sig;
        if (!SigFrom(op.Find("sig"), &sig)) return Fail("bad_op", "add-sub needs sig, four characters");
        Path path;
        uint32_t stored;
        if (!FindUnique(formText, op, &path, &stored)) return false;
        const Node& node = *doc.At(path);
        std::string rt = TypeOf(node);
        OwnedBody b;
        if (!LoadBody(node, &b)) return false;
        if (const Value* val = op.Find("value"); val && !op.Find("raw") &&
            (val->kind() == Value::Kind::Map || val->kind() == Value::Kind::List)) {
            const Pattern* pat = cat.Find(rt, SigText(sig));
            if (pat && !PatternIsLeaf(*pat)) return AddSubStructured(op, formText, sig, rt, node, b);
        }
        Bytes bytes;
        bool text = false;
        if (!e.localized_ && !op.Find("raw") && op.Find("value")) {
            const Pattern* pat = cat.Find(rt, SigText(sig));
            if (pat && PatternIsLeaf(*pat) && LeafTypeName(*pat) == "lstring" && IsStringId(*op.Find("value"))) {
                return Fail("bad_value", SigText(sig) + ": " + doc.name() + " is not localized: its text fields hold text, not string IDs");
            }
        }
        if (e.localized_ && !op.Find("raw") && op.Find("value")) {
            const Pattern* pat = cat.Find(rt, SigText(sig));
            if (pat && PatternIsLeaf(*pat) && LeafTypeName(*pat) == "lstring") {
                if (!NewLocalizedSub(op, formText, rt, SigText(sig), &bytes)) return false;
                text = true;
            }
        }
        if (!text && !SubBytesFrom(rt, sig, op, &bytes)) return false;
        size_t at = 0;
        if (!PlaceNew(rt, b, sig, op, &at)) return false;
        std::vector<SubView> oldSubs = b.subs;
        std::string after = JsonText(HexOf(bytes.data(), bytes.size()));
        b.Insert(at, sig, std::move(bytes));
        if (!CheckNeighbours(rt, node, oldSubs, b, BoolOr(op, "force", false))) return false;
        if (!SyncCounts(rt, b, sig)) return false;
        bool indexValid = text && e.indexedRoot_ && e.indexedRoot_ == doc.rootPtr();
        PutRecord(path, WithBody(node, b));
        if (text) IndexMoved(indexValid, StringsClassIndex(cat.LstringClass(rt, SigText(sig))), 0, U32(b.subs[at].data));
        Changed(formText, "add-sub", SigText(sig), "", after);
        return true;
    }

    // add-sub of a structure from named values: the smallest zero-filled subrecord in which every named value exists
    // (so a layout that depends on size, like BODT's 8 or 12 bytes, takes the one the values need), then one set per
    // value. Values not named stay zero and are listed in a warning.
    bool AddSubStructured(const Value& op, const std::string& formText, const Sig& sig, const std::string& rt, const Node& node,
                          const OwnedBody& b) {
        const Value& val = *op.Find("value");
        std::vector<std::string> keys;
        if (val.kind() == Value::Kind::Map) {
            for (const auto& m : val.Members()) keys.push_back(m.first);
        } else {
            for (size_t i = 0; i < val.Items().size(); ++i) keys.push_back("[" + std::to_string(i) + "]");
        }
        if (keys.empty()) return Fail("bad_value", SigText(sig) + ": an empty object sets nothing");
        auto covers = [](const std::string& leafPath, const std::string& key) {
            return leafPath == key || leafPath.rfind(key + ".", 0) == 0 || leafPath.rfind(key + "[", 0) == 0;
        };
        size_t at = 0;
        if (!PlaceNew(rt, b, sig, op, &at)) return false;
        size_t found = SIZE_MAX;
        std::vector<std::string> leftZero;
        for (size_t n = 0; n <= 4096 && found == SIZE_MAX; ++n) {
            OwnedBody trial = b;
            trial.Insert(at, sig, Bytes(n, 0));
            auto tr = TraceSubs(rt, node.formVersion(), e.localized_, trial.subs, cat);
            if (!tr[at].decoded) continue;
            bool all = true;
            for (const auto& k : keys) {
                bool any = false;
                for (const TraceLeaf& l : tr[at].leaves)
                    if (l.pattern && covers(l.path, k)) any = true;
                all = all && any;
            }
            if (!all) continue;
            found = n;
            for (const TraceLeaf& l : tr[at].leaves) {
                if (!l.pattern || l.path.empty()) continue;
                bool named = false;
                for (const auto& k : keys) named = named || covers(l.path, k);
                if (!named) leftZero.push_back(l.path);
            }
        }
        if (found == SIZE_MAX) {
            return Fail("not_found", rt + "." + SigText(sig) + ": no layout of the catalog has all of these values; give raw bytes");
        }
        size_t before = 0, total = 1;
        for (size_t i = 0; i < b.subs.size(); ++i) {
            if (b.subs[i].sig != sig) continue;
            ++total;
            if (i < at) ++before;
        }
        Value zeros = Value::Map();
        for (const auto& m : op.Members()) {
            if (m.first != "value") zeros.Set(m.first, m.second);
        }
        zeros.Set("raw", Value::Str(std::string(found * 2, '0')));
        if (!OpAddSub(zeros)) return false;
        std::string field = SigText(sig);
        if (total > 1 || cat.IsMulti(rt, field)) field += "[" + std::to_string(before) + "]";
        Value set = Value::Map();
        set.Set("op", Value::Str("set"));
        set.Set("form", Value::Str(formText));
        if (const Value* nth = op.Find("nth")) set.Set("nth", *nth);
        if (const Value* f = op.Find("force")) set.Set("force", *f);
        set.Set("field", Value::Str(field));
        set.Set("value", val);
        if (!OpSet(set)) return false;
        if (!leftZero.empty()) {
            std::string names;
            for (const auto& z : leftZero) names += (names.empty() ? "" : ", ") + z;
            Warn(formText + " " + SigText(sig) + ": not given, left at zero: " + names);
        }
        return true;
    }

    // The other subrecords must decode as before: a new ANAM or EDID can change
    // how later ones read. The new subrecord should fit its pattern.
    bool CheckNeighbours(const std::string& rt, const Node& node, const std::vector<SubView>& oldSubs,
                         const OwnedBody& b, bool force) {
        auto before = TraceSubs(rt, node.formVersion(), e.localized_, oldSubs, cat);
        auto after = TraceSubs(rt, node.formVersion(), e.localized_, b.subs, cat);
        size_t i = 0, j = 0;
        while (i < oldSubs.size() && j < b.subs.size()) {
            if (SameBytes(oldSubs[i], b.subs[j])) {
                if (before[i].json != after[j].json) {
                    if (!force) return Fail("layout_dependency", SigText(oldSubs[i].sig) + " would decode differently; force to accept");
                    Warn(SigText(oldSubs[i].sig) + " now decodes differently");
                }
                ++i;
                ++j;
            } else {
                if (after[j].hasPattern && !after[j].decoded) Warn(SigText(b.subs[j].sig) + ": the new bytes do not fit the catalog's pattern");
                ++j;
            }
        }
        return true;
    }

    bool OpRemoveSub(const Value& op) {
        const std::string& formText = StrOr(op, "form", "");
        Sig sig;
        if (!SigFrom(op.Find("sig"), &sig)) return Fail("bad_op", "remove-sub needs sig, four characters");
        bool force = BoolOr(op, "force", false);
        Path path;
        uint32_t stored;
        if (!FindUnique(formText, op, &path, &stored)) return false;
        const Node& node = *doc.At(path);
        std::string rt = TypeOf(node);
        OwnedBody b;
        if (!LoadBody(node, &b)) return false;
        std::vector<size_t> occ;
        for (size_t i = 0; i < b.subs.size(); ++i)
            if (b.subs[i].sig == sig) occ.push_back(i);
        if (occ.empty()) return Fail("not_found", formText + " has no " + SigText(sig));
        size_t which = 0;
        if (const Value* n = op.Find("occurrence")) {
            int64_t i;
            if (!n->ToInt(&i) || i < 0 || static_cast<size_t>(i) >= occ.size()) return Fail("not_found", "no such occurrence of " + SigText(sig));
            which = static_cast<size_t>(i);
        } else if (occ.size() > 1) {
            return Fail("ambiguous_field", SigText(sig) + " occurs " + std::to_string(occ.size()) + " times: give occurrence");
        }
        for (const CountedList& c : kCounted) {
            if (SigIs(sig, c.count) && FindSub(b, c.list) != SIZE_MAX && !force) {
                return Fail("linked_subrecord", SigText(sig) + " holds the length of " + c.list + ": remove the list");
            }
        }
        std::vector<SubView> oldSubs = b.subs;
        size_t first = occ[which], last = first + 1;
        // A leader takes its followers along.
        const std::string sigT = SigText(sig);
        while (last < b.subs.size() && IsFollowerOf(b.subs[last].sig, sigT.c_str())) ++last;
        std::string removed;
        for (size_t i = first; i < last; ++i) removed += (removed.empty() ? "" : " ") + SigText(b.subs[i].sig);
        std::string before = JsonText(HexOf(b.subs[first].data, b.subs[first].size));
        b.subs.erase(b.subs.begin() + first, b.subs.begin() + last);
        if (!SyncCounts(rt, b, sig)) return false;
        PutRecord(path, WithBody(node, b));
        Changed(formText, "remove-sub", removed, before, "");
        return true;
    }

    // A FormID into / out of a pure FormID array, like KWDA.
    bool OpFormList(const Value& op, bool add) {
        const std::string& formText = StrOr(op, "form", "");
        Sig sig;
        if (!SigFrom(op.Find("sig"), &sig)) return Fail("bad_op", "needs sig, four characters");
        Path path;
        uint32_t stored;
        if (!FindUnique(formText, op, &path, &stored)) return false;
        uint32_t item;
        if (!ResolveForm(StrOr(op, "item", ""), &item)) return false;
        if (add && !CheckReference(item)) return false;
        const Node& node = *doc.At(path);
        std::string rt = TypeOf(node);
        OwnedBody b;
        if (!LoadBody(node, &b)) return false;
        size_t at = SIZE_MAX;
        for (size_t i = 0; i < b.subs.size(); ++i)
            if (b.subs[i].sig == sig) at = i;
        Bytes list;
        if (at != SIZE_MAX) {
            if (b.subs[at].size % 4) return Fail("not_a_list", SigText(sig) + " is not a list of FormIDs here");
            list.assign(b.subs[at].data, b.subs[at].data + b.subs[at].size);
        }
        size_t found = SIZE_MAX;
        for (size_t k = 0; k + 4 <= list.size(); k += 4)
            if (U32(list.data() + k) == item) found = k;
        if (add) {
            if (found != SIZE_MAX) {
                Changed(formText, "unchanged", SigText(sig), "", StrOr(op, "item", ""));
                return true;
            }
            list.resize(list.size() + 4);
            PutU32(list.data() + list.size() - 4, item);
            if (at != SIZE_MAX) {
                b.Replace(at, std::move(list));
            } else {
                size_t pos = 0;
                Sig countSig{};
                bool hasCount = false;
                for (const CountedList& c : kCounted) {
                    if (SigIs(sig, c.list)) {
                        countSig = MakeSig(c.count);
                        hasCount = true;
                    }
                }
                // The count's position, when it has one in the order map, comes first.
                if (!PlaceNew(rt, b, hasCount ? countSig : sig, op, &pos)) return false;
                b.Insert(pos, sig, std::move(list));
            }
        } else {
            if (found == SIZE_MAX) return Fail("not_found", StrOr(op, "item", "") + " is not in " + SigText(sig));
            list.erase(list.begin() + found, list.begin() + found + 4);
            if (list.empty()) b.subs.erase(b.subs.begin() + at);
            else b.Replace(at, std::move(list));
        }
        if (!SyncCounts(rt, b, sig)) return false;
        PutRecord(path, WithBody(node, b));
        Changed(formText, add ? "add-item" : "remove-item", SigText(sig), add ? "" : StrOr(op, "item", ""), add ? StrOr(op, "item", "") : "");
        return true;
    }

    // --- groups ------------------------------------------------------------

    static std::shared_ptr<Node> NewGroup(uint32_t label, uint32_t type) {
        auto g = std::make_shared<Node>();
        g->isGroup = true;
        std::memcpy(g->header.data(), "GRUP", 4);
        SetU32(g.get(), 8, label);
        SetU32(g.get(), 12, type);
        return g;
    }

    static uint32_t SigLabel(const Sig& s) { return U32(reinterpret_cast<const uint8_t*>(s.data())); }

    // A child group of `parent` by type and label, created at `insertAt` when
    // missing (nullopt: keep group order within the parent).
    Path ChildGroup(const Path& parent, uint32_t type, uint32_t label, std::optional<size_t> insertAt = std::nullopt) {
        const Node& p = *doc.At(parent);
        for (uint32_t i = 0; i < p.children.size(); ++i) {
            const Node& c = *p.children[i];
            if (c.isGroup && c.groupType() == type && c.groupLabel() == label) {
                Path out = parent;
                out.push_back(i);
                return out;
            }
        }
        size_t at = insertAt ? *insertAt : p.children.size();
        if (!insertAt && type == 8) {
            // Persistent children go before temporary ones.
            for (size_t i = 0; i < p.children.size(); ++i) {
                const Node& c = *p.children[i];
                if (c.isGroup && (c.groupType() == 9 || c.groupType() == 10)) {
                    at = i;
                    break;
                }
            }
        }
        doc.SetRoot(doc.Inserted(parent, at, NewGroup(label, type)));
        Path out = parent;
        out.push_back(static_cast<uint32_t>(at));
        return out;
    }

    Path TopGroup(const Sig& type) {
        const Node& root = doc.root();
        int rank = TopRank(type);
        size_t at = root.children.size();
        for (uint32_t i = 1; i < root.children.size(); ++i) {
            const Node& c = *root.children[i];
            if (!c.isGroup) continue;
            if (c.groupType() == 0 && c.groupLabel() == SigLabel(type)) return Path{i};
            Sig other;
            std::memcpy(other.data(), c.header.data() + 8, 4);
            if (c.groupType() == 0 && TopRank(other) > rank && at == root.children.size()) at = i;
        }
        return ChildGroup(Path{}, 0, SigLabel(type), at);
    }

    // The group right after a parent record (WRLD -> 1, CELL -> 6, DIAL -> 7).
    Path OwnedGroup(const Path& parentRecord, uint32_t type, uint32_t label) {
        Path up(parentRecord.begin(), parentRecord.end() - 1);
        return ChildGroup(up, type, label, parentRecord.back() + 1);
    }

    bool AppendRecord(const Path& group, NodePtr rec) {
        const Node& g = *doc.At(group);
        size_t at = g.children.size();
        doc.SetRoot(doc.Inserted(group, at, std::move(rec)));
        return true;
    }

    // Where a record of this type lives: for a new record.
    bool GroupForNew(const Sig& type, uint32_t formId, uint32_t flags, const Value& op, Path* group) {
        std::string t = SigText(type);
        std::string parentText = StrOr(op, "parent", "");
        if (t == "CELL") {
            if (parentText.empty()) {  // interior
                Path top = TopGroup(type);
                uint32_t obj = formId & 0xFFFFFF;
                Path block = ChildGroup(top, 2, obj % 10);
                *group = ChildGroup(block, 3, (obj % 100) / 10);
                return true;
            }
            uint32_t wrld;
            Path wp;
            if (!FindUnique(parentText, Value::Map(), &wp, &wrld)) return false;
            if (TypeOf(*doc.At(wp)) != "WRLD") return Fail("bad_parent", parentText + " is not a WRLD");
            Path kids = OwnedGroup(wp, 1, wrld);
            if (flags & 0x400 && BoolOr(op, "persistentCell", false)) {
                *group = kids;  // a world's persistent cell sits directly under it
                return true;
            }
            const Value* grid = op.Find("grid");
            if (!grid || grid->kind() != Value::Kind::List || grid->Items().size() != 2) {
                return Fail("bad_op", "an exterior CELL needs grid: [x, y]");
            }
            int64_t x = 0, y = 0;
            grid->Items()[0].ToInt(&x);
            grid->Items()[1].ToInt(&y);
            auto packed = [](int64_t a, int64_t b, int shift) {
                return static_cast<uint32_t>((static_cast<uint32_t>(a >> shift) << 16) | (static_cast<uint32_t>(b >> shift) & 0xFFFF));
            };
            Path block = ChildGroup(kids, 4, packed(x, y, 5));
            *group = ChildGroup(block, 5, packed(x, y, 3));
            return true;
        }
        if (IsCellChildType(t)) {
            uint32_t cell;
            Path cp;
            if (parentText.empty()) return Fail("bad_op", t + " needs parent, its CELL");
            if (!FindUnique(parentText, Value::Map(), &cp, &cell)) return false;
            if (TypeOf(*doc.At(cp)) != "CELL") return Fail("bad_parent", parentText + " is not a CELL");
            Path kids = OwnedGroup(cp, 6, cell);
            uint32_t kind = (IsPlacedType(t) && (flags & 0x400)) ? 8 : 9;
            *group = ChildGroup(kids, kind, cell);
            return true;
        }
        if (t == "INFO") {
            uint32_t dial;
            Path dp;
            if (parentText.empty()) return Fail("bad_op", "INFO needs parent, its DIAL");
            if (!FindUnique(parentText, Value::Map(), &dp, &dial)) return false;
            if (TypeOf(*doc.At(dp)) != "DIAL") return Fail("bad_parent", parentText + " is not a DIAL");
            *group = OwnedGroup(dp, 7, dial);
            return true;
        }
        *group = TopGroup(type);
        return true;
    }

    // --- add-record --------------------------------------------------------

    bool OpAddRecord(const Value& op) {
        Sig type;
        if (!SigFrom(op.Find("type"), &type)) return Fail("bad_op", "add-record needs type, four characters");
        std::string t = SigText(type);
        if (t == "TES4" || t == "GRUP") return Fail("bad_op", "not a record type you can add");
        uint32_t flags = 0;
        if (const Value* f = op.Find("flags")) {
            int64_t v;
            if (!f->ToInt(&v)) return Fail("bad_op", "flags must be a number");
            flags = static_cast<uint32_t>(v);
        }
        if (flags & (kFlagCompressed | kFlagDeleted)) return Fail("bad_op", "a new record is neither compressed nor deleted");
        // An ID: the one asked for, or the next free one at or above 0x800.
        const auto& index = doc.Index();
        std::set<uint32_t> used;
        uint32_t self = SelfIndex();
        for (const auto& en : index)
            if (en.first >> 24 >= self) used.insert(en.first & 0xFFFFFF);
        uint32_t id;
        uint32_t next = NextObjectId() & 0xFFFFFF;
        std::optional<uint32_t> newNext;
        if (const Value* want = op.Find("objectId")) {
            int64_t v = 0;
            if (want->IsString()) v = strtoll(want->AsString().c_str(), nullptr, 16);
            else want->ToInt(&v);
            if (v <= 0 || v > 0xFFFFFF) return Fail("bad_op", "objectId out of range");
            id = static_cast<uint32_t>(v);
            if (used.count(id)) return Fail("id_in_use", "object ID " + Hex6(id) + " is already used here");
            if (id < 0x800 && e.version_ < 1.705f) return Fail("low_id_needs_171", "object IDs below 0x800 need HEDR 1.71");
            if (id < 0x800 && e.masters_.empty()) return Fail("low_id_needs_master", "a plugin with no masters reads IDs below 0x800 as the engine's own");
            if (id >= next) newNext = id + 1;
        } else {
            id = std::max<uint32_t>(next, 0x800);
            while (used.count(id)) ++id;
            newNext = id + 1;
        }
        if (id > 0xFFFFFF) return Fail("id_exhausted", "no object IDs left");
        if (IsLightSelf() && id > 0xFFF) {
            return Fail("light_full", doc.name() + " is light: object ID " + Hex6(id) + " is past 0xFFF");
        }
        uint32_t formId = self << 24 | id;

        // Subrecords in order; add-sub's placing rules apply.
        OwnedBody b;
        auto addSub = [&](const Value& spec) {
            Sig sig;
            if (!SigFrom(spec.Find("sig"), &sig)) return Fail("bad_op", "each sub needs sig, four characters");
            Bytes bytes;
            if (!SubBytesFrom(t, sig, spec, &bytes)) return false;
            size_t at = b.subs.size();
            if (e.data_->order.Of(t) && !PlaceNew(t, b, sig, spec, &at)) return false;
            b.Insert(at, sig, std::move(bytes));
            return SyncCounts(t, b, sig);
        };
        if (const Value* edid = op.Find("edid")) {
            Value spec = Value::Map();
            spec.Set("sig", Value::Str("EDID"));
            spec.Set("value", *edid);
            if (!addSub(spec)) return false;
        }
        if (const Value* subs = op.Find("subs")) {
            if (subs->kind() != Value::Kind::List) return Fail("bad_op", "subs must be a list");
            for (const auto& spec : subs->Items())
                if (!addSub(spec)) return false;
        }

        auto rec = std::make_shared<Node>();
        std::memcpy(rec->header.data(), type.data(), 4);
        SetU32(rec.get(), 8, flags);
        SetU32(rec.get(), 12, formId);
        rec->header[20] = 44;  // form version, what the Creation Kit writes
        auto plain = std::make_shared<Bytes>();
        EmitBody(b.subs, plain.get());
        rec->plain = plain;

        Path group;
        if (!GroupForNew(type, formId, flags, op, &group)) return false;
        AppendRecord(group, rec);
        if (t == "CELL" && StrOr(op, "parent", "").empty()) BumpIncc(+1);
        if (!RefreshHedr(newNext ? std::optional<uint32_t>(*newNext) : std::nullopt)) return false;
        res.newForm = doc.name() + ":" + Hex6(formId);
        Changed(res.newForm, "add-record", t, "", "");
        MissingFieldsWarning(t, b);
        return true;
    }

    void BumpIncc(int delta) {
        EditTes4([&](OwnedBody& b) {
            size_t i = FindSub(b, "INCC");
            if (i == SIZE_MAX || b.subs[i].size != 4) return true;
            uint32_t v = U32(b.subs[i].data);
            Bytes raw(4);
            PutU32(raw.data(), v + static_cast<uint32_t>(delta));
            b.Replace(i, std::move(raw));
            return true;
        });
    }

    // What a Creation Kit save always writes for this type, and the record lacks.
    // Only a warning: values for them are the caller's to choose.
    void MissingFieldsWarning(const std::string& t, const OwnedBody& b) {
        const auto* order = e.data_->order.Of(t);
        if (!order) return;
        std::string missing;
        for (const auto& en : *order) {
            if (!en.always) continue;
            bool there = false;
            for (const SubView& s : b.subs) there = there || s.sig == en.sig;
            if (!there) missing += (missing.empty() ? "" : " ") + SigText(en.sig);
        }
        if (!missing.empty()) Warn(t + ": the Creation Kit always writes these and this record lacks them: " + missing);
    }

    // --- FormID remapping --------------------------------------------------

    using ByteMap = std::function<uint32_t(uint32_t)>;

    struct RemapStats {
        bool undecodable = false;
        int unscanned = 0;  // subrecords with no decode, so no FormIDs found in them
        std::vector<std::string> possible;
    };

    // A record's FormIDs rewritten through `map`. Returns null when nothing
    // changed: the node, and its compressed bytes, stay as they are.
    NodePtr RemapRecord(const Node& n, const std::string& rt, const ByteMap& map, bool localized,
                        const std::vector<uint32_t>* selfIds, uint32_t selfByte, RemapStats* stats) const {
        Bytes scratch;
        const uint8_t* body;
        size_t size;
        uint32_t oldId = n.formId();
        uint32_t newId = map(oldId);
        bool headerChanged = newId != oldId;
        if (!Document::PlainBody(n, &scratch, &body, &size)) {
            stats->undecodable = true;
            stats->possible.push_back(rt + " " + Hex6(oldId) + ": compressed body will not inflate");
            if (!headerChanged) return nullptr;
            auto c = std::make_shared<Node>(n);
            c->span = nullptr;
            c->spanSize = 0;
            SetU32(c.get(), 12, newId);
            return c;
        }
        ParsedBody parsed = ParseBody(body, size);
        if (parsed.issue != BodyIssue::None) {
            stats->undecodable = true;
            stats->possible.push_back(rt + " " + Hex6(oldId) + ": body cannot be split");
            if (!headerChanged) return nullptr;
            auto c = std::make_shared<Node>(n);
            c->span = nullptr;
            c->spanSize = 0;
            SetU32(c.get(), 12, newId);
            return c;
        }
        auto traces = TraceSubs(rt, n.formVersion(), localized, parsed.subs, cat);
        std::deque<Bytes> changed;
        bool any = false;
        for (size_t i = 0; i < parsed.subs.size(); ++i) {
            SubView& s = parsed.subs[i];
            const SubTrace& st = traces[i];
            if (!st.decoded && s.size >= 4) ++stats->unscanned;
            std::set<size_t> formOffsets;
            Bytes copy;
            for (const TraceLeaf& l : st.leaves) {
                if (!l.pattern || !LeafIsFormId(*l.pattern) || l.size != 4) continue;
                formOffsets.insert(l.offset);
                uint32_t v = U32(s.data + l.offset);
                uint32_t m = map(v);
                if (m == v) continue;
                if (copy.empty()) copy.assign(s.data, s.data + s.size);
                PutU32(copy.data() + l.offset, m);
            }
            if (!copy.empty()) {
                changed.push_back(std::move(copy));
                s.data = changed.back().data();
                any = true;
            }
            // The audit: a 4-byte value the catalog doesn't call a FormID, whose
            // high byte is the moving one and whose low bits name a form here.
            if (selfIds) {
                auto looksLikeSelf = [&](uint32_t v) {
                    return v >> 24 == selfByte && std::binary_search(selfIds->begin(), selfIds->end(), v & 0xFFFFFF);
                };
                auto note = [&](size_t off, uint32_t v, const char* kind) {
                    if (stats->possible.size() < 200) {
                        char buf[32];
                        snprintf(buf, sizeof(buf), "%08X", v);
                        stats->possible.push_back(rt + " " + Hex6(oldId) + " " + SigText(s.sig) + " +" + std::to_string(off) + " = " + buf + " (" + kind + ")");
                    }
                };
                if (!st.decoded) {
                    if (s.size >= 4) {
                        for (size_t off = 0; off + 4 <= s.size; off += 4) {
                            uint32_t v = U32(s.data + off);
                            if (looksLikeSelf(v)) note(off, v, st.hasPattern ? "undecodable" : "no pattern");
                        }
                    }
                } else {
                    for (const TraceLeaf& l : st.leaves) {
                        if (!l.pattern || formOffsets.count(l.offset)) continue;
                        if (l.size == 4 && rt != "TES4" && LeafTypeName(*l.pattern) != "lstring") {  // a string ID is no FormID
                            uint32_t v = U32(s.data + l.offset);
                            if (looksLikeSelf(v)) note(l.offset, v, "not marked as a FormID");
                        } else if (l.size > 4 && LeafIsByteRun(*l.pattern) && !GeometryRun(rt, s.sig)) {
                            for (size_t off = 0; off + 4 <= l.size; off += 4) {
                                uint32_t v = U32(s.data + l.offset + off);
                                if (looksLikeSelf(v)) note(l.offset + off, v, "raw bytes");
                            }
                        }
                    }
                }
            }
        }
        if (!any && !headerChanged) return nullptr;
        auto c = std::make_shared<Node>(n);
        c->span = nullptr;
        c->spanSize = 0;
        SetU32(c.get(), 12, newId);
        if (any) {
            auto plain = std::make_shared<Bytes>();
            EmitBody(parsed.subs, plain.get());
            c->plain = plain;
            c->stored = nullptr;
            c->storedSize = 0;
            c->owned.reset();
        }
        return c;
    }

    // Raw runs known to hold heights, normals, vertices or offsets, never a FormID.
    // (A navmesh's FormIDs are marked as such: only its vertex and triangle
    // arrays are raw.)
    static bool GeometryRun(const std::string& rt, const Sig& sig) {
        return rt == "LAND" || rt == "NAVM" || SigIs(sig, "MHDT") || SigIs(sig, "TVDT") || SigIs(sig, "OFST");
    }

    static bool GroupLabelIsForm(uint32_t type) { return type == 1 || type == 6 || type == 7 || type == 8 || type == 9 || type == 10; }

    // The whole tree through `map`, on all cores. Untouched nodes stay shared.
    NodePtr RemapTree(const ByteMap& map, const std::vector<uint32_t>& selfIds, uint32_t selfByte, RemapStats* stats) {
        std::vector<const Node*> records;
        std::function<void(const Node&)> walk = [&](const Node& n) {
            for (const auto& c : n.children) {
                if (c->isGroup) walk(*c);
                else records.push_back(c.get());
            }
        };
        walk(doc.root());
        std::vector<NodePtr> results(records.size());
        std::vector<RemapStats> perThread(std::max(1u, std::thread::hardware_concurrency()));
        std::atomic<size_t> next{0};
        bool localized = e.localized_;
        auto work = [&](size_t slot) {
            for (size_t i; (i = next++) < records.size();) {
                results[i] = RemapRecord(*records[i], SigText(records[i]->sig()), map, localized, &selfIds, selfByte, &perThread[slot]);
            }
        };
        std::vector<std::thread> pool;
        for (size_t t = 1; t < perThread.size(); ++t) pool.emplace_back(work, t);
        work(0);
        for (auto& t : pool) t.join();
        for (const auto& s : perThread) {
            stats->undecodable = stats->undecodable || s.undecodable;
            stats->possible.insert(stats->possible.end(), s.possible.begin(), s.possible.end());
        }
        std::unordered_map<const Node*, NodePtr> replaced;
        for (size_t i = 0; i < records.size(); ++i)
            if (results[i]) replaced[records[i]] = results[i];
        std::function<NodePtr(const NodePtr&)> rebuild = [&](const NodePtr& n) -> NodePtr {
            if (!n->isGroup) {
                auto it = replaced.find(n.get());
                return it == replaced.end() ? n : it->second;
            }
            bool changed = false;
            std::vector<NodePtr> kids;
            kids.reserve(n->children.size());
            for (const auto& c : n->children) {
                kids.push_back(rebuild(c));
                changed = changed || kids.back() != c;
            }
            uint32_t label = n->groupLabel();
            uint32_t newLabel = GroupLabelIsForm(n->groupType()) ? map(label) : label;
            if (!changed && newLabel == label) return n;
            auto g = std::make_shared<Node>(*n);
            g->span = nullptr;
            g->spanSize = 0;
            g->children = std::move(kids);
            SetU32(g.get(), 8, newLabel);
            return g;
        };
        auto root = std::make_shared<Node>(doc.root());
        root->span = nullptr;
        for (auto& c : root->children) c = rebuild(c);
        return root;
    }

    std::vector<uint32_t> SelfObjectIds() {
        std::vector<uint32_t> ids;
        uint32_t self = SelfIndex();
        for (const auto& en : doc.Index())
            if (en.first >> 24 >= self) ids.push_back(en.first & 0xFFFFFF);
        std::sort(ids.begin(), ids.end());
        return ids;
    }

    // What the load order rules need to know about a master: its sort group and its own masters.
    struct MasterFacts {
        bool masterGroup = false;  // .esm or .esl, or the ESM flag. The ESL flag alone does not count.
        std::vector<std::string> masters;
    };

    static bool EndsWith(const std::string& lowName, const char* ext) {
        size_t n = std::strlen(ext);
        return lowName.size() >= n && lowName.compare(lowName.size() - n, n, ext) == 0;
    }

    // Reads a master's header from `dir`. False when the file can't be read.
    bool FactsOf(const std::string& name, const std::wstring& dir, MasterFacts* out, std::string* why) {
        std::wstring path = dir;
        if (!path.empty() && path.back() != L'\\' && path.back() != L'/') path += L'\\';
        int n = MultiByteToWideChar(CP_UTF8, 0, name.c_str(), -1, nullptr, 0);
        std::wstring w(static_cast<size_t>(std::max(n - 1, 0)), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, name.c_str(), -1, w.data(), n);
        path += w;
        auto it = e.sources_.find(path);
        Document* d = nullptr;
        if (it != e.sources_.end()) {
            d = it->second.get();
        } else {
            auto opened = Document::Open(path, why);
            if (!opened) return false;
            d = opened.get();
            e.sources_[path] = std::move(opened);
        }
        std::string low = Lower(name);
        out->masterGroup = EndsWith(low, ".esm") || EndsWith(low, ".esl") || (d->tes4()->flags() & 0x1) != 0;
        out->masters = MastersOf(*d);
        return true;
    }

    // Where a new master goes under the load order rules: every plugin of the masters group (.esm, .esl or the
    // ESM flag) before every .esp without the ESM flag, and every master before the plugins that depend on it.
    // The latest position that keeps both; false, with a reason, when there is none.
    bool PlaceMaster(const std::string& name, const std::wstring& dir, size_t* at) {
        std::vector<std::string> missing;
        std::string why;
        MasterFacts mine;
        if (!FactsOf(name, dir, &mine, &why)) missing.push_back(name);
        std::vector<MasterFacts> facts(e.masters_.size());
        for (size_t i = 0; i < e.masters_.size(); ++i)
            if (!FactsOf(e.masters_[i], dir, &facts[i], &why)) missing.push_back(e.masters_[i]);
        if (!missing.empty()) {
            std::string list;
            for (const auto& m : missing) list += (list.empty() ? "" : ", ") + m;
            return Fail("master_not_found", "to place " + name + " by the load order rules every master's file is needed, and these aren't in the data folder: " + list);
        }
        auto lists = [](const std::vector<std::string>& v, const std::string& n) {
            for (const auto& m : v)
                if (Lower(m) == Lower(n)) return true;
            return false;
        };
        size_t lo = 0, hi = e.masters_.size();
        std::string loWhy, hiWhy;
        for (size_t i = 0; i < e.masters_.size(); ++i) {
            const std::string& m = e.masters_[i];
            if (mine.masterGroup && !facts[i].masterGroup && i < hi) {
                hi = i;
                hiWhy = m + " is not in the masters group";
            }
            if (!mine.masterGroup && facts[i].masterGroup && i + 1 > lo) {
                lo = i + 1;
                loWhy = m + " is in the masters group";
            }
            if (lists(mine.masters, m) && i + 1 > lo) {
                lo = i + 1;
                loWhy = name + " depends on " + m;
            }
            if (lists(facts[i].masters, name) && i < hi) {
                hi = i;
                hiWhy = m + " depends on " + name;
            }
        }
        if (lo > hi) {
            return Fail("master_order", name + " has no valid place among the masters: it must come after position " + std::to_string(lo) + " (" + loWhy +
                                            ") and no later than position " + std::to_string(hi) + " (" + hiWhy + ")");
        }
        *at = hi;
        // With a load order, masters that don't depend on one another follow it: before the first listed master
        // that loads after the new one, kept within what the rules allow.
        auto rank = [&](const std::string& n) {
            auto it = e.loadRank_.find(Lower(n));
            return it == e.loadRank_.end() ? -1 : it->second;
        };
        int mine_rank = rank(name);
        if (mine_rank >= 0) {
            size_t p = e.masters_.size();
            for (size_t i = 0; i < e.masters_.size(); ++i) {
                int r = rank(e.masters_[i]);
                if (r > mine_rank) {
                    p = i;
                    break;
                }
            }
            *at = std::min(std::max(p, lo), hi);
        }
        return true;
    }

    // `dir`: the folder with the masters' files, for placing it by the load order rules. atEnd appends without
    // reading anything (checks and tests only: it can break those rules).
    bool AddMaster(const std::string& name, bool force, const std::wstring& dir, bool atEnd) {
        if (name.empty()) return Fail("bad_op", "add-master needs name");
        for (const auto& m : e.masters_) {
            if (Lower(m) == Lower(name)) {
                Changed(doc.name(), "unchanged", "master", "", name);
                return true;
            }
        }
        if (Lower(name) == Lower(doc.name())) return Fail("bad_op", "a plugin cannot be its own master");
        uint32_t oldSelf = SelfIndex();
        if (oldSelf >= 0xFD) return Fail("too_many_masters", "no room for another master");
        size_t at = oldSelf;
        if (!atEnd) {
            if (dir.empty()) {
                return Fail("no_data", "add-master needs the folder that holds the masters (data, or --data) to place " + name +
                                           " by the load order rules; at:\"end\" appends without checking");
            }
            if (!PlaceMaster(name, dir, &at)) return false;
        }
        uint32_t pos = static_cast<uint32_t>(at);
        // Every index from the new master's position up moves up one: the masters after it and the plugin itself.
        // A value with a higher byte still means self. In a plugin with no masters, IDs below 0x800 under byte 00
        // are the engine's own forms and stay.
        ByteMap map = [=](uint32_t v) {
            uint32_t h = v >> 24;
            uint32_t id = v & 0xFFFFFF;
            if (h < pos || h > oldSelf) return v;
            if (oldSelf == 0 && h == 0 && id < 0x800) return v;
            return (h + 1) << 24 | id;
        };
        if (pos < oldSelf && doc.Index().size() > 0) {
            Warn(std::to_string(oldSelf - pos) + " master(s) after " + name + " moved up one index; values the catalog doesn't mark as FormIDs are only checked against this plugin's own forms");
        }
        std::vector<uint32_t> selfIds = SelfObjectIds();
        RemapStats stats;
        NodePtr root = RemapTree(map, selfIds, oldSelf, &stats);
        if (!stats.possible.empty()) {
            res.possibleMisses = stats.possible;
            if (!force) {
                return Fail("possible_formids", std::to_string(stats.possible.size()) +
                                                    " values may be FormIDs the catalog does not mark: they would keep pointing at the old index. See possibleMisses; force to accept.");
            }
            Warn(std::to_string(stats.possible.size()) + " possible FormIDs left as they were");
        }
        doc.SetRoot(root);
        e.LoadHeaderFacts();
        if (!EditTes4([&](OwnedBody& b) {
                size_t at = 0;
                for (size_t k = 0; k < b.subs.size(); ++k) {
                    if (SigIs(b.subs[k].sig, "HEDR") || SigIs(b.subs[k].sig, "CNAM") || SigIs(b.subs[k].sig, "SNAM") ||
                        SigIs(b.subs[k].sig, "MAST") || SigIs(b.subs[k].sig, "DATA")) {
                        at = k + 1;
                    }
                }
                // Before the master now at the new one's position, if there is one.
                size_t seen = 0;
                for (size_t k = 0; k < b.subs.size() && pos < oldSelf; ++k) {
                    if (!SigIs(b.subs[k].sig, "MAST")) continue;
                    if (seen++ == pos) {
                        at = k;
                        break;
                    }
                }
                Bytes nameBytes(name.begin(), name.end());
                nameBytes.push_back(0);
                b.Insert(at, MakeSig("MAST"), std::move(nameBytes));
                b.Insert(at + 1, MakeSig("DATA"), Bytes(8, 0));  // what shipped files hold
                return true;
            })) {
            return false;
        }
        Changed(doc.name(), "add-master", name, "", std::to_string(pos));
        return true;
    }

    // The folder an op names for the masters' files, else the editor's default.
    std::wstring DataDir(const Value& op) {
        const std::string& d = StrOr(op, "data", "");
        if (d.empty()) return e.dataDir_;
        int n = MultiByteToWideChar(CP_UTF8, 0, d.c_str(), -1, nullptr, 0);
        std::wstring w(static_cast<size_t>(std::max(n - 1, 0)), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, d.c_str(), -1, w.data(), n);
        return w;
    }

    // Clean masters: every master nothing in the plugin points at leaves the list, the last first, and the
    // indexes above it move down. "Points at" = a FormID the catalog marks (record and group-label FormIDs
    // included); a null FormID points at nothing.
    bool OpCleanMasters(const Value& op) {
        bool force = BoolOr(op, "force", false);
        std::vector<std::string> removed;
        for (int m = static_cast<int>(e.masters_.size()) - 1; m >= 0; --m) {
            uint32_t mm = static_cast<uint32_t>(m);
            std::atomic<bool> used{false};
            ByteMap probe = [&used, mm](uint32_t v) {
                if (v != 0 && (v >> 24) == mm) used = true;
                return v;
            };
            RemapStats probeStats;
            RemapTree(probe, {}, SelfIndex(), &probeStats);
            if (used) continue;
            uint32_t oldSelf = SelfIndex();
            ByteMap down = [mm, oldSelf](uint32_t v) {
                uint32_t h = v >> 24;
                if (h <= mm || h > oldSelf) return v;
                return (h - 1) << 24 | (v & 0xFFFFFF);
            };
            std::vector<uint32_t> selfIds = SelfObjectIds();
            RemapStats stats;
            NodePtr root = RemapTree(down, selfIds, oldSelf, &stats);
            if (!stats.possible.empty()) {
                res.possibleMisses = stats.possible;
                if (!force) {
                    return Fail("possible_formids", std::to_string(stats.possible.size()) +
                                                        " values may be FormIDs the catalog does not mark: removing " + e.masters_[m] +
                                                        " would leave them pointing at the old index. See possibleMisses; force to accept.");
                }
                Warn(std::to_string(stats.possible.size()) + " possible FormIDs left as they were");
            }
            std::string name = e.masters_[m];
            doc.SetRoot(root);
            e.LoadHeaderFacts();
            if (!EditTes4([&](OwnedBody& b) {
                    size_t seen = 0;
                    for (size_t k = 0; k < b.subs.size(); ++k) {
                        if (!SigIs(b.subs[k].sig, "MAST")) continue;
                        if (seen++ != mm) continue;
                        size_t n = (k + 1 < b.subs.size() && SigIs(b.subs[k + 1].sig, "DATA")) ? 2 : 1;
                        b.subs.erase(b.subs.begin() + k, b.subs.begin() + k + n);
                        return true;
                    }
                    return Fail("bad_header", "master " + std::to_string(mm) + " not in the header");
                })) {
                return false;
            }
            removed.push_back(name);
            Changed(doc.name(), "clean-masters", name, std::to_string(mm), "");
        }
        if (removed.empty()) Changed(doc.name(), "unchanged", "masters", "", "");
        return true;
    }

    // Sort masters under the load order rules: the masters group before the rest, every master before the
    // plugins in the list that depend on it, and otherwise the load order (--load-order) or, without one, the order
    // they are in now. Every FormID pointing at a master that moves is rewritten.
    bool OpSortMasters(const Value& op) {
        std::wstring dir = DataDir(op);
        if (dir.empty()) return Fail("no_data", "sort-masters needs the folder that holds the masters (data, or --data)");
        size_t n = e.masters_.size();
        std::vector<MasterFacts> facts(n);
        std::vector<std::string> missing;
        std::string why;
        for (size_t i = 0; i < n; ++i)
            if (!FactsOf(e.masters_[i], dir, &facts[i], &why)) missing.push_back(e.masters_[i]);
        if (!missing.empty()) {
            std::string list;
            for (const auto& m : missing) list += (list.empty() ? "" : ", ") + m;
            return Fail("master_not_found", "sorting needs every master's file; not in the data folder: " + list);
        }
        auto rank = [&](size_t i) {
            auto it = e.loadRank_.find(Lower(e.masters_[i]));
            return it == e.loadRank_.end() ? 1000000 + static_cast<int>(i) : it->second;
        };
        // Kahn's order: among the masters whose masters (in this list) are placed, the masters group first, then
        // the lowest load-order rank.
        std::vector<size_t> order;
        std::vector<bool> placed(n, false);
        while (order.size() < n) {
            size_t best = SIZE_MAX;
            for (size_t i = 0; i < n; ++i) {
                if (placed[i]) continue;
                bool ready = true;
                for (const auto& dep : facts[i].masters)
                    for (size_t j = 0; j < n; ++j)
                        if (!placed[j] && j != i && Lower(e.masters_[j]) == Lower(dep)) ready = false;
                if (!ready) continue;
                if (best == SIZE_MAX || (facts[i].masterGroup && !facts[best].masterGroup) ||
                    (facts[i].masterGroup == facts[best].masterGroup && rank(i) < rank(best)))
                    best = i;
            }
            if (best == SIZE_MAX) return Fail("master_order", "the masters depend on one another in a circle");
            placed[best] = true;
            order.push_back(best);
        }
        // A non-master before a master-group plugin can't be avoided only if a master-group plugin depends on it.
        bool changed = false;
        std::vector<uint32_t> newIndex(n);
        for (size_t k = 0; k < n; ++k) {
            newIndex[order[k]] = static_cast<uint32_t>(k);
            if (order[k] != k) changed = true;
        }
        if (!changed) {
            Changed(doc.name(), "unchanged", "masters", "", "");
            return true;
        }
        uint32_t self = SelfIndex();
        ByteMap map = [newIndex, self](uint32_t v) {
            uint32_t h = v >> 24;
            if (h >= self) return v;
            return newIndex[h] << 24 | (v & 0xFFFFFF);
        };
        RemapStats stats;
        NodePtr root = RemapTree(map, SelfObjectIds(), self, &stats);
        doc.SetRoot(root);
        std::vector<std::string> before = e.masters_;
        e.LoadHeaderFacts();
        if (!EditTes4([&](OwnedBody& b) {
                // the MAST/DATA pairs, in their new order, into the slots the old ones held
                std::vector<std::pair<Bytes, Bytes>> pairs;
                std::vector<size_t> slots;
                for (size_t k = 0; k < b.subs.size(); ++k) {
                    if (!SigIs(b.subs[k].sig, "MAST")) continue;
                    Bytes m(b.subs[k].data, b.subs[k].data + b.subs[k].size);
                    Bytes d;
                    if (k + 1 < b.subs.size() && SigIs(b.subs[k + 1].sig, "DATA"))
                        d.assign(b.subs[k + 1].data, b.subs[k + 1].data + b.subs[k + 1].size);
                    else
                        d = Bytes(8, 0);
                    pairs.emplace_back(m, d);
                    slots.push_back(k);
                }
                if (pairs.size() != n) return Fail("bad_header", "MAST count differs from the master list");
                for (size_t k = 0; k < n; ++k) {
                    b.Replace(slots[k], pairs[order[k]].first);
                    if (slots[k] + 1 < b.subs.size() && SigIs(b.subs[slots[k] + 1].sig, "DATA"))
                        b.Replace(slots[k] + 1, pairs[order[k]].second);
                }
                return true;
            })) {
            return false;
        }
        std::string from, to;
        for (const auto& m : before) from += (from.empty() ? "" : "|") + m;
        for (const auto& m : e.masters_) to += (to.empty() ? "" : "|") + m;
        Changed(doc.name(), "sort-masters", "masters", from, to);
        if (!stats.possible.empty()) Warn(std::to_string(stats.possible.size()) + " values that may be FormIDs the catalog does not mark were left as they were");
        return true;
    }

    bool OpAddMaster(const Value& op) {
        const std::string& at = StrOr(op, "at", "");
        if (!at.empty() && at != "end") return Fail("bad_op", "at is \"end\" or left out");
        return AddMaster(StrOr(op, "name", ""), BoolOr(op, "force", false), DataDir(op), at == "end");
    }

    // --- copy-as-override --------------------------------------------------

    Document* Source(const std::string& utf8Path) {
        int n = MultiByteToWideChar(CP_UTF8, 0, utf8Path.c_str(), -1, nullptr, 0);
        std::wstring w(static_cast<size_t>(std::max(n - 1, 0)), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, utf8Path.c_str(), -1, w.data(), n);
        auto it = e.sources_.find(w);
        if (it != e.sources_.end()) return it->second.get();
        std::string err;
        auto d = Document::Open(w, &err);
        if (!d) {
            Fail("bad_source", utf8Path + ": " + err);
            return nullptr;
        }
        Document* out = d.get();
        e.sources_[w] = std::move(d);
        return out;
    }

    static std::vector<std::string> MastersOf(const Document& d) {
        std::vector<std::string> out;
        Bytes scratch;
        const uint8_t* body;
        size_t size;
        if (!Document::PlainBody(*d.tes4(), &scratch, &body, &size)) return out;
        ParsedBody p = ParseBody(body, size);
        for (const SubView& s : p.subs) {
            if (SigIs(s.sig, "MAST")) out.emplace_back(reinterpret_cast<const char*>(s.data), strnlen(reinterpret_cast<const char*>(s.data), s.size));
        }
        return out;
    }

    // Copies a source record here, group chain and parents included. `added`
    // reports what was copied.
    bool CopyOne(const Document& src, const Path& srcPath, const std::vector<std::string>& srcMasters, bool localizedSrc,
                 const std::string& asked, bool replace, bool force, bool parentOnly) {
        std::vector<const Node*> chain;
        const Node* rec = src.At(srcPath, &chain);
        std::string rt = TypeOf(*rec);
        auto mapped = [&](uint32_t v, uint32_t* out) {
            uint32_t h = v >> 24;
            std::string owner = h < srcMasters.size() ? srcMasters[h] : src.name();
            if (v == 0 || (srcMasters.empty() && (v & 0xFFFFFF) < 0x800)) {
                *out = v;
                return true;
            }
            std::string low = Lower(owner);
            for (size_t i = 0; i < e.masters_.size(); ++i) {
                if (Lower(e.masters_[i]) == low) {
                    *out = static_cast<uint32_t>(i) << 24 | (v & 0xFFFFFF);
                    return true;
                }
            }
            if (low == Lower(doc.name())) {
                *out = SelfIndex() << 24 | (v & 0xFFFFFF);
                return true;
            }
            return false;
        };
        // Every master this record's references need.
        std::set<std::string> needed;
        auto needOwner = [&](uint32_t v) {
            uint32_t ignored;
            if (mapped(v, &ignored)) return;
            uint32_t h = v >> 24;
            needed.insert(h < srcMasters.size() ? srcMasters[h] : src.name());
        };
        needOwner(rec->formId());
        // The groups it sits in name their parent records (a cell's worldspace, a reference's cell): those
        // records' plugins are needed too, or the group labels can't be written.
        for (size_t depth = 1; depth + 1 < chain.size(); ++depth) {
            const Node& g = *chain[depth];
            if (GroupLabelIsForm(g.groupType())) needOwner(g.groupLabel());
        }
        {
            Bytes scratch;
            const uint8_t* body;
            size_t size;
            if (!Document::PlainBody(*rec, &scratch, &body, &size)) return Fail("opaque_record", asked + ": will not inflate");
            ParsedBody parsed = ParseBody(body, size);
            auto traces = TraceSubs(rt, rec->formVersion(), localizedSrc, parsed.subs, cat);
            for (size_t i = 0; i < parsed.subs.size(); ++i) {
                for (const TraceLeaf& l : traces[i].leaves) {
                    if (l.pattern && LeafIsFormId(*l.pattern) && l.size == 4) needOwner(U32(parsed.subs[i].data + l.offset));
                }
            }
        }
        for (const std::string& m : needed) {
            if (!AddMaster(m, force, copyMasterDir, false)) return false;
        }

        uint32_t targetId;
        if (!mapped(rec->formId(), &targetId)) return Fail("master_missing", "cannot map " + asked);
        if (const auto* there = doc.Find(targetId)) {
            if (parentOnly) return true;  // the parent is already here
            if (!replace) return Fail("already_here", asked + " is already in " + doc.name() + "; give replace to overwrite it");
            if (there->size() != 1) return Fail("duplicate_form", asked + " occurs several times here");
            NodePtr copy = BuildCopy(*rec, rt, srcMasters, mapped, localizedSrc);
            if (!copy) return false;
            PutRecord((*there)[0], copy);
            Changed(asked, "replace-record", rt);
            return true;
        }

        // The group chain, parents first.
        Path group{};
        for (size_t depth = 1; depth + 1 < chain.size(); ++depth) {
            const Node& g = *chain[depth];
            uint32_t type = g.groupType();
            uint32_t label = g.groupLabel();
            if (GroupLabelIsForm(type) && !mapped(label, &label)) {
                return Fail("master_missing", "cannot map a group label");
            }
            if (depth == 1 && type == 0) {
                Sig s;
                std::memcpy(s.data(), g.header.data() + 8, 4);
                group = TopGroup(s);
                continue;
            }
            if (type == 1 || type == 6 || type == 7) {
                // Its owner record sits just before it in the source.
                const Node& parent = *chain[depth - 1];
                size_t idx = srcPath[depth - 1];
                if (idx == 0 || parent.children[idx - 1]->isGroup || parent.children[idx - 1]->formId() != g.groupLabel()) {
                    return Fail("bad_source", "group " + Hex6(g.groupLabel()) + " has no parent record before it");
                }
                Path ownerPath(srcPath.begin(), srcPath.begin() + static_cast<std::ptrdiff_t>(depth - 1));
                ownerPath.push_back(static_cast<uint32_t>(idx - 1));
                if (!CopyOne(src, ownerPath, srcMasters, localizedSrc, FormKeyIn(src, srcMasters, g.groupLabel()), false, force, true)) {
                    return false;
                }
                // Masters may have been added: labels and paths move.
                if (!mapped(g.groupLabel(), &label)) return Fail("master_missing", "cannot map a group label");
                const std::vector<Path>* owners = doc.Find(label);
                if (!owners || owners->empty()) return Fail("bad_source", "parent record did not copy");
                group = OwnedGroup((*owners)[0], type, label);
                continue;
            }
            group = ChildGroup(group, type, label);
        }
        NodePtr copy = BuildCopy(*rec, rt, srcMasters, mapped, localizedSrc);
        if (!copy) return false;
        AppendRecord(group, copy);
        if (rt == "CELL" && chain.size() >= 2 && chain[chain.size() - 2]->isGroup && chain[chain.size() - 2]->groupType() == 3) BumpIncc(+1);
        if (!RefreshHedr()) return false;
        if (!SyncOnam(rt, rec->flags(), targetId, true)) return false;
        Changed(asked, "copy-as-override", rt);
        return true;
    }

    std::string FormKeyIn(const Document& d, const std::vector<std::string>& masters, uint32_t v) const {
        uint32_t h = v >> 24;
        return (h < masters.size() ? masters[h] : d.name()) + ":" + Hex6(v);
    }

    template <typename Mapped>
    NodePtr BuildCopy(const Node& rec, const std::string& rt, const std::vector<std::string>&, Mapped& mapped,
                      bool localizedSrc) {
        ByteMap map = [&](uint32_t v) {
            uint32_t out = v;
            mapped(v, &out);
            return out;
        };
        RemapStats stats;
        NodePtr changed = RemapRecord(rec, rt, map, localizedSrc, nullptr, 0, &stats);
        if (stats.unscanned && IdentityBroken(map)) {
            Warn(rt + ": " + std::to_string(stats.unscanned) + " subrecords have no decode, so FormIDs in them were not remapped");
        }
        // Either way it no longer views the source file: the copy owns its bytes
        // (the source's stored form, so a compressed record stays identical).
        auto c = std::make_shared<Node>(changed ? *changed : rec);
        c->span = nullptr;
        c->spanSize = 0;
        if (!c->plain) {
            auto own = std::make_shared<Bytes>(rec.stored, rec.stored + rec.storedSize);
            c->owned = own;
            c->stored = own->data();
            c->storedSize = own->size();
        }
        if (inlineFrom && !InlineStrings(c.get(), rt)) return nullptr;
        if (localizeInto && !LocalizeCopy(c.get(), rt, localizedSrc)) return nullptr;
        return c;
    }

    // A localized source into a plugin that isn't: each text field's string ID
    // becomes its text, read from the source's strings. Without this the field
    // would read as garbage, which is the damage this avoids.
    const StringTables* inlineFrom = nullptr;
    // Into a localized plugin: each text field gets a new ID in this plugin's
    // tables, holding the source's text (from its tables, or inline).
    bool localizeInto = false;
    const StringTables* fromTables = nullptr;  // a localized source's
    std::string copyLanguage;
    std::wstring copyMasterDir;  // where copy-as-override finds the masters it adds: data, --data, else the source's folder
    bool forceMissingText = false;

    // A source field's ID with no text: refused, or empty with force.
    bool MissingSourceText(const StringTables& t, const std::string& where, int c, uint32_t id) {
        const StringFile& f = t.file(c);
        const char* code = "string_missing";
        std::string what = "no text for string ID " + std::to_string(id);
        if (f.conflicts.count(id)) {
            code = "strings_damaged";
            what = "string ID " + std::to_string(id) + " is listed twice with different text in " + f.Where() + " (which one the game reads is not known)";
        } else if (!f.damage.empty()) {
            code = "strings_damaged";
            what += ": the source's " + f.Where() + " is damaged (" + f.damage + ")";
        } else if (!f.found) {
            what += ": the source has no " + std::string(StringsExt(c)) + " table";
        } else {
            what += " in the source's " + std::string(StringsExt(c)) + " table";
            for (int k = 0; k < 3; ++k) {
                if (k != c && t.file(k).raw.count(id)) what += " (it is in the " + std::string(StringsExt(k)) + " table, which this field does not read)";
            }
        }
        if (!forceMissingText) return Fail(code, where + ": " + what + "; force to write it empty");
        Warn(where + ": " + what + ": written empty");
        return true;
    }

    bool InlineStrings(Node* c, const std::string& rt) {
        return RewriteNode(c, rt, true, [&](const std::string& rtype, const SubView& s, const TraceLeaf* l, Bytes* out) {
            std::string fs = SigText(s.sig), where = rtype + "." + fs;
            if (!l || s.size != 4 || l->offset != 0) {
                return Fail("localized_damage", "the source's " + where + " is " + std::to_string(s.size) +
                                                    " byte(s), not a 4-byte string ID (text written inline under the flag)");
            }
            uint32_t id = U32(s.data);
            std::string text;
            if (id) {
                std::string cls = cat.LstringClass(rtype, fs);
                if (const std::string* found = inlineFrom->Find(id, cls)) text = *found;
                else if (!MissingSourceText(*inlineFrom, where, std::max(StringsClassIndex(cls), 0), id)) return false;
            }
            std::string err;
            if (!EncodeLeaf(*l->pattern, Value::Str(text), nullptr, 0, false, out, &err)) return Fail("bad_value", err);
            return true;
        });
    }

    bool LocalizeCopy(Node* c, const std::string& rt, bool localizedSrc) {
        return RewriteNode(c, rt, localizedSrc, [&](const std::string& rtype, const SubView& s, const TraceLeaf* l, Bytes* out) {
            std::string fs = SigText(s.sig), where = rtype + "." + fs;
            int cls = StringsClassIndex(cat.LstringClass(rtype, fs));
            if (cls < 0) return Fail("unknown_table", where + ": the catalog names no string table for it");
            if (!l) return Fail(localizedSrc ? "localized_damage" : "not_decodable", "the source's " + where + " does not decode");
            std::string text;  // table bytes
            if (localizedSrc) {
                if (s.size != 4 || l->offset != 0) {
                    return Fail("localized_damage", "the source's " + where + " is " + std::to_string(s.size) +
                                                        " byte(s), not a 4-byte string ID (text written inline under the flag)");
                }
                uint32_t id = U32(s.data);
                if (id) {
                    const StringFile& f = fromTables->file(cls);
                    auto it = f.raw.find(id);
                    if (it == f.raw.end() || f.conflicts.count(id)) {
                        if (!MissingSourceText(*fromTables, where, cls, id)) return false;
                    } else {
                        text = it->second;
                    }
                }
            } else {
                if (l->offset + l->size != s.size) return Fail("bad_text", "the source's " + where + " has bytes after its text's terminator");
                const uint8_t* p = s.data + l->offset;
                size_t n = strnlen(reinterpret_cast<const char*>(p), l->size);
                if (n && !InlineToTable(p, n, "the source's " + where, &text)) return false;
            }
            out->assign(4, 0);
            if (text.empty()) return true;  // ID 0: empty in game, no entry
            if (text.find('\0') != std::string::npos) return Fail("bad_text", "the source's " + where + " text holds a NUL character");
            if (UnconfirmedTable(rtype, fs)) {
                if (!forceMissingText) {
                    return Fail("unknown_table", where + ": no Bethesda plugin shows which table the game reads it from (the catalog says " +
                                                     cat.LstringClass(rtype, fs) + "); force to write it there");
                }
                Warn(where + ": written to the catalog's table, which no Bethesda plugin confirms (forced)");
            }
            uint32_t id;
            if (!NewStringId(copyLanguage, &id)) return false;
            PutEntry(copyLanguage, cls, id, text);
            PutU32(out->data(), id);
            Changed(FormKey(c->formId()), "string-id", fs, "", JsonText(IdText(id)));
            return true;
        });
    }

    // The tables of a plugin copied from, read once per plugin and language.
    const StringTables* SourceTables(const Document& src, const std::string& language) {
        auto& tables = e.sourceStrings_[Lower(src.name()) + "|" + language];
        if (!tables) {
            tables = std::make_unique<StringTables>();
            std::wstring dir = DirOf(src);
            if (!dir.empty()) tables->Load(dir, BaseOf(src.name()), language);
        }
        return tables.get();
    }

    // Whether the two plugins' master lists disagree anywhere.
    bool IdentityBroken(const ByteMap& map) const {
        for (uint32_t h = 0; h <= SelfIndex(); ++h)
            if (map(h << 24 | 0x800) != (h << 24 | 0x800)) return true;
        return false;
    }

    bool OpCopy(const Value& op) {
        const std::string& fromPath = StrOr(op, "from", "");
        const std::string& formText = StrOr(op, "form", "");
        if (fromPath.empty()) return Fail("bad_op", "copy-as-override needs from, a plugin path");
        Document* src = Source(fromPath);
        if (!src) return false;
        copyMasterDir = DataDir(op);
        if (copyMasterDir.empty()) {
            size_t slash = src->path().find_last_of(L"\\/");
            copyMasterDir = slash == std::wstring::npos ? std::wstring(L".") : src->path().substr(0, slash);
        }
        std::vector<std::string> srcMasters = MastersOf(*src);
        bool localizedSrc = (src->tes4()->flags() & 0x80) != 0;
        bool force = BoolOr(op, "force", false);
        forceMissingText = force;
        std::string language;
        if (!LanguageOf(op, &language)) return false;
        if (localizedSrc && !e.localized_) {
            // Text comes along as text.
            const StringTables* tables = SourceTables(*src, language);
            if (!tables->anyFound() && !force) {
                return Fail("strings_missing", src->name() + " is localized and " + doc.name() + " is not, and no " + language +
                                                   " strings were found beside the source; force to write its text empty");
            }
            inlineFrom = tables;
        } else if (e.localized_) {
            // Text gets new IDs in this plugin's tables.
            if (localizedSrc) {
                fromTables = SourceTables(*src, language);
                if (!fromTables->anyFound() && !force) {
                    return Fail("strings_missing", src->name() + " is localized and no " + language + " strings were found beside it; force to write its text empty");
                }
            }
            if (!CheckTablesForWrite(language)) return false;
            NoteWrites(language);
            localizeInto = true;
            copyLanguage = language;
        }
        // The form is named as the source names it.
        uint32_t stored = 0;
        size_t colon = formText.rfind(':');
        if (colon == std::string::npos) {
            stored = static_cast<uint32_t>(strtoul(formText.c_str(), nullptr, 16));
        } else {
            std::string owner = Lower(formText.substr(0, colon));
            uint32_t id = static_cast<uint32_t>(strtoul(formText.c_str() + colon + 1, nullptr, 16));
            bool found = false;
            for (size_t i = 0; i < srcMasters.size(); ++i) {
                if (Lower(srcMasters[i]) == owner) {
                    stored = static_cast<uint32_t>(i) << 24 | id;
                    found = true;
                }
            }
            if (!found && owner == Lower(src->name())) {
                stored = static_cast<uint32_t>(srcMasters.size()) << 24 | id;
                found = true;
            }
            if (!found) return Fail("not_found", formText + ": not in " + src->name() + "'s masters");
        }
        const auto* paths = src->Find(stored);
        if (!paths || paths->empty()) return Fail("not_found", formText + " is not in " + src->name());
        return CopyOne(*src, (*paths)[0], srcMasters, localizedSrc, formText, BoolOr(op, "replace", false),
                       BoolOr(op, "force", false), false);
    }

    // --- delete ------------------------------------------------------------

    void PruneEmpty(Path group) {
        while (!group.empty()) {
            const Node* g = doc.At(group);
            if (!g || !g->isGroup || !g->children.empty()) return;
            doc.SetRoot(doc.Replaced(group, nullptr));
            group.pop_back();
        }
    }

    bool OpDelete(const Value& op) {
        const std::string& formText = StrOr(op, "form", "");
        Path path;
        uint32_t stored;
        if (!FindUnique(formText, op, &path, &stored)) return false;
        std::vector<const Node*> chain;
        const Node& node = *doc.At(path, &chain);
        NodePtr keepAlive = doc.rootPtr();  // chain views the current tree
        std::string rt = TypeOf(node);
        bool own = stored >> 24 >= SelfIndex();
        const Node& parent = *chain[chain.size() - 2];
        size_t idx = path.back();
        bool hasKids = idx + 1 < parent.children.size() && parent.children[idx + 1]->isGroup &&
                       parent.children[idx + 1]->groupLabel() == stored &&
                       (parent.children[idx + 1]->groupType() == 1 || parent.children[idx + 1]->groupType() == 6 ||
                        parent.children[idx + 1]->groupType() == 7);
        bool interior = rt == "CELL" && chain.size() >= 2 && chain[chain.size() - 2]->groupType() == 3;
        if (own) {
            bool withChildren = BoolOr(op, "withChildren", false);
            if (hasKids && !withChildren) {
                return Fail("has_children", formText + " has a child group; give withChildren to remove it too");
            }
            Path up(path.begin(), path.end() - 1);
            if (hasKids) {
                Path kids = up;
                kids.push_back(static_cast<uint32_t>(idx + 1));
                doc.SetRoot(doc.Replaced(kids, nullptr));
            }
            doc.SetRoot(doc.Replaced(path, nullptr));
            PruneEmpty(up);
            if (interior) BumpIncc(-1);
            if (!RefreshHedr()) return false;
            Changed(formText, "remove-record", rt);
            Warn("references to " + formText + " elsewhere are not touched");
            return true;
        }
        // An override: it stays as a deleted record. What the Creation Kit
        // writes: placed references keep EDID, VMAD, NAME; CELL, WRLD and DIAL
        // keep their bodies; anything else is a header (doc 30).
        OwnedBody b;
        if (!LoadBody(node, &b)) return false;
        auto c = std::make_shared<Node>(node);
        c->span = nullptr;
        c->spanSize = 0;
        uint32_t flags = (node.flags() | kFlagDeleted);
        if (rt == "CELL" || rt == "WRLD" || rt == "DIAL") {
            auto plain = std::make_shared<Bytes>();
            EmitBody(b.subs, plain.get());
            c->plain = plain;
        } else {
            std::vector<SubView> keep;
            if (IsPlacedType(rt)) {
                for (const SubView& s : b.subs) {
                    if (SigIs(s.sig, "EDID") || SigIs(s.sig, "VMAD") || SigIs(s.sig, "NAME")) keep.push_back(s);
                }
            }
            auto plain = std::make_shared<Bytes>();
            EmitBody(keep, plain.get());
            c->plain = plain;
            flags &= ~kFlagCompressed;
        }
        c->stored = nullptr;
        c->storedSize = 0;
        c->owned.reset();
        SetU32(c.get(), 8, flags);
        PutRecord(path, c);
        if (!SyncOnam(rt, node.flags(), stored, false)) return false;
        Changed(formText, "delete-override", rt);
        if (IsPlacedType(rt)) Warn(formText + ": deleting a placed reference breaks anything that reaches it at runtime; marking it Initially Disabled is the safe form");
        return true;
    }

    // --- record flags, header ----------------------------------------------

    bool OpSetFlags(const Value& op) {
        const std::string& formText = StrOr(op, "form", "");
        Path path;
        uint32_t stored;
        if (!FindUnique(formText, op, &path, &stored)) return false;
        const Node& node = *doc.At(path);
        int64_t set = 0, clear = 0;
        if (const Value* v = op.Find("set")) {
            if (!(v->IsString() ? (set = strtoll(v->AsString().c_str(), nullptr, 0), true) : v->ToInt(&set))) return Fail("bad_op", "set must be a number");
        }
        if (const Value* v = op.Find("clear")) {
            if (!(v->IsString() ? (clear = strtoll(v->AsString().c_str(), nullptr, 0), true) : v->ToInt(&clear))) return Fail("bad_op", "clear must be a number");
        }
        uint32_t bits = static_cast<uint32_t>(set | clear);
        if (bits & kFlagDeleted) return Fail("bad_op", "use delete-record for the deleted flag");
        uint32_t before = node.flags();
        uint32_t after = (before | static_cast<uint32_t>(set)) & ~static_cast<uint32_t>(clear);
        if (before == after) {
            Changed(formText, "unchanged", "flags");
            return true;
        }
        auto c = std::make_shared<Node>(node);
        c->span = nullptr;
        c->spanSize = 0;
        if ((before ^ after) & kFlagCompressed) {
            // Switching compression needs the plain body.
            Bytes scratch;
            const uint8_t* body;
            size_t size;
            if (!Document::PlainBody(node, &scratch, &body, &size)) return Fail("opaque_record", formText + ": will not inflate");
            c->plain = std::make_shared<Bytes>(body, body + size);
            c->stored = nullptr;
            c->storedSize = 0;
            c->owned.reset();
        }
        SetU32(c.get(), 8, after);
        PutRecord(path, c);
        char a[16], b[16];
        snprintf(a, sizeof(a), "%08X", before);
        snprintf(b, sizeof(b), "%08X", after);
        Changed(formText, "set-flags", "flags", a, b);
        return true;
    }

    // A record's form version (record header bytes 20-21), for tests with older versions; the body is left as it
    // is, so the catalog may read it differently afterwards.
    bool OpSetFormVersion(const Value& op) {
        const std::string& formText = StrOr(op, "form", "");
        Path path;
        uint32_t stored;
        if (!FindUnique(formText, op, &path, &stored)) return false;
        const Node& node = *doc.At(path);
        int64_t v = -1;
        const Value* vv = op.Find("version");
        if (!vv || !vv->ToInt(&v) || v < 0 || v > 0xFFFF) return Fail("bad_op", "version must be a number from 0 to 65535");
        uint16_t before = node.formVersion();
        if (before == v) {
            Changed(formText, "unchanged", "form_version");
            return true;
        }
        auto c = std::make_shared<Node>(node);
        c->span = nullptr;
        c->spanSize = 0;
        c->header[20] = static_cast<uint8_t>(v & 0xFF);
        c->header[21] = static_cast<uint8_t>(v >> 8);
        PutRecord(path, c);
        Changed(formText, "set-form-version", "form_version", std::to_string(before), std::to_string(v));
        return true;
    }

    bool OpSetHeader(const Value& op) {
        std::string self = doc.name();
        auto setText = [&](const char* key, const char* sig) {
            const Value* v = op.Find(key);
            if (!v) return true;
            if (!v->IsString()) return Fail("bad_op", std::string(key) + " must be text");
            std::string t = v->AsString();
            return EditTes4([&](OwnedBody& b) {
                size_t i = FindSub(b, sig);
                Bytes raw(t.begin(), t.end());
                raw.push_back(0);
                if (t.empty()) {
                    if (i != SIZE_MAX) b.subs.erase(b.subs.begin() + i);
                } else if (i != SIZE_MAX) {
                    b.Replace(i, std::move(raw));
                } else {
                    size_t at = FindSub(b, "HEDR") + 1;
                    if (std::strcmp(sig, "SNAM") == 0 && FindSub(b, "CNAM") != SIZE_MAX) at = FindSub(b, "CNAM") + 1;
                    b.Insert(at, MakeSig(sig), std::move(raw));
                }
                Changed(self, "set-header", sig, "", JsonText(t));
                return true;
            });
        };
        if (!setText("author", "CNAM") || !setText("description", "SNAM")) return false;
        if (const Value* v = op.Find("version")) {
            double d;
            if (v->kind() == Value::Kind::Float) d = v->AsFloat();
            else if (v->kind() == Value::Kind::Int) d = static_cast<double>(v->AsInt());
            else return Fail("bad_op", "version must be a number");
            float f = static_cast<float>(d);
            if (!EditTes4([&](OwnedBody& b) {
                    size_t i = FindSub(b, "HEDR");
                    if (i == SIZE_MAX || b.subs[i].size < 12) return Fail("bad_header", "no usable HEDR");
                    Bytes h(b.subs[i].data, b.subs[i].data + b.subs[i].size);
                    std::memcpy(h.data(), &f, 4);
                    b.Replace(i, std::move(h));
                    return true;
                })) {
                return false;
            }
            Changed(self, "set-header", "version", "", std::to_string(d));
        }
        auto setFlag = [&](const char* key, uint32_t bit) {
            const Value* v = op.Find(key);
            if (!v) return true;
            if (v->kind() != Value::Kind::Bool) return Fail("bad_op", std::string(key) + " must be true or false");
            auto c = std::make_shared<Node>(*doc.tes4());
            c->span = nullptr;
            c->spanSize = 0;
            uint32_t f = v->AsBool() ? c->flags() | bit : c->flags() & ~bit;
            SetU32(c.get(), 8, f);
            PutRecord(Path{0}, c);
            Changed(self, "set-header", key, "", v->AsBool() ? "true" : "false");
            e.LoadHeaderFacts();
            return true;
        };
        if (const Value* v = op.Find("esl"); v && v->kind() == Value::Kind::Bool && v->AsBool()) {
            std::vector<uint32_t> ids = SelfObjectIds();
            if (!ids.empty() && ids.back() > 0xFFF) {
                return Fail("light_full", "object ID " + Hex6(ids.back()) + " is past 0xFFF: compact the IDs before flagging it light");
            }
            // HEDR 1.70: a light plugin's object IDs start at 0x800 (1.71 allows 0x000-0x7FF too).
            if (!ids.empty() && ids.front() < 0x800 && e.version_ < 1.705f) {
                return Fail("low_id_needs_171", "object ID " + Hex6(ids.front()) +
                                                    " is below 0x800, which a light plugin with HEDR 1.70 can't hold: set version 1.71 first (same op is fine)");
            }
        }
        if (op.Find("localized")) return Fail("bad_op", "changing the localized flag changes how every text field reads; not supported");
        if (!setFlag("esm", 0x1) || !setFlag("esl", 0x200)) return false;
        return true;
    }

    // The editor ID of a record node as UTF-8 (the plugin's Windows-1252 converted; "" when it has none or the body
    // can't be read). Map rows and documents hold editor IDs this way.
    static std::string EditorIdOf(const Node& n) {
        Bytes scratch;
        const uint8_t* body;
        size_t size;
        if (!Document::PlainBody(n, &scratch, &body, &size)) return {};
        ParsedBody parsed = ParseBody(body, size);
        for (const auto& sub : parsed.subs)
            if (SigIs(sub.sig, "EDID")) return TextToUtf8(sub.data, strnlen(reinterpret_cast<const char*>(sub.data), sub.size));
        return {};
    }

    // A dependent's records with the target's index, against the map. An old ID of the map is one of the target's
    // records: an override. Any other ID was no record of the copy the map was made from:
    //  - in a copy the map lists as already updated (by CRC32), a new ID of the map is that record's new place;
    //  - otherwise an ID that is only a new ID of the map (not an old ID) is checked against the map's row at that
    //    ID: when the record has that row's type and editor ID, the dependent was made for a compacted copy of the
    //    target (an override of the record that now sits there), and it is reported as such, not as an injection;
    //    when they differ it is injected, like every ID the map doesn't explain.
    struct TargetRecordUse {
        std::vector<InjectedRecord> injected, compactedCopy;
        size_t injectedAtNewIds = 0;  // injected records on an ID the map gives another record
    };
    static TargetRecordUse ClassifyTargetRecords(const Node& root, uint32_t t, const MapDocument& m, bool updatedCopy) {
        std::set<uint32_t> oldIds, newIds;
        std::map<uint32_t, const MapRow*> rowAtNew;
        for (const auto& r : m.rows) {
            oldIds.insert(r.oldId);
            if (!r.placed) continue;
            newIds.insert(r.newId);
            if (r.newId != r.oldId) rowAtNew[r.newId] = &r;
        }
        TargetRecordUse out;
        std::set<uint32_t> seen;
        std::function<void(const Node&)> walk = [&](const Node& n) {
            for (const auto& c : n.children) {
                if (c->isGroup) {
                    walk(*c);
                    continue;
                }
                uint32_t id = c->formId();
                if (SigIs(c->sig(), "TES4") || id >> 24 != t) continue;
                uint32_t o = id & 0xFFFFFF;
                if (oldIds.count(o) || !seen.insert(o).second) continue;
                if (updatedCopy && newIds.count(o)) continue;
                InjectedRecord rec{o, SigText(c->sig()), EditorIdOf(*c)};
                auto it = rowAtNew.find(o);
                if (it != rowAtNew.end() && !it->second->type.empty() && it->second->type == rec.type && it->second->editorId == rec.editorId) {
                    out.compactedCopy.push_back(std::move(rec));
                } else {
                    out.injectedAtNewIds += newIds.count(o);
                    out.injected.push_back(std::move(rec));
                }
            }
        };
        walk(root);
        auto byId = [](const InjectedRecord& a, const InjectedRecord& b) { return a.objectId < b.objectId; };
        std::sort(out.injected.begin(), out.injected.end(), byId);
        std::sort(out.compactedCopy.begin(), out.compactedCopy.end(), byId);
        return out;
    }

    // True when the file at `path` is a copy of `name` the map lists as already updated (CRC32 of its updated copy).
    static bool IsUpdatedCopy(const std::wstring& path, const std::string& name, const MapDocument& m) {
        FileIdentity id;
        if (path.empty() || !IdentityOf(path, &id)) return false;
        for (const auto& d : m.dependents)
            if (Lower(d.plugin) == Lower(name) && d.updated.known && id.crc32 == d.updated.crc32) return true;
        return false;
    }

    static std::wstring WidenUtf8(const std::string& s) {
        int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
        std::wstring w(static_cast<size_t>(std::max(n - 1, 0)), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
        return w;
    }

    // Dependent mode: the user's copy of the target (op target_file, else the one in the data folder) must be the
    // compacted copy the map describes: its CRC32 is the map's compacted one, or every renumbered record of the map
    // sits at its new ID with the map's type and editor ID. Compactions of one plugin differ (which dependents were
    // loaded changes which IDs are free), so a map only fits the compacted file it was made with. Not checked when
    // neither file is given; force-identity applies anyway.
    bool CheckUsersTarget(const Value& op, const MapDocument& m, const std::string& target, bool forceIdentity) {
        if (!BoolOr(op, "check_target", true)) return true;
        const std::string& tf = StrOr(op, "target_file", "");
        std::wstring path;
        if (!tf.empty()) path = WidenUtf8(tf);
        else if (!e.dataDir_.empty()) path = e.dataDir_ + (e.dataDir_.back() == L'\\' || e.dataDir_.back() == L'/' ? L"" : L"\\") + WidenUtf8(target);
        if (path.empty()) return true;
        FileIdentity id;
        if (!IdentityOf(path, &id)) {
            if (!tf.empty()) return Fail("bad_op", "cannot read target_file " + tf);
            Warn(target + " is not in the data folder: which copy of it you have was not checked");
            return true;
        }
        if (m.compacted.known && id.crc32 == m.compacted.crc32) return true;
        std::string why;
        if (m.original.known && id.crc32 == m.original.crc32) {
            why = "it is the copy the map was made from, not renumbered yet: apply the map to it first";
        } else {
            std::string err;
            auto td = Document::Open(path, &err);
            if (!td) {
                why = "it does not read: " + err;
            } else {
                const uint32_t ts = static_cast<uint32_t>(MastersOf(*td).size());
                std::map<uint32_t, std::pair<std::string, std::string>> facts;
                std::function<void(const Node&)> walk = [&](const Node& n) {
                    for (const auto& c : n.children) {
                        if (c->isGroup) walk(*c);
                        else if (!SigIs(c->sig(), "TES4") && c->formId() >> 24 >= ts)
                            facts.emplace(c->formId() & 0xFFFFFF, std::make_pair(SigText(c->sig()), EditorIdOf(*c)));
                    }
                };
                walk(td->root());
                size_t checked = 0, bad = 0;
                std::string first;
                for (const auto& r : m.rows) {
                    if (!r.placed || r.newId == r.oldId || IsInjectedRow(r) || r.type.empty()) continue;
                    ++checked;
                    auto f = facts.find(r.newId);
                    if (f != facts.end() && f->second.first == r.type && (r.editorId.empty() || f->second.second == r.editorId)) continue;
                    if (!bad++) {
                        first = Hex6(r.newId) + " should be " + r.type + (r.editorId.empty() ? "" : " " + r.editorId) +
                                (f == facts.end() ? ", nothing is there" : ", it is " + f->second.first + (f->second.second.empty() ? "" : " " + f->second.second));
                    }
                }
                if (!checked) {
                    Warn("the map gives no record types and " + target + " (CRC32 " + id.crc32 + ") is not its compacted copy: which copy you have was not checked");
                    return true;
                }
                if (!bad && !m.compacted.known) return true;  // numbered as the map says; the map names no file to compare
                if (!bad) {
                    // A compacted copy numbered as the map says, edited since (the ESL flag set, records added): fine for
                    // this plugin, but said, with the records the map doesn't know.
                    std::set<uint32_t> listed;
                    for (const auto& r : m.rows) listed.insert(r.placed ? r.newId : r.oldId);
                    std::vector<std::string> extra;
                    for (const auto& [fid, f] : facts)
                        if (!listed.count(fid)) extra.push_back(f.first + " " + Hex6(fid) + (f.second.empty() ? "" : " " + f.second));
                    std::string list;
                    for (size_t i = 0; i < extra.size() && i < 10; ++i) list += (i ? ", " : "") + extra[i];
                    if (extra.size() > 10) list += ", ...";
                    Warn("your " + target + " (CRC32 " + id.crc32 + ") is not the compacted copy the map names (CRC32 " + m.compacted.crc32 +
                         "), but holds all " + std::to_string(checked) +
                         " renumbered records at their new IDs with the map's type and editor ID: taken as that copy, edited since" +
                         (extra.empty() ? std::string(" (the header, or record contents)")
                                        : " (" + std::to_string(extra.size()) + " record(s) the map doesn't list: " + list + ")") +
                         ". If it is another compaction of " + target + ", use the map made with it.");
                    return true;
                }
                why = std::to_string(bad) + " of the map's " + std::to_string(checked) +
                      " renumbered records are not at their new IDs with the map's type and editor ID (first: " + first + ")";
            }
        }
        std::string msg = "your " + target + " (CRC32 " + id.crc32 + ") is not the compacted copy this map describes" +
                          (m.compacted.known ? " (CRC32 " + m.compacted.crc32 + ")" : std::string()) + ": " + why;
        if (!forceIdentity) return Fail("target_mismatch", msg + ". Updated against it, this plugin would point at the wrong records; force-identity applies it anyway");
        Warn(msg);
        return true;
    }

    // apply-map: a FormID map document (see formid_map.h) applied to this plugin. When the plugin is the map's
    // plugin, its own records take their new IDs; when the map's plugin is one of its masters, every FormID that
    // points at a renumbered record of it is rewritten (fields, overrides of its records, group labels). Same
    // remap and audit as add-master. The file is matched to the map by CRC32: the renumbered or updated copy is
    // "unchanged", a copy the map was not made from is refused (force-identity to apply anyway). Possible FormIDs
    // the catalog doesn't mark refuse it unless force-possible ("force" alone is force-identity only).
    bool OpApplyMap(const Value& op) {
        const std::string& mapArg = StrOr(op, "map", "");
        if (mapArg.empty()) return Fail("bad_op", "apply-map needs map (a map document, .json or .csv)");
        const bool forceIdentity = BoolOr(op, "force-identity", false) || BoolOr(op, "force", false);
        const bool forcePossible = BoolOr(op, "force-possible", false);
        std::wstring mapPath = WidenUtf8(mapArg);
        auto applied = std::make_shared<MapApplied>();
        applied->mapPath = mapPath;
        std::string err;
        if (!ReadMapDocument(mapPath, &applied->source, &err)) return Fail("bad_map", err);
        return ApplyMapDocument(op, applied, StrOr(op, "target", applied->source.plugin), forceIdentity, forcePossible);
    }

    // apply-map's work, on a map already in memory (read from a document, or made by compact-light).
    bool ApplyMapDocument(const Value& op, const std::shared_ptr<MapApplied>& applied, const std::string& target, bool forceIdentity,
                          bool forcePossible) {
        MapDocument& m = applied->source;

        const uint32_t self = SelfIndex();
        uint32_t t = UINT32_MAX;
        applied->asTarget = Lower(target) == Lower(doc.name());
        if (applied->asTarget) {
            t = self;
            // Two records with one FormID (a broken plugin): renumbered, both would take one new ID, and nothing that
            // points at them can tell them apart. Refused.
            std::unordered_map<uint32_t, std::vector<const Node*>> seenOwn;  // object ID -> its records
            std::function<void(const Node&)> dupWalk = [&](const Node& n) {
                for (const auto& c : n.children) {
                    if (c->isGroup) dupWalk(*c);
                    else if (!SigIs(c->sig(), "TES4") && c->formId() >> 24 >= self) seenOwn[c->formId() & 0xFFFFFF].push_back(c.get());
                }
            };
            dupWalk(doc.root());
            std::map<uint32_t, std::string> dupOf;
            for (const auto& [id, nodes] : seenOwn) {
                if (nodes.size() < 2) continue;
                std::string w;
                for (const Node* x : nodes) {
                    std::string edid = EditorIdOf(*x);
                    w += (w.empty() ? "" : ", ") + SigText(x->sig()) + (edid.empty() ? "" : " " + edid);
                }
                dupOf[id] = FormKey(self << 24 | id) + " (" + std::to_string(nodes.size()) + " records: " + w + ")";
            }
            std::vector<std::string> dups;
            for (auto& [id, d] : dupOf) dups.push_back(std::move(d));
            if (!dups.empty()) {
                res.possibleMisses = dups;
                return Fail("duplicate_formids", doc.name() + " holds " + std::to_string(dups.size()) + " FormID(s) used by more than one record (first: " + dups[0] +
                                                     "). Renumbered, they would share one new ID. Remove or renumber the duplicates first; listed in possibleMisses.");
            }
        } else {
            for (size_t i = 0; i < e.masters_.size(); ++i)
                if (Lower(e.masters_[i]) == Lower(target)) t = static_cast<uint32_t>(i);
            if (t == UINT32_MAX) return Fail("not_a_dependent", doc.name() + " is not " + target + " and does not have it as a master");
        }

        // The rows: a renumbered record's new ID is an object ID a light plugin can hold. Never 0 (a null FormID);
        // at most 0xFFF; from 0x800 when the plugin's HEDR is 1.70 (1.71 allows 0x001 up). The HEDR is known for
        // the plugin itself; for a dependent 0x001 is the floor.
        // A renumbering (the map source or the row says "renumber") may give IDs past 0xFFF, unless the plugin is light.
        const uint32_t floor = applied->asTarget && e.version_ < 1.705f ? 0x800 : 0x001;
        auto saysRenumber = [](const std::string& s) { return Lower(s).find("renumber") != std::string::npos; };
        const bool renumberMap = saysRenumber(m.mapSource);
        for (const auto& r : m.rows) {
            if (!r.placed || r.newId == r.oldId) continue;
            std::string row = "row " + Hex6(r.oldId) + " -> " + Hex6(r.newId);
            if (r.newId == 0) return Fail("bad_map", row + ": object ID 0 is no record (a null FormID)");
            if (r.newId > 0xFFF && !(renumberMap || saysRenumber(r.how)))
                return Fail("bad_map", row + ": past 0xFFF, outside what a light plugin can hold (a map that renumbers past it says so: \"renumber\" in its map source or the row's how)");
            if (r.newId > 0xFFF && applied->asTarget && IsLightSelf())
                return Fail("bad_map", row + ": past 0xFFF, and " + doc.name() + " is light (ESL flag or .esl), which holds 0x000-0xFFF only");
            if (r.newId < floor) return Fail("bad_map", row + ": below 0x800, which a light plugin with HEDR 1.70 can't hold (1.71 allows 0x001 up)");
        }

        // The map: unique old IDs; unique new IDs among the placed rows.
        std::unordered_map<uint32_t, uint32_t> renum;
        std::set<uint32_t> newIds;
        size_t notPlaced = 0;
        for (const auto& r : m.rows) {
            if (!r.placed) {
                ++notPlaced;
                continue;
            }
            if (!renum.emplace(r.oldId, r.newId).second) return Fail("bad_map", "old ID " + Hex6(r.oldId) + " is in the map twice");
            if (!newIds.insert(r.newId).second) return Fail("bad_map", "new ID " + Hex6(r.newId) + " is given to two records");
        }
        for (auto it = renum.begin(); it != renum.end();) it = it->first == it->second ? renum.erase(it) : std::next(it);
        if (notPlaced) Warn(std::to_string(notPlaced) + " record(s) the map could not place keep their IDs");

        // The map's plugin against the map: the renumbered copy is left alone, another copy is refused.
        if (applied->asTarget) {
            FileIdentity tid;
            if (!doc.path().empty() && IdentityOf(doc.path(), &tid)) {
                if (m.compacted.known && tid.crc32 == m.compacted.crc32) {
                    Changed(doc.name(), "unchanged", "apply-map", "", "already renumbered (CRC32 matches the map's compacted copy)");
                    return true;
                }
                if (m.original.known && tid.crc32 != m.original.crc32) {
                    if (!forceIdentity) {
                        return Fail("map_mismatch", "this file (CRC32 " + tid.crc32 + ") is not the copy the map was made from (CRC32 " + m.original.crc32 +
                                                        "); force-identity to apply anyway");
                    }
                    Warn("the file is not the copy the map was made from (CRC32 " + tid.crc32 + ", the map's " + m.original.crc32 + ")");
                }
            }
        }

        // The target's own records: every new ID must be free.
        std::vector<const Node*> records;
        std::function<void(const Node&)> walk = [&](const Node& n) {
            for (const auto& c : n.children) {
                if (c->isGroup) walk(*c);
                else records.push_back(c.get());
            }
        };
        walk(doc.root());
        if (applied->asTarget) {
            std::map<uint32_t, uint32_t> finalOf;  // new object ID -> old, for the records this plugin owns
            std::set<uint32_t> own;
            for (const Node* r : records) {
                if (SigIs(r->sig(), "TES4") || r->formId() >> 24 < self) continue;
                uint32_t old = r->formId() & 0xFFFFFF;
                if (!own.insert(old).second) continue;  // the same form twice (a broken plugin): one row
                auto it = renum.find(old);
                uint32_t nw = it == renum.end() ? old : it->second;
                auto [pos, fresh] = finalOf.emplace(nw, old);
                if (!fresh) return Fail("map_collision", "records " + Hex6(pos->second) + " and " + Hex6(old) + " would both become " + Hex6(nw));
            }
            size_t absent = 0;
            for (const auto& r : m.rows) {
                if (!IsInjectedRow(r) || !r.placed) continue;
                if (finalOf.count(r.newId))
                    return Fail("map_collision", "the injected record " + Hex6(r.oldId) + " would become " + Hex6(r.newId) + ", which record " +
                                                     Hex6(finalOf[r.newId]) + " holds");
            }
            for (const auto& r : m.rows)
                if (!IsInjectedRow(r) && renum.count(r.oldId) && !own.count(r.oldId)) ++absent;
            if (absent) Warn(std::to_string(absent) + " renumbered ID(s) in the map are not records of this plugin");
            // Complete the rows: type and editor ID from the plugin; records the map leaves out keep their IDs.
            std::map<uint32_t, std::pair<std::string, std::string>> facts;
            for (const Node* r : records)
                if (!SigIs(r->sig(), "TES4") && r->formId() >> 24 >= self) facts.emplace(r->formId() & 0xFFFFFF, std::make_pair(SigText(r->sig()), EditorIdOf(*r)));
            std::set<uint32_t> inMap;
            for (auto& r : m.rows) {
                inMap.insert(r.oldId);
                auto f = facts.find(r.oldId);
                if (f == facts.end()) continue;
                if (r.type.empty()) r.type = f->second.first;
                if (r.editorId.empty()) r.editorId = f->second.second;
            }
            for (const auto& [o, f] : facts) {
                if (inMap.count(o)) continue;
                MapRow r;
                r.oldId = r.newId = o;
                r.type = f.first;
                r.editorId = f.second;
                r.how = "unchanged";
                m.rows.push_back(std::move(r));
            }
            std::sort(m.rows.begin(), m.rows.end(), [](const MapRow& a, const MapRow& b) { return a.oldId < b.oldId; });
        }

        // A dependent: its records with the target's index (see ClassifyTargetRecords). Injected records are never
        // kept silently, and a plugin made for a compacted copy of the target is never "updated" a second time:
        // both are refused, always (left as they were; --dependents reports them and updates the rest).
        bool updatedCopy = false;
        if (!applied->asTarget) {
            updatedCopy = IsUpdatedCopy(doc.path(), doc.name(), m);
            TargetRecordUse use = ClassifyTargetRecords(doc.root(), t, m, updatedCopy);
            auto describe = [&](const std::vector<InjectedRecord>& list) {
                std::vector<std::string> out;
                for (const auto& r : list) out.push_back(r.type + " " + target + ":" + Hex6(r.objectId) + (r.editorId.empty() ? "" : " " + r.editorId));
                return out;
            };
            if (!use.injected.empty()) {
                res.possibleMisses = describe(use.injected);
                // An injected record on an ID the map gives one of the target's records: both are named.
                std::map<uint32_t, const MapRow*> rowAtNew;
                for (const auto& r : m.rows)
                    if (r.placed && r.newId != r.oldId) rowAtNew[r.newId] = &r;
                std::string firstClash;
                for (size_t i = 0; i < use.injected.size(); ++i) {
                    auto it = rowAtNew.find(use.injected[i].objectId);
                    if (it == rowAtNew.end()) continue;
                    const MapRow& row = *it->second;
                    std::string other = (row.type.empty() ? std::string("record") : row.type) + (row.editorId.empty() ? "" : " " + row.editorId) + " " +
                                        Hex6(row.oldId) + " -> " + Hex6(row.newId);
                    res.possibleMisses[i] += " (the map gives this ID to " + target + "'s " + other + ")";
                    if (firstClash.empty()) firstClash = "; first: " + res.possibleMisses[i];
                }
                return Fail("injected_records",
                            doc.name() + " injects " + std::to_string(use.injected.size()) + " record(s) into " + target +
                                " (records with its index that are none of its records in the map" +
                                (use.injectedAtNewIds ? ", " + std::to_string(use.injectedAtNewIds) + " of them on IDs the map gives other records" + firstClash
                                                      : std::string()) +
                                "): an anomalous patch, most likely out of date for this version of " + target +
                                ", and it should be replaced. It is left as it was; its injected IDs are never kept against the new map. Listed in possibleMisses.");
            }
            if (!use.compactedCopy.empty()) {
                res.possibleMisses = describe(use.compactedCopy);
                return Fail("made_for_compacted_copy",
                            doc.name() + " was made for a compacted copy of " + target + ": its " + std::to_string(use.compactedCopy.size()) + " record(s) with " +
                                target + "'s index sit at IDs that are only new IDs of the map, each with the type and editor ID of the map's record there "
                                "(overrides of the compacted records, not injections). It goes with a compacted " + target +
                                " numbered like this map and needs no update; the copy the map was made from does not fit it. Left as it was; listed in possibleMisses.");
            }
        }

        // A dependent against the map: the copy the map lists as updated is left alone.
        if (updatedCopy) {
            Changed(doc.name(), "unchanged", "apply-map", "", "already updated (CRC32 matches the map's updated copy)");
            return true;
        }

        // What points at the target (dependent): for the document's mini-map, and every ID checked against the map.
        if (!applied->asTarget) {
            std::mutex mu;
            std::set<uint32_t> used;
            ByteMap probe = [&](uint32_t v) {
                if (v != 0 && v >> 24 == t) {
                    std::lock_guard<std::mutex> lock(mu);
                    used.insert(v & 0xFFFFFF);
                }
                return v;
            };
            RemapStats probeStats;
            RemapTree(probe, {}, self, &probeStats);
            applied->usesRecords = used.size();
            for (uint32_t u : used) {
                auto it = renum.find(u);
                if (it != renum.end()) applied->used.push_back({u, it->second});
            }
            // References to IDs that are no old ID of the map (records are checked above): a new ID of the map is a
            // record of the compacted copy only, so the plugin was made for that copy (or another version); an ID
            // inside the range of new IDs will be some other record's (or nothing) once renumbered. Both refused.
            // Outside that range: a record this version of the target doesn't have; a warning.
            std::set<uint32_t> oldIds;
            uint32_t lo = UINT32_MAX, hi = 0;
            for (const auto& r : m.rows) {
                oldIds.insert(r.oldId);
                if (r.placed && r.newId != r.oldId) {
                    lo = std::min(lo, r.newId);
                    hi = std::max(hi, r.newId);
                }
            }
            std::vector<std::string> atNew, inRange, outside;
            for (uint32_t u : used) {
                if (oldIds.count(u)) continue;
                std::string ref = target + ":" + Hex6(u);
                if (newIds.count(u)) atNew.push_back(ref);
                else if (u >= lo && u <= hi) inRange.push_back(ref);
                else outside.push_back(ref);
            }
            auto some = [](const std::vector<std::string>& v) {
                std::string s;
                for (size_t i = 0; i < v.size() && i < 20; ++i) s += (i ? ", " : "") + v[i];
                return v.size() > 20 ? s + ", ..." : s;
            };
            if (!atNew.empty()) {
                res.possibleMisses = atNew;
                return Fail("new_id_references", doc.name() + " points at " + std::to_string(atNew.size()) + " ID(s) of " + target +
                                                     " that are no records of the copy the map was made from but new IDs the map gives other records: it "
                                                     "was made for a compacted copy of " + target + " or another version of it. Left as it was; listed in possibleMisses.");
            }
            if (!inRange.empty()) {
                res.possibleMisses = inRange;
                return Fail("dangling_references", doc.name() + " points at " + std::to_string(inRange.size()) + " ID(s) of " + target +
                                                       " that are none of its records in the map, inside the range of new IDs (" + Hex6(lo) + "-" + Hex6(hi) +
                                                       "): renumbered, they would name whatever record the map puts there. A plugin for another version of " +
                                                       target + "; left as it was; listed in possibleMisses.");
            }
            if (!outside.empty()) {
                Warn(std::to_string(outside.size()) + " reference(s) to IDs of " + target + " that are none of its records in the map (a record this version of " +
                     target + " doesn't have): left as they are: " + some(outside));
            }
            // Overrides of renumbered NPC_ and INFO records: FaceGen and voice files this plugin's mod may ship for them
            // are named by the old IDs.
            std::vector<MapRow> overridden;
            std::set<uint32_t> seenOverride;
            for (const Node* r : records) {
                if (SigIs(r->sig(), "TES4") || r->formId() >> 24 != t) continue;
                auto it = renum.find(r->formId() & 0xFFFFFF);
                std::string type = SigText(r->sig());
                if (it == renum.end() || (type != "NPC_" && type != "INFO") || !seenOverride.insert(it->first).second) continue;
                MapRow row;
                row.oldId = it->first;
                row.newId = it->second;
                row.type = type;
                overridden.push_back(std::move(row));
            }
            auto files = FilesNamedByIds(target, overridden);
            if (!files.empty()) {
                for (const auto& f : files) res.filesToRename.push_back(f.oldPath + " -> " + f.newPath);
                Warn(std::to_string(overridden.size()) + " override(s) of renumbered NPC_/INFO records of " + target +
                     ": FaceGen or voice files this plugin's mod ships for them are named by the old IDs; rename them (skqeedit does not). Listed in files_to_rename.");
            }
        }

        if (renum.empty() || (!applied->asTarget && applied->used.empty())) {
            Changed(doc.name(), "unchanged", "apply-map", "", applied->asTarget ? "the map renumbers nothing" : "uses none of the renumbered records");
            res.mapApplied = applied;
            return true;
        }
        if (!applied->asTarget && !CheckUsersTarget(op, m, target, forceIdentity)) return false;
        const bool isTarget = applied->asTarget;
        ByteMap map = [&renum, t, self, isTarget](uint32_t v) {
            uint32_t h = v >> 24;
            if (!(h == t || (isTarget && h > self))) return v;
            auto it = renum.find(v & 0xFFFFFF);
            return it == renum.end() ? v : (t << 24 | it->second);
        };
        std::vector<uint32_t> oldIds;
        oldIds.reserve(renum.size());
        for (const auto& [o, n] : renum) oldIds.push_back(o);
        std::sort(oldIds.begin(), oldIds.end());
        RemapStats stats;
        NodePtr root = RemapTree(map, oldIds, t, &stats);
        if (!stats.possible.empty()) {
            res.possibleMisses = stats.possible;
            if (!forcePossible) {
                return Fail("possible_formids", std::to_string(stats.possible.size()) +
                                                    " value(s) hold the ID of a renumbered record where the catalog does not mark a FormID, so they would keep "
                                                    "the old ID. Either that field signature does not belong in that record, or the catalog is missing a "
                                                    "FormID there: both need looking into (report it). Listed in possibleMisses; force-possible keeps them as they are.");
            }
            Warn(std::to_string(stats.possible.size()) + " possible FormIDs left as they were");
        }
        doc.SetRoot(root);
        {
            // Interior cells that took new IDs move to the block and sub-block of those IDs (the group count changes).
            std::set<uint32_t> movedTo;
            for (const auto& [o, n] : renum) movedTo.insert(n);
            if (MoveRenumberedInteriorCells(t, movedTo) && !RefreshHedr()) return false;
        }
        e.LoadHeaderFacts();
        // ONAM is kept sorted: renumbered IDs of one master can change places.
        if (HasOnam()) {
            if (!EditTes4([&](OwnedBody& b) {
                    size_t i = FindSub(b, "ONAM");
                    std::vector<uint32_t> ids;
                    for (size_t k = 0; k + 4 <= b.subs[i].size; k += 4) ids.push_back(U32(b.subs[i].data + k));
                    if (std::is_sorted(ids.begin(), ids.end())) return true;
                    std::sort(ids.begin(), ids.end());
                    Bytes raw(ids.size() * 4);
                    for (size_t k = 0; k < ids.size(); ++k) PutU32(raw.data() + k * 4, ids[k]);
                    b.Replace(i, std::move(raw));
                    return true;
                })) {
                return false;
            }
        }
        // The target: HEDR's next object ID follows the last ID the map gave out, and is never below 0x800 (as
        // compaction tools set it); here it also steps past an ID a record already holds.
        if (isTarget) {
            uint32_t top = 0;
            for (const auto& r : m.rows)
                if (r.placed && r.newId != r.oldId && !IsInjectedRow(r)) top = std::max(top, r.newId);
            uint32_t next = std::max<uint32_t>(top + 1, 0x800);
            if (next > 0xFFFFFF) next = 0x800;  // past the last object ID (a renumbering up to 0xFFFFFF): from 0x800 again
            std::vector<uint32_t> own = SelfObjectIds();
            while (std::binary_search(own.begin(), own.end(), next)) ++next;
            uint32_t before = NextObjectId();
            if (next != before) {
                if (!RefreshHedr(next)) return false;
                Changed(doc.name(), "apply-map", "HEDR next object ID", Hex6(before), Hex6(next));
            }
            m.nextObjectId = next;
            // Accepted injections hold IDs counting down from 0xFFF; the plugin's own new records count up toward them.
            if (uint32_t lowest = LowestInjectedId(m.rows)) {
                uint32_t room = lowest > next ? lowest - next : 0;
                Warn(std::to_string(room) + " object ID(s) remain between the next object ID " + Hex6(next) + " and the accepted injections at " + Hex6(lowest) +
                     ": after that many new records, the plugin's own new records take IDs the injected records hold");
            }
            // Files named by the old IDs (FaceGen, voice) or holding them (seq): listed, never renamed here.
            auto files = FilesNamedByIds(doc.name(), m.rows);
            if (!files.empty()) {
                size_t npc = 0, info = 0;
                bool seq = false;
                for (const auto& f : files) {
                    npc += f.type == "NPC_";
                    info += f.type == "INFO";
                    seq = seq || f.type == "QUST";
                    res.filesToRename.push_back(f.oldPath + " -> " + (f.newPath.empty() ? "(regenerate: it lists quests by FormID)" : f.newPath));
                }
                Warn(std::to_string(npc / 2) + " NPC_ (FaceGen), " + std::to_string(info) + " INFO (voice files)" + (seq ? " and QUST (the seq file)" : "") +
                     " renumbered: files named by the old IDs must be renamed" + (seq ? " and the seq file regenerated" : "") +
                     "; skqeedit does not. Listed in files_to_rename and the map document.");
            }
        }
        size_t n = isTarget ? renum.size() : applied->used.size();
        Changed(doc.name(), "apply-map", target, "", std::to_string(n) + (isTarget ? " record(s) renumbered" : " renumbered record(s) of " + target + " now pointed at by their new IDs"));
        res.mapApplied = applied;
        return true;
    }

    // A child group of `parent` by type and label; a missing one is made where ascending label order puts it among
    // its siblings of that type.
    Path SortedChildGroup(const Path& parent, uint32_t type, uint32_t label) {
        const Node& p = *doc.At(parent);
        size_t at = p.children.size();
        for (uint32_t i = 0; i < p.children.size(); ++i) {
            const Node& c = *p.children[i];
            if (!c.isGroup || c.groupType() != type) continue;
            if (c.groupLabel() == label) {
                Path out = parent;
                out.push_back(i);
                return out;
            }
            if (c.groupLabel() > label && at == p.children.size()) at = i;
        }
        return ChildGroup(parent, type, label, at);
    }

    // An interior cell lives in the block (object ID mod 10) and sub-block ((object ID / 10) mod 10) of its own
    // object ID. After a renumbering, every interior CELL of file index `t` whose object ID is one of `newIds` and
    // that sits in another block or sub-block moves to its own, its child group (references, navmeshes) with it.
    // Blocks and sub-blocks are made in ascending order; ones left empty are removed. This covers the renumbered
    // plugin's own cells and a dependent's overrides of them. The number of cells moved.
    size_t MoveRenumberedInteriorCells(uint32_t t, const std::set<uint32_t>& newIds) {
        const Node& root = doc.root();
        uint32_t top = UINT32_MAX;
        for (uint32_t i = 1; i < root.children.size(); ++i) {
            const Node& c = *root.children[i];
            if (c.isGroup && c.groupType() == 0 && c.groupLabel() == SigLabel(Sig{'C', 'E', 'L', 'L'})) top = i;
        }
        if (top == UINT32_MAX) return 0;
        struct Moving {
            Path cell;  // where it is now
            bool kids = false;
            NodePtr cellPtr, kidsPtr;
        };
        std::vector<Moving> moving;
        const Node& cellTop = *root.children[top];
        for (uint32_t b = 0; b < cellTop.children.size(); ++b) {
            const Node& block = *cellTop.children[b];
            if (!block.isGroup || block.groupType() != 2) continue;
            for (uint32_t s = 0; s < block.children.size(); ++s) {
                const Node& sub = *block.children[s];
                if (!sub.isGroup || sub.groupType() != 3) continue;
                for (uint32_t i = 0; i < sub.children.size(); ++i) {
                    const Node& c = *sub.children[i];
                    if (c.isGroup || !SigIs(c.sig(), "CELL") || c.formId() >> 24 != t) continue;
                    const uint32_t id = c.formId() & 0xFFFFFF;
                    if (!newIds.count(id) || (block.groupLabel() == id % 10 && sub.groupLabel() == (id / 10) % 10)) continue;
                    Moving m;
                    m.cell = Path{top, b, s, i};
                    m.cellPtr = sub.children[i];
                    if (i + 1 < sub.children.size() && sub.children[i + 1]->isGroup && sub.children[i + 1]->groupType() == 6 &&
                        sub.children[i + 1]->groupLabel() == c.formId()) {
                        m.kids = true;
                        m.kidsPtr = sub.children[i + 1];
                    }
                    moving.push_back(std::move(m));
                }
            }
        }
        if (moving.empty()) return 0;
        // Out, last first so the paths of the others stay valid; then the groups left empty.
        for (auto it = moving.rbegin(); it != moving.rend(); ++it) {
            if (it->kids) {
                Path k = it->cell;
                ++k.back();
                doc.SetRoot(doc.Replaced(k, nullptr));
            }
            doc.SetRoot(doc.Replaced(it->cell, nullptr));
        }
        {
            const NodePtr ct = doc.root().children[top];  // held: SetRoot below drops the tree it belongs to
            for (uint32_t b = static_cast<uint32_t>(ct->children.size()); b-- > 0;) {
                const NodePtr block = ct->children[b];
                if (!block->isGroup || block->groupType() != 2) continue;
                for (uint32_t s = static_cast<uint32_t>(block->children.size()); s-- > 0;)
                    if (block->children[s]->isGroup && block->children[s]->children.empty()) doc.SetRoot(doc.Replaced(Path{top, b, s}, nullptr));
                if (doc.root().children[top]->children[b]->children.empty()) doc.SetRoot(doc.Replaced(Path{top, b}, nullptr));
            }
        }
        // In, lowest FormID first: each before the first cell of its sub-block with a higher FormID.
        std::sort(moving.begin(), moving.end(), [](const Moving& a, const Moving& b) { return a.cellPtr->formId() < b.cellPtr->formId(); });
        for (const auto& m : moving) {
            const uint32_t form = m.cellPtr->formId();
            const uint32_t id = form & 0xFFFFFF;
            Path block = SortedChildGroup(Path{top}, 2, id % 10);
            Path sub = SortedChildGroup(block, 3, (id / 10) % 10);
            const Node& g = *doc.At(sub);
            size_t at = g.children.size();
            for (size_t i = 0; i < g.children.size(); ++i) {
                const Node& c = *g.children[i];
                if (!c.isGroup && c.formId() > form) {
                    at = i;
                    break;
                }
            }
            doc.SetRoot(doc.Inserted(sub, at, m.cellPtr));
            if (m.kids) doc.SetRoot(doc.Inserted(sub, at + 1, m.kidsPtr));
            Changed(FormKey(form), "apply-map", "cell block", "",
                    "block " + std::to_string(id % 10) + ", sub-block " + std::to_string((id / 10) % 10));
        }
        return moving.size();
    }

    // compact-light: this plugin's own records renumbered into the light range, as a FormID map that apply-map's
    // work then applies (and that the tool writes as the map document). The range is 0x001-0xFFF with HEDR 1.71
    // and at least one master, else 0x800-0xFFF (1.70 and older; and a plugin without masters, whose stored IDs
    // below 0x800 would read as the engine's hard-coded forms of index 00). Records already in the range keep their
    // IDs; the rest, in old-ID order, take the lowest free IDs from the bottom of the range upward. "reserve" names
    // IDs not to give out (with --dependents: IDs that patches inject into this plugin, which the patches still use).
    // The ESL flag is not set here (set-header does that).
    // An op's "reserve": object IDs (hex text or numbers) not to give out.
    bool ReserveOf(const Value& op, std::set<uint32_t>* reserved) {
        const Value* rv = op.Find("reserve");
        if (!rv) return true;
        if (rv->kind() != Value::Kind::List) return Fail("bad_op", "reserve is a list of object IDs");
        for (const Value& x : rv->Items()) {
            uint32_t id = 0;
            if (x.IsString()) {
                if (!ParseHexId(x.AsString(), &id)) return Fail("bad_op", "reserve: not a hex object ID: " + x.AsString());
            } else if (x.kind() == Value::Kind::Int) {
                id = static_cast<uint32_t>(x.AsInt());
            } else {
                return Fail("bad_op", "reserve is a list of object IDs");
            }
            reserved->insert(id & 0xFFFFFF);
        }
        return true;
    }

    // renumber: this plugin's own records renumbered to IDs from start up. N = the records it renumbers plus the
    // reserved IDs (IDs other plugins inject into it). With HEDR 1.70 or no masters, records below 0x800 are left
    // alone and not counted, and start is at least 0x800; with HEDR 1.71 and a master every record counts. Records
    // already at start through start + N keep their IDs; the rest, lowest old ID first, take the free IDs (neither
    // kept nor reserved) from start upward. start + N - 1 must not pass 0xFFFFFF, or 0xFFF in a light plugin. Applied
    // as apply-map does; the map's rows say "skqeedit renumber" (a map that may go past 0xFFF).
    bool OpRenumber(const Value& op) {
        const bool forceIdentity = BoolOr(op, "force-identity", false) || BoolOr(op, "force", false);
        const bool forcePossible = BoolOr(op, "force-possible", false);
        const uint32_t self = SelfIndex();
        const uint32_t floor = (e.version_ >= 1.705f && self > 0) ? 0x000 : 0x800;
        uint32_t start = 0;
        const Value* sv = op.Find("start");
        if (!sv || !sv->IsString() || !ParseHexId(sv->AsString(), &start)) return Fail("bad_op", "renumber needs start, the first new object ID (hex, e.g. \"000800\")");
        if (start == 0) return Fail("bad_op", "start 000000: object ID 0 is no record (a null FormID)");
        if (start < floor)
            return Fail("bad_op", "start " + Hex6(start) + " is below 0x800, which this plugin can't hold (HEDR 1.70" + std::string(self ? "" : ", or no masters") +
                                      "; HEDR 1.71 with a master allows 0x001 up)");
        std::set<uint32_t> reserved;
        if (!ReserveOf(op, &reserved)) return false;
        std::map<uint32_t, std::pair<std::string, std::string>> own;  // object ID -> type, editor ID
        std::function<void(const Node&)> walk = [&](const Node& n) {
            for (const auto& c : n.children) {
                if (c->isGroup) {
                    walk(*c);
                    continue;
                }
                if (SigIs(c->sig(), "TES4") || c->formId() >> 24 < self) continue;
                own.emplace(c->formId() & 0xFFFFFF, std::make_pair(SigText(c->sig()), EditorIdOf(*c)));
            }
        };
        walk(doc.root());
        size_t considered = 0;
        for (const auto& [id, f] : own)
            if (id >= floor) ++considered;
        const uint64_t n = considered + reserved.size();
        if (n == 0) return Fail("nothing_to_renumber", doc.name() + " has no records of its own to renumber" + (floor ? " at 0x800 or above" : ""));
        const uint64_t last = start + n - 1;
        const uint32_t ceiling = IsLightSelf() ? 0xFFF : 0xFFFFFF;
        if (last > ceiling) {
            return Fail("too_many_records", std::to_string(considered) + " record(s)" + (reserved.empty() ? "" : " and " + std::to_string(reserved.size()) + " reserved ID(s)") +
                                                " don't fit between " + Hex6(start) + " and " + Hex6(ceiling) + (ceiling == 0xFFF ? " (a light plugin)" : ""));
        }
        // A record already at an ID from start through start + N stays (N + 1 IDs: one more than the records need, so a
        // record just past them is not moved for nothing); the moved ones take the free IDs from start up.
        const uint64_t keepEnd = start + n;
        auto inWindow = [&](uint32_t id) { return id >= start && id <= keepEnd; };
        std::set<uint32_t> taken = reserved;
        for (const auto& [id, f] : own)
            if (id >= floor && inWindow(id)) taken.insert(id);
        for (uint32_t id : reserved)
            if (own.count(id) && own.find(id)->first >= floor)
                return Fail("reserved_id", "record " + Hex6(id) + " (" + own.find(id)->second.first + ") holds an ID that is reserved: another plugin injects a record with it");
        auto applied = std::make_shared<MapApplied>();
        MapDocument& m = applied->source;
        m.plugin = doc.name();
        m.mapSource = "skqeedit renumber";
        uint32_t next = start;
        size_t moved = 0;
        for (const auto& [id, f] : own) {
            MapRow r;
            r.oldId = r.newId = id;
            r.type = f.first;
            r.editorId = f.second;
            if (id < floor || inWindow(id)) {
                r.how = "unchanged";
            } else {
                while (next <= ceiling && taken.count(next)) ++next;
                if (next > ceiling) return Fail("too_many_records", "no free ID left for record " + Hex6(id) + " up to " + Hex6(ceiling));
                r.newId = next++;
                r.how = "skqeedit renumber";
                ++moved;
            }
            m.rows.push_back(std::move(r));
        }
        if (!ApplyMapDocument(op, applied, doc.name(), forceIdentity, forcePossible)) return false;
        Changed(doc.name(), "renumber", "window", "", Hex6(start) + "-" + Hex6(static_cast<uint32_t>(last)) + ", " + std::to_string(moved) + " of " +
                                                          std::to_string(own.size()) + " record(s) renumbered");
        return true;
    }

    bool OpCompactLight(const Value& op) {
        const bool forceIdentity = BoolOr(op, "force-identity", false) || BoolOr(op, "force", false);
        const bool forcePossible = BoolOr(op, "force-possible", false);
        const uint32_t self = SelfIndex();
        const uint32_t lo = (e.version_ >= 1.705f && self > 0) ? 0x001 : 0x800;
        std::set<uint32_t> reserved;
        if (const Value* rv = op.Find("reserve")) {
            if (rv->kind() != Value::Kind::List) return Fail("bad_op", "reserve is a list of object IDs");
            for (const Value& x : rv->Items()) {
                uint32_t id = 0;
                if (x.IsString()) {
                    const std::string& t = x.AsString();
                    char* end = nullptr;
                    unsigned long v = strtoul(t.c_str(), &end, 16);
                    if (t.empty() || *end) return Fail("bad_op", "reserve: not a hex object ID: " + t);
                    id = static_cast<uint32_t>(v);
                } else if (x.kind() == Value::Kind::Int) {
                    id = static_cast<uint32_t>(x.AsInt());
                } else {
                    return Fail("bad_op", "reserve is a list of object IDs");
                }
                reserved.insert(id & 0xFFFFFF);
            }
        }
        // The plugin's own records (TES4 aside), one row per object ID.
        std::map<uint32_t, std::pair<std::string, std::string>> own;  // object ID -> type, editor ID
        std::function<void(const Node&)> walk = [&](const Node& n) {
            for (const auto& c : n.children) {
                if (c->isGroup) {
                    walk(*c);
                    continue;
                }
                if (SigIs(c->sig(), "TES4") || c->formId() >> 24 < self) continue;
                own.emplace(c->formId() & 0xFFFFFF, std::make_pair(SigText(c->sig()), EditorIdOf(*c)));
            }
        };
        walk(doc.root());
        std::set<uint32_t> taken = reserved;
        for (const auto& [id, f] : own)
            if (id >= lo && id <= 0xFFF) taken.insert(id);
        auto applied = std::make_shared<MapApplied>();
        MapDocument& m = applied->source;
        m.plugin = doc.name();
        m.mapSource = "skqeedit compact-light";
        uint32_t next = lo;
        size_t moved = 0, navm = 0;
        for (const auto& [id, f] : own) {
            MapRow r;
            r.oldId = r.newId = id;
            r.type = f.first;
            r.editorId = f.second;
            if (id >= lo && id <= 0xFFF) {
                if (reserved.count(id)) {
                    return Fail("reserved_id", "record " + Hex6(id) + " (" + f.first + ") holds an ID that is reserved: another plugin injects a record with it");
                }
                r.how = "unchanged";
            } else {
                while (next <= 0xFFF && taken.count(next)) ++next;
                if (next > 0xFFF) {
                    size_t outside = 0;
                    for (const auto& o : own)
                        if (o.first < lo || o.first > 0xFFF) ++outside;
                    return Fail("too_many_records", std::to_string(own.size()) + " records (" + std::to_string(outside) +
                                                        " outside the range) don't fit in " + Hex6(lo) + "-000FFF" +
                                                        (reserved.empty() ? "" : " with " + std::to_string(reserved.size()) + " reserved ID(s)") +
                                                        (lo == 0x800 && self > 0 ? " (HEDR 1.71 would add 0x001-0x7FF)" : ""));
                }
                r.newId = next++;
                r.how = "skqeedit compact-light";
                ++moved;
                if (f.first == "NAVM") ++navm;
            }
            m.rows.push_back(std::move(r));
        }
        if (navm) {
            std::function<bool(const Node&)> anyNavi = [&](const Node& n) {
                for (const auto& c : n.children)
                    if (c->isGroup ? anyNavi(*c) : SigIs(c->sig(), "NAVI")) return true;
                return false;
            };
            if (anyNavi(doc.root())) {
                Warn(std::to_string(navm) + " navmesh(es) renumbered: NAVI.NVMI entries keep their order (no longer sorted by navmesh FormID); "
                     "whether the CK or the game needs them sorted is not yet checked");
            }
        }
        if (!ApplyMapDocument(op, applied, doc.name(), forceIdentity, forcePossible)) return false;
        Changed(doc.name(), "compact-light", "range", "", Hex6(lo) + "-000FFF, " + std::to_string(moved) + " of " + std::to_string(own.size()) + " record(s) renumbered");
        return true;
    }

    bool Dispatch(const Value& op) {
        if (op.kind() != Value::Kind::Map) return Fail("bad_op", "an op is a JSON object");
        const std::string& name = StrOr(op, "op", "");
        if (!DamageGate(op, name)) return false;
        if (name == "localize") return OpLocalize(op);
        if (name == "delocalize") return OpDelocalize(op);
        if (name == "set") return OpSet(op);
        if (name == "add-sub") return OpAddSub(op);
        if (name == "remove-sub") return OpRemoveSub(op);
        if (name == "add-item") return OpFormList(op, true);
        if (name == "remove-item") return OpFormList(op, false);
        if (name == "add-record") return OpAddRecord(op);
        if (name == "copy-as-override") return OpCopy(op);
        if (name == "delete-record") return OpDelete(op);
        if (name == "add-master") return OpAddMaster(op);
        if (name == "clean-masters") return OpCleanMasters(op);
        if (name == "sort-masters") return OpSortMasters(op);
        if (name == "set-flags") return OpSetFlags(op);
        if (name == "set-form-version") return OpSetFormVersion(op);
        if (name == "set-header") return OpSetHeader(op);
        if (name == "apply-map") return OpApplyMap(op);
        if (name == "compact-light") return OpCompactLight(op);
        if (name == "renumber") return OpRenumber(op);
        return Fail("unknown_op", "no op named " + name);
    }
};

Editor::Editor(Document* doc, const EditData* data) : doc_(doc), data_(data), original_(doc->rootPtr()) { LoadHeaderFacts(); }

void Editor::SetLoadOrder(const std::vector<std::string>& names) {
    loadRank_.clear();
    if (names.empty()) return;
    // The base masters always load first, in this order, whether the list names them or not.
    static const char* const kBase[] = {"skyrim.esm", "update.esm", "dawnguard.esm", "hearthfires.esm", "dragonborn.esm"};
    int next = 0;
    for (const char* b : kBase) loadRank_[b] = next++;
    for (const auto& n : names) {
        std::string low = Lower(n);
        if (loadRank_.find(low) == loadRank_.end()) loadRank_[low] = next++;
    }
}

bool ReadLoadOrder(const std::wstring& path, std::vector<std::string>* names, std::string* error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        if (error) *error = "cannot read the load order file";
        return false;
    }
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (text.size() >= 3 && static_cast<uint8_t>(text[0]) == 0xEF && static_cast<uint8_t>(text[1]) == 0xBB && static_cast<uint8_t>(text[2]) == 0xBF) text.erase(0, 3);
    std::istringstream lines(text);
    std::string line;
    while (std::getline(lines, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
        size_t s = line.find_first_not_of(" \t");
        if (s == std::string::npos || line[s] == '#') continue;
        line.erase(0, s);
        if (line[0] == '*') line.erase(0, 1);
        if (!line.empty()) names->push_back(line);
    }
    return true;
}

std::vector<std::string> MastersOfDocument(const Document& d) { return Editor::Impl::MastersOf(d); }

std::vector<InjectedRecord> InjectedRecordsOf(const Document& d, const std::string& target, const MapDocument& m) {
    auto masters = Editor::Impl::MastersOf(d);
    uint32_t t = UINT32_MAX;
    for (size_t i = 0; i < masters.size(); ++i)
        if (Lower(masters[i]) == Lower(target)) t = static_cast<uint32_t>(i);
    if (t == UINT32_MAX) return {};
    return Editor::Impl::ClassifyTargetRecords(d.root(), t, m, Editor::Impl::IsUpdatedCopy(d.path(), d.name(), m)).injected;
}

void Editor::LoadHeaderFacts() {
    masters_ = Impl::MastersOf(*doc_);
    localized_ = (doc_->tes4()->flags() & 0x80) != 0;
    version_ = 0;
    Bytes scratch;
    const uint8_t* body;
    size_t size;
    if (Document::PlainBody(*doc_->tes4(), &scratch, &body, &size)) {
        ParsedBody p = ParseBody(body, size);
        for (const SubView& s : p.subs) {
            if (SigIs(s.sig, "HEDR") && s.size >= 4) {
                std::memcpy(&version_, s.data, 4);
                break;
            }
        }
    }
}

OpResult Editor::Apply(const Value& op) {
    NodePtr before = doc_->rootPtr();
    StringsState stringsBefore = strings_;
    Impl impl(*this);
    bool ok = false;
    try {
        ok = impl.Dispatch(op);
    } catch (const std::exception& ex) {
        impl.Fail("internal", ex.what());
    }
    impl.res.ok = ok;
    if (!ok) {
        doc_->SetRoot(before);  // nothing happened
        strings_ = stringsBefore;
        LoadHeaderFacts();
        impl.res.changes.clear();
        return impl.res;
    }
    if (doc_->rootPtr() != before || !impl.writable_.empty()) {
        undo_.push_back({before, stringsBefore});
        redo_.clear();
    }
    return impl.res;
}

bool Editor::Undo() {
    if (undo_.empty()) return false;
    redo_.push_back({doc_->rootPtr(), strings_});
    doc_->SetRoot(undo_.back().root);
    strings_ = undo_.back().strings;
    undo_.pop_back();
    LoadHeaderFacts();
    return true;
}

bool Editor::Redo() {
    if (redo_.empty()) return false;
    undo_.push_back({doc_->rootPtr(), strings_});
    doc_->SetRoot(redo_.back().root);
    strings_ = redo_.back().strings;
    redo_.pop_back();
    LoadHeaderFacts();
    return true;
}

bool Editor::Dirty() const {
    if (doc_->rootPtr() != original_) return true;
    for (const auto& [lang, t] : strings_) {
        if (!t->changed) continue;
        auto it = savedStrings_.find(lang);
        if (it == savedStrings_.end() || it->second != t) return true;
    }
    return false;
}

OpResult Editor::Describe(const std::string& form, std::string* json) {
    Impl impl(*this);
    Path path;
    uint32_t stored = 0;
    bool isHeader = form == "TES4";
    Value none = Value::Map();
    if (isHeader) path = Path{0};
    else if (!impl.FindUnique(form, none, &path, &stored)) return impl.res;
    const Node& node = *doc_->At(path);
    OwnedBody b;
    if (!impl.LoadBody(node, &b)) return impl.res;
    std::string rt = SigText(node.sig());
    auto traces = TraceSubs(rt, node.formVersion(), localized_, b.subs, *data_->catalog);
    Value subs = Value::List();
    for (size_t i = 0; i < b.subs.size(); ++i) {
        Value s = Value::Map();
        s.Set("sig", Value::Str(SigText(b.subs[i].sig)));
        s.Set("size", Value::Int(static_cast<int64_t>(b.subs[i].size)));
        {
            static const char kHex[] = "0123456789ABCDEF";
            std::string hex;
            hex.reserve(b.subs[i].size * 2);
            for (size_t k = 0; k < b.subs[i].size; ++k) {
                hex.push_back(kHex[b.subs[i].data[k] >> 4]);
                hex.push_back(kHex[b.subs[i].data[k] & 15]);
            }
            s.Set("hex", Value::Str(hex));  // the exact bytes, for "raw" in add-sub
        }
        if (!traces[i].hasPattern) s.Set("pattern", Value::Bool(false));
        else if (!traces[i].decoded) s.Set("error", Value::Str(traces[i].failure));
        Value leaves = Value::List();
        for (const TraceLeaf& l : traces[i].leaves) {
            Value lv = Value::Map();
            lv.Set("path", Value::Str(l.path));
            lv.Set("offset", Value::Int(static_cast<int64_t>(l.offset)));
            lv.Set("size", Value::Int(static_cast<int64_t>(l.size)));
            lv.Set("value", l.value);
            if (l.bound) lv.Set("bound", Value::Bool(true));
            if (l.pattern && LeafIsFormId(*l.pattern)) lv.Set("formid", Value::Bool(true));
            if (localized_ && l.pattern && LeafTypeName(*l.pattern) == "lstring" && l.size == 4 && b.subs[i].size == 4) {
                // The text the ID reads in the plugin's english tables.
                int c = StringsClassIndex(data_->catalog->LstringClass(rt, SigText(b.subs[i].sig)));
                const LanguageTables& t = impl.Tables("english");
                uint32_t id = U32(b.subs[i].data);
                if (c >= 0 && id) {
                    auto it = t.raw[c].find(id);
                    if (it != t.raw[c].end() && !t.found[c].conflicts.count(id)) {
                        lv.Set("text", Value::Str(TextToUtf8(reinterpret_cast<const uint8_t*>(it->second.data()), it->second.size())));
                    }
                }
            }
            leaves.Items().push_back(std::move(lv));
        }
        s.Set("values", std::move(leaves));
        subs.Items().push_back(std::move(s));
    }
    Value out = Value::Map();
    out.Set("type", Value::Str(rt));
    char flags[16];
    snprintf(flags, sizeof(flags), "%08X", node.flags());
    out.Set("flags", Value::Str(flags));
    out.Set("form_version", Value::Int(node.formVersion()));
    out.Set("subs", std::move(subs));
    WriteJson(out, json);
    impl.res.ok = true;
    return impl.res;
}

namespace {

std::wstring FullPath(const std::wstring& p) {
    DWORD n = GetFullPathNameW(p.c_str(), 0, nullptr, nullptr);
    std::wstring out(n, L'\0');
    n = GetFullPathNameW(p.c_str(), n, out.data(), nullptr);
    out.resize(n);
    return out;
}

// Where a folder really is, past junctions and symlinks.
std::wstring FinalPath(const std::wstring& p) {
    HANDLE h = CreateFileW(p.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return p;
    wchar_t buf[4096];
    DWORD n = GetFinalPathNameByHandleW(h, buf, 4096, FILE_NAME_NORMALIZED);
    CloseHandle(h);
    if (n == 0 || n >= 4096) return p;
    return std::wstring(buf, n);
}

bool FileIdOf(const std::wstring& p, BY_HANDLE_FILE_INFORMATION* info) {
    HANDLE h = CreateFileW(p.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    BOOL ok = GetFileInformationByHandle(h, info);
    CloseHandle(h);
    return ok != 0;
}

bool InGameData(std::wstring folder) {
    for (auto& c : folder) c = towlower(c);
    for (auto& c : folder)
        if (c == L'/') c = L'\\';
    folder += L"\\";
    return folder.find(L"\\skyrim special edition\\data\\") != std::wstring::npos;
}

}  // namespace

bool CanWriteOutput(const std::wstring& path, bool overwrite, const std::vector<std::wstring>& inputs, std::string* why) {
    std::wstring full = FullPath(path);
    size_t slash = full.find_last_of(L"\\/");
    std::wstring folder = slash == std::wstring::npos ? L"." : full.substr(0, slash);
    // The nearest folder that exists: the output's own, or the one its missing folders would be made in.
    std::wstring existing = folder;
    while (GetFileAttributesW(existing.c_str()) == INVALID_FILE_ATTRIBUTES) {
        size_t up = existing.find_last_of(L"\\/");
        if (up == std::wstring::npos || up < 3) break;
        existing.resize(up);
    }
    if (InGameData(folder) || InGameData(FinalPath(existing))) {
        *why = "never writes into a Skyrim Special Edition\\Data folder";
        return false;
    }
    DWORD attr = GetFileAttributesW(existing.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        *why = "the output folder can't be made (no existing folder above it)";
        return false;
    }
    BY_HANDLE_FILE_INFORMATION out{};
    if (FileIdOf(full, &out)) {
        if (out.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            *why = "the output is a folder";
            return false;
        }
        for (const auto& src : inputs) {
            BY_HANDLE_FILE_INFORMATION in{};
            if (!src.empty() && FileIdOf(src, &in) && in.dwVolumeSerialNumber == out.dwVolumeSerialNumber && in.nFileIndexHigh == out.nFileIndexHigh &&
                in.nFileIndexLow == out.nFileIndexLow) {
                *why = "the output is an input file (or a hard link of it)";
                return false;
            }
        }
        if (!overwrite) {
            *why = "the output exists (overwrite to replace it)";
            return false;
        }
    }
    return true;
}

bool Editor::Save(const std::wstring& path, const SaveOptions& opt, std::string* error) {
    std::wstring full = FullPath(path);
    size_t slash = full.find_last_of(L"\\/");
    std::wstring folder = slash == std::wstring::npos ? L"." : full.substr(0, slash);
    if (InGameData(folder) || InGameData(FinalPath(folder))) {
        *error = "refused: never writes into a Skyrim Special Edition\\Data folder";
        return false;
    }
    BY_HANDLE_FILE_INFORMATION out{};
    if (FileIdOf(full, &out)) {
        if (!opt.overwrite) {
            *error = "refused: the output exists (overwrite to replace it)";
            return false;
        }
    }
    // The file this document maps, or a hard link of it, must not be replaced,
    // whatever overwrite says. Also a source copied from.
    std::vector<std::wstring> inputs{doc_->path()};
    for (const auto& s : sources_) inputs.push_back(s.first);
    if (out.nNumberOfLinks) {
        for (const auto& src : inputs) {
            BY_HANDLE_FILE_INFORMATION in{};
            if (!src.empty() && FileIdOf(src, &in) && in.dwVolumeSerialNumber == out.dwVolumeSerialNumber &&
                in.nFileIndexHigh == out.nFileIndexHigh && in.nFileIndexLow == out.nFileIndexLow) {
                *error = "refused: the output is an input file (or a hard link of it)";
                return false;
            }
        }
    }
    // The string tables an op changed go beside the output, under the same rules.
    struct TableOut {
        std::wstring path;
        Bytes bytes;
    };
    std::vector<TableOut> tables;
    for (const std::wstring& tp : TableOutputs(path)) tables.push_back({tp, {}});
    if (!tables.empty()) {
        std::wstring stringsDir = folder + L"\\Strings";
        // Another plugin of the same base name in the folder reads the same tables.
        std::wstring name = full.substr(slash + 1);
        std::wstring base = name.substr(0, name.find_last_of(L'.'));
        for (const wchar_t* ext : {L".esm", L".esp", L".esl"}) {
            std::wstring sibling = folder + L"\\" + base + ext;
            std::wstring a = sibling, b = full;
            for (auto& ch : a) ch = towlower(ch);
            for (auto& ch : b) ch = towlower(ch);
            if (a != b && GetFileAttributesW(sibling.c_str()) != INVALID_FILE_ATTRIBUTES) {
                *error = "refused: another plugin of the same name (" + doc_->name().substr(0, doc_->name().find_last_of('.')) +
                         " with another extension) is in the output folder and would read these string tables";
                return false;
            }
        }
        size_t k = 0;
        for (const auto& [lang, t] : strings_) {
            if (!t->changed) continue;
            for (int c = 0; c < 3; ++c, ++k) {
                TableOut& o = tables[k];
                // A table no op changed is copied as it was read; a changed one is written whole.
                if (t->found[c].found && t->found[c].damage.empty() && t->raw[c] == t->found[c].raw) o.bytes = t->found[c].bytes;
                else o.bytes = WriteStringFile(c, t->raw[c]);
                BY_HANDLE_FILE_INFORMATION ti{};
                if (FileIdOf(o.path, &ti)) {
                    if (!opt.overwrite) {
                        *error = "refused: a string table exists at the output (overwrite to replace it)";
                        return false;
                    }
                    // Never the tables read, or a hard link of them.
                    for (const auto& [lang2, t2] : strings_) {
                        for (int c2 = 0; c2 < 3; ++c2) {
                            BY_HANDLE_FILE_INFORMATION in{};
                            if (t2->found[c2].found && !t2->found[c2].inBsa && FileIdOf(t2->found[c2].path, &in) &&
                                in.dwVolumeSerialNumber == ti.dwVolumeSerialNumber && in.nFileIndexHigh == ti.nFileIndexHigh &&
                                in.nFileIndexLow == ti.nFileIndexLow) {
                                *error = "refused: a string table at the output is one the plugin was read with (or a hard link of it)";
                                return false;
                            }
                        }
                    }
                }
            }
        }
        if (InGameData(stringsDir) || InGameData(FinalPath(folder))) {
            *error = "refused: never writes into a Skyrim Special Edition\\Data folder";
            return false;
        }
        CreateDirectoryW(stringsDir.c_str(), nullptr);
    }
    Bytes bytes;
    if (!doc_->Serialize(&bytes, {}, error)) return false;
    // It must read back before it replaces anything.
    std::string reread;
    if (!Document::FromMemory(bytes.data(), bytes.size(), doc_->name(), &reread)) {
        *error = "internal: the result does not read back: " + reread;
        return false;
    }
    auto writeTemp = [&](const std::wstring& temp, const Bytes& b) {
        std::ofstream f(temp.c_str(), std::ios::binary | std::ios::trunc);
        if (!f) {
            *error = "cannot create the output file";
            return false;
        }
        f.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
        f.flush();
        if (!f) {
            *error = "write failed";
            return false;
        }
        return true;
    };
    std::wstring temp = full + L".skqeedit.tmp";
    std::vector<std::wstring> temps;
    auto dropTemps = [&] {
        for (const auto& t : temps) DeleteFileW(t.c_str());
    };
    for (const TableOut& t : tables) {
        temps.push_back(t.path + L".skqeedit.tmp");
        if (!writeTemp(temps.back(), t.bytes)) {
            dropTemps();
            return false;
        }
    }
    temps.push_back(temp);
    if (!writeTemp(temp, bytes)) {
        dropTemps();
        return false;
    }
    // Renames, never a write into an old file: a hard link (Vortex) is
    // replaced here rather than written through into Data. The tables first,
    // then the plugin.
    for (size_t i = 0; i < tables.size(); ++i) {
        if (!MoveFileExW(temps[i].c_str(), tables[i].path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            *error = "cannot rename a string table into place (error " + std::to_string(GetLastError()) + ")";
            dropTemps();
            return false;
        }
    }
    if (!MoveFileExW(temp.c_str(), full.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        *error = "cannot rename the output into place (error " + std::to_string(GetLastError()) + ")";
        DeleteFileW(temp.c_str());
        return false;
    }
    original_ = doc_->rootPtr();
    savedStrings_ = strings_;
    return true;
}

std::vector<std::wstring> Editor::TableOutputs(const std::wstring& path) const {
    std::vector<std::wstring> out;
    std::wstring full = FullPath(path);
    size_t slash = full.find_last_of(L"\\/");
    std::wstring folder = slash == std::wstring::npos ? L"." : full.substr(0, slash);
    std::wstring name = slash == std::wstring::npos ? full : full.substr(slash + 1);
    std::wstring base = name.substr(0, name.find_last_of(L'.'));
    for (const auto& [lang, t] : strings_) {
        if (!t->changed) continue;
        for (int c = 0; c < 3; ++c) {
            std::wstring l(lang.begin(), lang.end()), ext;
            for (const char* p = StringsExt(c); *p; ++p) ext.push_back(static_cast<wchar_t>(*p));
            out.push_back(folder + L"\\Strings\\" + base + L"_" + l + L"." + ext);
        }
    }
    return out;
}

namespace {

int TopRankPublic(const Sig& s) { return TopRank(s); }

void CheckPlacement(const Node& parent, const std::vector<const Node*>& stack, uint32_t wrldLabel, SelfCheck* c,
                    const PatternCatalog& cat, bool localized) {
    for (size_t i = 0; i < parent.children.size(); ++i) {
        const Node& n = *parent.children[i];
        auto problem = [&](uint64_t* counter, const std::string& what) {
            ++*counter;
            if (c->firstPlacement.empty()) c->firstPlacement = what;
        };
        if (n.isGroup) {
            uint32_t t = n.groupType();
            // A group owned by a record comes right after it.
            if (t == 1 || t == 6 || t == 7) {
                const Node* before = i ? parent.children[i - 1].get() : nullptr;
                const char* want = t == 1 ? "WRLD" : t == 6 ? "CELL" : "DIAL";
                if (!before || before->isGroup || !SigIs(before->sig(), want) || before->formId() != n.groupLabel()) {
                    problem(&c->orphanGroups, "group type " + std::to_string(t) + " label " + Hex6(n.groupLabel()) + " does not follow its record");
                }
            }
            std::vector<const Node*> next = stack;
            next.push_back(&n);
            CheckPlacement(n, next, t == 1 ? n.groupLabel() : wrldLabel, c, cat, localized);
            continue;
        }
        std::string rt = SigText(n.sig());
        if (rt != "CELL") {
            if (IsCellChildType(rt) && !stack.empty()) {
                uint32_t t = stack.back()->groupType();
                bool persistent = (n.flags() & 0x400) != 0;
                bool ok = rt == "LAND" || rt == "NAVM" ? t == 9 : (t == 8 && persistent) || (t == 9 && !persistent) || t == 10;
                if (!ok) problem(&c->childGroupWrong, rt + " " + Hex6(n.formId()) + " in group type " + std::to_string(t) + " flags " + std::to_string(n.flags()));
            }
            continue;
        }
        if (stack.empty()) continue;
        ++c->cellsChecked;
        const Node& g = *stack.back();
        uint32_t id = n.formId() & 0xFFFFFF;
        if (g.groupType() == 3) {
            const Node* block = stack.size() >= 2 ? stack[stack.size() - 2] : nullptr;
            if (g.groupLabel() != (id % 100) / 10 || !block || block->groupType() != 2 || block->groupLabel() != id % 10) {
                problem(&c->cellGroupWrong, "interior CELL " + Hex6(id) + " in sub-block " + std::to_string(g.groupLabel()));
            }
        } else if (g.groupType() == 5) {
            Bytes scratch;
            const uint8_t* body;
            size_t size;
            if (!Document::PlainBody(n, &scratch, &body, &size)) continue;
            ParsedBody p = ParseBody(body, size);
            for (const SubView& s : p.subs) {
                if (!SigIs(s.sig, "XCLC") || s.size < 8) continue;
                int32_t x = static_cast<int32_t>(U32(s.data)), y = static_cast<int32_t>(U32(s.data + 4));
                auto packed = [](int32_t a, int32_t b, int shift) {
                    return (static_cast<uint32_t>(a >> shift) << 16) | (static_cast<uint32_t>(b >> shift) & 0xFFFF);
                };
                const Node* block = stack.size() >= 2 ? stack[stack.size() - 2] : nullptr;
                // The label's two halves in either order count: which half is X is what this finds out.
                if (g.groupLabel() != packed(x, y, 3) || !block || block->groupLabel() != packed(x, y, 5)) {
                    problem(&c->cellGroupWrong, "exterior CELL " + Hex6(id) + " at " + std::to_string(x) + "," + std::to_string(y));
                }
            }
        }
    }
}

}  // namespace

SelfCheck RunSelfCheck(const std::wstring& path, const PatternCatalog& cat) {
    SelfCheck c;
    std::string err;
    auto doc = Document::Open(path, &err);
    if (!doc) {
        c.refused = err;
        return c;
    }
    bool localized = (doc->tes4()->flags() & 0x80) != 0;
    // A localized plugin's text is checked against its english tables.
    StringTables tables;
    c.localized = localized;
    if (localized) {
        size_t slash = path.find_last_of(L"\\/");
        std::wstring dir = slash == std::wstring::npos ? std::wstring(L".\\") : path.substr(0, slash + 1);
        tables.Load(dir, doc->name().substr(0, doc->name().find_last_of('.')), "english");
        if (!tables.anyFound()) c.tableProblem = "no english string tables found";
        for (int k = 0; k < 3; ++k) {
            const StringFile& f = tables.file(k);
            std::string problem;
            if (!f.damage.empty()) problem = f.Where() + " is damaged: " + f.damage;
            else if (!f.conflicts.empty()) problem = f.Where() + " lists " + std::to_string(f.conflicts.size()) + " ID(s) twice with different text";
            if (!problem.empty()) c.tableProblem += (c.tableProblem.empty() ? "" : "; ") + problem;
        }
    }
    int lastRank = -1;
    for (size_t i = 1; i < doc->root().children.size(); ++i) {
        const Node& g = *doc->root().children[i];
        if (!g.isGroup || g.groupType() != 0) continue;
        Sig s;
        std::memcpy(s.data(), g.header.data() + 8, 4);
        int rank = TopRankPublic(s);
        if (rank < lastRank) {
            ++c.topOutOfOrder;
            if (c.firstPlacement.empty()) c.firstPlacement = "top group " + SigText(s) + " out of order";
        }
        lastRank = std::max(lastRank, rank);
    }
    CheckPlacement(doc->root(), {}, 0, &c, cat, localized);

    std::function<void(const Node&)> walk = [&](const Node& n) {
        for (const auto& child : n.children) {
            if (child->isGroup) {
                walk(*child);
                continue;
            }
            ++c.records;
            Bytes scratch;
            const uint8_t* body;
            size_t size;
            if (!Document::PlainBody(*child, &scratch, &body, &size)) continue;
            ParsedBody parsed = ParseBody(body, size);
            std::string rt = SigText(child->sig());
            auto traces = TraceSubs(rt, child->formVersion(), localized, parsed.subs, cat);
            if (localized && cat.HasLstrings(rt)) {
                // Under the flag every text field is a 4-byte ID with text in its own table.
                for (size_t i = 0; i < parsed.subs.size(); ++i) {
                    std::string fs = SigText(parsed.subs[i].sig);
                    std::string cls = cat.LstringClass(rt, fs);
                    if (cls.empty()) continue;
                    const TraceLeaf* leaf = nullptr;
                    for (const TraceLeaf& l : traces[i].leaves)
                        if (l.pattern && LeafTypeName(*l.pattern) == "lstring") leaf = &l;
                    if (!leaf && (traces[i].decoded || !traces[i].hasPattern)) continue;
                    ++c.lstrings;
                    char where[64];
                    snprintf(where, sizeof(where), "%08X %s.%s", child->formId(), rt.c_str(), fs.c_str());
                    if (!leaf || parsed.subs[i].size != 4) {
                        ++c.lstringWrongSize;
                        if (c.firstLstring.empty()) c.firstLstring = std::string(where) + " is " + std::to_string(parsed.subs[i].size) + " byte(s), not a 4-byte string ID";
                        continue;
                    }
                    uint32_t id = U32(parsed.subs[i].data);
                    if (!id || tables.Find(id, cls)) continue;
                    ++c.lstringDangling;
                    bool text = true;
                    for (int k = 0; k < 4; ++k) {
                        uint8_t b = parsed.subs[i].data[k];
                        text = text && b >= 0x20 && b <= 0x7E;
                    }
                    if (text) ++c.lstringLooksText;
                    if (c.firstLstring.empty() || (text && c.lstringLooksText == 1 && c.lstringWrongSize == 0)) {
                        c.firstLstring = std::string(where) + " string ID " + std::to_string(id) + " has no text in its table" +
                                         (text ? " (its bytes are text: \"" + std::string(reinterpret_cast<const char*>(parsed.subs[i].data), 4) + "\")" : "");
                    }
                }
            }
            DecodeContext ctx;
            ctx.rt = rt;
            ctx.formVersion = child->formVersion();
            ctx.localized = localized;
            int64_t lastEpft = 0;
            for (size_t i = 0; i < parsed.subs.size(); ++i) {
                const SubView& s = parsed.subs[i];
                const SubTrace& t = traces[i];
                ++c.subs;
                std::string fs = SigText(s.sig);
                if (rt == "PERK") {
                    if (fs == "PRKE") lastEpft = 0;
                    else if (fs == "EPFT" && s.size) lastEpft = s.data[0];
                    ctx.epft = lastEpft;
                }
                if (rt == "GMST" && fs == "EDID" && s.size) ctx.edidPrefix = std::string(1, static_cast<char>(tolower(s.data[0])));
                if (rt == "PACK" && fs == "ANAM") ctx.lastAnam.assign(reinterpret_cast<const char*>(s.data), strnlen(reinterpret_cast<const char*>(s.data), s.size));
                if (!t.hasPattern) continue;
                ctx.fsig = fs;
                std::string plain;
                bool decoded = false;
                try {
                    Value v = DecodeSubrecord(*cat.Find(rt, fs), s.data, s.size, ctx);
                    plain = JsonOf(v);
                    decoded = true;
                } catch (const std::exception&) {
                }
                auto report = [&](uint64_t* counter, const std::string& leafPath) {
                    ++*counter;
                    if (c.firstProblem.empty()) c.firstProblem = rt + "." + fs + " " + Hex6(child->formId()) + " " + leafPath;
                };
                if (decoded != t.decoded || (decoded && plain != t.json)) report(&c.traceDiffers, "");
                if (!t.decoded) {
                    ++c.undecoded;
                    continue;
                }
                size_t leafIndex = 0;
                const size_t leafCount = t.leaves.size();
                for (const TraceLeaf& l : t.leaves) {
                    ++c.leaves;
                    size_t thisLeaf = leafIndex++;
                    if (l.offset + l.size > s.size) {
                        report(&c.leafOutOfRange, l.path);
                        continue;
                    }
                    if (!l.pattern) continue;
                    std::string want = JsonOf(l.value);
                    // A leaf's path leads to its value in the decoded tree. Select
                    // copies the tree, so a huge subrecord (navmesh, landscape) is
                    // checked at its first and last values only, and is encoded
                    // back below in full either way.
                    if (leafCount <= 256 || thisLeaf < 32 || thisLeaf + 32 >= leafCount) {
                        auto found = Select(t.value, l.path);
                        bool pathOk = false;
                        for (const Value& f : found) pathOk = pathOk || JsonOf(f) == want;
                        if (!pathOk) report(&c.leafPathWrong, l.path);
                    }
                    // Encoding what it shows.
                    auto& e = c.encode[LeafTypeName(*l.pattern)];
                    ++e.total;
                    Bytes enc;
                    std::string encErr;
                    const uint8_t* cur = s.data + l.offset;
                    if (!EncodeLeaf(*l.pattern, l.value, cur, l.size, localized, &enc, &encErr)) {
                        ++e.refused;
                        if (e.example.empty()) e.example = rt + "." + fs + " " + l.path + ": " + encErr;
                        continue;
                    }
                    if (enc.size() == l.size && std::memcmp(enc.data(), cur, l.size) == 0) {
                        ++e.identical;
                        continue;
                    }
                    // Bytes differ (a display that rounds, lossy text). Does it
                    // still show the same? Only re-decoded when it comes to this,
                    // which is rare, and the same size for most types.
                    Bytes spliced(s.data, s.data + l.offset);
                    spliced.insert(spliced.end(), enc.begin(), enc.end());
                    spliced.insert(spliced.end(), s.data + l.offset + l.size, s.data + s.size);
                    bool same = false;
                    try {
                        same = JsonOf(DecodeSubrecord(*cat.Find(rt, fs), spliced.data(), spliced.size(), ctx)) == plain;
                    } catch (const std::exception&) {
                    }
                    if (same) {
                        ++e.sameDisplay;
                    } else {
                        ++e.differs;
                        if (e.example.empty()) e.example = rt + "." + fs + " " + Hex6(child->formId()) + " " + l.path + " shows " + want;
                    }
                }
            }
        }
    };
    walk(doc->root());
    return c;
}

const char* OpHelp() {
    return R"(Ops (JSON objects; `skqeedit apply` takes a list of them):

  {"op":"set","form":F,"field":"DATA.damage","value":9}
  {"op":"set","form":F,"field":"QNAM","value":{"Red":198,"Green":176,"Blue":168}}
      Several values of one subrecord at once: an object by name, or a list by
      position. Each is set with all the checks of a single set; one failure
      stops the whole op.
      One value. Field paths are skqe's: DATA.damage, CTDA[2].func_idx, EDID, KWDA[0]
      ("skqeedit show" lists every path of a record with its bytes). A FormID value
      is Owner.esm:XXXXXX. Flags: a list of names, or {"add":[..],"remove":[..]}.
      Any value: "raw:<hex>" for exact bytes. Asking for the value it already
      shows changes nothing. Refused: a value later data depends on, a catalog
      row whose layout is in question; force accepts these.
  {"op":"set","form":F,"field":"DATA","raw":"0A0B..."}
      A whole subrecord's bytes; the catalog is not involved.
  {"op":"set","form":F,"field":"FULL","value":"Name"[,"language":"english"][,"string_id":"new"|"keep"]}
      Text in a localized plugin (TES4 flag 0x80) goes into its string tables
      (Strings\<plugin>_<language>.STRINGS / .DLSTRINGS / .ILSTRINGS, the table
      the catalog names for the field, read loose, else from <plugin>.bsa or
      Skyrim - Interface.bsa). A field whose ID no other field holds has its
      entry changed in place; a field with no ID, ID 0, an ID with no text, or
      an ID other fields share (they keep the old text) gets a new ID: one
      above the highest in the language's three tables and in the records.
      string_id "new" always takes a new ID, "keep" changes a shared entry for
      every field holding it. Save writes the language's three tables, every
      other entry as it was, beside the output in its Strings folder, named
      after the output; other languages are left alone (a warning names them).
      Refused: empty text (give 0 for ID 0, or remove-sub), no tables found
      while the plugin holds string IDs, a damaged table, an ID listed twice
      with different text, fields whose table no Bethesda plugin confirms
      (ALCH/APPA/BPTD/CLAS DESC, AMMO ONAM, MSTT/SOPM FULL) unless force.
      A number or "[LSTRING:0x..]" sets the ID itself: refused unless it has
      text in the field's own table (force to write it anyway); 0 is empty.
      A plugin that isn't localized holds text: a string ID there is refused.
  {"op":"add-sub","form":F,"sig":"FULL","value":"Name"}   or "raw":"hex"
  {"op":"add-sub","form":F,"sig":"QNAM","value":{"Red":198,"Green":176,"Blue":168}}
      A structure from named values: the smallest layout that has them all,
      values not given left at zero (listed in a warning).
      At its place in the Creation Kit's order, or "after"/"before":"SIG". Nothing
      else moves. A list's count (KSIZ, COCT, SPCT, LLCT, CITC) follows.
  {"op":"remove-sub","form":F,"sig":"KWDA"[,"occurrence":n]}
      Takes its followers along (CNTO+COED, CTDA+CIS1/2, MODL+MODT/MODS).
  {"op":"add-item","form":F,"sig":"KWDA","item":"Skyrim.esm:01E718"}, {"op":"remove-item",...}
      A FormID in or out of a list held in one subrecord; KSIZ follows.
  {"op":"add-record","type":"WEAP","edid":"MySword","subs":[{"sig":"FULL","value":"x"},..]
                     [,"parent":CELL|DIAL|WRLD][,"flags":n][,"objectId":"000900"]
                     [,"grid":[x,y]][,"persistentCell":true]}
      A new form at the next free object ID. Records under a CELL, DIAL or WRLD
      name it in parent. Result: newForm.
  {"op":"copy-as-override","from":"path\\Source.esm","form":"Skyrim.esm:012EB7"[,"replace":true]}
      A record from another plugin, with its group chain and parent records
      (a REFR brings its CELL, a CELL its WRLD). Unchanged bytes where the two
      plugins' master lists agree; FormIDs remapped where they don't; masters
      added as needed, placed as add-master places them, from the files in
      data (or --data), else in the source's folder.
      Text: from a localized source into a plain plugin it is written inline,
      read from the source's tables in the field's own table (a missing or
      damaged entry refuses; force writes it empty). Into a localized plugin
      each text field gets a new ID in this plugin's tables holding the
      source's text (from its tables, or its inline text); ID 0 stays 0.
      "language" picks the tables (default english).
  {"op":"delete-record","form":F[,"withChildren":true]}
      A form this plugin owns goes away. An override stays, marked deleted, in
      the shape the Creation Kit writes.
  {"op":"add-master","name":"Other.esm"[,"data":"<folder>"][,"at":"end"]}
      Placed by the load order rules, from the masters' own files in data (or
      --data): every .esm, .esl or ESM-flagged plugin before every .esp without
      the ESM flag (the ESL flag alone doesn't count), and every master before the
      plugins that depend on it. With --load-order, masters that don't depend
      on one another follow that load order; without it, the latest position
      that keeps both rules. Refused when there is none or a master's file is
      missing. at:"end" appends without
      reading anything (for checks; it can break those rules). The indexes from
      its position up move, so every FormID pointing at them is rewritten; values
      that look like FormIDs of this plugin the catalog doesn't mark are listed in
      possibleMisses and refuse the op unless force.
  {"op":"sort-masters"[,"data":"<folder>"]}
      Sorts the masters under the load order rules: the masters group first,
      every master before the plugins that depend on it, then --load-order (or
      the current order). FormIDs pointing at moved masters are rewritten.
  {"op":"clean-masters"[,"force":true]}
      Every master nothing points at is removed and the
      indexes above it move down. Values that look like FormIDs of this plugin
      the catalog doesn't mark refuse it unless force.
  {"op":"localize"[,"language":"english"][,"force":true]}
      Sets the localized flag: every text field the catalog marks gets its own
      new ID (from 1, file order; empty text is ID 0) and its text goes into
      the table the catalog names, UTF-8 (Windows-1252 text converted). EDID,
      scripts, condition strings and the header's author and description stay
      inline. The three tables are written on save. Refused: already
      localized, loose tables of this plugin already there, text starting with
      an <ID=..> tag, bytes that are neither UTF-8 nor Windows-1252, fields
      whose table no Bethesda plugin confirms (force). INTV is not changed.
  {"op":"delocalize"[,"language":"english"][,"force":true]}
      Clears the flag: every text field's ID becomes its text inline, the
      table's bytes as they are; ID 0 becomes empty text (one 00 byte). All or
      nothing: an ID with no text in its own table refuses it and names the
      fields (force writes them empty). The tables on disk are not touched;
      INTV is not changed.
  A localized plugin with text where an ID belongs (a subrecord not 4 bytes,
  or 4 bytes of text that are no ID of its table: what a Creation Kit save of a
  localized plugin leaves) refuses every op; force lets an op that touches no
  text through. skqeedit selfcheck reports it.
  {"op":"set-flags","form":F,"set":"0x400","clear":"0x0"}
  {"op":"set-form-version","form":F,"version":43}
      The record header's form version only, for tests; the body is not converted.
  {"op":"set-header","author":"..","description":"..","version":1.71,"esm":true,"esl":true}
      esm/esl: true sets the flag, false clears it. esl:true is refused while an
      object ID is past 0xFFF (compact first), or below 0x800 with HEDR 1.70
      (give version 1.71 in the same op). The localized flag is not changed here:
      localize and delocalize change it with the text.
  {"op":"apply-map","map":"X.esp.json"[,"target":"X.esp"][,"target_file":"<path>"]
                      [,"force-identity":true][,"force-possible":true]}
      A FormID map document (.json or .csv: old_id,new_id per record, from a
      compaction) applied to this plugin. If it is the map's plugin, its records
      take their new IDs; if the map's plugin is one of its masters, every
      reference to a renumbered record (fields, overrides, group labels) is
      rewritten. The copy the map says was renumbered or updated (by CRC32) is
      left unchanged; a copy the map wasn't made from is refused unless
      force-identity ("force" alone means force-identity).
      New IDs are checked: never 0, at most 0xFFF, from 0x800 with HEDR 1.70;
      a map whose map source or row how says "renumber" may go past 0xFFF
      (not on a light plugin). A renumbered interior CELL moves to the block
      and sub-block of its new ID, its child group with it (own and override).
      A plugin with two records of one FormID is refused (duplicate_formids).
      Editor IDs in the map and its documents are UTF-8.
      A dependent that injects records into the map's plugin (its index at an ID
      that is no old ID of the map) is an anomalous patch: refused alone, left
      as it was and reported with --dependents (the rest are updated). A record
      at an ID that is only a new ID counts as injected too, unless it has the
      type and editor ID of the map's record there: then the plugin was made
      for a compacted copy (made_for_compacted_copy, also left as it was).
      References to an ID that is only a new ID (new_id_references) or to an
      ID the map doesn't list inside its range of new IDs (dangling_references)
      are refused; elsewhere they are a warning. A dependent checks the user's
      copy of the map's plugin (target_file, else --data): it must be the
      compacted copy (CRC32), or hold the map's records at their new IDs with
      the map's type and editor ID (target_mismatch unless force-identity).
      Renumbered NPC_, INFO and QUST records name files (FaceGen, voice, seq):
      listed in files_to_rename and the map document, never renamed. After review, --accept-injections
      <patch> (repeatable) renumbers its injected records down from 0xFFF if all
      those IDs are free (else nothing is written); they join the map as rows
      "injected by <patch>; accepted by the user"; the result and the map
      document say how many IDs the next object ID has left before them.
      Values holding a renumbered record's ID where the catalog marks no FormID
      (a stray field or a catalog gap: report it) refuse it unless
      force-possible. The map document is written after the save to
      skqe-ESLification\<plugin>.json/.csv beside the output (--map-doc <file>
      elsewhere, --no-map-doc skips it). --dependents --load-order <plugins.txt>
      --data <folder>: the map's plugin (the plugin given must be it), then
      every plugin of the load order that has it as a master, written beside
      --out; all checked first (the ops and every output path), nothing written
      if any is refused. Plugins of the load order missing from --data or
      unreadable refuse it unless --allow-missing. An existing map document is
      reused only when it renumbers the same records the same way.
  {"op":"compact-light"[,"reserve":["000800",..]][,"force":true]}
      Renumbers this plugin's own records into the light range: 0x001-0xFFF
      with HEDR 1.71 and at least one master, else 0x800-0xFFF. Records already
      in range keep their IDs; the rest, lowest old ID first, take the lowest
      free IDs upward. The map is applied as apply-map does and written as the
      map document (same --map-doc / --no-map-doc). reserve: IDs not to give
      out. With --dependents --load-order --data, the IDs that patches inject
      into the plugin are reserved (unless --accept-injections names the
      patch), then every dependent is updated as with apply-map. Refused when
      the records don't fit. The ESL flag is not set: use set-header. NAVI
      navmesh info entries keep their order.
  {"op":"renumber","start":"000800"[,"reserve":["000801",..]][,"force":true]}
      Renumbers this plugin's own records to IDs from start up. N = the records
      it renumbers plus the reserved IDs. HEDR 1.70 or no masters: records
      below 0x800 stay and don't count, start is 0x800 or more. Records already
      at start through start + N keep their IDs; the rest, lowest old ID first,
      take the free IDs from start upward. start + N - 1 must not pass
      0xFFFFFF (0xFFF in a light plugin). Applied and written as apply-map
      does (map source "skqeedit renumber", so new IDs may pass 0xFFF). With
      --dependents, IDs patches inject into the plugin are reserved.

F is Owner.esm:XXXXXX, or a stored FormID as eight hex digits. "nth" picks among
duplicates of one FormID in a file. HEDR's count and next object ID, ONAM and
INCC follow structural ops; everything else in the header stays as it was.)";
}

std::string ResultJson(const OpResult& r) {
    Value v = Value::Map();
    v.Set("ok", Value::Bool(r.ok));
    if (!r.ok) {
        v.Set("code", Value::Str(r.code));
        v.Set("message", Value::Str(r.message));
    }
    if (!r.newForm.empty()) v.Set("newForm", Value::Str(r.newForm));
    if (!r.changes.empty()) {
        Value list = Value::List();
        for (const Change& c : r.changes) {
            Value m = Value::Map();
            m.Set("form", Value::Str(c.form));
            m.Set("what", Value::Str(c.what));
            if (!c.field.empty()) m.Set("field", Value::Str(c.field));
            if (!c.before.empty()) m.Set("before", Value::Str(c.before));
            if (!c.after.empty()) m.Set("after", Value::Str(c.after));
            list.Items().push_back(std::move(m));
        }
        v.Set("changes", std::move(list));
    }
    auto strings = [&](const char* key, const std::vector<std::string>& items) {
        if (items.empty()) return;
        Value list = Value::List();
        for (const auto& s : items) list.Items().push_back(Value::Str(s));
        v.Set(key, std::move(list));
    };
    strings("warnings", r.warnings);
    strings("possibleMisses", r.possibleMisses);
    strings("files_to_rename", r.filesToRename);
    return JsonOf(v);
}

}  // namespace skqe::edit
