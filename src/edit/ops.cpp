#include "edit/ops.h"

#include <windows.h>

#include "plugin.h"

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

// Followers: subrecords that belong right after another one. An item of a
// repeated list that is several subrecords (an effect and its conditions, a
// furniture marker) is its leader and the followers after it, followers of
// followers included. rt null: in every record type.
struct Follower {
    const char* rt;
    const char* leader;
    const char* follower;
};
const Follower kFollowers[] = {
    {nullptr, "CNTO", "COED"}, {nullptr, "LVLO", "COED"}, {nullptr, "CTDA", "CIS1"}, {nullptr, "CTDA", "CIS2"},
    {nullptr, "MODL", "MODT"}, {nullptr, "MODL", "MODS"}, {nullptr, "MOD2", "MO2T"}, {nullptr, "MOD2", "MO2S"},
    {nullptr, "MOD3", "MO3T"}, {nullptr, "MOD3", "MO3S"}, {nullptr, "MOD4", "MO4T"}, {nullptr, "MOD4", "MO4S"},
    {nullptr, "MOD5", "MO5T"}, {nullptr, "MOD5", "MO5S"}, {nullptr, "DMDL", "DMDT"}, {nullptr, "DMDL", "DMDS"},
    {nullptr, "XAMT", "XAMC"}, {nullptr, "XPSN", "XPSC"}, {nullptr, "XRGD", "XRGB"}, {nullptr, "XAPD", "XAPR"},
    {nullptr, "XWCN", "XWCU"}, {nullptr, "EFID", "EFIT"}, {nullptr, "EFID", "CTDA"}, {nullptr, "ATKD", "ATKE"},
    // debris model: percentage and path, then its texture hashes
    {"DEBR", "DATA", "MODT"},
    // furniture marker: index, disabled entry points, keyword
    {"FURN", "ENAM", "NAM0"}, {"FURN", "ENAM", "FNMK"},
    // head part extra parts: type, then the file
    {"HDPT", "NAM0", "NAM1"},
    // region area: edge falloff, then its points
    {"REGN", "RPLI", "RPLD"},
    // message box button: text, then its conditions
    {"MESG", "ITXT", "CTDA"},
    // perk tree node
    {"AVIF", "PNAM", "FNAM"}, {"AVIF", "PNAM", "XNAM"}, {"AVIF", "PNAM", "YNAM"}, {"AVIF", "PNAM", "HNAM"},
    {"AVIF", "PNAM", "VNAM"}, {"AVIF", "PNAM", "SNAM"}, {"AVIF", "PNAM", "CNAM"}, {"AVIF", "PNAM", "INAM"}};

// A list and the subrecord holding its length. rt null: in every record type.
struct CountedList {
    const char* rt;
    const char* list;
    const char* count;
    int width;
    bool bytes4;      // count = size / 4 of one subrecord, not occurrences
    bool required;    // the count must exist while the list does
    bool keepZero;    // an empty list keeps its count at 0 (the Creation Kit always writes it)
};
const CountedList kCounted[] = {{nullptr, "KWDA", "KSIZ", 4, true, true, false},
                                {nullptr, "CNTO", "COCT", 4, false, true, false},
                                {nullptr, "SPLO", "SPCT", 4, false, true, false},
                                {nullptr, "LVLO", "LLCT", 1, false, true, false},
                                {nullptr, "CTDA", "CITC", 4, false, false, false},
                                {"NPC_", "PRKR", "PRKZ", 4, false, true, false},
                                {nullptr, "IDLA", "IDLC", 1, true, true, false},
                                {"SMQN", "NNAM", "QNAM", 4, false, true, true}};

bool AppliesTo(const char* rt, const std::string& type) { return !rt || type == rt; }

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

// Two leaves read the same kind of value: both a list's count, or the same leaf type.
bool SameKind(const Pattern* a, const Pattern* b) {
    if (!a || !b) return a == b;
    return a == b || LeafTypeName(*a) == LeafTypeName(*b);
}

// Every subrecord reads with the same layout as before: the same values, at the same places, of the same
// kinds (a union that picks another case can read other kinds where names and bytes agree).
bool LayoutSame(const std::vector<SubTrace>& before, const std::vector<SubTrace>& after, std::string* why) {
    if (before.size() != after.size()) {
        *why = "the number of subrecords changed";
        return false;
    }
    for (size_t i = 0; i < before.size(); ++i) {
        const auto& a = before[i].leaves;
        const auto& b = after[i].leaves;
        bool same = before[i].decoded == after[i].decoded && a.size() == b.size();
        for (size_t k = 0; same && k < a.size(); ++k)
            same = a[k].path == b[k].path && a[k].offset == b[k].offset && a[k].size == b[k].size && SameKind(a[k].pattern, b[k].pattern);
        if (!same) {
            *why = "it picks another layout for the values that follow it";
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

    // What the Creation Kit lists in ONAM, measured on the Bethesda masters and the ESM-flagged plugins it saved:
    // overrides of temporary placed references (REFR and ACHR alike), LAND and NAVM. Persistent references are
    // left out.
    static bool OnamBelongs(const std::string& type, uint32_t recordFlags) {
        bool persistent = (recordFlags & 0x400) != 0;
        return type == "LAND" || type == "NAVM" || (IsPlacedType(type) && !persistent);
    }

    // Keeps ONAM true for an override that came or went: only where the plugin
    // already keeps one or is ESM-flagged; the Creation Kit's rule for what
    // belongs in it (OnamBelongs); sorted.
    bool SyncOnam(const std::string& type, uint32_t recordFlags, uint32_t stored, bool add) {
        if (stored >> 24 >= SelfIndex()) return true;  // not an override
        if (!OnamBelongs(type, recordFlags)) return true;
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
            WriteOnam(b, i, ids);
            return true;
        });
    }

    // ONAM in the header body: replaced, removed when empty, or inserted where the Creation Kit writes it.
    void WriteOnam(OwnedBody& b, size_t i, const std::vector<uint32_t>& ids) {
        Bytes raw(ids.size() * 4);
        for (size_t k = 0; k < ids.size(); ++k) PutU32(raw.data() + k * 4, ids[k]);
        if (i != SIZE_MAX) {
            if (raw.empty()) b.subs.erase(b.subs.begin() + i);
            else b.Replace(i, std::move(raw));
        } else if (!raw.empty()) {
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
    }

    // rebuild-onam: ONAM made again from the records, by the Creation Kit's rule (OnamBelongs), sorted. A deleted
    // override counts like any other: the Bethesda masters list their deleted temporary references and navmeshes.
    // Only where the game reads ONAM: a plugin that keeps one or is ESM-flagged.
    bool OpRebuildOnam(const Value&) {
        if (!HasOnam() && !(doc.tes4()->flags() & 1)) {
            return Fail("bad_op", doc.name() + " has no ONAM and is not ESM-flagged: the game reads ONAM only from master files, so there is nothing to rebuild");
        }
        uint32_t self = SelfIndex();
        std::vector<uint32_t> want;
        std::function<void(const Node&)> walk = [&](const Node& n) {
            for (const auto& c : n.children) {
                if (c->isGroup) {
                    walk(*c);
                    continue;
                }
                if (SigIs(c->sig(), "TES4") || c->formId() >> 24 >= self) continue;
                if (OnamBelongs(SigText(c->sig()), c->flags())) want.push_back(c->formId());
            }
        };
        walk(doc.root());
        std::sort(want.begin(), want.end());
        want.erase(std::unique(want.begin(), want.end()), want.end());
        std::vector<uint32_t> had;
        {
            OwnedBody b;
            if (!LoadBody(*doc.tes4(), &b)) return false;
            size_t i = FindSub(b, "ONAM");
            if (i != SIZE_MAX)
                for (size_t k = 0; k + 4 <= b.subs[i].size; k += 4) had.push_back(U32(b.subs[i].data + k));
        }
        if (had == want) {
            Changed(doc.name(), "unchanged", "ONAM");
            return true;
        }
        std::vector<uint32_t> hadSorted = had;
        std::sort(hadSorted.begin(), hadSorted.end());
        size_t added = 0, dropped = 0;
        for (uint32_t v : want) added += !std::binary_search(hadSorted.begin(), hadSorted.end(), v);
        for (uint32_t v : hadSorted) dropped += !std::binary_search(want.begin(), want.end(), v);
        if (!EditTes4([&](OwnedBody& b) {
                WriteOnam(b, FindSub(b, "ONAM"), want);
                return true;
            })) {
            return false;
        }
        if (dropped) Warn(std::to_string(dropped) + " ONAM entries named no override that belongs there and were dropped");
        Changed(doc.name(), "rebuild-onam", "ONAM", std::to_string(had.size()) + " entries",
                std::to_string(want.size()) + " entries (" + std::to_string(added) + " added, " + std::to_string(dropped) + " dropped" +
                    (added == 0 && dropped == 0 ? ", sorted" : "") + ")");
        return true;
    }

    // --- subrecord placement ------------------------------------------------

    // Where a new subrecord goes: after its leader if it has one; then the
    // Creation Kit's written order; nothing already there moves.
    bool PlaceNew(const std::string& rt, const OwnedBody& b, const Sig& sig, const Value& op, size_t* at) {
        Sig anchor;
        if (SigFrom(op.Find("after"), &anchor)) {
            for (size_t i = b.subs.size(); i-- > 0;) {
                if (b.subs[i].sig == anchor) {
                    // After that item: past its followers, unless the new one is one of them.
                    *at = IsFollowerOf(rt, sig, anchor) ? i + 1 : BlockEnd(rt, b.subs, i);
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
            if (!AppliesTo(f.rt, rt) || std::memcmp(f.follower, sig.data(), 4) != 0) continue;
            for (size_t i = b.subs.size(); i-- > 0;) {
                if (SigIs(b.subs[i].sig, f.leader)) {
                    *at = BlockEnd(rt, b.subs, i);
                    return true;
                }
            }
        }
        std::string why;
        if (!SlotByOrder(rt, b, sig, at, &why)) {
            return Fail(why.rfind("ambiguous", 0) == 0 ? "ambiguous_position" : "no_order", why.substr(why.find(':') + 2));
        }
        return true;
    }

    // Where the Creation Kit's written order puts a new subrecord: after the
    // last one already there that comes at or before it (so after a run of its
    // own kind, and after that item's followers). False with "kind: why".
    bool SlotByOrder(const std::string& rt, const OwnedBody& b, const Sig& sig, size_t* at, std::string* why) const {
        const auto* order = e.data_->order.Of(rt);
        if (!order) {
            *why = "no_order: " + rt + " has no known subrecord order; give after or before";
            return false;
        }
        std::vector<int> mine;
        bool extra = false;
        for (const auto& en : *order) {
            if (en.sig == sig) {
                mine.push_back(en.position);
                extra = extra || en.extraList;
            }
        }
        if (mine.empty()) {
            *why = "no_order: " + SigText(sig) + " has no known position in " + rt + "; give after or before";
            return false;
        }
        // Several positions next to each other with nothing else between them are one run (NPC_ spells,
        // shouts and leveled spells are all SPLO).
        std::sort(mine.begin(), mine.end());
        bool contiguous = true;
        for (const auto& en : *order) {
            if (en.position > mine.front() && en.position < mine.back() && en.sig != sig) contiguous = false;
        }
        for (size_t k = 1; k < mine.size(); ++k) contiguous = contiguous && mine[k] - mine[k - 1] <= 1;
        if (contiguous) mine.resize(1);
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
            *why = "ambiguous: " + SigText(sig) + " appears at several positions in " + rt + "; give after or before";
            return false;
        }
        int rank = mine[0];
        auto minRank = [&](const Sig& s) {
            int best = INT_MAX;
            for (const auto& en : *order)
                if (en.sig == s) best = std::min(best, en.position);
            return best;
        };
        for (size_t i = b.subs.size(); i-- > 0;) {
            if (minRank(b.subs[i].sig) <= rank) {
                *at = BlockEnd(rt, b.subs, i);
                return true;
            }
        }
        *at = 0;
        return true;
    }

    static bool IsFollowerOf(const std::string& rt, const Sig& s, const Sig& leader) {
        for (const Follower& f : kFollowers)
            if (AppliesTo(f.rt, rt) && SigIs(leader, f.leader) && SigIs(s, f.follower)) return true;
        return false;
    }

    static bool IsLeader(const std::string& rt, const Sig& s, std::string* followers = nullptr) {
        bool any = false;
        for (const Follower& f : kFollowers) {
            if (!AppliesTo(f.rt, rt) || !SigIs(s, f.leader)) continue;
            if (followers) *followers += (followers->empty() ? "" : " ") + std::string(f.follower, 4);
            any = true;
        }
        return any;
    }

    // One past the last subrecord of the item that starts at `i`: its followers, and theirs.
    static size_t BlockEnd(const std::string& rt, const std::vector<SubView>& subs, size_t i) {
        size_t j = i + 1;
        while (j < subs.size()) {
            bool follows = false;
            for (size_t k = i; k < j && !follows; ++k) follows = IsFollowerOf(rt, subs[j].sig, subs[k].sig);
            if (!follows) break;
            ++j;
        }
        return j;
    }

    // Keep list lengths true after a list changed. A count that would not fit its width is refused.
    bool SyncCounts(const std::string& rt, OwnedBody& b, const Sig& changed) {
        for (const CountedList& c : kCounted) {
            if (!AppliesTo(c.rt, rt) || !SigIs(changed, c.list)) continue;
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
            if (c.width < 8 && n >> (8 * c.width)) {
                return Fail("count_overflow", rt + " " + c.list + ": " + std::to_string(n) + " items do not fit " + c.count + " (" +
                                                  std::to_string(c.width) + " byte" + (c.width > 1 ? "s" : "") + ", at most " +
                                                  std::to_string((uint64_t{1} << (8 * c.width)) - 1) + ")");
            }
            if (n == 0 && !c.keepZero) {
                if (countAt != SIZE_MAX) b.subs.erase(b.subs.begin() + countAt);
                return true;
            }
            if (n == 0 && countAt == SIZE_MAX) return true;
            // The count's own bytes past its width (if any) stay as they were.
            Bytes raw(static_cast<size_t>(c.width));
            if (countAt != SIZE_MAX && b.subs[countAt].size > raw.size())
                raw.assign(b.subs[countAt].data, b.subs[countAt].data + b.subs[countAt].size);
            for (int i = 0; i < c.width; ++i) raw[i] = static_cast<uint8_t>(n >> (8 * i));
            if (countAt != SIZE_MAX) {
                b.Replace(countAt, std::move(raw));
            } else if (c.required) {
                // Where the Creation Kit writes it (PACK: IDLF, IDLC, IDLT, IDLA), never after the list.
                size_t at = first;
                std::string why;
                if (!SlotByOrder(rt, b, MakeSig(c.count), &at, &why) || at > first) at = first;
                b.Insert(at, MakeSig(c.count), std::move(raw));
            }
        }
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
        if (!CheckFormTarget(rt, sig, "", *pat, input, *val)) return false;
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

        // A list's length is the list's: it follows add-item / remove-item / add-sub / remove-sub on its own.
        for (const CountedList& c : kCounted) {
            if (AppliesTo(c.rt, rt) && SigIs(fp.sig, c.count) && FindSub(b, c.list) != SIZE_MAX) {
                if (!force) return Fail("linked_subrecord", sigText + " holds the length of " + c.list + ", which other data depends on: edit the list, or force");
                Warn(sigText + " now disagrees with the length of " + c.list);
            }
        }
        const Value* val = op.Find("value");
        if (SigIs(fp.sig, "EDID") && inner.empty() && val && val->IsString()) {
            const std::string& edid = val->AsString();
            if (rt == "GMST" && (stored >> 24 < SelfIndex() || edid.empty()) && !force) {
                return Fail("bad_op", "a GMST is identified by its EDID: renaming it makes another setting; force to do it anyway");
            }
            if (edid.empty()) {
                // The Creation Kit writes no EDID for an empty editor ID.
                std::string before = JsonText(HexOf(b.subs[target].data, b.subs[target].size));
                b.subs.erase(b.subs.begin() + static_cast<std::ptrdiff_t>(target));
                PutRecord(path, WithBody(node, b));
                Changed(formText, "remove-sub", "EDID", before, "");
                return true;
            }
            if (!force && !CheckEditorIdFree(edid, stored)) return false;
        }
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
        // One component of a colour, by its index as in a list: "CNAM[2]", "CNAM.[2]", "DATA.color[0]". The colour is
        // one value, so the set is of the whole colour with that component replaced.
        const Value* asked = val;
        Value wholeColour;
        if (!leaf && !inner.empty() && inner.back() == ']') {
            size_t open = inner.rfind('[');
            std::string base = inner.substr(0, open);
            if (!base.empty() && base.back() == '.') base.pop_back();
            std::string digits = inner.substr(open + 1, inner.size() - open - 2);
            bool number = !digits.empty() && std::all_of(digits.begin(), digits.end(), [](char c) { return c >= '0' && c <= '9'; });
            for (const TraceLeaf& l : st.leaves) {
                if (!number || l.path != base || !l.pattern || LeafTypeName(*l.pattern).rfind("color_rgb", 0) != 0) continue;
                if (l.value.kind() != Value::Kind::List) continue;
                size_t index = static_cast<size_t>(std::strtoull(digits.c_str(), nullptr, 10));
                if (digits.size() > 3 || index >= l.value.Items().size()) {
                    return Fail("not_found", fieldText + ": the colour has " + std::to_string(l.value.Items().size()) + " components, [0] to [" +
                                                 std::to_string(l.value.Items().size() - 1) + "]");
                }
                wholeColour = l.value;
                wholeColour.Items()[index] = *val;
                asked = &wholeColour;
                leaf = &l;
            }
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
        // A value later values depend on (a union's selector, a size) may change as long as the layout stays: checked
        // after the write, below.
        const bool bound = leaf->bound;
        for (const CatalogOpen::Row& r : e.data_->open.Overlapping(rt, sigText, leaf->offset, leaf->size)) {
            bool layout = r.correction == "SIZE_MISMATCH" || r.correction == "FIELD_SPLIT" ||
                          r.correction == "MISSING_FIELD" || r.correction == "REPEAT_WRONG";
            if (layout && !force) {
                return Fail("catalog_open", fieldText + ": the catalog's layout here is in question (" + r.correction + "); use raw, or force");
            }
            Warn(fieldText + ": open catalog row (" + r.correction + ")");
        }
        Value input = *asked;
        if (!ResolveInput(*leaf->pattern, &input)) return false;
        if (!CheckFormTarget(rt, fp.sig, leaf->path, *leaf->pattern, input, *val)) return false;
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
        if (bound && !LayoutSame(beforeTrace, afterTrace, &why)) {
            if (!force) return Fail("layout_dependency", fieldText + ": " + why + "; use raw on the whole subrecord, or force");
            Warn(fieldText + ": " + why);
        }
        if (!OnlyTargetChanged(oldSubs, beforeTrace, b.subs, afterTrace, target, leafPath, &why)) {
            if (!force) return Fail("layout_dependency", fieldText + ": " + why + "; use raw on the whole subrecord, or force");
            Warn(fieldText + ": " + why);
        }
        std::string afterJson;
        for (const TraceLeaf& l : afterTrace[target].leaves) {
            if (l.path != leafPath) continue;
            afterJson = JsonOf(l.value);
            if (!ReadsBackAs(l.value, input, *asked)) {
                return Fail("readback", fieldText + ": wrote " + JsonOf(*asked) + " but it reads back as " + afterJson);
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
                // Text and enum names read back as written (an enum name in any case), unless a number was given
                // for an enum.
                char* end = nullptr;
                strtod(t.c_str(), &end);
                if (!t.empty() && *end == 0) return true;
                return Lower(shown.AsString()) == Lower(t);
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
        if (!op.Find("value") && !op.Find("raw") && cat.Find(rt, SigText(sig))) {
            // No value: the catalog's smallest layout, zero-filled, as add-sub with values makes it (a marker, or a
            // list that may be empty, stays empty).
            size_t at = 0;
            if (!PlaceNew(rt, b, sig, op, &at)) return false;
            std::vector<std::string> leftZero;
            size_t n = SmallestLayout(rt, node, b, at, sig, {}, &leftZero);
            if (n == SIZE_MAX) {
                return Fail("not_found", rt + "." + SigText(sig) + ": no layout of the catalog reads from zero bytes; give values or raw bytes");
            }
            if (n > 0) {
                Value zeros = op;
                zeros.Set("raw", Value::Str(std::string(n * 2, '0')));
                if (!OpAddSub(zeros)) return false;
                if (!leftZero.empty()) {
                    std::string names;
                    for (const auto& z : leftZero) names += (names.empty() ? "" : ", ") + z;
                    Warn(formText + " " + SigText(sig) + ": no value given, left at zero: " + names);
                }
                return true;
            }
        }
        Bytes bytes;
        if (!SubBytesFrom(rt, sig, op, &bytes)) return false;
        size_t at = 0;
        if (!PlaceNew(rt, b, sig, op, &at)) return false;
        std::vector<SubView> oldSubs = b.subs;
        std::string after = JsonText(HexOf(bytes.data(), bytes.size()));
        b.Insert(at, sig, std::move(bytes));
        if (!CheckNeighbours(rt, node, oldSubs, b, BoolOr(op, "force", false))) return false;
        if (!SyncCounts(rt, b, sig)) return false;
        PutRecord(path, WithBody(node, b));
        Changed(formText, "add-sub", SigText(sig), "", after);
        // An item made of several subrecords needs all of them, or the parallel runs no longer line up.
        std::string parts;
        for (const Follower& f : kFollowers)
            if (f.rt && AppliesTo(f.rt, rt) && SigIs(sig, f.leader)) parts += (parts.empty() ? "" : " ") + std::string(f.follower, 4);
        if (!parts.empty() && BlockEnd(rt, b.subs, at) == at + 1) {
            Warn(rt + " " + SigText(sig) + " starts an item that also has " + parts + ": add those right after it (after: \"" + SigText(sig) + "\")");
        }
        return true;
    }

    // The size of the smallest zero-filled subrecord, inserted at `at`, that decodes and holds every named value;
    // the values it holds that are not named go to *leftZero. SIZE_MAX when no size up to 4096 bytes does.
    size_t SmallestLayout(const std::string& rt, const Node& node, const OwnedBody& b, size_t at, const Sig& sig,
                          const std::vector<std::string>& keys, std::vector<std::string>* leftZero) {
        auto covers = [](const std::string& leafPath, const std::string& key) {
            return leafPath == key || leafPath.rfind(key + ".", 0) == 0 || leafPath.rfind(key + "[", 0) == 0;
        };
        for (size_t n = 0; n <= 4096; ++n) {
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
            for (const TraceLeaf& l : tr[at].leaves) {
                if (!l.pattern || l.path.empty()) continue;
                bool named = false;
                for (const auto& k : keys) named = named || covers(l.path, k);
                if (!named) leftZero->push_back(l.path);
            }
            return n;
        }
        return SIZE_MAX;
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
        size_t at = 0;
        if (!PlaceNew(rt, b, sig, op, &at)) return false;
        std::vector<std::string> leftZero;
        size_t found = SmallestLayout(rt, node, b, at, sig, keys, &leftZero);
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
            if (AppliesTo(c.rt, rt) && SigIs(sig, c.count) && FindSub(b, c.list) != SIZE_MAX && !force) {
                return Fail("linked_subrecord", SigText(sig) + " holds the length of " + c.list + ": remove the list");
            }
        }
        size_t first = occ[which];
        // A leader takes its followers along (an effect its conditions, a marker its parts).
        size_t last = BlockEnd(rt, b.subs, first);
        std::string removed;
        std::vector<Sig> removedSigs;
        for (size_t i = first; i < last; ++i) {
            removed += (removed.empty() ? "" : " ") + SigText(b.subs[i].sig);
            if (std::find(removedSigs.begin(), removedSigs.end(), b.subs[i].sig) == removedSigs.end()) removedSigs.push_back(b.subs[i].sig);
        }
        std::string before = JsonText(HexOf(b.subs[first].data, b.subs[first].size));
        b.subs.erase(b.subs.begin() + first, b.subs.begin() + last);
        for (const Sig& s : removedSigs)
            if (!SyncCounts(rt, b, s)) return false;
        PutRecord(path, WithBody(node, b));
        Changed(formText, "remove-sub", removed, before, "");
        return true;
    }

    // The record types a FormID field may hold, where the field is known: "RT.SIG" or "*.SIG" for a whole subrecord
    // or a FormID list's items, "RT.SIG.path" for a value inside one ("[]" for any index). Each set holds at least
    // every type the Bethesda plugins point at from that field.
    static const std::vector<std::string>* FieldItemTypes(const std::string& rt, const Sig& sig, const std::string& leafPath) {
        static const std::vector<std::string> kInventory = {"ALCH", "AMMO", "ARMO", "BOOK", "INGR", "KEYM",
                                                            "LIGH", "LVLI", "MISC", "SCRL", "SLGM", "WEAP"};
        static const std::map<std::string, std::vector<std::string>> kTypes = {
            // FormID lists (add-item / remove-item, and set of one item)
            {"*.KWDA", {"KYWD"}}, {"*.IDLA", {"IDLE"}}, {"NPC_.PKID", {"PACK"}}, {"OTFT.INAM", {"ARMO", "LVLI"}},
            {"RACE.HNAM", {"HDPT"}}, {"RACE.ENAM", {"EYES"}}, {"CELL.XCLR", {"REGN"}}, {"EQUP.PNAM", {"EQUP"}},
            {"DIAL.INOA", {"INFO"}}, {"DIAL.INOM", {"INFO"}}, {"FSTS.DATA", {"FSTP"}}, {"MUSC.TNAM", {"MUST"}},
            {"MUST.SNAM", {"MUST"}}, {"COLL.CNAM", {"COLL"}},
            // single FormIDs and values inside a subrecord
            {"*.ETYP", {"EQUP"}}, {"*.EITM", {"ENCH"}}, {"*.BIDS", {"IPDS"}}, {"*.BAMT", {"MATT"}},
            {"ARMO.RNAM", {"RACE"}}, {"ARMA.RNAM", {"RACE"}}, {"NPC_.RNAM", {"RACE"}},
            {"ARMO.TNAM", {"ARMO"}}, {"ARMO.MODL", {"ARMA"}}, {"WEAP.CNAM", {"WEAP"}}, {"WEAP.INAM", {"IPDS"}},
            {"ALCH.YNAM", {"SNDR"}}, {"ALCH.ZNAM", {"SNDR"}}, {"AMMO.YNAM", {"SNDR"}}, {"AMMO.ZNAM", {"SNDR"}},
            {"ARMO.YNAM", {"SNDR"}}, {"ARMO.ZNAM", {"SNDR"}}, {"BOOK.YNAM", {"SNDR"}}, {"INGR.YNAM", {"SNDR"}},
            {"INGR.ZNAM", {"SNDR"}}, {"KEYM.YNAM", {"SNDR"}}, {"KEYM.ZNAM", {"SNDR"}}, {"MISC.YNAM", {"SNDR"}},
            {"MISC.ZNAM", {"SNDR"}}, {"WEAP.YNAM", {"SNDR"}}, {"WEAP.ZNAM", {"SNDR"}},
            {"NPC_.CNAM", {"CLAS"}}, {"NPC_.VTCK", {"VTYP"}}, {"NPC_.TPLT", {"NPC_", "LVLN"}}, {"NPC_.HCLF", {"CLFM"}},
            {"NPC_.DOFT", {"OTFT"}}, {"NPC_.SOFT", {"OTFT"}}, {"NPC_.ZNAM", {"CSTY"}}, {"NPC_.INAM", {"LVLI"}},
            {"NPC_.WNAM", {"ARMO"}}, {"NPC_.ANAM", {"ARMO"}}, {"NPC_.FTST", {"TXST"}}, {"NPC_.CRIF", {"FACT"}},
            {"NPC_.PNAM", {"HDPT"}},
            {"BOOK.DATA.teaches", {"SPEL"}},
            {"*.CNTO.[]", kInventory}, {"LVLI.LVLO.reference", kInventory},
            {"LVLN.LVLO.reference", {"NPC_", "LVLN"}}, {"LVSP.LVLO.reference", {"SPEL", "LVSP"}}};
        std::string norm;
        for (size_t i = 0; i < leafPath.size(); ++i) {
            norm.push_back(leafPath[i]);
            if (leafPath[i] == '[') {
                while (i + 1 < leafPath.size() && leafPath[i + 1] != ']') ++i;
            }
        }
        std::string sigText = SigText(sig);
        std::vector<std::string> keys;
        if (!norm.empty()) keys = {rt + "." + sigText + "." + norm, "*." + sigText + "." + norm};
        if (norm.empty() || norm == "[]") {
            keys.push_back(rt + "." + sigText);
            keys.push_back("*." + sigText);
        }
        for (const auto& k : keys)
            if (auto it = kTypes.find(k); it != kTypes.end()) return &it->second;
        return nullptr;
    }

    // A form a FormID field is about to point at must exist, and be of a kind the field holds where that is known.
    // A master's form is looked up in its file in the data folder; without one it is written with a warning.
    bool CheckFormExists(uint32_t item, const std::vector<std::string>* allowed, const std::string& fieldName,
                         const std::string& itemText) {
        std::string type;
        int there = FormTypeOf(item, &type);
        std::string owner = FormKey(item).substr(0, FormKey(item).rfind(':'));
        if (there == 0) return Fail("form_missing", itemText + ": " + owner + " has no record with that ID");
        if (there < 0) {
            Warn(itemText + ": not checked that it exists" + std::string(allowed ? " and is a " + allowed->front() : "") +
                 " (" + owner + " is not in the data folder; give --data)");
        } else if (allowed && std::find(allowed->begin(), allowed->end(), type) == allowed->end()) {
            std::string list;
            for (const auto& t : *allowed) list += (list.empty() ? "" : " or ") + t;
            return Fail("wrong_type", itemText + " is a " + type + "; " + fieldName + " holds " + list);
        }
        return true;
    }

    // set / add-sub of one FormID value. NULL and raw: bytes are not looked up; nor is an index past the master
    // list, which names no file.
    bool CheckFormTarget(const std::string& rt, const Sig& sig, const std::string& leafPath, const Pattern& leaf,
                         const Value& input, const Value& asked) {
        if (!LeafIsFormId(leaf)) return true;
        int64_t v;
        if (!input.ToInt(&v) || v == 0) return true;
        uint32_t stored = static_cast<uint32_t>(v);
        if (stored >> 24 > SelfIndex()) return true;
        std::string fieldName = rt + "." + SigText(sig) + (leafPath.empty() ? "" : leafPath[0] == '[' ? leafPath : "." + leafPath);
        return CheckFormExists(stored, FieldItemTypes(rt, sig, leafPath), fieldName, asked.IsString() ? asked.AsString() : JsonOf(asked));
    }

    // A master's file in the data folder, opened once; null when there is no data folder or it can't be read.
    Document* MasterDocument(uint32_t h) {
        if (e.dataDir_.empty() || h >= e.masters_.size()) return nullptr;
        std::wstring path = e.dataDir_;
        if (path.back() != L'\\' && path.back() != L'/') path += L'\\';
        const std::string& name = e.masters_[h];
        int n = MultiByteToWideChar(CP_UTF8, 0, name.c_str(), -1, nullptr, 0);
        std::wstring w(static_cast<size_t>(std::max(n - 1, 0)), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, name.c_str(), -1, w.data(), n);
        path += w;
        if (auto it = e.sources_.find(path); it != e.sources_.end()) return it->second.get();
        std::string why;
        auto opened = Document::Open(path, &why);
        if (!opened) return nullptr;
        Document* d = opened.get();
        e.sources_[path] = std::move(opened);
        return d;
    }

    // The record type of the form a stored FormID names: this plugin's own, or its master's read from the data
    // folder. 1 found, 0 not there, -1 can't tell (no data folder, or a master's file can't be read). A master's
    // form missing from its own file may be a record a later master (or this plugin) adds under the master's ID;
    // Skyrim.esm:000014 is the player's reference, which the game makes and no file holds.
    int FormTypeOf(uint32_t stored, std::string* type) {
        uint32_t h = stored >> 24, id = stored & 0xFFFFFF;
        if (h >= SelfIndex()) {
            const auto* found = doc.Find(SelfIndex() << 24 | id);
            if (!found || found->empty()) return 0;
            *type = TypeOf(*doc.At((*found)[0]));
            return 1;
        }
        if (id == 0x14 && Lower(e.masters_[h]) == "skyrim.esm") {
            *type = "ACHR";
            return 1;
        }
        if (const auto* found = doc.Find(stored); found && !found->empty()) {
            *type = TypeOf(*doc.At((*found)[0]));
            return 1;
        }
        bool unknown = false;
        for (uint32_t m = h; m < SelfIndex(); ++m) {
            Document* d = MasterDocument(m);
            if (!d) {
                unknown = true;
                continue;
            }
            // The owner's index in that file's own master list (the owner's own file: its own index).
            std::vector<std::string> masters = MastersOf(*d);
            uint32_t index = static_cast<uint32_t>(masters.size());
            if (m != h) {
                index = UINT32_MAX;
                for (size_t i = 0; i < masters.size(); ++i)
                    if (Lower(masters[i]) == Lower(e.masters_[h])) index = static_cast<uint32_t>(i);
                if (index == UINT32_MAX) continue;
            }
            const auto* found = d->Find(index << 24 | id);
            if (!found || found->empty()) continue;
            *type = TypeOf(*d->At((*found)[0]));
            return 1;
        }
        return unknown ? -1 : 0;
    }

    // A FormID into / out of a pure FormID array, like KWDA.
    bool OpFormList(const Value& op, bool add) {
        const std::string& formText = StrOr(op, "form", "");
        Sig sig;
        if (!SigFrom(op.Find("sig"), &sig)) return Fail("bad_op", "needs sig, four characters");
        Path path;
        uint32_t stored;
        if (!FindUnique(formText, op, &path, &stored)) return false;
        const std::string& itemText = StrOr(op, "item", "");
        uint32_t item;
        if (!ResolveForm(itemText, &item)) return false;
        if (add && !CheckReference(item)) return false;
        const Node& node = *doc.At(path);
        std::string rt = TypeOf(node);
        // Only a list of FormIDs as long as its subrecord: not a structure's array, not a fixed-size one.
        const Pattern* pat = cat.Find(rt, SigText(sig));
        if (!pat || !PatternIsFormIdList(*pat)) {
            return Fail("not_a_list", rt + "." + SigText(sig) + " is not a list of FormIDs" +
                                          std::string(pat && !PatternIsLeaf(*pat) ? " (its items are structures, or its length is fixed): use set or add-sub" : ""));
        }
        // The form must exist, and be of a kind the list holds.
        if (add && item != 0 && !CheckFormExists(item, FieldItemTypes(rt, sig, ""), rt + "." + SigText(sig), itemText)) return false;
        OwnedBody b;
        if (!LoadBody(node, &b)) return false;
        std::vector<size_t> occ;
        for (size_t i = 0; i < b.subs.size(); ++i)
            if (b.subs[i].sig == sig) occ.push_back(i);
        const CountedList* counted = nullptr;
        for (const CountedList& c : kCounted)
            if (AppliesTo(c.rt, rt) && SigIs(sig, c.list)) counted = &c;
        size_t countSubs = 0;
        if (counted)
            for (const SubView& s : b.subs) countSubs += SigIs(s.sig, counted->count);
        // Several lists of this kind (a quest's alias keyword lists): which one must be named.
        const bool scoped = occ.size() > 1 || countSubs > 1;
        size_t at = occ.empty() ? SIZE_MAX : occ.back();
        if (scoped) {
            const Value* n = op.Find("occurrence");
            int64_t i = -1;
            if (!n) {
                return Fail("ambiguous_field", rt + " " + formText + " has " + std::to_string(std::max<size_t>(occ.size(), countSubs)) + " " +
                                                   SigText(sig) + " lists (one per alias or group): give occurrence");
            }
            if (!n->ToInt(&i) || i < 0 || static_cast<size_t>(i) >= occ.size()) return Fail("not_found", "no such occurrence of " + SigText(sig));
            at = occ[static_cast<size_t>(i)];
            if (counted && !(at > 0 && SigIs(b.subs[at - 1].sig, counted->count))) {
                return Fail("linked_subrecord", "that " + SigText(sig) + " has no " + counted->count + " right before it to keep its length");
            }
        }
        Bytes list;
        if (at != SIZE_MAX) {
            if (b.subs[at].size % 4) return Fail("not_a_list", SigText(sig) + " is not a list of FormIDs here");
            list.assign(b.subs[at].data, b.subs[at].data + b.subs[at].size);
        }
        size_t found = SIZE_MAX;
        for (size_t k = 0; k + 4 <= list.size(); k += 4)
            if (U32(list.data() + k) == item) found = k;
        bool gone = false;
        if (add) {
            if (found != SIZE_MAX) {
                Changed(formText, "unchanged", SigText(sig), "", itemText);
                return true;
            }
            list.resize(list.size() + 4);
            PutU32(list.data() + list.size() - 4, item);
            if (at != SIZE_MAX) {
                b.Replace(at, std::move(list));
            } else {
                size_t pos = 0;
                // Its own place in the order map (the count then goes where it belongs, before it); else the count's.
                std::string why;
                if (op.Find("after") || op.Find("before") || !SlotByOrder(rt, b, sig, &pos, &why)) {
                    if (!PlaceNew(rt, b, counted ? MakeSig(counted->count) : sig, op, &pos)) return false;
                }
                b.Insert(pos, sig, std::move(list));
            }
        } else {
            if (found == SIZE_MAX) return Fail("not_found", itemText + " is not in " + SigText(sig));
            list.erase(list.begin() + found, list.begin() + found + 4);
            gone = list.empty();
            if (gone) b.subs.erase(b.subs.begin() + at);
            else b.Replace(at, std::move(list));
        }
        if (scoped && counted) {
            // The count right before this list.
            size_t c = at - 1;
            uint64_t n = gone ? 0 : b.subs[at].size / 4;
            if (counted->width < 8 && n >> (8 * counted->width)) {
                return Fail("count_overflow", std::string(counted->count) + " cannot hold " + std::to_string(n));
            }
            if (gone && !counted->keepZero) {
                b.subs.erase(b.subs.begin() + c);
            } else {
                Bytes raw(b.subs[c].data, b.subs[c].data + b.subs[c].size);
                if (raw.size() < static_cast<size_t>(counted->width)) raw.resize(static_cast<size_t>(counted->width));
                for (int k = 0; k < counted->width; ++k) raw[k] = static_cast<uint8_t>(n >> (8 * k));
                b.Replace(c, std::move(raw));
            }
        } else if (!SyncCounts(rt, b, sig)) {
            return false;
        }
        PutRecord(path, WithBody(node, b));
        Changed(formText, add ? "add-item" : "remove-item", SigText(sig), add ? "" : itemText, add ? itemText : "");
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
        if (!insertAt && (type == 2 || type == 3)) {
            // Interior blocks and sub-blocks are written in label order, 0 to 9, whatever order the cells came in.
            for (size_t i = 0; i < p.children.size(); ++i) {
                const Node& c = *p.children[i];
                if (c.isGroup && c.groupType() == type && c.groupLabel() > label) {
                    at = i;
                    break;
                }
            }
        }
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
            if (BoolOr(op, "persistentCell", false)) {
                // A world has one persistent cell, directly under it.
                for (const auto& c : doc.At(kids)->children) {
                    if (!c->isGroup && TypeOf(*c) == "CELL") {
                        return Fail("persistent_cell_exists", parentText + " already has its persistent cell " + FormKey(c->formId()));
                    }
                }
                *group = kids;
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
            if (t == "LAND") {
                // Landscape belongs to an exterior cell, one per cell.
                std::vector<const Node*> chain;
                doc.At(cp, &chain);
                if (chain.size() >= 2 && chain[chain.size() - 2]->isGroup && chain[chain.size() - 2]->groupType() == 3) {
                    return Fail("bad_parent", parentText + " is an interior cell: interior cells have no LAND");
                }
                const Node& up = *doc.At(Path(cp.begin(), cp.end() - 1));
                size_t k = cp.back() + 1;
                if (k < up.children.size() && up.children[k]->isGroup && up.children[k]->groupType() == 6 && up.children[k]->groupLabel() == cell) {
                    for (const auto& g : up.children[k]->children) {
                        if (!g->isGroup) continue;
                        for (const auto& r : g->children)
                            if (!r->isGroup && TypeOf(*r) == "LAND") return Fail("already_here", parentText + " already has its LAND " + FormKey(r->formId()));
                    }
                }
            }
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
        if (!parentText.empty()) return Fail("bad_parent", t + " is a top-level record: it takes no parent");
        *group = TopGroup(type);
        return true;
    }

    // --- add-record --------------------------------------------------------

    bool OpAddRecord(const Value& op) {
        Sig type;
        if (!SigFrom(op.Find("type"), &type)) return Fail("bad_op", "add-record needs type, four characters");
        std::string t = SigText(type);
        if (t == "TES4" || t == "GRUP") return Fail("bad_op", "not a record type you can add");
        // One of each in the game, owned by Skyrim.esm: a plugin overrides them, never adds another.
        if (t == "PLYR") return Fail("bad_op", "PLYR: the player is the engine's form 00000007; a plugin cannot add another");
        if (t == "NAVI") return Fail("bad_op", "NAVI: the game has one navmesh info map, Skyrim.esm's; a plugin overrides it");
        const Value* edidValue = op.Find("edid");
        // The Creation Kit writes no EDID for an empty editor ID.
        if (edidValue && edidValue->IsString() && edidValue->AsString().empty()) edidValue = nullptr;
        if (t == "GMST" && !edidValue) return Fail("bad_op", "a GMST is identified by its EDID: give edid");
        if (edidValue && edidValue->IsString() && !CheckEditorIdFree(edidValue->AsString(), 0)) return false;
        uint32_t flags = 0;
        if (const Value* f = op.Find("flags")) {
            int64_t v;
            if (!f->ToInt(&v)) return Fail("bad_op", "flags must be a number");
            flags = static_cast<uint32_t>(v);
        }
        if (flags & (kFlagCompressed | kFlagDeleted)) return Fail("bad_op", "a new record is neither compressed nor deleted");
        const bool persistentCell = t == "CELL" && BoolOr(op, "persistentCell", false);
        if (persistentCell) flags |= 0x400;  // what makes it the world's persistent cell
        // An ID: the one asked for, or the next free one at or above 0x800.
        const auto& index = doc.Index();
        std::set<uint32_t> used;
        uint32_t self = SelfIndex();
        for (const auto& en : index)
            if (en.first >> 24 >= self) used.insert(en.first & 0xFFFFFF);
        uint32_t id;
        // HEDR's next object ID past 0xFFFFFF means every ID was given out: no wrapping back to 0x800.
        uint32_t next = NextObjectId();
        if (next > 0xFFFFFF && !op.Find("objectId")) return Fail("id_exhausted", "no object IDs left: HEDR's next object ID is past FFFFFF");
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
        if (edidValue) {
            Value spec = Value::Map();
            spec.Set("sig", Value::Str("EDID"));
            spec.Set("value", *edidValue);
            if (!addSub(spec)) return false;
        }
        if (const Value* subs = op.Find("subs")) {
            if (subs->kind() != Value::Kind::List) return Fail("bad_op", "subs must be a list");
            for (const auto& spec : subs->Items())
                if (!addSub(spec)) return false;
        }
        // An exterior cell's XCLC holds its grid, the same one its block groups are labelled with.
        if (t == "CELL" && !StrOr(op, "parent", "").empty() && !persistentCell) {
            const Value* grid = op.Find("grid");
            int64_t x = 0, y = 0;
            if (grid && grid->kind() == Value::Kind::List && grid->Items().size() == 2 && grid->Items()[0].ToInt(&x) && grid->Items()[1].ToInt(&y)) {
                size_t at = FindSub(b, "XCLC");
                if (at == SIZE_MAX) {
                    Bytes xclc(12, 0);
                    PutU32(xclc.data(), static_cast<uint32_t>(x));
                    PutU32(xclc.data() + 4, static_cast<uint32_t>(y));
                    Value spec = Value::Map();
                    spec.Set("sig", Value::Str("XCLC"));
                    spec.Set("raw", Value::Str(HexOf(xclc.data(), xclc.size())));
                    if (!addSub(spec)) return false;
                } else if (b.subs[at].size < 8 || static_cast<int32_t>(U32(b.subs[at].data)) != x ||
                           static_cast<int32_t>(U32(b.subs[at].data + 4)) != y) {
                    return Fail("bad_op", "XCLC and grid name different cells");
                }
            }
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

    // Editor IDs are unique: no other record of this plugin may have this one (compared without case, as the
    // Creation Kit does). `except`: the record being renamed. Only this plugin's records are seen.
    bool CheckEditorIdFree(const std::string& edid, uint32_t except) {
        if (edid.empty()) return true;
        std::string want = Lower(edid);
        std::string clash;
        std::function<void(const Node&)> walk = [&](const Node& n) {
            for (const auto& c : n.children) {
                if (!clash.empty()) return;
                if (c->isGroup) {
                    walk(*c);
                } else if (!SigIs(c->sig(), "TES4") && c->formId() != except && Lower(EditorIdOf(*c)) == want) {
                    clash = TypeOf(*c) + " " + FormKey(c->formId());
                }
            }
        };
        walk(doc.root());
        if (!clash.empty()) return Fail("duplicate_edid", "editor ID " + edid + " is already used by " + clash);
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

    // This plugin loads in the masters group: .esm or .esl, or the ESM flag.
    bool InMastersGroup() const {
        std::string low = Lower(doc.name());
        return EndsWith(low, ".esm") || EndsWith(low, ".esl") || (doc.tes4()->flags() & 0x1) != 0;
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
        if (InMastersGroup() && !mine.masterGroup) {
            return Fail("not_a_master", name + " is an .esp without the ESM flag, so it loads after every plugin of the masters group; " + doc.name() +
                                            " is in that group and would load before its own master");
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
        if (IsLeFormat()) return Fail("le_format", doc.name() + " has HEDR 0.94, the older (Legendary Edition) format: convert it before adding masters");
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
            if (MasterUsed(mm)) continue;
            std::string name = e.masters_[m];
            if (!RemoveMasterAt(mm, force)) return false;
            removed.push_back(name);
            Changed(doc.name(), "clean-masters", name, std::to_string(mm), "");
        }
        if (removed.empty()) Changed(doc.name(), "unchanged", "masters", "", "");
        return true;
    }

    // Anything in the plugin points at master `mm`: a FormID the catalog marks (record and group-label FormIDs
    // included); a null FormID points at nothing.
    bool MasterUsed(uint32_t mm) {
        std::atomic<bool> used{false};
        ByteMap probe = [&used, mm](uint32_t v) {
            if (v != 0 && (v >> 24) == mm) used = true;
            return v;
        };
        RemapStats probeStats;
        RemapTree(probe, {}, SelfIndex(), &probeStats);
        return used;
    }

    // Master `mm` leaves the list (nothing may point at it any more) and the indexes above it move down.
    bool RemoveMasterAt(uint32_t mm, bool force) {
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
                                                    " values may be FormIDs the catalog does not mark: removing " + e.masters_[mm] +
                                                    " would leave them pointing at the old index. See possibleMisses; force to accept.");
            }
            Warn(std::to_string(stats.possible.size()) + " possible FormIDs left as they were");
        }
        doc.SetRoot(root);
        e.LoadHeaderFacts();
        return EditTes4([&](OwnedBody& b) {
            size_t seen = 0;
            for (size_t k = 0; k < b.subs.size(); ++k) {
                if (!SigIs(b.subs[k].sig, "MAST")) continue;
                if (seen++ != mm) continue;
                size_t n = (k + 1 < b.subs.size() && SigIs(b.subs[k + 1].sig, "DATA")) ? 2 : 1;
                b.subs.erase(b.subs.begin() + k, b.subs.begin() + k + n);
                return true;
            }
            return Fail("bad_header", "master " + std::to_string(mm) + " not in the header");
        });
    }

    // Where master `mm` is pointed at, one line per record (an override of its form, or the subrecords holding
    // FormIDs of it) and per group label not right after its own record. The count, and the first `limit` lines.
    size_t UsesOf(uint32_t mm, std::vector<std::string>* first, size_t limit) {
        size_t count = 0;
        auto note = [&](std::string s) {
            ++count;
            if (first->size() < limit) first->push_back(std::move(s));
        };
        std::function<void(const Node&)> walk = [&](const Node& n) {
            uint32_t lastRecord = 0;
            for (const auto& c : n.children) {
                if (c->isGroup) {
                    uint32_t label = c->groupLabel();
                    if (GroupLabelIsForm(c->groupType()) && label != 0 && label >> 24 == mm && label != lastRecord) {
                        note("group (type " + std::to_string(c->groupType()) + ") labelled " + FormKey(label));
                    }
                    walk(*c);
                    continue;
                }
                bool tes4 = SigIs(c->sig(), "TES4");
                std::string rt = SigText(c->sig());
                bool overrides = !tes4 && c->formId() >> 24 == mm;
                if (!tes4) lastRecord = c->formId();
                std::set<std::string> sigs;
                Bytes scratch;
                const uint8_t* body;
                size_t size;
                if (Document::PlainBody(*c, &scratch, &body, &size)) {
                    ParsedBody parsed = ParseBody(body, size);
                    if (parsed.issue == BodyIssue::None) {
                        auto traces = TraceSubs(rt, c->formVersion(), e.localized_, parsed.subs, cat);
                        for (size_t i = 0; i < parsed.subs.size(); ++i) {
                            for (const TraceLeaf& l : traces[i].leaves) {
                                if (!l.pattern || !LeafIsFormId(*l.pattern) || l.size != 4) continue;
                                uint32_t v = U32(parsed.subs[i].data + l.offset);
                                if (v != 0 && v >> 24 == mm) sigs.insert(SigText(parsed.subs[i].sig));
                            }
                        }
                    }
                }
                if (!overrides && sigs.empty()) continue;
                std::string line = rt + " " + (tes4 ? std::string("header") : FormKey(c->formId())) + ":";
                if (overrides) line += " overrides it";
                if (!sigs.empty()) {
                    line += overrides ? "; FormIDs in" : " FormIDs in";
                    for (const auto& sg : sigs) line += " " + sg;
                }
                note(line);
            }
        };
        walk(doc.root());
        return count;
    }

    // remove-master: one master leaves the list. Refused while anything points at it; with redirect, every FormID
    // of it first points at the same object ID in another master (listed, or added here by the load order rules).
    bool OpRemoveMaster(const Value& op) {
        const std::string& name = StrOr(op, "name", "");
        if (name.empty()) return Fail("bad_op", "remove-master needs name");
        if (IsLeFormat()) return Fail("le_format", doc.name() + " has HEDR 0.94, the older (Legendary Edition) format: convert it before editing its masters");
        bool force = BoolOr(op, "force", false);
        auto indexOf = [&](const std::string& n) {
            for (size_t i = 0; i < e.masters_.size(); ++i)
                if (Lower(e.masters_[i]) == Lower(n)) return static_cast<uint32_t>(i);
            return UINT32_MAX;
        };
        uint32_t mm = indexOf(name);
        if (mm == UINT32_MAX) return Fail("not_found", name + " is not a master of " + doc.name());
        std::string stored = e.masters_[mm];
        const std::string& redirect = StrOr(op, "redirect", "");
        if (!redirect.empty()) {
            if (!RedirectMaster(mm, redirect, op)) return false;
            mm = indexOf(stored);  // adding the new master can move it
            if (MasterUsed(mm)) return Fail("master_in_use", stored + " is still pointed at after the redirect");
        } else {
            std::vector<std::string> uses;
            size_t n = UsesOf(mm, &uses, 50);
            if (n) {
                res.uses = uses;
                return Fail("master_in_use", std::to_string(n) + " record(s) or group(s) of " + doc.name() + " point at " + stored +
                                                 " (see uses, the first 50); remove those uses, or give redirect to point them at another master");
            }
        }
        std::vector<uint32_t> own = SelfObjectIds();
        if (e.masters_.size() == 1 && !own.empty() && own.front() < 0x800) {
            return Fail("low_id_needs_master", "own object ID " + Hex6(own.front()) +
                                                   " is below 0x800: with no masters left it would read as one of the engine's own forms");
        }
        if (!RemoveMasterAt(mm, force)) return false;
        Changed(doc.name(), "remove-master", stored, std::to_string(mm), "");
        return true;
    }

    // Every FormID of master `mm` points at the same object ID in `target` instead. With the masters' files
    // (data, or --data), each such form must exist in the target's file with the same record type (force: a
    // warning). Overrides of mm's forms become overrides of the target's.
    bool RedirectMaster(uint32_t mm, const std::string& target, const Value& op) {
        bool force = BoolOr(op, "force", false);
        std::string from = e.masters_[mm];
        if (Lower(target) == Lower(from)) return Fail("bad_op", "redirect names the master being removed");
        if (Lower(target) == Lower(doc.name())) return Fail("bad_op", "a plugin cannot be its own master");
        std::wstring dir = DataDir(op);
        bool listed = false;
        for (const auto& m : e.masters_) listed = listed || Lower(m) == Lower(target);
        if (!listed) {
            if (!AddMaster(target, force, dir, false)) return false;
            for (uint32_t i = 0; i < e.masters_.size(); ++i)
                if (Lower(e.masters_[i]) == Lower(from)) mm = i;
        }
        uint32_t tb = UINT32_MAX;
        for (uint32_t i = 0; i < e.masters_.size(); ++i)
            if (Lower(e.masters_[i]) == Lower(target)) tb = i;
        // The object IDs of mm in use, and the ones this plugin overrides.
        std::mutex mu;
        std::set<uint32_t> ids;
        uint32_t a = mm;
        ByteMap probe = [&mu, &ids, a](uint32_t v) {
            if (v != 0 && v >> 24 == a) {
                std::lock_guard<std::mutex> lock(mu);
                ids.insert(v & 0xFFFFFF);
            }
            return v;
        };
        RemapStats probeStats;
        RemapTree(probe, {}, SelfIndex(), &probeStats);
        std::map<uint32_t, std::string> overridden;  // object ID -> record type
        for (const auto& en : doc.Index()) {
            if (en.first >> 24 != mm || en.second.empty()) continue;
            overridden[en.first & 0xFFFFFF] = TypeOf(*doc.At(en.second[0]));
            if (doc.Find(tb << 24 | (en.first & 0xFFFFFF))) {
                return Fail("duplicate_form", doc.name() + " overrides both " + FormKey(en.first) + " and " + FormKey(tb << 24 | (en.first & 0xFFFFFF)) +
                                                  ": redirected, they would be two records with one FormID");
            }
        }
        for (uint32_t id : ids)
            if (!CheckReference(tb << 24 | id)) return false;
        // Each form must be in the target, as the same type.
        Document* fromDoc = dir.empty() ? nullptr : OpenIn(dir, from);
        Document* toDoc = dir.empty() ? nullptr : OpenIn(dir, target);
        if (!toDoc) {
            Warn("the forms were not checked against " + target + " (its file is not in the data folder; give data or --data)");
        } else {
            uint32_t toSelf = static_cast<uint32_t>(MastersOf(*toDoc).size());
            uint32_t fromSelf = fromDoc ? static_cast<uint32_t>(MastersOf(*fromDoc).size()) : 0;
            std::vector<std::string> missing, wrong;
            for (uint32_t id : ids) {
                const auto* there = toDoc->Find(toSelf << 24 | id);
                if (!there || there->empty()) {
                    missing.push_back(Hex6(id));
                    continue;
                }
                std::string toType = TypeOf(*toDoc->At((*there)[0])), fromType;
                if (auto it = overridden.find(id); it != overridden.end()) {
                    fromType = it->second;
                } else if (fromDoc) {
                    const auto* f = fromDoc->Find(fromSelf << 24 | id);
                    if (f && !f->empty()) fromType = TypeOf(*fromDoc->At((*f)[0]));
                }
                if (!fromType.empty() && fromType != toType) wrong.push_back(Hex6(id) + " (" + fromType + " in " + from + ", " + toType + " in " + target + ")");
            }
            auto listOf = [](const std::vector<std::string>& v) {
                std::string s;
                for (size_t i = 0; i < v.size() && i < 20; ++i) s += (i ? ", " : "") + v[i];
                if (v.size() > 20) s += ", ...";
                return s;
            };
            if (!missing.empty()) {
                if (!force) {
                    return Fail("form_missing", std::to_string(missing.size()) + " object ID(s) of " + from + " in use here are not in " + target + ": " +
                                                    listOf(missing) + "; force to redirect anyway");
                }
                Warn(std::to_string(missing.size()) + " redirected object ID(s) are not in " + target + ": " + listOf(missing));
            }
            if (!wrong.empty()) {
                if (!force) {
                    return Fail("wrong_type", std::to_string(wrong.size()) + " object ID(s) are another record type in " + target + ": " + listOf(wrong) +
                                                  "; force to redirect anyway");
                }
                Warn(std::to_string(wrong.size()) + " redirected object ID(s) are another record type in " + target + ": " + listOf(wrong));
            }
        }
        ByteMap map = [a, tb](uint32_t v) { return v != 0 && v >> 24 == a ? (tb << 24 | (v & 0xFFFFFF)) : v; };
        std::vector<uint32_t> idList(ids.begin(), ids.end());
        RemapStats stats;
        NodePtr root = RemapTree(map, idList, mm, &stats);
        if (!stats.possible.empty()) {
            res.possibleMisses = stats.possible;
            if (!force) {
                return Fail("possible_formids", std::to_string(stats.possible.size()) + " values may be FormIDs of " + from +
                                                    " the catalog does not mark: they would keep pointing at it. See possibleMisses; force to accept.");
            }
            Warn(std::to_string(stats.possible.size()) + " possible FormIDs left as they were");
        }
        doc.SetRoot(root);
        e.LoadHeaderFacts();
        if (!SortOnam()) return false;
        Changed(doc.name(), "redirect-master", from, "", target + " (" + std::to_string(ids.size()) + " object IDs)");
        return true;
    }

    // ONAM in ascending order (a remap can change the order of its entries).
    bool SortOnam() {
        if (!HasOnam()) return true;
        return EditTes4([&](OwnedBody& b) {
            size_t i = FindSub(b, "ONAM");
            std::vector<uint32_t> ids;
            for (size_t k = 0; k + 4 <= b.subs[i].size; k += 4) ids.push_back(U32(b.subs[i].data + k));
            if (std::is_sorted(ids.begin(), ids.end())) return true;
            std::sort(ids.begin(), ids.end());
            WriteOnam(b, i, ids);
            return true;
        });
    }

    // A plugin file in `dir`, opened once and kept; null when it can't be read.
    Document* OpenIn(const std::wstring& dir, const std::string& name) {
        std::wstring path = dir;
        if (!path.empty() && path.back() != L'\\' && path.back() != L'/') path += L'\\';
        int n = MultiByteToWideChar(CP_UTF8, 0, name.c_str(), -1, nullptr, 0);
        std::wstring w(static_cast<size_t>(std::max(n - 1, 0)), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, name.c_str(), -1, w.data(), n);
        path += w;
        if (auto it = e.sources_.find(path); it != e.sources_.end()) return it->second.get();
        std::string why;
        auto opened = Document::Open(path, &why);
        if (!opened) return nullptr;
        Document* d = opened.get();
        e.sources_[path] = std::move(opened);
        return d;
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
        return c;
    }

    // A localized source into a plugin that isn't: each text field's string ID
    // becomes its text, read from the source's strings. Without this the field
    // would read as garbage, which is the damage this avoids.
    const StringTables* inlineFrom = nullptr;
    std::wstring copyMasterDir;  // where copy-as-override finds the masters it adds: data, --data, else the source's folder
    bool forceMissingText = false;

    bool InlineStrings(Node* c, const std::string& rt) {
        Bytes scratch;
        const uint8_t* body;
        size_t size;
        if (!Document::PlainBody(*c, &scratch, &body, &size)) return Fail("opaque_record", rt + ": will not inflate");
        ParsedBody parsed = ParseBody(body, size);
        if (parsed.issue != BodyIssue::None) return Fail("opaque_record", rt + ": cannot split the body to convert its text");
        auto traces = TraceSubs(rt, c->formVersion(), true, parsed.subs, cat);
        std::deque<Bytes> converted;
        bool any = false;
        for (size_t i = 0; i < parsed.subs.size(); ++i) {
            SubView& s = parsed.subs[i];
            std::vector<const TraceLeaf*> texts;
            for (const TraceLeaf& l : traces[i].leaves) {
                if (l.pattern && l.size == 4 && LeafTypeName(*l.pattern) == "lstring") texts.push_back(&l);
            }
            if (texts.empty()) continue;
            Bytes out;
            size_t at = 0;
            for (const TraceLeaf* l : texts) {
                out.insert(out.end(), s.data + at, s.data + l->offset);
                uint32_t id = U32(s.data + l->offset);
                std::string text;
                if (id) {
                    const std::string* found = inlineFrom->Find(id, cat.LstringClass(rt, SigText(s.sig)));
                    if (found) {
                        text = *found;
                    } else if (!forceMissingText) {
                        return Fail("string_missing", rt + "." + SigText(s.sig) + ": no text for string ID " + std::to_string(id) + " in the source's strings; force to write it empty");
                    } else {
                        Warn(rt + "." + SigText(s.sig) + ": no text for string ID " + std::to_string(id) + ": written empty");
                    }
                }
                Bytes enc;
                std::string err;
                if (!EncodeLeaf(*l->pattern, Value::Str(text), nullptr, 0, false, &enc, &err)) return Fail("bad_value", err);
                out.insert(out.end(), enc.begin(), enc.end());
                at = l->offset + l->size;
            }
            out.insert(out.end(), s.data + at, s.data + s.size);
            converted.push_back(std::move(out));
            s.data = converted.back().data();
            s.size = converted.back().size();
            s.viaXxxx = s.size > 0xFFFF;
            s.sizeField = s.viaXxxx ? 0 : static_cast<uint16_t>(s.size);
            any = true;
        }
        if (!any) return true;
        auto plain = std::make_shared<Bytes>();
        EmitBody(parsed.subs, plain.get());
        c->plain = plain;
        c->stored = nullptr;
        c->storedSize = 0;
        c->owned.reset();
        return true;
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
        if (localizedSrc && !e.localized_) {
            // Text comes along as text.
            std::string language = StrOr(op, "language", "english");
            std::string base = src->name().substr(0, src->name().find_last_of('.'));
            auto& tables = e.sourceStrings_[Lower(src->name()) + "|" + language];
            if (!tables) {
                tables = std::make_unique<StringTables>();
                const std::wstring& srcPath = src->path();
                size_t slash = srcPath.find_last_of(L"\\/");
                tables->Load(slash == std::wstring::npos ? std::wstring(L".\\") : srcPath.substr(0, slash + 1), base, language);
            }
            forceMissingText = BoolOr(op, "force", false);
            if (tables->empty() && !forceMissingText) {
                return Fail("strings_missing", src->name() + " is localized and " + doc.name() + " is not, and no " + language + " strings were found beside the source; force to write its text empty");
            }
            inlineFrom = tables.get();
        } else if (!localizedSrc && e.localized_) {
            if (!BoolOr(op, "force", false)) {
                return Fail("localized_mismatch", doc.name() + " is localized and the source is not: its text cannot become string IDs here; force to keep inline text under the flag");
            }
            Warn("inline text under the localized flag: the record's text fields will not read correctly");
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
            flags &= ~kFlagCompressed;  // a deleted record is written plain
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
        std::string rt = TypeOf(node);
        if (IsPlacedType(rt) && ((before ^ after) & 0x400)) {
            // Persistent placed references sit in their cell's persistent group (8), temporary ones in the
            // temporary group (9); an override's ONAM entry follows (temporary ones only).
            if (!MovePlaced(path, c, (after & 0x400) != 0, BoolOr(op, "force", false), formText)) return false;
            if (!SyncOnam(rt, (after & 0x400) ? before : after, stored, (after & 0x400) == 0)) return false;
        } else {
            PutRecord(path, c);
        }
        char a[16], b[16];
        snprintf(a, sizeof(a), "%08X", before);
        snprintf(b, sizeof(b), "%08X", after);
        Changed(formText, "set-flags", "flags", a, b);
        return true;
    }

    // A placed reference whose Persistent flag changed, into the group of its cell that matches: persistent (8)
    // or temporary (9). Interior cells only: an exterior cell's persistent references live in the world's
    // persistent cell, which is refused (force: the flag only, the record stays where it is).
    bool MovePlaced(const Path& path, const NodePtr& rec, bool persistent, bool force, const std::string& formText) {
        std::vector<const Node*> chain;
        doc.At(path, &chain);
        NodePtr keepAlive = doc.rootPtr();
        const Node* g = chain.size() >= 2 ? chain[chain.size() - 2] : nullptr;
        const Node* kids = chain.size() >= 3 ? chain[chain.size() - 3] : nullptr;
        const Node* holder = chain.size() >= 4 ? chain[chain.size() - 4] : nullptr;
        bool inCell = g && g->isGroup && (g->groupType() == 8 || g->groupType() == 9 || g->groupType() == 10) && kids && kids->isGroup &&
                      kids->groupType() == 6;
        if (!inCell) {
            PutRecord(path, rec);
            return true;
        }
        uint32_t want = persistent ? 8 : 9;
        if (g->groupType() == want || (!persistent && g->groupType() == 10)) {
            PutRecord(path, rec);
            return true;
        }
        bool interior = holder && holder->isGroup && holder->groupType() == 3;
        if (!interior) {
            if (!force) {
                return Fail("bad_op", formText + " is in an exterior cell: its persistent references live in the world's persistent cell, "
                                                 "which set-flags does not move it to; force sets the flag only");
            }
            Warn(formText + ": the flag changed, the record stays in its group");
            PutRecord(path, rec);
            return true;
        }
        uint32_t cell = kids->groupLabel();
        Path groupPath(path.begin(), path.end() - 1);
        Path kidsPath(path.begin(), path.end() - 2);
        doc.SetRoot(doc.Replaced(path, nullptr));
        if (doc.At(groupPath)->children.empty()) doc.SetRoot(doc.Replaced(groupPath, nullptr));
        Path target = ChildGroup(kidsPath, want, cell);
        AppendRecord(target, rec);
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

    // HEDR's version as stored (0 when there is no usable HEDR).
    float HedrVersion() {
        OwnedBody b;
        if (!LoadBody(*doc.tes4(), &b)) return 0;
        size_t i = FindSub(b, "HEDR");
        if (i == SIZE_MAX || b.subs[i].size < 12) return 0;
        float f;
        std::memcpy(&f, b.subs[i].data, 4);
        return f;
    }

    // An older format (HEDR 0.94): converting it is no header edit.
    bool IsLeFormat() const { return e.version_ > 0 && e.version_ < 1.695f; }

    // The first value that HEDR 1.70 can't hold: an own object ID below 0x800, or a reference below 0x800 into a
    // master other than Skyrim.esm (both read as Skyrim.esm's forms below 1.71). Empty when there is none.
    std::string NeedsVersion171() {
        std::vector<uint32_t> own = SelfObjectIds();
        uint32_t self = SelfIndex();
        if (!own.empty() && own.front() < 0x800) return "own object ID " + Hex6(own.front());
        if (self == 0) return {};  // no masters: low IDs under index 00 are the engine's own forms
        std::mutex mu;
        uint32_t first = 0;
        std::vector<std::string> masters = e.masters_;
        ByteMap probe = [&](uint32_t v) {
            uint32_t h = v >> 24, id = v & 0xFFFFFF;
            if (v == 0 || id >= 0x800 || h >= masters.size() || Lower(masters[h]) == "skyrim.esm") return v;
            std::lock_guard<std::mutex> lock(mu);
            if (first == 0 || v < first) first = v;
            return v;
        };
        RemapStats stats;
        RemapTree(probe, {}, self, &stats);
        if (first == 0) return {};
        return "a reference to " + FormKey(first);
    }

    // set-header nextObjectId: a hex text ("0x000900", "000900") or a number.
    static bool ParseObjectId(const Value& v, uint32_t* out) {
        if (v.IsString()) {
            std::string s = v.AsString();
            if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s = s.substr(2);
            if (s.empty() || s.size() > 8 || s.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) return false;
            *out = static_cast<uint32_t>(strtoul(s.c_str(), nullptr, 16));
            return true;
        }
        int64_t i = 0;
        if (v.kind() != Value::Kind::Int || !v.ToInt(&i) || i < 0 || i > 0xFFFFFFFFLL) return false;
        *out = static_cast<uint32_t>(i);
        return true;
    }

    bool OpSetHeader(const Value& op) {
        std::string self = doc.name();
        // Every key is checked before anything changes: a key this op doesn't know is refused, not ignored.
        static const char* const kKeys[] = {"op", "author", "description", "version", "esm", "esl", "nextObjectId", "force"};
        for (const auto& kv : op.Members()) {
            const std::string& k = kv.first;
            if (std::any_of(std::begin(kKeys), std::end(kKeys), [&](const char* x) { return k == x; })) continue;
            if (k == "localized") return Fail("bad_op", "changing the localized flag changes how every text field reads; not supported");
            if (k == "intv" || k == "incc" || k == "recordCount" || k == "count" || k == "onam") {
                return Fail("bad_op", k + " is derived from the records and kept by the editor; it can't be set by hand");
            }
            if (k == "medium") return Fail("bad_op", "Skyrim Special Edition has no medium plugins");
            return Fail("bad_op", "set-header has no key " + k + "; the keys are author, description, version, esm, esl, nextObjectId (and force)");
        }
        for (const char* key : {"author", "description"}) {
            const Value* v = op.Find(key);
            if (v && v->IsString() && v->AsString().find('\0') != std::string::npos) {
                return Fail("bad_value", std::string(key) + " holds a NUL character, which would end the text there");
            }
        }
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
            // Only the versions Skyrim plugins are written in: 1.71, 1.70 (Skyrim Special Edition) and 0.94 (the older
            // format). The game refuses files newer than 1.71.
            if (d != 1.71 && d != 1.7 && d != 0.94) {
                return Fail("bad_op", "version " + JsonOf(*v) + " is not one Skyrim plugins are written in: give 1.71, 1.70 or 0.94");
            }
            float f = static_cast<float>(d);
            float now = HedrVersion();
            if (now == f) {
                Changed(self, "unchanged", "version");
            } else if (IsLeFormat() || d == 0.94) {
                return Fail("le_format", "HEDR 0.94 is the older (Legendary Edition) format; converting a plugin to or from it is not a header edit");
            } else if (d == 1.7) {
                std::string low = NeedsVersion171();
                if (!low.empty()) {
                    return Fail("low_id_needs_171", low + " is below 0x800: with HEDR 1.70 it would read as a Skyrim.esm form, so the plugin needs 1.71");
                }
            }
            if (now != f && !EditTes4([&](OwnedBody& b) {
                    size_t i = FindSub(b, "HEDR");
                    if (i == SIZE_MAX || b.subs[i].size < 12) return Fail("bad_header", "no usable HEDR");
                    Bytes h(b.subs[i].data, b.subs[i].data + b.subs[i].size);
                    std::memcpy(h.data(), &f, 4);
                    b.Replace(i, std::move(h));
                    return true;
                })) {
                return false;
            }
            if (now != f) {
                char was[32];
                snprintf(was, sizeof(was), "%.2f", now);
                Changed(self, "set-header", "version", was, JsonOf(*v));
            }
        }
        if (const Value* v = op.Find("nextObjectId")) {
            uint32_t next = 0;
            if (!ParseObjectId(*v, &next)) return Fail("bad_op", "nextObjectId must be an object ID: hex text such as \"0x000900\", or a number");
            uint32_t now = NextObjectId();
            std::vector<uint32_t> ids = SelfObjectIds();
            if (next == now) {
                Changed(self, "unchanged", "nextObjectId");
            } else {
                if (!ids.empty() && (next & 0xFFFFFF) <= ids.back()) {
                    if (!BoolOr(op, "force", false)) {
                        return Fail("id_in_use", "next object ID " + Hex6(next) + " is at or below " + Hex6(ids.back()) +
                                                     ", an object ID this plugin already uses: new forms would collide with it; force to set it anyway");
                    }
                    Warn("next object ID " + Hex6(next) + " is at or below the highest own object ID " + Hex6(ids.back()));
                }
                if ((doc.tes4()->flags() & 0x200) && (next & 0xFFFFFF) > 0xFFF) {
                    Warn("next object ID " + Hex6(next) + " is past 0xFFF in a light plugin (common in real plugins; new forms still take free light IDs)");
                }
                if (!EditTes4([&](OwnedBody& b) {
                        size_t i = FindSub(b, "HEDR");
                        if (i == SIZE_MAX || b.subs[i].size < 12) return Fail("bad_header", "no usable HEDR");
                        Bytes h(b.subs[i].data, b.subs[i].data + b.subs[i].size);
                        PutU32(h.data() + 8, next);
                        b.Replace(i, std::move(h));
                        return true;
                    })) {
                    return false;
                }
                char a[16], c[16];
                snprintf(a, sizeof(a), "%08X", now);
                snprintf(c, sizeof(c), "%08X", next);
                Changed(self, "set-header", "nextObjectId", a, c);
            }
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
        if (!setFlag("esm", 0x1) || !setFlag("esl", 0x200)) return false;
        return true;
    }

    // The editor ID of a record node ("" when it has none or the body can't be read).
    static std::string EditorIdOf(const Node& n) {
        Bytes scratch;
        const uint8_t* body;
        size_t size;
        if (!Document::PlainBody(n, &scratch, &body, &size)) return {};
        ParsedBody parsed = ParseBody(body, size);
        for (const auto& sub : parsed.subs)
            if (SigIs(sub.sig, "EDID")) return std::string(reinterpret_cast<const char*>(sub.data), strnlen(reinterpret_cast<const char*>(sub.data), sub.size));
        return {};
    }

    // apply-map: a FormID map document (see formid_map.h) applied to this plugin. When the plugin is the map's
    // plugin, its own records take their new IDs; when the map's plugin is one of its masters, every FormID that
    // points at a renumbered record of it is rewritten (fields, overrides of its records, group labels). Same
    // remap and audit as add-master. The file is matched to the map by CRC32: the renumbered or updated copy is
    // "unchanged", a copy the map was not made from is refused (force to apply anyway).
    bool OpApplyMap(const Value& op) {
        const std::string& mapArg = StrOr(op, "map", "");
        if (mapArg.empty()) return Fail("bad_op", "apply-map needs map (a map document, .json or .csv)");
        bool force = BoolOr(op, "force", false);
        int wn = MultiByteToWideChar(CP_UTF8, 0, mapArg.c_str(), -1, nullptr, 0);
        std::wstring mapPath(static_cast<size_t>(std::max(wn - 1, 0)), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, mapArg.c_str(), -1, mapPath.data(), wn);
        auto applied = std::make_shared<MapApplied>();
        applied->mapPath = mapPath;
        std::string err;
        if (!ReadMapDocument(mapPath, &applied->source, &err)) return Fail("bad_map", err);
        MapDocument& m = applied->source;
        const std::string target = StrOr(op, "target", m.plugin);

        const uint32_t self = SelfIndex();
        uint32_t t = UINT32_MAX;
        applied->asTarget = Lower(target) == Lower(doc.name());
        if (applied->asTarget) {
            t = self;
        } else {
            for (size_t i = 0; i < e.masters_.size(); ++i)
                if (Lower(e.masters_[i]) == Lower(target)) t = static_cast<uint32_t>(i);
            if (t == UINT32_MAX) return Fail("not_a_dependent", doc.name() + " is not " + target + " and does not have it as a master");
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
                    if (!force) {
                        return Fail("map_mismatch", "this file (CRC32 " + tid.crc32 + ") is not the copy the map was made from (CRC32 " + m.original.crc32 +
                                                        "); force to apply anyway");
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

        // Injected records: records of this dependent that carry the target's index but are none of the target's
        // records (the map lists every record the target owns, renumbered or not). The renumbering gave them no
        // new ID, so keeping theirs could leave them outside the light range or on an ID another record now has.
        // Never kept silently: refused, always.
        if (!applied->asTarget) {
            std::set<uint32_t> known;
            for (const auto& r : m.rows) {
                known.insert(r.oldId);
                if (r.placed) known.insert(r.newId);
            }
            std::vector<std::string> injected;
            for (const Node* r : records) {
                if (SigIs(r->sig(), "TES4") || r->formId() >> 24 != t) continue;
                if (known.count(r->formId() & 0xFFFFFF)) continue;
                if (injected.size() < 50) {
                    std::string edid = EditorIdOf(*r);
                    injected.push_back(SigText(r->sig()) + " " + target + ":" + Hex6(r->formId()) + (edid.empty() ? "" : " " + edid));
                }
                else if (injected.size() == 50) injected.push_back("...");
            }
            if (!injected.empty()) {
                res.possibleMisses = injected;
                return Fail("injected_records", doc.name() + " injects " + std::to_string(injected.size() > 50 ? 51 : injected.size()) +
                                                    (injected.size() > 50 ? "+" : "") + " record(s) into " + target +
                                                    " (records with its index that are not its records): an anomalous patch, most likely out of "
                                                    "date for this version of " + target + ", and it should be replaced. It is left as it was; "
                                                    "its injected IDs are never kept against the new map. Listed in possibleMisses.");
            }
        }

        // A dependent against the map (after the injected check: a copy marked "updated" can still hold injected records).
        FileIdentity id;
        if (!applied->asTarget && !doc.path().empty() && IdentityOf(doc.path(), &id)) {
            for (const auto& d : m.dependents) {
                if (Lower(d.plugin) == Lower(doc.name()) && d.updated.known && id.crc32 == d.updated.crc32) {
                    Changed(doc.name(), "unchanged", "apply-map", "", "already updated (CRC32 matches the map's updated copy)");
                    return true;
                }
            }
        }

        // What points at the target (dependent): for the document's mini-map.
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
        }

        if (renum.empty() || (!applied->asTarget && applied->used.empty())) {
            Changed(doc.name(), "unchanged", "apply-map", "", applied->asTarget ? "the map renumbers nothing" : "uses none of the renumbered records");
            res.mapApplied = applied;
            return true;
        }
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
            if (!force) {
                return Fail("possible_formids", std::to_string(stats.possible.size()) +
                                                    " value(s) hold the ID of a renumbered record where the catalog does not mark a FormID, so they would keep "
                                                    "the old ID. Either that field signature does not belong in that record, or the catalog is missing a "
                                                    "FormID there: both need looking into (report it). Listed in possibleMisses; force keeps them as they are.");
            }
            Warn(std::to_string(stats.possible.size()) + " possible FormIDs left as they were");
        }
        doc.SetRoot(root);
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
            std::vector<uint32_t> own = SelfObjectIds();
            while (std::binary_search(own.begin(), own.end(), next)) ++next;
            uint32_t before = NextObjectId();
            if (next != before) {
                if (!RefreshHedr(next)) return false;
                Changed(doc.name(), "apply-map", "HEDR next object ID", Hex6(before), Hex6(next));
            }
        }
        size_t n = isTarget ? renum.size() : applied->used.size();
        Changed(doc.name(), "apply-map", target, "", std::to_string(n) + (isTarget ? " record(s) renumbered" : " renumbered record(s) of " + target + " now pointed at by their new IDs"));
        res.mapApplied = applied;
        return true;
    }

    bool Dispatch(const Value& op) {
        if (op.kind() != Value::Kind::Map) return Fail("bad_op", "an op is a JSON object");
        const std::string& name = StrOr(op, "op", "");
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
        if (name == "remove-master") return OpRemoveMaster(op);
        if (name == "rebuild-onam") return OpRebuildOnam(op);
        if (name == "sort-masters") return OpSortMasters(op);
        if (name == "set-flags") return OpSetFlags(op);
        if (name == "set-form-version") return OpSetFormVersion(op);
        if (name == "set-header") return OpSetHeader(op);
        if (name == "apply-map") return OpApplyMap(op);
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
    std::vector<InjectedRecord> out;
    auto masters = Editor::Impl::MastersOf(d);
    uint32_t t = UINT32_MAX;
    for (size_t i = 0; i < masters.size(); ++i)
        if (Lower(masters[i]) == Lower(target)) t = static_cast<uint32_t>(i);
    if (t == UINT32_MAX) return out;
    std::set<uint32_t> known;
    for (const auto& r : m.rows) {
        known.insert(r.oldId);
        if (r.placed) known.insert(r.newId);
    }
    std::set<uint32_t> seen;
    std::function<void(const Node&)> walk = [&](const Node& n) {
        for (const auto& c : n.children) {
            if (c->isGroup) {
                walk(*c);
                continue;
            }
            uint32_t id = c->formId();
            if (SigIs(c->sig(), "TES4") || id >> 24 != t || known.count(id & 0xFFFFFF) || !seen.insert(id & 0xFFFFFF).second) continue;
            out.push_back({id & 0xFFFFFF, SigText(c->sig()), Editor::Impl::EditorIdOf(*c)});
        }
    };
    walk(d.root());
    std::sort(out.begin(), out.end(), [](const InjectedRecord& a, const InjectedRecord& b) { return a.objectId < b.objectId; });
    return out;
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
        LoadHeaderFacts();
        impl.res.changes.clear();
        return impl.res;
    }
    if (doc_->rootPtr() != before) {
        undo_.push_back(before);
        redo_.clear();
    }
    return impl.res;
}

bool Editor::Undo() {
    if (undo_.empty()) return false;
    redo_.push_back(doc_->rootPtr());
    doc_->SetRoot(undo_.back());
    undo_.pop_back();
    LoadHeaderFacts();
    return true;
}

bool Editor::Redo() {
    if (redo_.empty()) return false;
    undo_.push_back(doc_->rootPtr());
    doc_->SetRoot(redo_.back());
    redo_.pop_back();
    LoadHeaderFacts();
    return true;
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
    Bytes bytes;
    if (!doc_->Serialize(&bytes, {}, error)) return false;
    // It must read back before it replaces anything.
    std::string reread;
    if (!Document::FromMemory(bytes.data(), bytes.size(), doc_->name(), &reread)) {
        *error = "internal: the result does not read back: " + reread;
        return false;
    }
    std::wstring temp = full + L".skqeedit.tmp";
    {
        std::ofstream f(temp.c_str(), std::ios::binary | std::ios::trunc);
        if (!f) {
            *error = "cannot create the output file";
            return false;
        }
        f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        f.flush();
        if (!f) {
            *error = "write failed";
            return false;
        }
    }
    // A rename, never a write into the old file: a hard link (Vortex) is
    // replaced here rather than written through into Data.
    if (!MoveFileExW(temp.c_str(), full.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        *error = "cannot rename the output into place (error " + std::to_string(GetLastError()) + ")";
        DeleteFileW(temp.c_str());
        return false;
    }
    original_ = doc_->rootPtr();
    return true;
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
      ("skqeedit show" lists every path of a record with its bytes); one
      component of a colour: CNAM[2] (or CNAM.[2]). A FormID value is
      Owner.esm:XXXXXX: the record must exist, and be of the kind the field
      holds where that is known (form_missing, wrong_type); a master's form is
      checked in its file in data (--data), else written with a warning. Enum
      names in any case. Flags: a list of names, or {"add":[..],"remove":[..]}.
      Any value: "raw:<hex>" for exact bytes. Asking for the value it already
      shows changes nothing. Refused: a change of a value later data depends on
      that gives that data another layout (a union's key, a size; a change that
      keeps the layout is made), a catalog row whose layout is in question, a
      list's count (KSIZ ...) while the list is there; force accepts these.
      true / false only fit a bool value. EDID:
      unique in the plugin (duplicate_edid), "" removes it, a GMST override's
      is refused (force).
  {"op":"set","form":F,"field":"DATA","raw":"0A0B..."}
      A whole subrecord's bytes; the catalog is not involved.
  {"op":"add-sub","form":F,"sig":"FULL","value":"Name"}   or "raw":"hex"
  {"op":"add-sub","form":F,"sig":"QNAM","value":{"Red":198,"Green":176,"Blue":168}}
      A structure from named values: the smallest layout that has them all,
      values not given left at zero (listed in a warning). With no value nor
      raw: the smallest layout, all zero (a marker stays empty).
      At its place in the Creation Kit's order (after the last one of its run,
      and after that item's followers), or "after"/"before":"SIG" ("after" an
      item: past its followers). Nothing else moves. A list's count follows
      (KSIZ, COCT, SPCT, LLCT, CITC, PRKZ, IDLC, SMQN QNAM); one that would not
      fit (LLCT, IDLC: 255) is refused (count_overflow).
  {"op":"remove-sub","form":F,"sig":"KWDA"[,"occurrence":n]}
      Takes its followers along (CNTO+COED, CTDA+CIS1/2, MODL+MODT/MODS, an
      effect's EFIT and conditions, the parts of a FURN marker, HDPT extra
      part, REGN area, MESG button, AVIF perk node, DEBR model).
  {"op":"add-item","form":F,"sig":"KWDA","item":"Skyrim.esm:01E718"}, {"op":"remove-item",...}
      A FormID in or out of a list held in one subrecord (a FormID list, not
      structures or a fixed length: not_a_list); its count follows. The item
      must be a record, of the kind the list holds where that is known
      (form_missing, wrong_type); a master's form is checked in its file in
      data (--data), else written with a warning. Several lists of the kind in
      one record (alias keywords): give "occurrence".
  {"op":"add-record","type":"WEAP","edid":"MySword","subs":[{"sig":"FULL","value":"x"},..]
                     [,"parent":CELL|DIAL|WRLD][,"flags":n][,"objectId":"000900"]
                     [,"grid":[x,y]][,"persistentCell":true]}
      A new form at the next free object ID (none past FFFFFF: id_exhausted).
      Records under a CELL, DIAL or WRLD name it in parent; other types take
      none. An exterior CELL gets XCLC from grid; persistentCell makes the
      world's one persistent cell. Refused: PLYR, NAVI, a GMST without edid, a
      second LAND in a cell or one in an interior cell, an editor ID another
      record has. edid "" writes no EDID. Result: newForm.
  {"op":"copy-as-override","from":"path\\Source.esm","form":"Skyrim.esm:012EB7"[,"replace":true]}
      A record from another plugin, with its group chain and parent records
      (a REFR brings its CELL, a CELL its WRLD). Unchanged bytes where the two
      plugins' master lists agree; FormIDs remapped where they don't; masters
      added as needed, placed as add-master places them, from the files in
      data (or --data), else in the source's folder.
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
      Refused: a plugin of the masters group (.esm, .esl or ESM-flagged) taking
      an .esp without the ESM flag as a master (not_a_master); a HEDR 0.94
      target (le_format).
  {"op":"remove-master","name":"Other.esm"[,"redirect":"Another.esm"][,"data":"<folder>"][,"force":true]}
      One master leaves the list and the indexes above it move down. Refused
      while anything points at it (master_in_use; uses lists the records and
      groups, the first 50). redirect first points every FormID of it at the
      same object ID in another master (listed, or added as add-master adds
      it); overrides of its forms become overrides of the other's. With the
      masters' files in data (or --data) each such form must exist there as
      the same record type (form_missing, wrong_type; force accepts them with
      a warning); without them it is not checked. Removing the last master
      while an own object ID is below 0x800 is refused (low_id_needs_master).
  {"op":"sort-masters"[,"data":"<folder>"]}
      Sorts the masters under the load order rules: the masters group first,
      every master before the plugins that depend on it, then --load-order (or
      the current order). FormIDs pointing at moved masters are rewritten.
  {"op":"clean-masters"[,"force":true]}
      Every master nothing points at is removed and the
      indexes above it move down. Values that look like FormIDs of this plugin
      the catalog doesn't mark refuse it unless force.
  {"op":"set-flags","form":F,"set":"0x400","clear":"0x0"}
      Persistent on a placed reference of an interior cell moves it to the
      cell's persistent or temporary group, and its ONAM entry follows; in an
      exterior cell it is refused (force: the flag only).
  {"op":"set-form-version","form":F,"version":43}
      The record header's form version only, for tests; the body is not converted.
  {"op":"set-header","author":"..","description":"..","version":1.71,"esm":true,"esl":true,"nextObjectId":"0x000900"}
      esm/esl: true sets the flag, false clears it. esl:true is refused while an
      object ID is past 0xFFF (compact first), or below 0x800 with HEDR 1.70
      (give version 1.71 in the same op). version: 1.71, 1.70 or 0.94 only;
      1.70 is refused while an own object ID, or a reference into a master
      other than Skyrim.esm, is below 0x800 (low_id_needs_171); to or from
      0.94 is a conversion, refused (le_format). nextObjectId at or below the
      highest own object ID is refused unless force. A NUL in author or
      description is refused. Any other key is refused: INTV, INCC, the record
      count and ONAM follow the records; the localized flag is not changed here.
  {"op":"rebuild-onam"}
      ONAM made again from the records: every override of a temporary placed
      reference (REFR, ACHR and the other placed types), LAND and NAVM,
      deleted ones included, sorted. Only for a plugin that keeps ONAM or is
      ESM-flagged (the game reads it only from masters).
  {"op":"apply-map","map":"X.esp.json"[,"target":"X.esp"][,"force":true]}
      A FormID map document (.json or .csv: old_id,new_id per record, from a
      compaction) applied to this plugin. If it is the map's plugin, its records
      take their new IDs; if the map's plugin is one of its masters, every
      reference to a renumbered record (fields, overrides, group labels) is
      rewritten. The copy the map says was renumbered or updated (by CRC32) is
      left unchanged; a copy the map wasn't made from is refused unless force.
      A dependent that injects records into the map's plugin (its index, not its
      records) is an anomalous patch: refused alone, left as it was and reported
      with --dependents (the rest are updated). After review, --accept-injections
      <patch> (repeatable) renumbers its injected records down from 0xFFF if all
      those IDs are free (else nothing is written); they join the map as rows
      "injected by <patch>; accepted by the user". Values holding a renumbered record's ID
      where the catalog marks no FormID (a stray field or a catalog gap: report
      it) refuse it unless force. The map document is written after the save to
      skqe-ESLification\<plugin>.json/.csv beside the output (--map-doc <file>
      elsewhere, --no-map-doc skips it). --dependents --load-order <plugins.txt>
      --data <folder>: the map's plugin, then every plugin of the load order that
      has it as a master, written beside --out; all checked first, nothing
      written if any is refused.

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
    strings("uses", r.uses);
    return JsonOf(v);
}

}  // namespace skqe::edit
