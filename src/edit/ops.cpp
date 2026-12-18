#include "edit/ops.h"
#include "side_files.h"
#include "edit/check.h"
#include "edit/counts.h"
#include "edit/crash_rules.h"
#include "edit/cycles.h"
#include "edit/field_model.h"
#include "edit/journal.h"
#include "inflate.h"
#include "edit/persistence.h"

#include "platform/platform.h"

#include "edit/upgrade_le.h"
#include "edit/vmad.h"
#include "edit/nav_doormarker.h"
#include "edit/nav_geometry.h"
#include "db_build.h"
#include "edit/nav_finalize.h"
#include "edit/nav_finalize_view.h"
#include "edit/nav_nvpp.h"
#include "edit/nav_ops.h"
#include "edit/nav_prims.h"
#include "data_files.h"
#include "itm.h"
#include "plugin.h"
#include "pattern_value.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <climits>
#include <cmath>
#include <cstring>
#include <deque>
#include <limits>
#include <filesystem>
#include <fstream>
#include <functional>
#include <set>
#include <unordered_map>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>
#include <tuple>

#include <sqlite3.h>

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

bool FileIdOf(const std::wstring& p, skqe::platform::FileIdentity* info);  // below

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

std::string StrOr(const Value& op, const char* key, const std::string& dflt) {
    const Value* v = op.Find(key);
    return v && v->IsString() ? v->AsString() : dflt;
}
bool BoolOr(const Value& op, const char* key, bool dflt) {
    const Value* v = op.Find(key);
    return v && v->kind() == Value::Kind::Bool ? v->AsBool() : dflt;
}
// A whole number as an op gives one. Value::ToInt takes true and false as 1 and 0; here they are no number.
bool OpInt(const Value& v, int64_t* out) { return v.kind() != Value::Kind::Bool && v.ToInt(out); }

// set-flags "set" / "clear": a number, or text that is one number from end to end ("0x400", "1024"). Negative numbers
// down to -2^31 are their 32 bits, as before; anything wider than 32 bits is no set of record flags.
bool FlagBitsOf(const Value& v, int64_t* out) {
    int64_t n = 0;
    if (v.IsString()) {
        const std::string& s = v.AsString();
        const char* begin = s.c_str();
        char* end = nullptr;
        errno = 0;
        n = strtoll(begin, &end, 0);
        if (end == begin || errno == ERANGE) return false;
        while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') ++end;
        if (end != begin + s.size()) return false;
    } else if (!OpInt(v, &n)) {
        return false;
    }
    if (n < INT32_MIN || n > 0xFFFFFFFFLL) return false;
    *out = n;
    return true;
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
    const char* rt;  // null: every type; "A|B": either
    const char* leader;
    const char* follower;
};
// The placed reference types (and with CELL), for the tables' rt.
#define SKQE_PLACED "REFR|ACHR|PGRE|PHZD|PMIS|PARW|PBEA|PFLA|PCON|PBAR"
const char* const kPlacedTypes = SKQE_PLACED;
const char* const kPlacedOrCell = SKQE_PLACED "|CELL";
#undef SKQE_PLACED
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
    {"AVIF", "PNAM", "VNAM"}, {"AVIF", "PNAM", "SNAM"}, {"AVIF", "PNAM", "CNAM"}, {"AVIF", "PNAM", "INAM"},
    // Extra data of placed references (and cells) made of several subrecords, read by place after their leader: a
    // map marker (flags, name, type), patrol data (idle time, marker, idle, topic), a room marker (linked rooms, ...),
    // water currents. Detached from the leader they are lost or misread on load.
    {kPlacedTypes, "XMRK", "FNAM"}, {kPlacedTypes, "XMRK", "FULL"}, {kPlacedTypes, "XMRK", "TNAM"},
    {"CELL", "XMRK", "FNAM"}, {"CELL", "XMRK", "TNAM"},  // a cell's FULL is its name (position 3), never the marker's
    {kPlacedOrCell, "XPRD", "XPPA"}, {kPlacedOrCell, "XPRD", "INAM"}, {kPlacedOrCell, "XPRD", "PDTO"},
    {kPlacedOrCell, "XRMR", "LNAM"}, {kPlacedOrCell, "XRMR", "INAM"}, {kPlacedOrCell, "XRMR", "XLRM"},
    {kPlacedOrCell, "XCVL", "XCVR"}, {kPlacedOrCell, "XCVL", "XCZR"}, {kPlacedOrCell, "XCVL", "XCZA"}, {kPlacedOrCell, "XCZC", "XCZA"},
    // More items read by place after their first subrecord (the Creation Kit's write order): a quest alias's created
    // object (object, alias, level), a perk entry point's function (type, button label, flags, data), an NPC's tint
    // layer (index, colour, value, preset), an NPC's sound type (type, then sound / chance pairs), a weapon's
    // enchantment and its amount.
    {"QUST", "ALCO", "ALCA"}, {"QUST", "ALCO", "ALCL"},
    // An alias's fill type and the subrecords that belong to it (stored through what the fill type made: without it the
    // game writes to an invalid address): a reference's alias data, the find-matching-reference data, an event's data,
    // a name's text.
    {"QUST", "ALFA", "ALRT"}, {"QUST", "ALFE", "ALFD"}, {"QUST", "ALEQ", "ALEA"}, {"QUST", "ALNA", "ALNT"},
    {"PERK", "EPFT", "EPF2"}, {"PERK", "EPFT", "EPF3"}, {"PERK", "EPFT", "EPFD"},
    {"NPC_", "TINI", "TINC"}, {"NPC_", "TINI", "TINV"}, {"NPC_", "TINI", "TIAS"},
    {"NPC_", "CSDT", "CSDI"}, {"NPC_", "CSDT", "CSDC"}, {"NPC_", "CSDI", "CSDC"},
    {"WEAP", "EITM", "EAMT"}};

// Items of a repeating list that are a run of subrecords led by one signature: either up to an end marker
// (inclusive), or while the next subrecord is one of the members. Checked against every record of the 80 Bethesda
// plugins: each item ends at the next leader or at a subrecord that is no member (FACT ranks before VEND / VENV,
// stages before QOBJ / ANAM, objectives before ANAM, responses before CTDA / ONAM / the record's end), and every
// alias and perk entry reaches its end marker.
struct GroupItem {
    const char* rt;
    const char* leader;
    const char* end;  // null: members decide
    const char* members[16];
};
const GroupItem kGroupItems[] = {
    // faction rank: number, male and female titles, insignia
    {"FACT", "RNAM", nullptr, {"MNAM", "FNAM", "INAM"}},
    // quest stage: index, then its log entries (flags, conditions, log text, next quest, old script data)
    {"QUST", "INDX", nullptr, {"QSDT", "CTDA", "CIS1", "CIS2", "CNAM", "NAM0", "SCHR", "SCDA", "SCTX", "QNAM", "SCRO"}},
    // quest objective: index, flags, text, then its targets with their conditions
    {"QUST", "QOBJ", nullptr, {"FNAM", "NNAM", "QSTA", "CTDA", "CIS1", "CIS2"}},
    // quest alias (reference or location): to its ALED
    {"QUST", "ALST", "ALED", {}},
    {"QUST", "ALLS", "ALED", {}},
    // dialogue response: data, text, script notes, edits, speaker idle, listener idle
    {"INFO", "TRDT", nullptr, {"NAM1", "NAM2", "NAM3", "SNAM", "LNAM"}},
    // perk entry: to its PRKF
    {"PERK", "PRKE", "PRKF", {}},
    // perk entry condition tab (inside an entry): run index, then that tab's conditions (1,234 tabs in 417 PERKs, each
    // followed by EPFT, PRKC or PRKF)
    {"PERK", "PRKC", nullptr, {"CTDA", "CIS1", "CIS2"}},
    // patrol data of a placed reference / actor: idle time, marker, idle, old script data, topic (REFR 4,576 and
    // ACHR 7: XPRD XPPA INAM [SCHR [SCTX]] PDTO, nothing of it found elsewhere after an XPRD)
    {"REFR", "XPRD", nullptr, {"XPPA", "INAM", "SCHR", "SCDA", "SCTX", "QNAM", "SCRO", "PDTO"}},
    {"ACHR", "XPRD", nullptr, {"XPPA", "INAM", "SCHR", "SCDA", "SCTX", "QNAM", "SCRO", "PDTO"}},
    // quest log entry (inside a stage): flags, conditions, log text, next quest, old script data
    {"QUST", "QSDT", nullptr, {"CTDA", "CIS1", "CIS2", "CNAM", "NAM0", "SCHR", "SCDA", "SCTX", "QNAM", "SCRO"}},
    // scene phase and action: a marker pair (the first opens, the next one closes); actor: index, flags, behaviour
    {"SCEN", "HNAM", "HNAM", {}},
    {"SCEN", "ANAM", "ANAM", {}},
    {"SCEN", "ALID", nullptr, {"LNAM", "DNAM"}},
    // package data input (type, then its value) and procedure tree branch (type, conditions, branch count,
    // procedure, flags, the inputs it uses, flag overrides): one leader, never followed by the other's members
    {"PACK", "ANAM", nullptr, {"CNAM", "PLDT", "PTDA", "PDTO", "TPIC", "CITC", "CTDA", "CIS1", "CIS2", "PRCB", "PNAM", "FNAM", "PKC2", "PFO2", "PFOR"}},
    // package data input name entry (ID, name, flags) and the on begin / end / change blocks
    {"PACK", "UNAM", nullptr, {"BNAM", "PNAM"}},
    {"PACK", "POBA", nullptr, {"INAM", "PDTO", "SCHR", "SCDA", "SCTX", "QNAM", "SCRO", "TNAM"}},
    {"PACK", "POEA", nullptr, {"INAM", "PDTO", "SCHR", "SCDA", "SCTX", "QNAM", "SCRO", "TNAM"}},
    {"PACK", "POCA", nullptr, {"INAM", "PDTO", "SCHR", "SCDA", "SCTX", "QNAM", "SCRO", "TNAM"}},
    // race body / head part (index, then its model or head part), tint (index, file, preset, default, presets),
    // tint preset (colour, value, index), morph (index, values)
    {"RACE", "INDX", nullptr, {"HEAD", "MODL", "MODT", "MODS"}},
    {"RACE", "TINI", nullptr, {"TINT", "TINP", "TIND", "TINC", "TINV", "TIRS"}},
    {"RACE", "TINC", nullptr, {"TINV", "TIRS"}},
    {"RACE", "MPAI", nullptr, {"MPAV"}}};

// rt null: every type; else one type or several separated by '|'.
bool AppliesTo(const char* rt, const std::string& type) {
    if (!rt) return true;
    for (const char* p = rt;;) {
        const char* bar = std::strchr(p, '|');
        size_t n = bar ? static_cast<size_t>(bar - p) : std::strlen(p);
        if (type.size() == n && std::memcmp(p, type.data(), n) == 0) return true;
        if (!bar) return false;
        p = bar + 1;
    }
}

// Fields the lookup tables bind to a flag set or an enumeration: coded values, never FormIDs, so the possible-FormID
// audit passes them by (field_model.h: Dictionary).
const Dictionary& Coded() { return Dict(); }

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
    RecordContext rc(rt, formVersion, localized);
    for (size_t i = 0; i < subs.size(); ++i) {
        const SubView& s = subs[i];
        std::string fs = SigText(s.sig);
        const DecodeContext& ctx = rc.Next(fs, s.data, s.size);
        const Pattern* pat = cat.Find(rt, fs);
        if (!pat) continue;
        out[i].hasPattern = true;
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
    std::ifstream f(skqe::platform::FsPath(path), std::ios::binary);
    if (!f) return false;
    std::stringstream ss;
    ss << f.rdbuf();
    *out = ss.str();
    return true;
}

// A plugin file's record types by FormID as that file stores it (its first record of each), and its master list,
// for COED owners. Kept for the run, keyed by the full path (lower case), checked against size and write time.
// Editor::Save drops the entry of the file it writes (renumbering can keep the size, and a write within one tick of
// the clock keeps the time); Editor::ForgetFileTypes drops the lot, for callers that write plugin files themselves.
struct FileTypes {
    uint64_t size = 0;
    int64_t time = 0;
    std::vector<std::string> masters;
    std::unordered_map<uint32_t, std::string> types;
};
std::mutex g_fileTypesMu;
std::map<std::wstring, std::shared_ptr<const FileTypes>> g_fileTypes;

std::wstring FileTypesKey(const std::wstring& path) {
    std::wstring key = skqe::platform::FullPath(path);
    if (key.empty()) key = path;
    for (auto& ch : key) ch = ch == L'/' ? L'\\' : static_cast<wchar_t>(towlower(ch));
    return key;
}

}  // namespace

void Editor::ForgetFileTypes() {
    std::lock_guard<std::mutex> lock(g_fileTypesMu);
    g_fileTypes.clear();
}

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
    if (ReadWhole(folder + L"persistence_reasons.csv", &text)) {
        auto t = std::make_shared<PersistenceTexts>();
        std::string why;
        if (t->Load(text, &why)) out->persistence = std::move(t);
    }
    return true;
}

// ---- the editor --------------------------------------------------------------

// The base masters' files, shared by every editor while Editor::ShareBaseMasters is on.
namespace {
std::mutex g_sharedMutex;
bool g_shareBase = false;
std::map<std::wstring, std::unique_ptr<Document>> g_sharedDocs;
bool IsBaseMasterName(const std::string& name) {
    std::string l;
    for (char c : name) l += static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return l == "skyrim.esm" || l == "update.esm" || l == "dawnguard.esm" || l == "hearthfires.esm" || l == "dragonborn.esm";
}
}  // namespace

void Editor::ShareBaseMasters(bool on) {
    std::lock_guard<std::mutex> lock(g_sharedMutex);
    g_shareBase = on;
    if (!on) g_sharedDocs.clear();
}

// The portal index of the navmesh geometry ops: for each navmesh of a file its links (one row per linked edge), read once.
struct NavLinkRow {
    uint32_t tri = 0, edge = 0, slot = 0, type = 0, targetTri = 0;
    std::string target;  // the target navmesh, "owner.esm:xxxxxx" in lower case
};
struct NavRec {
    std::string key, display;
    bool deleted = false, decoded = false;
    bool known = false;  // the cell's grid position is known (exterior)
    int32_t gx = 0, gy = 0;
    bool hasParent = false;
    std::string parentKey;
    std::vector<NavLinkRow> rows;
};
struct NavFile {
    std::string name, error;
    std::unique_ptr<Plugin> plugin;
    std::vector<const Record*> recs;
    std::vector<NavRec> info;
    bool gridRead = false;
    std::shared_ptr<navfin::FileScan> scan;  // finalize-navmesh: the file's cells, navmeshes, doors and NAVI, read once
};
struct Editor::NavCache {
    std::map<std::string, std::shared_ptr<NavFile>> files;
    struct Own {
        NodePtr keep;
        NavRec rec;
    };
    std::map<const Node*, Own> own;
    uint64_t filesOpened = 0, recordsRead = 0;
};

// Every op the editor accepts, in apply and in the command line's flag form. Dispatch refuses a name that is not here, so
// a new op that is not listed answers unknown_op everywhere.
const std::vector<std::string>& EditOpNames() {
    static const std::vector<std::string> names = {
        "set", "add-sub", "remove-sub", "add-item", "remove-item", "add-record", "copy-as-override",
        "delete-record", "add-master", "remove-master", "clean-masters", "sort-masters", "rebuild-onam",
        "set-flags", "move-ref", "set-form-version", "set-header", "apply-map", "compact-light", "renumber",
        "copy-as-new", "duplicate", "change-formid", "remove-override", "upgrade-le", "refresh-header",
        "regenerate", "regenerate-locations", "localize", "delocalize", "convert-text-utf8", "undelete-refs",
        "clean-itm", "clean", "add-condition", "move-condition", "move-sub", "move-vertex", "move-edge",
        "snap-edge-to-cell-border", "finalize-navmesh", "drop-navmesh", "undelete-navmesh", "delete-navmesh",
        "repair-nvpp", "add-triangles", "remove-triangles", "flip-triangle", "set-navmesh-geometry",
        "add-navmesh", "trim-navi", "remove-navi", "move-record", "vmad-add-alias", "vmad-add-fragment",
        "vmad-add-property", "vmad-add-script", "vmad-array-add", "vmad-array-move", "vmad-array-remove",
        "vmad-array-set", "vmad-move-property", "vmad-move-script", "vmad-remove-alias",
        "vmad-remove-fragment", "vmad-remove-property", "vmad-remove-script", "vmad-set-fragment-file", "vmad-set-object-format",
        "vmad-set-property", "vmad-set-script", "restore", "persist-refs",
    };
    return names;
}

struct Editor::Impl {
    Editor& e;
    Document& doc;
    const PatternCatalog& cat;
    OpResult res;

    explicit Impl(Editor& ed) : e(ed), doc(*ed.doc_), cat(*ed.data_->catalog) {}

    // Which record of the tree before the op each record that a FormID remap made was (RemapTree): the identity the crash
    // check follows, whatever order the remap leaves the records in.
    std::map<const Node*, const Node*> remapPairs_;
    // The nodes the pairs name stay alive for the op: a node freed between two remaps could give its address to another one.
    std::vector<NodePtr> remapKeep_;
    // The record a copy-as-override of this op copied each override from, by the FormID the override has: the record the crash
    // check takes as "before" for an override the op makes (the source's file is kept by the editor for the session).
    std::map<uint32_t, const Node*> copiedFrom_;
    std::map<const Node*, uint32_t> remapOriginId_;  // the FormID a node a remap made had in the tree before the op
    // The FormID a record had in the tree before the op, by the FormID it holds now, for the records the op gave another one
    // (a remap, upgrade-le's index fix): the record is looked up where it was.
    std::map<uint32_t, uint32_t> idOrigin_;
    std::set<uint32_t> idLeft_;  // FormIDs a record left in this op: a record there now, with no origin, is a new one
    uint32_t OriginOf(uint32_t id) const {
        auto it = idOrigin_.find(id);
        return it == idOrigin_.end() ? id : it->second;
    }

    bool Fail(const char* code, std::string message) {
        res.ok = false;
        res.code = code;
        res.message = std::move(message);
        return false;
    }
    // The same warning twice in one result says nothing more (several open catalog rows over one field): kept once.
    void Warn(std::string w) {
        if (std::find(res.warnings.begin(), res.warnings.end(), w) == res.warnings.end()) res.warnings.push_back(std::move(w));
    }

    // The kinds the op's "confirm" list names (ConfirmKinds).
    std::set<std::string> confirmed_;
    // A question (ConfirmKinds): passed when the op confirms `kind` (a warning says so) or with force (as before);
    // else refused with `kind` as the code and res.confirm set, so a caller can ask and send the op again.
    bool Confirm(const char* kind, const std::string& message, bool force) {
        if (confirmed_.count(kind)) {
            Warn(message + " (written: confirmed)");
            return true;
        }
        if (force) {
            Warn(message + " (written: force)");
            return true;
        }
        Fail(kind, message + " (confirm " + kind + " to write it)");
        res.confirm = kind;
        return false;
    }
    void Changed(const std::string& form, const char* what, const std::string& field, std::string before = {},
                 std::string after = {}) {
        res.changes.push_back({form, what, field, std::move(before), std::move(after)});
    }

    // A change made beyond what was asked, with the reason (the journal tags it as a ripple).
    void Rippled(const std::string& form, const std::string& field, std::string why) { res.ripples.push_back({form, field, std::move(why)}); }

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

    // A light plugin with HEDR 1.71 and a master: its own object IDs run 0x001-0xFFF. The Creation Kit hands out a
    // new object ID upward from HEDR's next object ID, stepping past every ID a loaded record already holds, so the
    // stored value needs only to be free and past the IDs that broken references name (no record holds those).
    bool Light171() const { return IsLightSelf() && e.version_ >= kHedr171 && SelfIndex() > 0; }

    // Such a plugin's next object ID: the lowest ID no own record holds, at or above 0x001 and past every own ID up to
    // 0xFFF that a broken reference names. Past 0xFFF when every ID there is taken: the plugin is full.
    static uint32_t LightNextId(const std::set<uint32_t>& dangling, const std::vector<uint32_t>& ownSorted) {
        return LightNextObjectId(dangling, ownSorted);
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
        if (id < 0x800 && e.version_ < kHedr171 && low != "skyrim.esm") {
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

    // Keeps ONAM true for an override that came or went: only where the plugin already keeps one or loads as a
    // master (the ESM flag, or the .esm / .esl extension). One rule with rebuild-onam, refresh-header and the check
    // (OnamRequired / OnamAccepted, check.h): an entry is added only for an override that belongs (a non-deleted
    // temporary placed reference, ACHR included, LAND or NAVM); one that goes (or stops belonging) loses its entry,
    // also when the entry was only accepted (a deleted one, dialogue). The list is searched as it is (the Creation
    // Kit often leaves it unsorted) and keeps its order: a new entry goes to its sorted place in a sorted list, else
    // at the end.
    bool SyncOnam(const std::string& type, uint32_t recordFlags, uint32_t stored, bool add) {
        if (stored >> 24 >= SelfIndex()) return true;  // not an override
        if (add ? !OnamRequired(type, recordFlags) : !(OnamRequired(type, recordFlags & ~kFlagDeleted) || OnamAccepted(type, recordFlags))) return true;
        if (!HasOnam() && !InMastersGroup()) return true;
        return EditTes4([&](OwnedBody& b) {
            size_t i = FindSub(b, "ONAM");
            std::vector<uint32_t> ids;
            if (i != SIZE_MAX) {
                for (size_t k = 0; k + 4 <= b.subs[i].size; k += 4) ids.push_back(U32(b.subs[i].data + k));
            }
            bool present = std::find(ids.begin(), ids.end(), stored) != ids.end();
            if (add) {
                if (present) return true;
                if (std::is_sorted(ids.begin(), ids.end())) {
                    ids.insert(std::lower_bound(ids.begin(), ids.end(), stored), stored);
                } else {
                    ids.push_back(stored);
                    Warn("ONAM is not sorted: " + FormKey(stored) + " was added at its end, the other entries kept in their order");
                }
            } else {
                if (!present) return true;
                ids.erase(std::remove(ids.begin(), ids.end(), stored), ids.end());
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

    // rebuild-onam: ONAM made again from the records by the one ONAM rule (OnamExpected, check.h), sorted: every
    // override that belongs, plus the entries already listed that are only accepted (deleted overrides, dialogue:
    // what to do with those is not decided, so they are neither added nor dropped). Only for a plugin that keeps one
    // or loads as a master (a plugin that is no master needs none: all of its records are made at start).
    bool OpRebuildOnam(const Value& op) {
        if (!HasOnam() && !InMastersGroup()) {
            return Fail("bad_op", doc.name() + " has no ONAM and is not a master (no ESM flag, not .esm or .esl): a plugin that is no master needs none (all of its records are made when the game starts), so there is nothing to rebuild");
        }
        std::vector<uint32_t> want, accepted;
        OnamExpected(doc, SelfIndex(), &want, &accepted);
        std::vector<uint32_t> had;
        {
            OwnedBody b;
            if (!LoadBody(*doc.tes4(), &b)) return false;
            size_t i = FindSub(b, "ONAM");
            if (i != SIZE_MAX)
                for (size_t k = 0; k + 4 <= b.subs[i].size; k += 4) had.push_back(U32(b.subs[i].data + k));
        }
        for (uint32_t v : had)
            if (std::binary_search(accepted.begin(), accepted.end(), v)) want.push_back(v);
        if (BoolOr(op, "deleted", false)) {
            // Deleted temporary overrides too, as Bethesda's masters list them: without the entry the game reads the
            // owner's copy and the deletion does nothing.
            for (uint32_t v : accepted) {
                const auto* f = doc.Find(v);
                const std::string t = f && !f->empty() ? TypeOf(*doc.At(f->front())) : std::string();
                if (t == "LAND" || t == "NAVM" || IsPlacedType(t)) want.push_back(v);
            }
        }
        std::sort(want.begin(), want.end());
        want.erase(std::unique(want.begin(), want.end()), want.end());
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
    // nth (add-sub): "occurrence" n names the n-th (from 0) "after" / "before" subrecord; without one it is refused.
    bool PlaceNew(const std::string& rt, const OwnedBody& b, const Sig& sig, const Value& op, size_t* at, bool nth = false) {
        Sig anchor;
        if (const Value* n = nth ? op.Find("occurrence") : nullptr) {
            int64_t k;
            if (!n->ToInt(&k) || k < 0) return Fail("bad_op", "occurrence is a number from 0");
            bool after = SigFrom(op.Find("after"), &anchor);
            if (!after && !SigFrom(op.Find("before"), &anchor)) {
                return Fail("bad_op", "occurrence says which \"after\" or \"before\" subrecord: give one of them with it");
            }
            if (op.Find("after") && op.Find("before")) return Fail("bad_op", "give after or before, not both");
            int64_t seen = 0;
            for (size_t i = 0; i < b.subs.size(); ++i) {
                if (b.subs[i].sig != anchor || seen++ != k) continue;
                // After an item: past its followers; a follower of it (or a member) at its place among them.
                if (after && MemberRank(rt, anchor, sig) >= 0) return FollowerInto(rt, b, i, sig, at, BoolOr(op, "force", false));
                *at = !after ? i : BlockEnd(rt, b.subs, i);
                return true;
            }
            return Fail("not_found", "no " + SigText(anchor) + " [" + std::to_string(k) + "] to place it " + (after ? "after" : "before") + " (" +
                                         std::to_string(seen) + " there)");
        }
        if (nth && SigIs(sig, "COED") && IsLeveledList(rt) && (op.Find("after") || op.Find("before"))) {
            size_t entries = 0;
            for (const SubView& s : b.subs) entries += SigIs(s.sig, "LVLO");
            if (entries > 1) {
                return Fail("ambiguous_position", "COED: the list has " + std::to_string(entries) + " entries and " +
                                                      (op.Find("after") ? "after" : "before") +
                                                      " without occurrence names none of them; give occurrence with it, or entry (its item)");
            }
        }
        if (SigFrom(op.Find("after"), &anchor)) {
            for (size_t i = b.subs.size(); i-- > 0;) {
                if (b.subs[i].sig == anchor) {
                    // After that item: past its followers, unless the new one is one of them (then at its place
                    // among them).
                    if (MemberRank(rt, anchor, sig) >= 0) return FollowerInto(rt, b, i, sig, at, BoolOr(op, "force", false));
                    *at = BlockEnd(rt, b.subs, i);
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
        // A follower goes into the last item of its leader, at its place among the leader's followers (MODT before
        // MODS, an effect's EFIT before its conditions). Which item: the last one; "after" with "occurrence" names
        // another.
        // A leveled list's COED goes with the entry the op names: "entry" (the item's FormID: the LVLO holding it), or
        // the only entry; with several entries and none named the editor can't tell which, so it asks.
        if (nth && SigIs(sig, "COED") && IsLeveledList(rt)) {
            std::vector<size_t> lvlo;
            for (size_t i = 0; i < b.subs.size(); ++i)
                if (SigIs(b.subs[i].sig, "LVLO")) lvlo.push_back(i);
            if (const Value* ev = op.Find("entry")) {
                uint32_t item = 0;
                if (!ev->IsString() || !ResolveForm(ev->AsString(), &item)) return Fail("bad_op", "entry is the FormID of the entry's item (Owner.esm:XXXXXX)");
                std::vector<size_t> match;
                for (size_t i : lvlo)
                    if (b.subs[i].size >= 8 && U32(b.subs[i].data + 4) == item) match.push_back(i);
                if (match.empty()) return Fail("not_found", "no LVLO entry holds " + ev->AsString());
                if (match.size() > 1) {
                    return Fail("ambiguous_position", std::to_string(match.size()) + " LVLO entries hold " + ev->AsString() +
                                                          ": name one with after \"LVLO\" and occurrence");
                }
                return FollowerInto(rt, b, match[0], sig, at, BoolOr(op, "force", false));
            }
            if (lvlo.size() > 1) {
                return Fail("ambiguous_position", "COED: the list has " + std::to_string(lvlo.size()) +
                                                      " entries; name the one it belongs to with entry (its item) or after \"LVLO\" and occurrence");
            }
        }
        // Of several leaders the table gives a follower (a reference's INAM: patrol XPRD or room marker XRMR), the one
        // nearest the end of the record.
        size_t leaderAt = SIZE_MAX;
        for (const Follower& f : kFollowers) {
            if (!AppliesTo(f.rt, rt) || std::memcmp(f.follower, sig.data(), 4) != 0) continue;
            for (size_t i = b.subs.size(); i-- > 0;) {
                if (SigIs(b.subs[i].sig, f.leader)) {
                    if (leaderAt == SIZE_MAX || i > leaderAt) leaderAt = i;
                    break;
                }
            }
        }
        if (leaderAt != SIZE_MAX) return FollowerInto(rt, b, leaderAt, sig, at);
        std::string why;
        if (!SlotByOrder(rt, b, sig, at, &why)) {
            return Fail(why.rfind("ambiguous", 0) == 0 ? "ambiguous_position" : "no_order", why.substr(why.find(':') + 2));
        }
        return true;
    }

    // A follower placed into the item that starts at `leaderAt`, at its rank there; a member the item holds once (the
    // game and the Creation Kit read it by place) is never added a second time (duplicate_member; force adds it).
    bool FollowerInto(const std::string& rt, const OwnedBody& b, size_t leaderAt, const Sig& sig, size_t* at, bool force = false) {
        static const char* const kOnce[] = {"INAM", "PDTO", "XPPA", "FNAM", "FULL", "TNAM", "EAMT", "ALCA", "ALCL", "EPF2", "EPF3", "EPFD",
                                            "TINC", "TINV", "TIAS", "COED", "EFIT", "MODT", "MODS", "MO2T", "MO2S", "MO3T", "MO3S",
                                            "MO4T", "MO4S", "MO5T", "MO5S", "DMDT", "DMDS", "XAMC", "XPSC", "XRGB", "ATKE"};  // not XAPR, XWCU: lists
        const bool once = std::any_of(std::begin(kOnce), std::end(kOnce), [&](const char* s) { return SigIs(sig, s); });
        const size_t end = BlockEnd(rt, b.subs, leaderAt);
        for (size_t j = leaderAt + 1; once && j < end; ++j) {
            if (b.subs[j].sig == sig && MemberRank(rt, b.subs[leaderAt].sig, sig) >= 0) {
                if (force) {
                    Warn(SigText(b.subs[leaderAt].sig) + "'s item already held a " + SigText(sig) + ": a second one added (forced; the first is the one read)");
                    break;
                }
                return Fail("duplicate_member", SigText(b.subs[leaderAt].sig) + "'s item already holds a " + SigText(sig) +
                                                    ", which it holds once (read by place): set it instead, or name another item with after and occurrence");
            }
        }
        *at = MemberSlot(rt, b.subs, leaderAt, sig);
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
        // The signature's positions. A signature written both as a field of its own and as a member of the extra data
        // (CELL.FULL: the cell's name at 3, a map marker's name in the extra list) takes its own field's positions;
        // only one that is extra data alone goes with the extra data.
        std::vector<int> mine, mineExtra;
        for (const auto& en : *order)
            if (en.sig == sig) (en.extraList ? mineExtra : mine).push_back(en.position);
        const bool extra = mine.empty() && !mineExtra.empty();
        if (extra) mine = mineExtra;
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
        const int rank = mine[0];
        // Each subrecord already there gets the position its context gives it: in file order, the first of its
        // signature's positions at or after the previous subrecord's (a signature written at several positions -
        // PACK's PDTO and CNAM in the package and in its data inputs, QUST's CTDA, WRLD's NAM0 - is ranked by the copy
        // it is, not by its first position). One with no such position (out of order) keeps its last; one with none
        // at all never anchors.
        std::map<Sig, std::vector<int>> positions;
        for (const auto& en : *order) positions[en.sig].push_back(en.position);
        for (auto& p : positions) std::sort(p.second.begin(), p.second.end());
        // An item that starts right where the previous item of its signature ends is the next of a repeated list (a
        // package's data inputs ANAM CNAM ANAM CNAM, its UNAM entries, quest aliases): it takes that item's position
        // again rather than a later one.
        std::vector<int> placedAt(b.subs.size(), INT_MAX);
        std::map<Sig, size_t> lastAt;
        int prev = 0;
        for (size_t i = 0; i < b.subs.size(); ++i) {
            auto it = positions.find(b.subs[i].sig);
            if (it == positions.end()) continue;
            // The first subrecord of an item that runs to an end marker (a quest alias ALST / ALLS .. ALED, a perk
            // entry PRKE .. PRKF) starts the ranking afresh at its own position, also below the previous field's: a
            // reference alias right after a location alias ranks its fields as a reference alias's.
            if (EndMarkedGroup(rt, b.subs[i].sig)) {
                placedAt[i] = it->second.front();
                prev = placedAt[i];
                lastAt[b.subs[i].sig] = i;
                continue;
            }
            auto last = lastAt.find(b.subs[i].sig);
            if (last != lastAt.end() && placedAt[last->second] != INT_MAX && BlockEnd(rt, b.subs, last->second) == i) {
                placedAt[i] = placedAt[last->second];
                prev = placedAt[i];
                last->second = i;
                continue;
            }
            lastAt[b.subs[i].sig] = i;
            auto p = std::lower_bound(it->second.begin(), it->second.end(), prev);
            if (p == it->second.end()) {
                placedAt[i] = it->second.back();
                continue;
            }
            placedAt[i] = *p;
            prev = *p;
        }
        *at = 0;
        for (size_t i = b.subs.size(); i-- > 0;) {
            if (placedAt[i] <= rank) {
                const GroupItem* g = EndMarkedGroup(rt, b.subs[i].sig);
                if (g && !EndMarkedGroup(rt, sig) && rank > placedAt[i]) {
                    // The first subrecord of an end-marked item, the new field one of the item's (it ranks after that
                    // first subrecord, and is no first subrecord itself: a new alias goes after the last one's end), and
                    // its place lies before the item's end marker: right after the first subrecord (every field of the
                    // item there ranks after it).
                    bool inside = false;
                    for (const auto& en : *order)
                        if (SigIs(en.sig, g->end) && en.position > rank && en.position > placedAt[i]) inside = true;
                    if (inside) {
                        *at = i + 1;
                        break;
                    }
                }
                // After that item; a member of it (an INFO response's NAM1 after its TRDT) at its place among the
                // item's members.
                *at = MemberRank(rt, b.subs[i].sig, sig) >= 0 ? MemberSlot(rt, b.subs, i, sig) : BlockEnd(rt, b.subs, i);
                break;
            }
        }
        // A field written only inside end-marked items (a quest alias's fields, a perk entry point's) never goes
        // outside one: when the place found is in no such item (the last alias is of the other kind, or there is none)
        // the editor can't tell which item is meant.
        if (OnlyInsideEndMarkedItems(rt, *order, sig) && !InsideEndMarkedItem(rt, b.subs, *at)) {
            bool anyItem = false;
            for (const SubView& s : b.subs) anyItem = anyItem || EndMarkedGroup(rt, s.sig);
            *why = "ambiguous: " + SigText(sig) + " belongs inside an item (" + EndMarkedLeaders(rt) + " .. its end marker) and " +
                   (anyItem ? std::string("the place found is in none; give after with occurrence to name the item")
                            : std::string("there is none: add the item (its first subrecord) first"));
            return false;
        }
        return true;
    }

    // The item table's row for `sig` when it opens an item that runs to an end marker other than itself (quest aliases,
    // perk entries); null otherwise.
    static const GroupItem* EndMarkedGroup(const std::string& rt, const Sig& sig) {
        for (const GroupItem& g : kGroupItems)
            if (AppliesTo(g.rt, rt) && g.end && std::strcmp(g.end, g.leader) != 0 && SigIs(sig, g.leader)) return &g;
        return nullptr;
    }
    static std::string EndMarkedLeaders(const std::string& rt) {
        std::string s;
        for (const GroupItem& g : kGroupItems)
            if (AppliesTo(g.rt, rt) && g.end && std::strcmp(g.end, g.leader) != 0) s += (s.empty() ? "" : " / ") + std::string(g.leader, 4);
        return s;
    }
    // Every position of `sig` in the order table lies within the span of an end-marked item (its first subrecord's
    // first position to its end marker's last), and `sig` is neither such a first subrecord nor an end marker.
    static bool OnlyInsideEndMarkedItems(const std::string& rt, const std::vector<FieldOrder::Entry>& order, const Sig& sig) {
        std::vector<std::pair<int, int>> spans;
        for (const GroupItem& g : kGroupItems) {
            if (!AppliesTo(g.rt, rt) || !g.end || std::strcmp(g.end, g.leader) == 0) continue;
            if (SigIs(sig, g.leader) || SigIs(sig, g.end)) return false;
            int lo = INT_MAX, hi = INT_MIN;
            for (const auto& en : order) {
                if (SigIs(en.sig, g.leader)) lo = std::min(lo, en.position);
                if (SigIs(en.sig, g.end)) hi = std::max(hi, en.position);
            }
            if (lo < hi) spans.emplace_back(lo, hi);
        }
        if (spans.empty()) return false;
        bool any = false;
        for (const auto& en : order) {
            if (en.sig != sig) continue;
            any = true;
            bool in = false;
            for (const auto& s : spans) in = in || (en.position > s.first && en.position < s.second);
            if (!in) return false;
        }
        return any;
    }
    // `at` lies inside an end-marked item: after its first subrecord and not past its end marker.
    static bool InsideEndMarkedItem(const std::string& rt, const std::vector<SubView>& subs, size_t at) {
        for (size_t j = 0; j < subs.size() && j < at; ++j) {
            const GroupItem* g = EndMarkedGroup(rt, subs[j].sig);
            if (!g) continue;
            size_t end = BlockEnd(rt, subs, j);
            size_t last = end > 0 && end - 1 > j && SigIs(subs[end - 1].sig, g->end) ? end - 1 : end;
            if (at > j && at <= last) return true;
        }
        return false;
    }

    static bool IsFollowerOf(const std::string& rt, const Sig& s, const Sig& leader) {
        for (const Follower& f : kFollowers)
            if (AppliesTo(f.rt, rt) && SigIs(leader, f.leader) && SigIs(s, f.follower)) return true;
        return false;
    }

    // `s`'s place among the members of the item `leader` opens (the item table's member list, else the leader's
    // followers in table order); -1: no member.
    static int MemberRank(const std::string& rt, const Sig& leader, const Sig& s) {
        for (const GroupItem& g : kGroupItems) {
            if (!AppliesTo(g.rt, rt) || !SigIs(leader, g.leader)) continue;
            for (int k = 0; k < 16 && g.members[k]; ++k)
                if (SigIs(s, g.members[k])) return k;
            return -1;
        }
        int k = 0;
        for (const Follower& f : kFollowers) {
            if (!AppliesTo(f.rt, rt) || !SigIs(leader, f.leader)) continue;
            if (SigIs(s, f.follower)) return k;
            ++k;
        }
        return -1;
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

    // Where `sig`, a follower or member of the item that starts at `i`, goes in it: before the first of the item's
    // own followers / members that comes after it in the item's order, else at the item's end.
    static size_t MemberSlot(const std::string& rt, const std::vector<SubView>& subs, size_t i, const Sig& sig) {
        const size_t end = BlockEnd(rt, subs, i);
        const int mine = MemberRank(rt, subs[i].sig, sig);
        if (mine < 0) return end;
        for (size_t j = i + 1; j < end; ++j)
            if (MemberRank(rt, subs[i].sig, subs[j].sig) > mine) return j;
        return end;
    }

    // One past the last subrecord of the item that starts at `i`: its followers, and theirs.
    static size_t BlockEnd(const std::string& rt, const std::vector<SubView>& subs, size_t i) {
        size_t j = i + 1;
        for (const GroupItem& g : kGroupItems) {
            if (!AppliesTo(g.rt, rt) || !SigIs(subs[i].sig, g.leader)) continue;
            if (g.end) {
                if (std::strcmp(g.end, g.leader) == 0) {
                    // A marker pair: a closing marker is an item's last subrecord, not the start of one.
                    size_t before = 0;
                    for (size_t k = 0; k < i; ++k) before += subs[k].sig == subs[i].sig;
                    if (before % 2 == 1) return i + 1;
                }
                // To its end marker; one missing ends the item at the next leader (or the record's end).
                while (j < subs.size() && !SigIs(subs[j].sig, g.end) && !SigIs(subs[j].sig, g.leader)) ++j;
                if (j < subs.size() && SigIs(subs[j].sig, g.end)) ++j;
                return j;
            }
            auto member = [&](const Sig& s) {
                for (const char* m : g.members)
                    if (m && SigIs(s, m)) return true;
                return false;
            };
            while (j < subs.size() && member(subs[j].sig)) ++j;
            return j;
        }
        while (j < subs.size()) {
            bool follows = false;
            for (size_t k = i; k < j && !follows; ++k) follows = IsFollowerOf(rt, subs[j].sig, subs[k].sig);
            if (!follows) break;
            ++j;
        }
        return j;
    }

    // set on the subrecord holding a list's length (kCountedInField): a count that no longer matches the list is
    // refused unless force, as set of KSIZ is.
    bool KeepsCountInField(const std::string& rt, const std::vector<SubView>& oldSubs, const OwnedBody& b, size_t target, bool force) {
        for (const CountInField& c : kCountedInField) {
            if (!AppliesTo(c.rt, rt) || !SigIs(b.subs[target].sig, c.holder)) continue;
            const SubView& now = b.subs[target];
            const SubView& was = oldSubs[target];
            size_t end = c.offset + static_cast<size_t>(c.width);
            if (now.size < end) continue;
            uint64_t v = 0, n = 0;
            for (int i = 0; i < c.width; ++i) v |= static_cast<uint64_t>(now.data[c.offset + static_cast<size_t>(i)]) << (8 * i);
            for (const SubView& s : b.subs) n += SigIs(s.sig, c.list);
            bool changed = was.size < end || std::memcmp(was.data + c.offset, now.data + c.offset, static_cast<size_t>(c.width)) != 0;
            if (!changed || v == n) continue;
            std::string name = std::string(c.holder) + "." + c.field;
            if (!force) return Fail("linked_subrecord", name + " holds the length of " + c.list + " (" + std::to_string(n) + "): edit the list, or force");
            Warn(name + " now disagrees with the length of " + c.list + " (" + std::to_string(n) + ")");
        }
        return true;
    }

    // Class C counts (counts.h) after their list changed: DEST.count (DSTD), XRMR's rooms (XLRM), XWCN (XWCU), PKCU's data
    // inputs (the ANAM before XNAM), IMAD's counts (their key arrays). A count with no place to sit here is left (the
    // check of the result says so).
    bool SyncDerivedCounts(const std::string& rt, OwnedBody& b, const Sig& changed) {
        auto put = [&](const char* holder, size_t offset, int width, uint64_t mask, uint64_t n, const std::string& name) {
            size_t at = FindSub(b, holder);
            int holders = 0;
            for (const SubView& s : b.subs) holders += SigIs(s.sig, holder);
            if (at == SIZE_MAX || holders != 1 || b.subs[at].size < offset + static_cast<size_t>(width)) return true;
            // A count that cannot say n is left as it is (never wrapped); a list that grew past it is refused by CrashGuard and
            // the check of the op's result (R-SHARED-002), one that did not grow is carried.
            if (n & ~mask) return true;
            Bytes raw(b.subs[at].data, b.subs[at].data + b.subs[at].size);
            uint64_t v = 0;
            for (int i = 0; i < width; ++i) v |= static_cast<uint64_t>(raw[offset + static_cast<size_t>(i)]) << (8 * i);
            v = (v & ~mask) | n;
            for (int i = 0; i < width; ++i) raw[offset + static_cast<size_t>(i)] = static_cast<uint8_t>(v >> (8 * i));
            if (std::memcmp(raw.data(), b.subs[at].data, raw.size()) != 0) b.Replace(at, std::move(raw));
            return true;
        };
        auto occurrences = [&](const char* sig) {
            uint64_t n = 0;
            for (const SubView& s : b.subs) n += SigIs(s.sig, sig);
            return n;
        };
        if (SigIs(changed, "DSTD") && !put("DEST", 4, 1, 0xFF, occurrences("DSTD"), "DEST.count")) return false;
        if (SigIs(changed, "XLRM") && !put("XRMR", 0, 2, 0x3FFF, occurrences("XLRM"), "XRMR.linked_rooms_count")) return false;
        if (SigIs(changed, "XWCU")) {
            size_t u = FindSub(b, "XWCU");
            if (u == SIZE_MAX) {
                // The velocities are gone: the count that is read with them goes too (an XWCN with no XWCU after it makes the
                // game take the next subrecord for them).
                for (size_t i = b.subs.size(); i-- > 0;)
                    if (SigIs(b.subs[i].sig, "XWCN")) b.subs.erase(b.subs.begin() + static_cast<std::ptrdiff_t>(i));
            } else if (!put("XWCN", 0, 4, 0xFFFFFFFFull, b.subs[u].size / 16, "XWCN")) {
                return false;
            }
            if (!put("XWCS", 0, 4, 0xFFFFFFFFull, u == SIZE_MAX ? 0 : b.subs[u].size / 16, "XWCS")) return false;
        }
        if ((SigIs(changed, "LNAM") || SigIs(changed, "INAM")) && (IsPlacedReferenceType(rt) || rt == "CELL")) {
            // A room marker's bit 15 says an LNAM follows it and bit 14 an INAM: they follow the subrecords.
            size_t x = FindSub(b, "XRMR");
            int holders = 0;
            for (const SubView& s : b.subs) holders += SigIs(s.sig, "XRMR");
            if (x != SIZE_MAX && holders == 1 && b.subs[x].size >= 2) {
                bool hasL = false, hasI = false;
                for (size_t j = x + 1; j < b.subs.size() && (SigIs(b.subs[j].sig, "LNAM") || SigIs(b.subs[j].sig, "INAM") || SigIs(b.subs[j].sig, "XLRM")); ++j) {
                    hasL = hasL || SigIs(b.subs[j].sig, "LNAM");
                    hasI = hasI || SigIs(b.subs[j].sig, "INAM");
                }
                if (!put("XRMR", 0, 2, 0xC000, (hasL ? 0x8000u : 0u) | (hasI ? 0x4000u : 0u), "XRMR bits 15 / 14")) return false;
            }
        }
        if (rt == "PACK" && (SigIs(changed, "ANAM") || SigIs(changed, "XNAM"))) {
            size_t xnam = FindSub(b, "XNAM"), pkcu = FindSub(b, "PKCU");
            if (xnam != SIZE_MAX && pkcu != SIZE_MAX && b.subs[pkcu].size == 12) {
                uint64_t n = 0;
                for (size_t i = 0; i < xnam; ++i) n += SigIs(b.subs[i].sig, "ANAM");
                if (!put("PKCU", 0, 4, 0xFFFFFFFFull, n, "PKCU.data_input_count")) return false;
            }
        }
        if (rt == "IMAD") {
            const std::string sig = SigText(changed);
            const bool array = sig.compare(1, 3, "IAD") == 0 || sig == "TNAM" || sig == "BNAM" || sig == "VNAM" || sig == "RNAM" || sig == "SNAM" ||
                               sig == "UNAM" || sig == "NAM1" || sig == "NAM2" || sig == "NAM3" || sig == "WNAM" || sig == "XNAM" || sig == "YNAM" || sig == "NAM4";
            size_t d = FindSub(b, "DNAM");
            if (array && d != SIZE_MAX) {
                Bytes dnam;
                if (ImadSyncedDnam(rt, 0, e.localized_, b.subs, cat, SigText(changed), &dnam) && !dnam.empty()) b.Replace(d, std::move(dnam));
            }
        }
        return true;
    }

    // Keep list lengths true after a list changed. A count that would not fit its width is refused.
    bool SyncCounts(const std::string& rt, OwnedBody& b, const Sig& changed) {
        if (SigIs(changed, "CTDA")) {
            SyncConditionCounts(rt, b);
            return true;
        }
        for (const CountInField& c : kCountedInField) {
            if (!AppliesTo(c.rt, rt) || !SigIs(changed, c.list)) continue;
            uint64_t n = 0;
            for (const SubView& s : b.subs) n += SigIs(s.sig, c.list);
            std::string name = std::string(c.holder) + "." + c.field;
            size_t at = FindSub(b, c.holder);
            int holders = 0;
            for (const SubView& s : b.subs) holders += SigIs(s.sig, c.holder);
            if (at == SIZE_MAX || holders > 1 || b.subs[at].size < c.offset + static_cast<size_t>(c.width)) {
                Warn(rt + " " + name + " has no place to hold the length of " + c.list + " here: not updated");
                continue;
            }
            if (n > CountInFieldMax(c)) continue;  // not said, never wrapped (R-SHARED-002 judges the list)
            Bytes raw(b.subs[at].data, b.subs[at].data + b.subs[at].size);
            for (int i = 0; i < c.width; ++i) raw[c.offset + static_cast<size_t>(i)] = static_cast<uint8_t>(n >> (8 * i));
            if (std::memcmp(raw.data(), b.subs[at].data, raw.size()) != 0) b.Replace(at, std::move(raw));
        }
        if (!SyncDerivedCounts(rt, b, changed)) return false;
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
            if (c.width >= 4 && (countSubs > 1 || (rt == "QUST" && countSubs == 1))) {
                // Several counts (a quest's aliases each count their own items): each count follows the run of the list (and its
                // COED) right after it. No count is made or needed where an alias holds none (Bethesda's quests have items
                // without one).
                for (size_t i = b.subs.size(); i-- > 0;) {
                    if (!SigIs(b.subs[i].sig, c.count)) continue;
                    size_t end = i + 1;
                    while (end < b.subs.size() && (SigIs(b.subs[end].sig, c.list) || SigIs(b.subs[end].sig, "COED"))) ++end;
                    uint64_t run = 0;
                    for (size_t k = i + 1; k < end; ++k)
                        if (SigIs(b.subs[k].sig, c.list)) run += c.bytes4 ? b.subs[k].size / 4 : 1;
                    if (c.width < 8 && run >> (8 * c.width)) continue;  // not said, never wrapped (R-SHARED-002 judges the list)
                    if (run == 0 && !c.keepZero) {
                        b.subs.erase(b.subs.begin() + static_cast<std::ptrdiff_t>(i));
                        continue;
                    }
                    Bytes raw(static_cast<size_t>(c.width));
                    if (b.subs[i].size > raw.size()) raw.assign(b.subs[i].data, b.subs[i].data + b.subs[i].size);
                    for (int k = 0; k < c.width; ++k) raw[static_cast<size_t>(k)] = static_cast<uint8_t>(run >> (8 * k));
                    if (raw.size() != b.subs[i].size || std::memcmp(raw.data(), b.subs[i].data, raw.size()) != 0) b.Replace(i, std::move(raw));
                }
                continue;
            }
            if (c.width < 8 && n >> (8 * c.width)) continue;  // not said, never wrapped (R-SHARED-002 judges the list)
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

    // Text (UTF-8) as the bytes of a new entry in table c of `lang`: UTF-8, always. The game reads every table, in every
    // language, as UTF-8 and converts nothing, so text in another code page shows wrong whatever the table already
    // holds. A table holding entries that are not UTF-8 (the Creation Kit's and other editors' saves hold
    // Windows-1252) gets a warning with their count, once per table and op; those entries keep their bytes until
    // convert-text-utf8 converts them.
    bool TextForTable(const std::string& lang, int c, const std::string& text, const std::string& fieldText, std::string* out) {
        *out = text;
        if (std::all_of(text.begin(), text.end(), [](char ch) { return static_cast<unsigned char>(ch) < 0x80; })) return true;
        const std::string key = lang + "/" + std::to_string(c);
        if (std::find(warnedTables_.begin(), warnedTables_.end(), key) != warnedTables_.end()) return true;
        size_t notUtf8 = 0;
        for (const auto& en : Tables(lang).raw[c]) {
            const auto* p = reinterpret_cast<const uint8_t*>(en.second.data());
            if (!IsValidUtf8(p, en.second.size())) ++notUtf8;
        }
        if (notUtf8) {
            warnedTables_.push_back(key);
            Warn(fieldText + ": written as UTF-8 into the " + lang + " " + StringsExt(c) + " table, which holds " + std::to_string(notUtf8) +
                 (notUtf8 == 1 ? " entry that is" : " entries that are") + " not UTF-8 (the game reads them as UTF-8: convert-text-utf8 converts them)");
        }
        return true;
    }
    std::vector<std::string> warnedTables_;  // tables TextForTable has warned about in this op

    // Whether an entry's bytes read as `text` (UTF-8): the table may hold it as UTF-8 or as Windows-1252.
    static bool EntryReads(const std::string& raw, const std::string& text) {
        return raw == text || TextToUtf8(reinterpret_cast<const uint8_t*>(raw.data()), raw.size()) == text;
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
        if (name == "localize" || name == "delocalize" || name == "copy-as-override" || name == "copy-as-new" || name == "duplicate") {
            return RefuseDamage();
        }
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
            Warn("string tables of " + others + " are not changed (" + lang +
                 " only): a new ID is free in every language's tables but has no text in theirs, an edited entry keeps its old text there");
        }
    }

    // A new ID: one above the highest in the three tables of every language found (and of `lang`) and in the records
    // (0xFFFFFFFF not counted), so a new ID never takes one another language holds. Gaps are not reused.
    bool NewStringId(const std::string& lang, uint32_t* out) {
        uint64_t max = 0;
        std::vector<std::string> langs = LanguagesFound();
        if (std::find(langs.begin(), langs.end(), lang) == langs.end()) langs.push_back(lang);
        for (const auto& l : langs) {
            const LanguageTables& t = Tables(l);
            for (int c = 0; c < 3; ++c) {
                for (const auto& en : t.raw[c])
                    if (en.first != 0xFFFFFFFF) max = std::max<uint64_t>(max, en.first);
            }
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
            if (s.size() != 20 || end != s.c_str() + 19 || *end != ']' || !isxdigit(static_cast<unsigned char>(s[11]))) return false;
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
        if (curOk && EntryReads(t.raw[c].at(cur), text)) {
            Changed(formText, "unchanged", fieldText, JsonText(text), JsonText(text));
            return true;
        }
        std::string bytes;
        if (!TextForTable(lang, c, text, fieldText, &bytes)) return false;
        std::string before = curOk ? JsonText(TextToUtf8(reinterpret_cast<const uint8_t*>(t.raw[c].at(cur).data()), t.raw[c].at(cur).size()))
                                   : JsonText(IdText(cur));
        uint32_t uses = curOk ? UsesOf(c, cur) : 0;
        NoteWrites(lang);
        if (curOk && (mode == "keep" || (mode.empty() && uses <= 1))) {
            if (uses > 1) Warn(fieldText + ": string ID " + std::to_string(cur) + " is held by " + std::to_string(uses) + " fields: all of them now read the new text");
            PutEntry(lang, c, cur, bytes);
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
        PutEntry(lang, c, id, bytes);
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
            std::string bytes;
            if (!TextForTable(lang, c, text, fs, &bytes)) return false;
            NoteWrites(lang);
            if (!NewStringId(lang, &id)) return false;
            PutEntry(lang, c, id, bytes);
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

    uint32_t rewriting_ = 0;  // the stored FormID of the record RewriteAllRecords is at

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
            rewriting_ = r->formId();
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
        // "ids": a skqe dump-strings strings.json ({"<number>":{"text":..},...}): each text takes its number as its ID, so
        // fields holding the same text share it. A field whose text is not in the file refuses the op.
        std::map<std::string, uint32_t> idOfText;
        const bool byIds = op.Find("ids") != nullptr;
        if (byIds) {
            const Value* iv = op.Find("ids");
            if (!iv->IsString() || iv->AsString().empty()) return Fail("bad_op", "ids: the path of a dump-strings .strings.json file");
            std::string text, err;
            Value doc2;
            std::wstring wpath = skqe::platform::FromUtf8(iv->AsString());
            if (!ReadWhole(wpath, &text)) return Fail("not_found", "ids: cannot read " + iv->AsString());
            if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF && static_cast<unsigned char>(text[1]) == 0xBB &&
                static_cast<unsigned char>(text[2]) == 0xBF) {
                text.erase(0, 3);
            }
            if (!ParseJson(text, &doc2, &err) || doc2.kind() != Value::Kind::Map) return Fail("bad_op", "ids: " + iv->AsString() + " is not a dump-strings strings.json (" + err + ")");
            for (const auto& kv : doc2.Members()) {
                const std::string& key = kv.first;
                char* end = nullptr;
                const unsigned long long n = std::strtoull(key.c_str(), &end, 10);
                const Value* tx = kv.second.Find("text");
                if (key.empty() || *end || n == 0 || n > 0xFFFFFFFFull || !tx || !tx->IsString()) {
                    return Fail("bad_op", "ids: entry \"" + key + "\" is not a number from 1 with a text");
                }
                if (!idOfText.emplace(tx->AsString(), static_cast<uint32_t>(n)).second) {
                    return Fail("bad_op", "ids: the text of " + key + " is listed under another number too");
                }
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
            if (byIds) {
                auto it = idOfText.find(text);
                if (it == idOfText.end()) return Fail("not_in_ids", where + ": its text is not in the ids file: \"" + text.substr(0, 60) + "\"");
                id = it->second;
            } else if (!NewStringId(lang, &id)) {
                return false;
            }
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

    // convert-text-utf8: existing text that is not UTF-8 rewritten as UTF-8, which is what the game reads (string tables
    // and inline text alike, in every language). A plain plugin: its text fields inline. A localized plugin: its string
    // tables (every language found, or "language"), entries keeping their IDs; the three tables of a language are saved
    // together. ASCII and valid UTF-8 are left as they are. The source code page is the language's own (LanguageCodePage; inline text: Windows-1252) unless "codepage" (all)
    // or "codepages" ({"polish":1250}, per language) says another. Every converted entry is reported with its bytes
    // before and after. Bytes the code page leaves undefined refuse the op (bad_text): nothing changes.
    // The code page a language's old tables are in (the languages of the game and of the translations in the wild);
    // 0: not known (chinese: 936 or 950).
    static int64_t LanguageCodePage(const std::string& lang) {
        static const std::map<std::string, int64_t> kPages = {
            {"english", 1252}, {"french", 1252}, {"german", 1252},   {"italian", 1252},   {"spanish", 1252},
            {"portuguese", 1252}, {"danish", 1252}, {"finnish", 1252}, {"norwegian", 1252}, {"swedish", 1252},
            {"polish", 1250},  {"czech", 1250},  {"hungarian", 1250}, {"russian", 1251},  {"greek", 1253},
            {"turkish", 1254}, {"japanese", 932}};
        auto it = kPages.find(Lower(lang));
        return it == kPages.end() ? 0 : it->second;
    }

    bool OpConvertTextUtf8(const Value& op) {
        int64_t defaultCp = 1252;
        const bool cpGiven = op.Find("codepage") != nullptr;
        if (const Value* v = op.Find("codepage")) {
            if (!v->ToInt(&defaultCp) || defaultCp <= 0 || defaultCp > 65535 || defaultCp == 65001) return Fail("bad_op", "codepage is a Windows code page number such as 1252");
        }
        std::map<std::string, int64_t> perLanguage;
        if (const Value* v = op.Find("codepages")) {
            if (v->kind() != Value::Kind::Map) return Fail("bad_op", "codepages is {\"language\":code page, ..}");
            for (const auto& m : v->Members()) {
                int64_t cp;
                if (!OpInt(m.second, &cp) || cp <= 0 || cp > 65535 || cp == 65001) return Fail("bad_op", "codepages: " + m.first + " needs a code page number");
                perLanguage[Lower(m.first)] = cp;
            }
        }
        std::string only;
        if (const Value* v = op.Find("language")) {
            if (!v->IsString() || v->AsString().empty()) return Fail("bad_op", "language names one language (english, french, ...)");
            only = Lower(v->AsString());
        }
        // One text as UTF-8: ok with *changed false when it is ASCII or UTF-8 already.
        auto toUtf8 = [&](const uint8_t* p, size_t n, int64_t cp, const std::string& where, std::string* out, bool* changed) {
            *changed = false;
            if (std::all_of(p, p + n, [](uint8_t b) { return b < 0x80; }) || IsValidUtf8(p, n)) return true;
            if (cp == 1252) {
                for (size_t i = 0; i < n; ++i) {
                    if (p[i] == 0x81 || p[i] == 0x8D || p[i] == 0x8F || p[i] == 0x90 || p[i] == 0x9D) {
                        char hex[8];
                        snprintf(hex, sizeof(hex), "%02X", p[i]);
                        return Fail("bad_text", where + ": byte " + std::string(hex) + " is no character of Windows-1252; nothing was changed");
                    }
                }
            }
            if (!skqe::platform::CodePageToUtf8(static_cast<uint32_t>(cp), p, n, out))
                return Fail("bad_text", where + ": not text in code page " + std::to_string(cp) + "; nothing was changed");
            *changed = true;
            return true;
        };
        size_t converted = 0;
        if (!e.localized_) {
            if (!only.empty() || !perLanguage.empty()) return Fail("bad_op", doc.name() + " is not localized: its text is inline, in no language's table; give codepage");
            size_t records = 0;
            auto fn = [&](const std::string& rt, const SubView& s, const TraceLeaf* leaf, Bytes* out) -> bool {
                const std::string where = FormKey(rewriting_) + " " + rt + "." + SigText(s.sig);
                if (!leaf) return true;  // does not decode: left as it is
                const uint8_t* p = s.data + leaf->offset;
                size_t n = leaf->size;
                size_t len = strnlen(reinterpret_cast<const char*>(p), n);
                std::string utf8;
                bool changed = false;
                if (!toUtf8(p, len, defaultCp, where, &utf8, &changed)) return false;
                if (!changed) {
                    out->assign(p, p + n);
                    return true;
                }
                // The text up to its first NUL converted; the NUL and any bytes after it kept as they were.
                out->assign(utf8.begin(), utf8.end());
                out->insert(out->end(), p + len, p + n);
                ++converted;
                Changed(FormKey(rewriting_), "convert-text-utf8", rt + "." + SigText(s.sig), JsonText(HexOf(p, n)),
                        JsonText(HexOf(out->data(), out->size())));
                return true;
            };
            if (!RewriteAllRecords(false, fn, &records)) return false;
            if (!converted) Changed(doc.name(), "unchanged", "text", "", "all ASCII or UTF-8");
            else Warn(std::to_string(converted) + " inline text(s) read as code page " + std::to_string(defaultCp) +
                      (cpGiven ? "" : " (Windows-1252, the default: give codepage when the plugin's text is in another language)"));
            return true;
        }
        std::vector<std::string> langs;
        for (const auto& l : LanguagesFound())
            if (only.empty() || Lower(l) == only) langs.push_back(l);
        if (langs.empty()) return Fail("strings_missing", "no " + (only.empty() ? std::string("") : only + " ") + "string tables of " + doc.name() + " were found");
        // Every entry first (nothing changes when one can't be converted), then the tables.
        struct Conv {
            std::string lang;
            int c;
            uint32_t id;
            std::string before, after;
        };
        std::vector<Conv> all;
        for (const auto& lang : langs) {
            // The language's own code page (codepages names one, else codepage for all, else the language's known
            // page); a language with none known is refused once it holds text that is not UTF-8.
            auto pl = perLanguage.find(Lower(lang));
            const int64_t cp = pl != perLanguage.end() ? pl->second : cpGiven ? defaultCp : LanguageCodePage(lang);
            const LanguageTables& t = Tables(lang);
            size_t n = 0;
            for (int c = 0; c < 3; ++c) {
                for (const auto& [id, raw] : t.raw[c]) {
                    const auto* p = reinterpret_cast<const uint8_t*>(raw.data());
                    if (std::all_of(p, p + raw.size(), [](uint8_t b) { return b < 0x80; }) || IsValidUtf8(p, raw.size())) continue;  // left as it is
                    const std::string where = lang + " " + StringsExt(c) + " ID " + std::to_string(id);
                    if (cp == 0) {
                        return Fail("bad_op", where + " is not UTF-8 and no code page is known for " + lang +
                                                  ": give codepages, e.g. {\"" + lang + "\":936}; nothing was changed");
                    }
                    std::string utf8;
                    bool changed = false;
                    if (!toUtf8(p, raw.size(), cp, where, &utf8, &changed)) return false;
                    if (changed) {
                        all.push_back({lang, c, id, raw, utf8});
                        ++n;
                    }
                }
            }
            if (n) Warn(lang + ": " + std::to_string(n) + " entr" + (n == 1 ? "y" : "ies") + " read as code page " + std::to_string(cp));
        }
        for (const Conv& v : all) {
            PutEntry(v.lang, v.c, v.id, v.after);
            Changed(doc.name(), "convert-text-utf8", v.lang + " " + StringsExt(v.c) + " ID " + std::to_string(v.id),
                    JsonText(HexOf(reinterpret_cast<const uint8_t*>(v.before.data()), v.before.size())),
                    JsonText(HexOf(reinterpret_cast<const uint8_t*>(v.after.data()), v.after.size())));
        }
        if (all.empty()) Changed(doc.name(), "unchanged", "string tables", "", "all ASCII or UTF-8");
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

    // CITC counts the conditions (CTDA, each with its CIS1 / CIS2) that follow it, as Bethesda's records hold it (all
    // records of the five base masters): FACT and MUST have one exactly while they have conditions; SMBN, SMEN and SMQN
    // always have one, 0 when empty; PACK's belong to procedure branches (top-level conditions have none): counted,
    // kept at 0, never made or removed here. Other types have none.
    static bool CitcKeepsZero(const std::string& rt) { return rt == "SMBN" || rt == "SMEN" || rt == "SMQN" || rt == "PACK"; }
    static bool CitcMadeHere(const std::string& rt) { return rt == "FACT" || rt == "MUST" || rt == "SMBN" || rt == "SMEN" || rt == "SMQN"; }
    static bool IsConditionSig(const Sig& s) { return SigIs(s, "CTDA") || SigIs(s, "CIS1") || SigIs(s, "CIS2"); }
    void SyncConditionCounts(const std::string& rt, OwnedBody& b) {
        if (!CitcMadeHere(rt) && rt != "PACK") return;
        auto runAfter = [&](size_t i) {
            uint32_t n = 0;
            for (size_t j = i; j < b.subs.size() && IsConditionSig(b.subs[j].sig); ++j) n += SigIs(b.subs[j].sig, "CTDA");
            return n;
        };
        bool anyCitc = false;
        for (size_t i = 0; i < b.subs.size(); ++i) {
            if (!SigIs(b.subs[i].sig, "CITC")) continue;
            anyCitc = true;
            uint32_t n = runAfter(i + 1);
            if (n == 0 && !CitcKeepsZero(rt)) {
                b.subs.erase(b.subs.begin() + static_cast<std::ptrdiff_t>(i));
                --i;
                continue;
            }
            Bytes raw(4);
            if (b.subs[i].size > 4) raw.assign(b.subs[i].data, b.subs[i].data + b.subs[i].size);
            for (int k = 0; k < 4; ++k) raw[k] = static_cast<uint8_t>(n >> (8 * k));
            if (b.subs[i].size < 4 || std::memcmp(raw.data(), b.subs[i].data, b.subs[i].size) != 0 || b.subs[i].size != raw.size())
                b.Replace(i, std::move(raw));
        }
        if (anyCitc || !CitcMadeHere(rt)) return;
        // No CITC yet: one before the conditions' run.
        for (size_t i = 0; i < b.subs.size(); ++i) {
            if (!SigIs(b.subs[i].sig, "CTDA")) continue;
            uint32_t n = runAfter(i);
            Bytes raw(4);
            for (int k = 0; k < 4; ++k) raw[k] = static_cast<uint8_t>(n >> (8 * k));
            b.Insert(i, MakeSig("CITC"), std::move(raw));
            return;
        }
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
                if (*end || !isxdigit(static_cast<unsigned char>(buf[0])) || !isxdigit(static_cast<unsigned char>(buf[1])))
                    return Fail("bad_value", "raw needs hex digits");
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
        if (PatternIsLeaf(*pat)) {
            // The same input syntax as set (field_model.h).
            const LeafSpec spec = SpecOfPattern(rt, SigText(sig), "", pat);
            std::string why;
            if (!ParseLeafInput(spec, *val, nullptr, 0, &input, &why)) return Fail("bad_value", SigText(sig) + ": " + why);
            if (!CheckEnumValue(spec, rt, SigText(sig), "", input, SigText(sig), BoolOr(op, "force", false))) return false;
        }
        if (!ResolveInput(*pat, &input)) return false;
        if (!CheckFormTarget(rt, sig, "", *pat, input, *val, BoolOr(op, "force", false))) return false;
        std::string err;
        if (!PatternIsLeaf(*pat)) return Fail("not_a_leaf", rt + "." + SigText(sig) + " has a structure: give raw bytes");
        if (!EncodeLeaf(*pat, input, nullptr, 0, e.localized_, out, &err, true, TranslatableZstring(rt, SigText(sig)))) return Fail("bad_value", err);
        return true;
    }

    // The bytes of a new subrecord from an op or an add-record sub (`spec`): a text field (lstring) of a localized
    // plugin gets a string ID by NewLocalizedSub's rules (text gets a new entry, an ID must have text in its table);
    // a plugin that is not localized takes text, never a string ID; anything else as SubBytesFrom.
    // Fields the Creation Kit reads but never writes (a save drops them): adding one is refused unless forced.
    bool CheckLoadOnly(const std::string& rt, const Sig& sig, const Value& spec, const std::string& formText) {
        static const std::set<std::string> kLoadOnly = {"INFO.QSTI", "NPC_.ENAM", "NPC_.HEAD", "RACE.INAM", "RACE.JNAM", "RACE.XNAM"};
        if (!kLoadOnly.count(rt + "." + SigText(sig))) return true;
        if (!BoolOr(spec, "force", false)) {
            return Fail("load_only", rt + "." + SigText(sig) + ": the Creation Kit reads it but never writes it (a save drops it); force to add it anyway");
        }
        Warn(formText + " " + rt + "." + SigText(sig) + ": added although the Creation Kit never writes it (a save drops it)");
        return true;
    }

    bool NewSubBytes(const std::string& rt, const Sig& sig, const Value& spec, const std::string& formText, Bytes* out) {
        if (!spec.Find("raw") && spec.Find("value")) {
            const Pattern* pat = cat.Find(rt, SigText(sig));
            if (pat && PatternIsLeaf(*pat) && LeafTypeName(*pat) == "lstring") {
                if (e.localized_) return NewLocalizedSub(spec, formText, rt, SigText(sig), out);
                if (IsStringId(*spec.Find("value"))) {
                    return Fail("bad_value", SigText(sig) + ": " + doc.name() + " is not localized: its text fields hold text, not string IDs");
                }
            }
        }
        return SubBytesFrom(rt, sig, spec, out);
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

    // --- the field model -----------------------------------------------------

    // What this editor knows about a leaf beyond its pattern (field_model.h): the record types a FormID may name, and
    // whether set changes it (a list's length, a count kept in another value). `subs` / `target`: the record's
    // subrecords, when there is a record (a count is read-only only while its list is there); null for the
    // catalogue alone.
    static void AddFieldFacts(const std::string& rt, const Sig& sig, const std::string& path, LeafSpec* s,
                              const std::vector<SubView>* subs = nullptr, size_t target = 0) {
        const std::string sigText = SigText(sig);
        if (s->kind == "formid") {
            const std::vector<std::string>* types = nullptr;
            std::vector<std::string> storage;
            bool typed = false;
            if (subs && SigIs(sig, "CTDA")) {
                types = Editor::FieldFormTypesIn(rt, sig, path, (*subs)[target].data, (*subs)[target].size, &storage, &typed);
            }
            if (!typed) types = FieldItemTypes(rt, sig, path);
            if (types) s->targets = *types;
        }
        if (!s->editable) return;
        for (const CountedList& c : kCounted) {
            if (!AppliesTo(c.rt, rt) || !SigIs(sig, c.count)) continue;
            bool listThere = !subs;
            if (subs)
                for (const SubView& v : *subs) listThere = listThere || SigIs(v.sig, c.list);
            if (!listThere) continue;
            s->editable = false;
            s->why = sigText + " holds the length of " + c.list + ", which follows the list: edit the list (force writes it)";
        }
        for (const CountInField& c : kCountedInField) {
            if (rt == c.rt && sigText == c.holder && path == c.field) {
                s->editable = false;
                s->why = std::string("holds how many ") + c.list + " follow: add or remove " + c.list + " (force writes it)";
            }
        }
        if (sigText == "CTDA" && (path == "type_flags" || path == "run_on")) {
            s->note = "a condition key: set checks it against the condition's other values as add-condition does";
        }
    }

    // The spec of one traced leaf of a record of this plugin: the pattern's facts, the value, editability and the
    // rules that apply.
    // Whether writing `data` as the target subrecord puts a count right that was wrong: the record then holds fewer count
    // disagreements than now and no new one. (Setting a count to the length of its list needs no force.)
    bool CountSetFixes(const std::string& rt, const Node& node, const std::vector<SubView>& subs, size_t target, const Bytes& data) {
        std::vector<SubView> after = subs;
        after[target].data = data.data();
        after[target].size = data.size();
        std::vector<CountMismatch> was = CountMismatches(rt, node.formVersion(), e.localized_, subs, cat);
        if (was.empty()) return false;
        std::vector<CountMismatch> now = CountMismatches(rt, node.formVersion(), e.localized_, after, cat);
        return now.size() < was.size() && NewCountMismatches(now, &was).empty();
    }

    // What a leaf counts when it is a structural count (counts.h): the catalog's own (a repeat of the subrecord reads it) or
    // one of class C. Empty: it is no count. The counts in another subrecord (KSIZ, COCT, ...) are kCounted.
    std::string DerivedCountOf(const std::string& rt, const std::string& sigText, const TraceLeaf& l) {
        if (const char* list = DerivedLeafOf(rt, sigText, l.path)) return list;
        if (!l.pattern) return "";
        const Pattern* root = cat.Find(rt, sigText);
        if (!root) return "";
        const PatternCounts pc = CountsOfPattern(*root);
        return pc.IsCountLeaf(l.pattern) ? "the entries that follow it in the subrecord" : "";
    }

    LeafSpec SpecFor(const std::string& rt, const std::vector<SubView>& subs, size_t target, const TraceLeaf& l, const Path& recPath) {
        const std::string sigText = SigText(subs[target].sig);
        LeafSpec s = SpecOfPattern(rt, sigText, l.path, l.pattern);
        s.hasValue = true;
        s.value = l.value;
        AddFieldFacts(rt, subs[target].sig, l.path, &s, &subs, target);
        if (s.editable) {
            const std::string counted = DerivedCountOf(rt, SigText(subs[target].sig), l);
            if (!counted.empty()) {
                s.editable = false;
                s.why = "holds how many " + counted + ": edit the list (force writes it)";
            }
        }
        if (s.editable && l.bound) s.note = "later values depend on it (a selector or a size): set changes it only where the layout stays";
        if (s.editable) {
            for (const CatalogOpen::Row& r : e.data_->open.Overlapping(rt, sigText, l.offset, l.size)) {
                if (r.correction == "SIZE_MISMATCH" || r.correction == "FIELD_SPLIT" || r.correction == "MISSING_FIELD" || r.correction == "REPEAT_WRONG") {
                    s.editable = false;
                    s.why = "the catalog's layout here is in question (" + r.correction + "): use raw, or force";
                }
            }
        }
        AddCellRule(rt, sigText, l.path, recPath, &s);
        return s;
    }

    // --- exterior positions ----------------------------------------------------

    // The exterior grid cell a placed reference sits in (not a world's persistent cell, not an interior).
    bool RefGridCell(const Path& refPath, int32_t* cx, int32_t* cy, uint32_t* world) {
        Path cell;
        if (!CellOfChild(refPath, &cell)) return false;
        if (KindOfCell(cell, world) != CellKind::Grid) return false;
        return GridOf(*doc.At(cell), cx, cy);
    }

    // A form's editor ID, here or in the masters' files; else Owner.esm:XXXXXX.
    std::string NameOf(uint32_t stored) {
        std::string edid;
        if (const auto* f = doc.Find(stored); f && !f->empty()) {
            edid = EditorIdOf(*doc.At((*f)[0]));
        } else {
            MasterHit hit;
            if (FindInMasters(stored, &hit) == 1) edid = EditorIdOf(*hit.d->At(hit.path));
        }
        return edid.empty() ? FormKey(stored) : edid;
    }

    static std::string GridText(int32_t x, int32_t y) { return "(" + std::to_string(x) + ", " + std::to_string(y) + ")"; }

    // Where a grid of a world is, for a refusal: "this would move the reference into cell <editor ID, else FormID>
    // (x, y) of <world>", or that no cell exists there (this plugin and its masters searched).
    std::string DestinationText(uint32_t world, int32_t gx, int32_t gy, int32_t cx, int32_t cy, const std::string& formText) {
        const std::string worldName = NameOf(world);
        if (std::abs(gx) >= kFarGrid || std::abs(gy) >= kFarGrid)
            return "this would move the reference far outside " + worldName + " (a position beyond any grid cell): it would leave its cell " + GridText(cx, cy);
        Path p;
        uint32_t cell = 0;
        int found = 0;
        if (GridCellIn(doc, world, gx, gy, &p)) {
            cell = doc.At(p)->formId();
            found = 1;
        } else if (world >> 24 < SelfIndex()) {
            MasterHit hit;
            found = GridCellInMasters(world, gx, gy, &hit, &cell);
        }
        if (found > 0) return "this would move the reference into cell " + NameOf(cell) + " " + GridText(gx, gy) + " of " + worldName;
        if (found < 0) {
            Warn(formText + ": the masters' files were not found (give --data), so the cell at " + GridText(gx, gy) + " could not be named");
            return "this would move the reference out of its cell " + GridText(cx, cy) + " into the cell at " + GridText(gx, gy) + " of " + worldName +
                   " (not named: the masters' files were not found)";
        }
        return "no cell exists at " + GridText(gx, gy) + " in " + worldName + ": the reference would leave its cell " + GridText(cx, cy);
    }

    // DATA.pos_x / pos_y of a placed reference in an exterior grid cell: the cell_crossing rule.
    void AddCellRule(const std::string& rt, const std::string& sigText, const std::string& path, const Path& recPath, LeafSpec* s) {
        if (!IsPlacedType(rt) || sigText != "DATA" || (path != "pos_x" && path != "pos_y")) return;
        int32_t cx = 0, cy = 0;
        uint32_t world = 0;
        LeafRule u;
        u.id = "unknown_area";
        u.severity = "error";
        u.confirm = true;
        u.summary = "its new position must lie in a cell with land (the parent world's where the world uses the parent's land)";
        if (!RefGridCell(recPath, &cx, &cy, &world)) {
            Path cell;
            if (CellOfChild(recPath, &cell) && KindOfCell(cell) == CellKind::Persistent) s->rules.push_back(std::move(u));  // anywhere, on land
            return;
        }
        const bool isX = path == "pos_x";
        const int32_t c = isX ? cx : cy;
        LeafRule r;
        r.id = "cell_crossing";
        r.severity = "error";
        r.confirm = true;
        r.remedy = "use move-ref to move it to another cell";
        // As float32 values, the type the position is stored in: the upper end is the last float below the next
        // cell's edge (143359.999 is stored as 143360.0 and is in the next cell).
        const double upper = static_cast<double>(std::nextafter(static_cast<float>((c + 1) * 4096.0), -std::numeric_limits<float>::infinity()));
        r.summary = std::string("its cell ") + GridText(cx, cy) + ": " + NumberText(c * 4096.0, false) + " <= " + (isX ? "x" : "y") +
                    " <= " + NumberText(upper, false) + "; into an adjoining cell: moved there; 2 or more cells away: asks";
        // Judged on the reference's final position after the op (CheckPlacedRefs), whatever path wrote it.
        s->rules.push_back(std::move(r));
        s->rules.push_back(std::move(u));
    }

    // Every placed reference of a world (not interior) an op moved is judged once on its final position, whatever wrote
    // it (set of one value, several or raw bytes, add-sub / remove-sub, add-record, move-ref, set-flags regrouping, a
    // bulk set). Moved: its position or its cell changed, or the op made it. A reference is the same record by FormID;
    // ops that change FormIDs (renumber, compact-light, change-formid, apply-map) move nothing and are not judged. A
    // deleted record is passed by. A reference with no old copy is judged only when the op makes references
    // (add-record, copy-as-new, duplicate, copy-as-override; an override new to the plugin is compared with the
    // master's copy). A reference that leaves the world's persistent cell for the grid is judged against the session's
    // base (its copy in the input, else as new), not against where it was while persistent. Without DATA a reference
    // lies at (0, 0).
    //   A temporary reference (grid cell):
    //     cell_crossing: its position lies 2 or more cells (max of |dx|, |dy|) from where it lay (a new one: from its
    //       cell); back into its own cell (unchanged) is never asked. An adjoining cell, diagonals too, is no surprise and is not
    //       asked. After a position edit it goes into the cell its position lies in, as move-ref places it (the
    //       Creation Kit keeps every temporary reference in the cell of its position), with a note. move-ref given a
    //       cell whose grid does not hold the position: cell_crossing (the reference is not re-homed).
    //     unknown_area: its position lies in no cell with land, unless it moved within its own cell.
    //   A persistent reference (the world's persistent cell): no cell_crossing (it may lie anywhere in its world);
    //     unknown_area when its position has no land.
    // Both are questions (Confirm). Only the changed parts of the tree are walked (nodes are shared between the trees).
    // The records an op changed: edited nodes of the new tree.
    static void EditedRecords(const Node& n, std::vector<const Node*>* out, bool top = true) {
        for (size_t i = 0; i < n.children.size(); ++i) {
            const Node* c = n.children[i].get();
            if (c->span) continue;  // unedited: as in the input
            if (c->isGroup) EditedRecords(*c, out, false);
            else if (!(top && i == 0)) out->push_back(c);
        }
    }
    static std::vector<CountMismatch> MismatchesOf(bool localized, const PatternCatalog& cat, const Node& rec) {
        Bytes scratch;
        const uint8_t* body;
        size_t size;
        if (!Document::PlainBody(rec, &scratch, &body, &size)) return {};
        ParsedBody pb = ParseBody(body, size);
        if (pb.issue != BodyIssue::None) return {};
        return CountMismatches(SigText(rec.sig()), rec.formVersion(), localized, pb.subs, cat);
    }
    using NodesById = std::unordered_map<uint32_t, std::vector<const Node*>>;
    static void IndexById(const Node& root, NodesById* out) {
        std::function<void(const Node&, bool)> index = [&](const Node& n, bool top) {
            for (size_t i = 0; i < n.children.size(); ++i) {
                const Node* c = n.children[i].get();
                if (c->isGroup) index(*c, false);
                else if (!(top && i == 0)) (*out)[c->formId()].push_back(c);
            }
        };
        index(root, true);
    }
    // Every record of a tree in file order (TES4 and groups left out).
    static void AllRecords(const Node& root, std::vector<const Node*>* out) {
        std::function<void(const Node&, bool)> walk = [&](const Node& n, bool top) {
            for (size_t i = 0; i < n.children.size(); ++i) {
                const Node* c = n.children[i].get();
                if (c->isGroup) walk(*c, false);
                else if (!(top && i == 0)) out->push_back(c);
            }
        };
        walk(root, true);
    }
    // What a record held in a tree: the disagreements of every copy of its FormID (a plugin can hold one twice), judged by
    // the record occurrence, plus what the session inherited for it.
    static std::vector<CountMismatch> BaselineOf(bool localized, const PatternCatalog& cat, const NodesById& index, const Node& rec,
                                                 const std::map<uint32_t, std::set<std::string>>& inherited) {
        std::vector<CountMismatch> old;
        if (auto it = index.find(rec.formId()); it != index.end())
            for (const Node* o : it->second)
                if (o->sig() == rec.sig())
                    for (CountMismatch& m : MismatchesOf(localized, cat, *o)) old.push_back(std::move(m));
        if (auto inh = inherited.find(rec.formId()); inh != inherited.end())
            for (const std::string& k : inh->second) old.push_back({"", k, ""});
        return old;
    }

    // Every structural count (counts.h) of a record this op changed must equal its list when the op is done: refused
    // (the op is undone) with the first count the op made wrong; force passes it, and the save refuses it (CountProblems).
    // A disagreement the record already had is not the op's: an existing plugin can have bad counts. A copy keeps the
    // disagreements its source had; an op that only changes FormIDs keeps the ones the record had under its old FormID.
    // What force wrote is never carried over (countsForced_), so no op launders it. (The caller undoes the bookkeeping
    // when the op is refused.)
    // A record copy-as-override put in the place of one the plugin held carries this in countsForced_: the first tree's record of its
    // FormID is not this record (CountProblems takes no baseline from it). Kept there so that undo and redo carry it.
    static constexpr const char* kReplacedMark = "<replaced by a copy>";
    // The first tree, by FormID (built when an op needs it).
    NodesById origIndex_;
    bool origIndexed_ = false;
    const NodesById& OrigIndex() {
        if (!origIndexed_) {
            origIndexed_ = true;
            IndexById(*e.countBase_, &origIndex_);
        }
        return origIndex_;
    }
    // The keys of the disagreements the record held in the input (found by the FormID it had there), none for a record a copy put in
    // another's place. What a record held in the input is not what force wrote, whatever it was set to in between.
    std::set<std::string> InputCountKeys(const Node& rec) {
        std::set<std::string> keys;
        if (auto fk = e.countsForced_.find(rec.formId()); fk != e.countsForced_.end() && fk->second.count(kReplacedMark)) return keys;
        const uint32_t in = InputStoredOf(rec.formId());
        if (in == UINT32_MAX) return keys;
        if (auto it = OrigIndex().find(in); it != OrigIndex().end())
            for (const Node* o : it->second)
                if (o->sig() == rec.sig())
                    for (const CountMismatch& x : MismatchesOf(e.localized_, cat, *o)) keys.insert(x.key);
        return keys;
    }
    bool CheckCounts(const NodePtr& before, const Value& op, bool force) {
        const std::string opName = StrOr(op, "op", "");
        if (!before || before.get() == &doc.root()) return true;
        std::vector<const Node*> now, was;
        EditedRecords(doc.root(), &now);
        EditedRecords(*before, &was);
        if (now.empty()) return true;
        std::set<const Node*> wasSet(was.begin(), was.end());
        const bool copiesOut = opName == "copy-as-new" || opName == "copy-as-override";
        const bool idsOnly = opName == "renumber" || opName == "compact-light" || opName == "change-formid" || opName == "apply-map" ||
                             opName == "add-master" || opName == "remove-master" || opName == "sort-masters" || opName == "clean-masters";
        NodesById oldById;
        IndexById(*before, &oldById);
        // An op that only changes FormIDs leaves the tree's shape: the record at a place is the same record.
        std::vector<const Node*> oldAll, newAll;
        if (idsOnly) {
            AllRecords(*before, &oldAll);
            AllRecords(doc.root(), &newAll);
        }
        std::map<const Node*, const Node*> counterpart;
        if (idsOnly && oldAll.size() == newAll.size())
            for (size_t i = 0; i < newAll.size(); ++i)
                if (newAll[i]->sig() == oldAll[i]->sig()) counterpart[newAll[i]] = oldAll[i];
        uint32_t dupSource = 0;
        bool haveDupSource = false;
        if (opName == "duplicate") {
            Path sp;
            if (FindUnique(StrOr(op, "form", ""), op, &sp, &dupSource)) haveDupSource = true;
            else {
                res.code.clear();
                res.message.clear();
            }
        }
        // An op that only changes FormIDs moves what was noted of a record to the FormID it holds now: the FormID it left keeps nothing, and
        // the one it arrives at holds only the record's own notes (a swap in one op: read first, written after the loop).
        std::set<uint32_t> vacated;
        std::map<uint32_t, std::set<std::string>> arriveInherited, arriveForced;
        // The record each changed one was before the op, when the op did no more to it than give it another FormID: an ids-only op, or a copy
        // whose new master remapped the plugin's own records. The FormIDs they left are known before any record is looked at (a copy can land on
        // one of them).
        std::map<const Node*, const Node*> movedOf;
        for (const Node* rec : now) {
            if (wasSet.count(rec)) continue;
            const Node* from = nullptr;
            if (idsOnly) {
                if (auto cp = counterpart.find(rec); cp != counterpart.end()) from = cp->second;
            } else if (copiesOut) {
                if (auto rp = remapPairs_.find(rec); rp != remapPairs_.end()) from = rp->second;
            }
            movedOf[rec] = from;
            if (from && from->formId() != rec->formId()) vacated.insert(from->formId());
        }
        for (const Node* rec : now) {
            if (wasSet.count(rec)) continue;
            const uint32_t id = rec->formId();
            const Node* movedFrom = movedOf[rec];
            // A copy-as-override that took the place of a record the plugin held: no baseline from the first tree for it (a FormID the plugin's
            // own record just left is not a record the copy replaced).
            if (opName == "copy-as-override" && !movedFrom && !vacated.count(id))
                if (auto it = oldById.find(id); it != oldById.end())
                    for (const Node* o : it->second)
                        if (o->sig() == rec->sig()) e.countsForced_[id].insert(kReplacedMark);
            if (movedFrom && movedFrom->formId() != id) {
                arriveInherited[id];
                arriveForced[id];
                if (auto fo = e.countsForced_.find(movedFrom->formId()); fo != e.countsForced_.end() && fo->second.count(kReplacedMark)) arriveForced[id].insert(kReplacedMark);
            }
            std::vector<CountMismatch> m = MismatchesOf(e.localized_, cat, *rec);
            if (m.empty()) continue;
            if (copiesOut && movedFrom) {
                // Not the copy: a record of the plugin that the copy's master remapped keeps what it was noted for, and what force wrote
                // in it stays forced.
                const uint32_t oid = movedFrom->formId();
                const std::set<std::string> forcedKeys = e.countsForced_.count(oid) ? e.countsForced_[oid] : std::set<std::string>();
                for (const CountMismatch& x : m) {
                    if (forcedKeys.count(x.key)) (oid != id ? arriveForced[id] : e.countsForced_[id]).insert(x.key);
                    else (oid != id ? arriveInherited[id] : e.countsInherited_[id]).insert(x.key);
                }
                continue;
            }
            if (copiesOut) {
                // The source's own disagreements: what the copy carries (written after the FormIDs the op vacated are cleared: the copy
                // may stand where the plugin's own record was).
                for (const CountMismatch& x : m) arriveInherited[id].insert(x.key);
                continue;
            }
            if (opName == "duplicate" && !oldById.count(id)) {
                const std::set<std::string> forcedKeys = haveDupSource && e.countsForced_.count(dupSource) ? e.countsForced_[dupSource] : std::set<std::string>();
                for (const CountMismatch& x : m) {
                    if (forcedKeys.count(x.key)) e.countsForced_[id].insert(x.key);
                    else e.countsInherited_[id].insert(x.key);
                }
                continue;
            }
            if (idsOnly) {
                auto cp = counterpart.find(rec);
                if (cp == counterpart.end()) continue;  // no old record to speak for it: judged at the save as it stands
                const uint32_t oid = cp->second->formId();
                const std::set<std::string> forcedKeys = e.countsForced_.count(oid) ? e.countsForced_[oid] : std::set<std::string>();
                for (const CountMismatch& x : m) {
                    if (forcedKeys.count(x.key)) (oid != id ? arriveForced[id] : e.countsForced_[id]).insert(x.key);
                    else (oid != id ? arriveInherited[id] : e.countsInherited_[id]).insert(x.key);
                }
                continue;
            }
            std::vector<CountMismatch> old = BaselineOf(e.localized_, cat, oldById, *rec, e.countsInherited_);
            std::vector<CountMismatch> fresh = NewCountMismatches(m, &old);
            // A list longer than its count can say is R-SHARED-002's (refused as count_overflow when it grew, carried when not), as long as
            // the op left the count's bytes as the record held them before this op: the record then inherits the key, whatever FormID it
            // has now or had in the session's first tree. A count the op set, forced or removed is an ordinary disagreement.
            std::vector<const Node*> beforeRecs;  // the record as it was before this op
            if (auto rp = remapPairs_.find(rec); rp != remapPairs_.end()) beforeRecs.push_back(rp->second);  // an op that remapped it: the record it was
            else if (auto it = oldById.find(id); it != oldById.end())
                for (const Node* o : it->second)
                    if (o->sig() == rec->sig()) beforeRecs.push_back(o);
            {
                std::vector<CountMismatch> keep;
                for (CountMismatch& x : fresh) {
                    if (!IsOverKey(x)) {
                        keep.push_back(std::move(x));
                        continue;
                    }
                    bool left = false;
                    const std::string stored = x.key.substr(x.field.size() + 1, x.key.size() - x.field.size() - 6);
                    for (const Node* o : beforeRecs) {
                        Bytes scratch2;
                        const uint8_t* body2;
                        size_t size2;
                        if (!Document::PlainBody(*o, &scratch2, &body2, &size2)) continue;
                        ParsedBody pb2 = ParseBody(body2, size2);
                        if (pb2.issue == BodyIssue::None) left = left || StoredCountText(SigText(o->sig()), pb2.subs, x.field) == stored;
                    }
                    if (left) e.countsInherited_[id].insert(x.key);
                    else keep.push_back(std::move(x));
                }
                fresh = std::move(keep);
            }
            if (fresh.empty()) continue;
            // A list longer than its count can say that the op made (or made longer) is count_overflow, whatever else disagrees with
            // it: no force writes it (R-SHARED-002, judged again by CrashGuard and the check after this one).
            {
                // (as the check after this one: a list is new when the record held fewer of the finding, or is longer than the most it may be; a
                // removal of an entry from a list that holds the finding keeps the order of the rest and is never a lengthening, though the count it
                // rewrites may give the array more slots than the wrapped one did)
                const bool pureRemoval = opName == "remove-sub" && StrOr(op, "sig", "") == "LVLO";
                std::map<std::string, size_t> had, allowed;
                for (const Node* o : beforeRecs) {
                    std::vector<CrashIssue> was;
                    had = CrashCountsOf(*o, &was);
                    for (const CrashIssue& w : was)
                        if (w.amount) allowed[w.key] = std::max(allowed[w.key], w.amount);
                }
                const std::string amtKey2 = kCrashAmountKey;
                if (auto ca = e.crashAllowed_.find(id); ca != e.crashAllowed_.end())
                    for (const auto& [k, v] : ca->second)
                        if (k.rfind(amtKey2, 0) == 0) allowed[k.substr(amtKey2.size())] = v;
                std::vector<CrashIssue> now;
                std::map<std::string, size_t> seen;
                CrashCountsOf(*rec, &now);
                for (const CrashIssue& i : now)
                    if (i.hard && (++seen[i.key] > (had.count(i.key) ? had.at(i.key) : size_t{0}) || (!pureRemoval && i.amount && i.amount > allowed[i.key])))
                        return Fail(i.code, OverflowText(FormKey(id), i));
            }
            if (force) {
                // (a count forced back to what the input held is the input's own, not forced)
                const std::set<std::string> inputKeys = InputCountKeys(*rec);
                for (const CountMismatch& x : fresh)
                    if (!inputKeys.count(x.key)) e.countsForced_[id].insert(x.key);
                continue;
            }
            std::string all;
            for (const CountMismatch& x : fresh) all += (all.empty() ? "" : "; ") + x.what;
            // A list with a second count (LLCT, IDLC): the ops keep the first one; the second has to go before the list can be edited.
            std::string second;
            {
                Bytes scratch3;
                const uint8_t* body3;
                size_t size3;
                if (Document::PlainBody(*rec, &scratch3, &body3, &size3)) {
                    ParsedBody pb3 = ParseBody(body3, size3);
                    for (const CountedList& c : kCounted) {
                        if (!AppliesTo(c.rt, SigText(rec->sig())) || c.width >= 4) continue;
                        size_t n = 0;
                        for (const SubView& s : pb3.subs) n += SigIs(s.sig, c.count);
                        if (n > 1)
                            second += std::string("; the record holds a second ") + c.count + " (a list has one count): remove it first, remove-sub " + c.count +
                                      " occurrence 1 with force";
                    }
                }
            }
            return Fail("count_mismatch", FormKey(id) + " " + SigText(rec->sig()) + ": the " + opName +
                                              " would leave a count that does not match its list: " + all + second +
                                              " (force writes it; saving is refused until it holds)");
        }
        for (uint32_t oid : vacated) {
            e.countsInherited_.erase(oid);
            e.countsForced_.erase(oid);
        }
        for (auto& [id, keys] : arriveInherited) {
            if (keys.empty()) e.countsInherited_.erase(id);
            else e.countsInherited_[id] = std::move(keys);
        }
        for (auto& [id, keys] : arriveForced) {
            if (keys.empty()) e.countsForced_.erase(id);
            else e.countsForced_[id] = std::move(keys);
        }
        return true;
    }

    // The refusal of a list longer than its count can say (R-SHARED-002), in one wording wherever it comes from.
    static std::string OverflowText(const std::string& form, const CrashIssue& i) {
        // (what says the length the op would give the list, not the one it holds now)
        return form + ": the change would leave it so: " + i.what + " (" + i.rule + "); " +
               (i.value.find(" twice") != std::string::npos ? "no force writes it (a list has one count: remove the second one first)"
                                                            : "no force writes a list its count cannot hold (shorten the list)");
    }

    // An encounter zone's max level (the last byte of DATA's optional tail) is zero for the game and the Creation Kit on a
    // record below form version 39: they read it as 0 whatever it holds. An op that leaves a record of that age with a max level
    // it did not have before raises the record's form version to 44, what the Creation Kit writes every record at (43 in a plugin upgrade-le
    // accepts, HEDR 0.94, whose records it brings to 44 later: at 44 it would find nothing to convert), so the value is read as written. Only that: the other header fields, the body and every other record keep what they have; a
    // max level of 0, or an op that did not change it, changes nothing. (Told in a warning and as a ripple of the op.)
    bool RaiseEcznVersions(const NodePtr& before) {
        if (!before || before.get() == &doc.root()) return true;
        std::vector<const Node*> now, was;
        EditedRecords(doc.root(), &now);
        std::vector<const Node*> candidates;
        for (const Node* rec : now)
            if (SigText(rec->sig()) == "ECZN" && rec->formVersion() < 39) candidates.push_back(rec);
        if (candidates.empty()) return true;
        EditedRecords(*before, &was);
        std::set<const Node*> wasSet(was.begin(), was.end());
        NodesById oldById;
        IndexById(*before, &oldById);
        auto maxLevelOf = [](const Node& rec, bool* has) {
            *has = false;
            Bytes scratch;
            const uint8_t* body;
            size_t size;
            if (!Document::PlainBody(rec, &scratch, &body, &size)) return 0;
            ParsedBody pb = ParseBody(body, size);
            for (const SubView& s : pb.subs)
                if (SigIs(s.sig, "DATA") && s.size >= 12) {
                    *has = true;
                    return static_cast<int>(s.data[11]);
                }
            return 0;
        };
        const uint8_t target = IsUpgradeLeHedr(e.version_) ? 43 : 44;
        for (const Node* rec : candidates) {
            if (wasSet.count(rec)) continue;
            bool hasNow = false;
            const int levelNow = maxLevelOf(*rec, &hasNow);
            if (!hasNow || levelNow == 0) continue;
            const Node* old = nullptr;
            // (the record before is the record that had this FormID, or came from the FormID it had: an ID a record left that no
            // record came to, and one the op copied a record into, hold a new record)
            const uint32_t idNow = rec->formId();
            if ((idOrigin_.count(idNow) || !idLeft_.count(idNow)) && !copiedFrom_.count(idNow))
                if (auto it = oldById.find(OriginOf(idNow)); it != oldById.end())
                    for (const Node* o : it->second)
                        if (o->sig() == rec->sig()) old = o;
            if (!old) continue;  // a record the op made or copied in: it is not a value the op wrote into an old record
            bool hadOld = false;
            if (maxLevelOf(*old, &hadOld) == levelNow) continue;
            const uint32_t id = rec->formId();
            const auto* found = doc.Find(id);
            if (!found) continue;
            for (const Path& p : *found) {
                if (doc.At(p) != rec) continue;
                auto c = std::make_shared<Node>(*rec);
                c->span = nullptr;
                c->spanSize = 0;
                const uint16_t was16 = rec->formVersion();
                c->header[20] = target;
                c->header[21] = 0;
                PutRecord(p, c);
                Warn(FormKey(id) + " ECZN: raised from form version " + std::to_string(was16) + " to " + std::to_string(target) + ", because the game ignores a max level below form version 39");
                Rippled(FormKey(id), "record.form_version", "ECZN max level set on a record of form version " + std::to_string(was16) + ": raised to " + std::to_string(target) + " (the game ignores max level below 39)");
                break;
            }
        }
        return true;
    }

    // How many findings of each kind (CrashIssue::key: rule, subrecord and what was found) a record holds.
    static std::map<std::string, size_t> CrashCountsOf(const Node& rec, std::vector<CrashIssue>* all = nullptr) {
        std::map<std::string, size_t> out;
        Bytes scratch;
        const uint8_t* body;
        size_t size;
        if (!Document::PlainBody(rec, &scratch, &body, &size)) return out;
        ParsedBody pb = ParseBody(body, size);
        if (pb.issue != BodyIssue::None && pb.issue != BodyIssue::TrailingBytes) return out;
        for (CrashIssue& i : CrashIssues(SigText(rec.sig()), pb.subs)) {
            ++out[i.key];
            if (all) all->push_back(std::move(i));
        }
        return out;
    }

    // Every record this op changed holds no crash-rule finding it did not hold before (crash_rules.h): refused (the op is
    // undone) with the first new one, whatever op made it (add-record, add-condition, move-sub, ...). force passes a value
    // the game breaks on; a leader and follower that do not go together are never accepted at the save.
    //
    // crashAllowed_ is what the save accepts, by the FormID the record holds now: per finding (its key), the findings the
    // record came into the session with and the values force wrote for it. It is made when a record is first edited and
    // moved with the record by the ops that change FormIDs, so a FormID that another record takes over carries nothing.
    // An add-sub of a group's leader may leave the group unfinished (CrashGuard judged it): it is not accepted, and the
    // save refuses the record until the group is whole.
    // A carry (a copy, a record whose FormID changed) passes on only what its source was accepted for; a copy of a record from
    // outside this session carries all it holds, and warns; an ids-only op with no counterpart for a record accepts nothing.
    bool CheckCrashShapes(const NodePtr& before, const Value& op, bool force) {
        const std::string opName = StrOr(op, "op", "");
        if (!before || before.get() == &doc.root()) return true;
        std::vector<const Node*> now, was;
        EditedRecords(doc.root(), &now);
        EditedRecords(*before, &was);
        if (now.empty()) return true;
        std::set<const Node*> wasSet(was.begin(), was.end());
        NodesById oldById;
        IndexById(*before, &oldById);
        const bool copiesOut = opName == "copy-as-new" || opName == "copy-as-override";
        const bool idsOnly = opName == "renumber" || opName == "compact-light" || opName == "change-formid" || opName == "apply-map" ||
                             opName == "add-master" || opName == "remove-master" || opName == "sort-masters" || opName == "clean-masters";
        // The record at a place before an ids-only op is the same record after it.
        // (by the remap's own record pairs; an op that changes FormIDs without one, add-master and the like, keeps the
        // records' order: by place)
        std::map<const Node*, const Node*> counterpart;
        if (idsOnly && !remapPairs_.empty()) {
            counterpart = remapPairs_;
        } else if (idsOnly) {
            std::vector<const Node*> oldAll, newAll;
            AllRecords(*before, &oldAll);
            AllRecords(doc.root(), &newAll);
            if (oldAll.size() == newAll.size())
                for (size_t i = 0; i < newAll.size(); ++i)
                    if (newAll[i]->sig() == oldAll[i]->sig()) counterpart[newAll[i]] = oldAll[i];
        }
        uint32_t dupSource = 0;
        bool haveDupSource = false;
        if (opName == "duplicate") {
            Path sp;
            if (FindUnique(StrOr(op, "form", ""), op, &sp, &dupSource)) haveDupSource = true;
            else {
                res.code.clear();
                res.message.clear();
            }
        }
        const auto allowedBefore = e.crashAllowed_;  // read for every record: nothing written until the loop is done
        using Counts = std::map<std::string, size_t>;
        // What the save accepted of a record before this op: an edited record's entry, an unedited one's own findings.
        auto acceptedOf = [&](const Node* old) {
            if (!old->span) {
                auto it = allowedBefore.find(old->formId());
                return it == allowedBefore.end() ? Counts() : it->second;
            }
            return CrashCountsOf(*old);
        };
        auto oldNodeOf = [&](uint32_t id, const Sig& sig) -> const Node* {
            if (auto it = oldById.find(id); it != oldById.end())
                for (const Node* o : it->second)
                    if (o->sig() == sig) return o;
            return nullptr;
        };
        // The most each counted finding (DALC beyond four) was accepted at before this op: an edited record's stored entry, an
        // unedited one's own.
        const std::string amtKey = kCrashAmountKey;
        auto amountsOf = [&](const Node* old) {
            std::map<std::string, size_t> out;
            if (!old) return out;
            if (!old->span) {
                auto it = allowedBefore.find(old->formId());
                if (it != allowedBefore.end())
                    for (const auto& [k, v] : it->second)
                        if (k.rfind(amtKey, 0) == 0) out[k.substr(amtKey.size())] = v;
                return out;
            }
            std::vector<CrashIssue> is;
            CrashCountsOf(*old, &is);
            for (const CrashIssue& i : is)
                if (i.amount) out[i.key] = std::max(out[i.key], i.amount);
            return out;
        };
        // A record this op leaves holding a list longer than its count can say is warned about, once per record and op, whatever
        // the op changed in it (R-SHARED-002: the game and the Creation Kit lose entries).
        auto warnWide = [&](uint32_t id, const Node& rec, const std::vector<CrashIssue>& found) {
            std::set<std::string> told;
            for (const CrashIssue& i : found)
                if (i.hard && told.insert(i.key).second) {
                    Warn(FormKey(id) + " " + SigText(rec.sig()) + ": " + i.what + " (R-SHARED-002)");
                    e.wideWarned_.insert(id);
                }
        };
        std::set<uint32_t> removeIds;
        std::map<uint32_t, Counts> assign;
        for (const Node* rec : now) {
            if (wasSet.count(rec)) continue;
            const uint32_t id = rec->formId();
            const Node* source = nullptr;  // the record this one is, or was copied from, in the tree before
            // A record a FormID remap rewrote (an op that adds a master does, whatever else it does: a copy, a navmesh op) is
            // the record it was: it keeps what that one was accepted for, and nothing a copy brought in is its business.
            bool remapped = false;
            if (auto rp = remapPairs_.find(rec); rp != remapPairs_.end()) {
                source = rp->second;
                remapped = true;
                // (an op that rewrites records before it adds a master, upgrade-le, pairs with a node of its own: the record of
                // the tree before the op with that FormID and type is the one it was)
                bool pre = false;
                if (auto it = oldById.find(source->formId()); it != oldById.end())
                    for (const Node* o : it->second) pre = pre || o == source;
                if (!pre) {
                    auto oid = remapOriginId_.find(rec);
                    source = oldNodeOf(oid != remapOriginId_.end() ? oid->second : OriginOf(source->formId()), source->sig());
                }
                if (source && source->formId() != id) removeIds.insert(source->formId());
            } else if (idsOnly) {
                if (auto cp = counterpart.find(rec); cp != counterpart.end()) {
                    source = cp->second;
                    removeIds.insert(source->formId());
                }
            } else if (haveDupSource) {
                source = oldNodeOf(dupSource, rec->sig());
            }
            std::vector<CrashIssue> issues;
            Counts held = CrashCountsOf(*rec, &issues);
            if (held.empty()) {
                if (e.crashAllowed_.count(id)) assign[id] = {};
                continue;
            }
            if (remapped || copiesOut || idsOnly || haveDupSource) {
                Counts carried;
                const Counts accepted = source ? acceptedOf(source) : Counts();
                for (const auto& [key, n] : held) {
                    const size_t keep = (copiesOut && !remapped) ? n : std::min(n, accepted.count(key) ? accepted.at(key) : size_t{0});
                    if (keep) carried[key] = keep;
                }
                if (source)
                    for (const auto& [key, amount] : amountsOf(source))
                        if (carried.count(key)) carried[amtKey + key] = amount;
                if (copiesOut && !remapped)  // a copy brought its findings in whole, counted ones at the amount they hold
                    for (const CrashIssue& i : issues)
                        if (i.amount && carried.count(i.key)) carried[amtKey + i.key] = std::max(carried[amtKey + i.key], i.amount);
                assign[id] = carried;
                if (!idsOnly && !remapped && !carried.empty()) {
                    std::string named;
                    for (const CrashIssue& i : issues)
                        if (!i.hard && carried.count(i.key) && named.find(i.rule) == std::string::npos) named += (named.empty() ? "" : ", ") + std::string(i.rule);
                    if (!named.empty())
                        Warn(FormKey(id) + " " + SigText(rec->sig()) + ": the " + opName + " carries findings its source record holds (" + named +
                             "; run check): the game breaks on them");
                }
                if (!idsOnly) warnWide(id, *rec, issues);
                continue;
            }
            // The record as it was before the op (by the FormID it had then). An override the op makes of a master's record is the
            // master's record to begin with: what that holds is the input's.
            // (an ID a record left in this op, that no record came to from another, was taken by a new one: no old record has it)
            const uint32_t origin = OriginOf(id);
            const Node* old = idOrigin_.count(id) || !idLeft_.count(id) ? oldNodeOf(origin, rec->sig()) : nullptr;
            if (old && origin != id) removeIds.insert(origin);
            Counts base, accepted;
            std::map<std::string, size_t> accAmount;  // the most a counted finding was accepted at
            if (old) {
                base = CrashCountsOf(*old);
                accAmount = amountsOf(old);
                accepted = acceptedOf(old);
            } else if ((id >> 24) < SelfIndex()) {
                // The record the op wrote the override from (the winning copy, from a plugin that need not be a master of the
                // output), else the master's own.
                const Node* mn = nullptr;
                if (auto cf = copiedFrom_.find(id); cf != copiedFrom_.end()) {
                    mn = cf->second;
                } else {
                    MasterHit hit;
                    if (FindInMasters(id, &hit) == 1) mn = hit.d->At(hit.path);
                }
                if (mn && mn->sig() == rec->sig()) {
                    std::vector<CrashIssue> masterIssues;
                    base = CrashCountsOf(*mn, &masterIssues);
                    accepted = base;
                    for (const CrashIssue& mi : masterIssues)
                        if (mi.amount) accAmount[mi.key] = std::max(accAmount[mi.key], mi.amount);
                    std::string named;  // what it carries in: said, as the copy ops say it
                    for (const CrashIssue& mi : masterIssues)
                        if (named.find(mi.rule) == std::string::npos) named += (named.empty() ? "" : ", ") + std::string(mi.rule);
                    if (!named.empty() && opName != "copy-as-override")
                        Warn(FormKey(id) + " " + SigText(rec->sig()) + ": the " + opName + " carries findings its source record holds (" + named +
                             "; run check): the game breaks on them");
                }
            }
            Counts forced;
            std::map<std::string, size_t> seen;
            for (const CrashIssue& i : issues) {
                // one more DALC beyond the four, say; not for the removal of an LVLO from a list that holds the finding (see CheckCounts)
                const bool more = i.amount && i.amount > accAmount[i.key] && !(i.hard && opName == "remove-sub" && StrOr(op, "sig", "") == "LVLO");
                if (++seen[i.key] <= (base.count(i.key) ? base.at(i.key) : size_t{0}) && !more) continue;
                const std::string text = FormKey(id) + " " + SigText(rec->sig()) + ": " + i.what + " (" + i.rule + ")";
                if (force && !i.hard) {
                    // A value force wrote is accepted at the save (this finding only); a leader and follower that do not go
                    // together are not: no file is written while a group is unfinished (as with a count that does not match).
                    if (std::strcmp(i.code, "linked_subrecord") != 0 && !i.never) {
                        ++forced[i.key];
                        if (more) accAmount[i.key] = i.amount;
                    }
                    if (opName != "set" && opName != "add-sub" && opName != "remove-sub") Warn(text + " (written: force)");
                } else if (opName == "add-sub" && i.incomplete) {
                    // judged by CrashGuard (the leader added alone); the save refuses the record until it is whole
                } else {
                    if (i.hard) return Fail(i.code, OverflowText(FormKey(id), i));
                    return Fail(i.code, "the " + opName + " would leave the record in a shape the game breaks on: " + text + "; force writes it anyway");
                }
            }
            warnWide(id, *rec, issues);
            Counts now2;
            for (const auto& [key, n] : held) {
                size_t ok = std::min(n, accepted.count(key) ? accepted.at(key) : size_t{0});
                ok = std::min(n, ok + (forced.count(key) ? forced.at(key) : size_t{0}));
                if (ok) now2[key] = ok;
            }
            // A list over its count's limit (a hard finding) may only shrink: what it may be after this op is what it is now, not
            // what the record came in with. The other counted findings keep the most they were accepted at.
            std::map<std::string, size_t> shrinkTo;
            for (const CrashIssue& i : issues)
                if (i.hard && i.amount) shrinkTo[i.key] = std::max(shrinkTo[i.key], i.amount);
            for (const auto& [key, amount] : accAmount)
                if (now2.count(key)) now2[amtKey + key] = shrinkTo.count(key) ? shrinkTo[key] : amount;
            assign[id] = now2;
        }
        for (uint32_t id : removeIds) e.crashAllowed_.erase(id);
        for (auto& [id, c] : assign) {
            if (c.empty()) e.crashAllowed_.erase(id);
            else e.crashAllowed_[id] = std::move(c);
        }
        return true;
    }

    bool CheckPlacedRefs(const NodePtr& before, const std::string& opName, bool force) {
        const Node* oldRoot = before.get();
        if (!oldRoot || oldRoot == &doc.root()) return true;
        if (opName == "renumber" || opName == "compact-light" || opName == "change-formid" || opName == "apply-map") return true;
        // An op that rewrote the master list (add-master, remove-master, sort-masters, clean-masters, ...) rewrote
        // stored FormIDs, not positions: nothing moved.
        {
            auto mastersOf = [](const Node& root) {
                std::vector<std::string> out;
                if (root.children.empty()) return out;
                Bytes scratch;
                const uint8_t* body;
                size_t size;
                const Node& tes4 = *root.children.front();
                if (tes4.isGroup || !Document::PlainBody(tes4, &scratch, &body, &size)) return out;
                for (const SubView& sv : ParseBody(body, size).subs)
                    if (SigIs(sv.sig, "MAST")) out.push_back(Lower(std::string(reinterpret_cast<const char*>(sv.data), strnlen(reinterpret_cast<const char*>(sv.data), sv.size))));
                return out;
            };
            if (oldRoot->children.empty() || doc.root().children.empty() || oldRoot->children.front() != doc.root().children.front()) {
                if (mastersOf(*oldRoot) != mastersOf(doc.root())) return true;
            }
        }
        const bool makes = opName == "add-record" || opName == "copy-as-new" || opName == "duplicate" || opName == "copy-as-override";
        struct Cand {
            Path path;
            const Node* node;
            const Node* old;
            uint32_t cell, oldCell;  // the CELL whose children group holds it (0: none)
        };
        std::vector<Cand> cands;
        struct Rehome {
            uint32_t form;
            float pos[3];
            uint32_t world;
            int32_t gx, gy;
            uint32_t from;  // the cell it leaves
        };
        std::vector<Rehome> rehome;
        Path at;
        std::function<void(const Node&, const Node*, uint32_t, uint32_t)> walk = [&](const Node& n, const Node* o, uint32_t cell, uint32_t oldCell) {
            for (uint32_t i = 0; i < n.children.size(); ++i) {
                const Node* c = n.children[i].get();
                const Node* oc = o && i < o->children.size() ? o->children[i].get() : nullptr;
                if (c == oc) continue;
                at.push_back(i);
                if (c->isGroup) {
                    const Node* og = oc && oc->isGroup ? oc : nullptr;
                    walk(*c, og, c->groupType() == 6 ? c->groupLabel() : cell, og ? (og->groupType() == 6 ? og->groupLabel() : oldCell) : 0);
                } else if (IsPlacedType(SigText(c->sig())) && !(c->flags() & 0x20)) {
                    const bool same = oc && !oc->isGroup && oc->formId() == c->formId() && oc->sig() == c->sig();
                    cands.push_back({at, c, same ? oc : nullptr, cell, same ? oldCell : 0});
                }
                at.pop_back();
            }
        };
        walk(doc.root(), oldRoot, 0, 0);
        if (cands.empty()) return true;
        // Copies by FormID in a tree, with the CELL of their children group.
        auto copiesIn = [&](const Node& root, const std::vector<uint32_t>& ids) {
            std::unordered_map<uint32_t, std::pair<const Node*, uint32_t>> found;
            for (uint32_t id : ids) found[id] = {nullptr, 0};
            std::function<void(const Node&, uint32_t)> find = [&](const Node& n, uint32_t cell) {
                for (const auto& ch : n.children) {
                    if (ch->isGroup) {
                        find(*ch, ch->groupType() == 6 ? ch->groupLabel() : cell);
                    } else if (auto it = found.find(ch->formId()); it != found.end() && !it->second.first && IsPlacedType(SigText(ch->sig()))) {
                        it->second = {ch.get(), cell};
                    }
                }
            };
            if (!ids.empty()) find(root, 0);
            return found;
        };
        auto isPersistentCell = [&](uint32_t cell) {
            const auto* f = cell ? doc.Find(cell) : nullptr;
            return f && !f->empty() && KindOfCell((*f)[0]) == CellKind::Persistent;
        };
        std::vector<uint32_t> lost;  // not lined up by the parallel walk
        for (const Cand& c : cands)
            if (!c.old) lost.push_back(c.node->formId());
        auto olds = copiesIn(*oldRoot, lost);
        std::vector<uint32_t> fromPersistent;  // left the persistent cell for the grid: judged against the input's copy
        for (Cand& c : cands) {
            if (!c.old) {
                c.old = olds[c.node->formId()].first;
                c.oldCell = olds[c.node->formId()].second;
            }
            if (c.old && c.oldCell != c.cell && isPersistentCell(c.oldCell) && !isPersistentCell(c.cell)) fromPersistent.push_back(c.node->formId());
        }
        // A record's stored FormID in the input (through the session's renumberings, by identity).
        auto inputId = [&](uint32_t id) { return InputStoredOf(id); };
        std::vector<uint32_t> allIds;
        for (const Cand& c : cands)
            if (inputId(c.node->formId()) != UINT32_MAX) allIds.push_back(inputId(c.node->formId()));
        auto base = copiesIn(*e.original_, allIds);
        std::set<uint32_t> leftPersistent(fromPersistent.begin(), fromPersistent.end());
        for (Cand& c : cands) {
            Path cellPath;
            if (!CellOfChild(c.path, &cellPath)) continue;
            uint32_t world = 0;
            const CellKind kind = KindOfCell(cellPath, &world);
            if (kind != CellKind::Grid && kind != CellKind::Persistent) continue;
            float now[3] = {0, 0, 0};
            PositionOf(*c.node, now);
            float was[3] = {0, 0, 0};
            bool known = false;
            uint32_t wasCell = c.cell;
            if (c.old) {
                known = true;
                wasCell = c.oldCell;
                PositionOf(*c.old, was);
                if (leftPersistent.count(c.node->formId())) {
                    // Out of the persistent cell: where it lay in the input; a reference persistent there too is new
                    // to the grid.
                    const auto& b = base[inputId(c.node->formId())];
                    known = b.first && !isPersistentCell(b.second);
                    if (known) {
                        wasCell = b.second;
                        was[0] = was[1] = was[2] = 0;
                        PositionOf(*b.first, was);
                    }
                }
            } else if (!makes) {
                continue;  // no old copy, and the op makes no references: nothing of it moved
            } else if (c.node->formId() >> 24 < SelfIndex()) {
                MasterHit hit;
                if (FindInMasters(c.node->formId(), &hit) == 1) {
                    known = true;
                    PositionOf(*hit.d->At(hit.path), was);
                }
            }
            const bool cellChanged = known && wasCell != c.cell;
            if (known && !cellChanged && was[0] == now[0] && was[1] == now[1]) continue;
            const std::string formText = FormKey(c.node->formId());
            const int32_t gx = GridAt(now[0]), gy = GridAt(now[1]);
            std::string why;
            if (kind == CellKind::Persistent) {
                // Anywhere in its world; asked only when its position changed (or it is new) and has no land.
                if (known && was[0] == now[0] && was[1] == now[1]) continue;
                if (!LandAt(world, gx, gy, formText, &why) && !Confirm("unknown_area", formText + " position: " + why, force)) return false;
                continue;
            }
            int32_t cx = 0, cy = 0;
            GridOf(*doc.At(cellPath), &cx, &cy);
            const bool inOwn = gx == cx && gy == cy;
            if (opName == "move-ref") {
                if (!inOwn &&
                    !Confirm("cell_crossing",
                             formText + " position: its new cell " + NameOf(c.cell) + " " + GridText(cx, cy) + " of " + NameOf(world) +
                                 " does not hold its position, which lies in grid " + GridText(gx, gy) + "; give move-ref a position in that cell",
                             force)) {
                    return false;
                }
            } else {
                // The distance counts from where the reference lay in the input (else the master's copy, else before
                // this op; a new one: its cell), so several short moves add up; back within a cell of it is no question.
                float org[3] = {0, 0, 0};
                bool haveOrg = false;
                const auto bi = base.find(inputId(c.node->formId()));
                if (bi != base.end() && bi->second.first) {
                    if (!isPersistentCell(bi->second.second)) haveOrg = PositionOf(*bi->second.first, org) || true;
                } else if (c.node->formId() >> 24 < SelfIndex()) {
                    MasterHit hit;
                    if (FindInMasters(c.node->formId(), &hit) == 1) haveOrg = PositionOf(*hit.d->At(hit.path), org) || true;
                }
                if (!haveOrg && known && !(bi != base.end() && bi->second.first)) {
                    org[0] = was[0];
                    org[1] = was[1];
                    haveOrg = true;
                }
                const int64_t ox = haveOrg ? GridAt(org[0]) : cx, oy = haveOrg ? GridAt(org[1]) : cy;
                const int64_t d = std::max(std::llabs(gx - ox), std::llabs(gy - oy));
                // Back into its own cell (it lay outside it) is never asked; a regroup into another cell is.
                if (d >= 2 && !(inOwn && !cellChanged) &&
                    !Confirm("cell_crossing",
                             formText + " position: " + DestinationText(world, gx, gy, cx, cy, formText) +
                                 (std::abs(gx) >= kFarGrid || std::abs(gy) >= kFarGrid ? std::string() : " (" + std::to_string(d) + " cells away)") +
                                 "; use move-ref to move it to another cell",
                             force)) {
                    return false;
                }
                if (!inOwn) rehome.push_back({c.node->formId(), {now[0], now[1], now[2]}, world, gx, gy, c.cell});
            }
            if ((!inOwn || !known || cellChanged) && !LandAt(world, gx, gy, formText, &why) &&
                !Confirm("unknown_area", formText + " position: " + why, force)) {
                return false;
            }
        }
        // Re-home: move-ref by the position it has now, into the cell there (an override of a master's cell made as
        // move-ref makes it). Where no cell is (here or in the masters), it stays in its cell, with a warning.
        for (const Rehome& h : rehome) {
            const std::string formText = FormKey(h.form);
            Path p;
            uint32_t cell = 0;
            int found = 0;
            // The cell at the grid, by the world's cells' own XCLC (every block), checked against where each sits
            // and against the masters: two cells claiming one grid is refused, not guessed (force: it stays).
            std::string conflict;
            const std::vector<Path> claims = GridClaimsIn(h.world, h.gx, h.gy);
            MasterHit mhit;
            uint32_t mcell = 0;
            const int mfound = h.world >> 24 < SelfIndex() ? GridCellInMasters(h.world, h.gx, h.gy, &mhit, &mcell) : 0;
            if (claims.size() > 1) {
                conflict = "cells " + FormKey(doc.At(claims[0])->formId()) + " and " + FormKey(doc.At(claims[1])->formId()) + " of this plugin both have XCLC " +
                           GridText(h.gx, h.gy);
            } else if (claims.size() == 1) {
                cell = doc.At(claims[0])->formId();
                std::vector<const Node*> chain;
                doc.At(claims[0], &chain);
                const Node* sub = chain.size() >= 2 ? chain[chain.size() - 2] : nullptr;
                const Node* block = chain.size() >= 3 ? chain[chain.size() - 3] : nullptr;
                if (!sub || !block || !sub->isGroup || !block->isGroup || sub->groupLabel() != PackedGrid(h.gx, h.gy, 3) ||
                    block->groupLabel() != PackedGrid(h.gx, h.gy, 5)) {
                    conflict = FormKey(cell) + " has XCLC " + GridText(h.gx, h.gy) + " but sits in the block of another grid";
                } else if (mfound > 0 && mcell != cell) {
                    conflict = FormKey(cell) + " of this plugin and " + FormKey(mcell) + " of the masters both lie at " + GridText(h.gx, h.gy);
                }
                found = 1;
                p = claims[0];
            } else if (mfound > 0 && doc.Find(mcell) && !doc.Find(mcell)->empty()) {
                int32_t ax = 0, ay = 0;
                GridOf(*doc.At((*doc.Find(mcell))[0]), &ax, &ay);
                conflict = FormKey(mcell) + " lies at " + GridText(h.gx, h.gy) + " in the masters, but this plugin's copy has XCLC " + GridText(ax, ay);
            } else {
                found = mfound;
                cell = mcell;
            }
            if (!conflict.empty()) {
                if (!force) {
                    return Fail("cell_conflict", formText + ": its position lies in " + GridText(h.gx, h.gy) + ", and " + conflict +
                                                     ": which cell is there can't be told; fix the cells' XCLC first, or force to leave it outside its cell");
                }
                Warn(formText + " stays outside its cell (force): " + conflict);
                continue;
            }
            if (found <= 0) {
                // A temporary reference always lies in the cell of its position: without that cell, refused (force:
                // it stays outside its cell, with a warning), whether or not --data was given decides nothing else.
                const std::string why = found < 0 ? "the cell at " + GridText(h.gx, h.gy) + " of " + NameOf(h.world) +
                                                        " is not in this plugin and the masters' files were not found (give --data)"
                                                  : "no cell exists at " + GridText(h.gx, h.gy) + " in " + NameOf(h.world);
                if (!force) {
                    return Fail(found < 0 ? "needs_data" : "no_cell",
                                formText + ": its position lies in another cell, which it must be moved into, and " + why +
                                    (found < 0 ? "" : ": add the cell first (add-record CELL with parent and grid)") + "; or force to leave it outside its cell");
                }
                Warn(formText + " stays outside its cell (force): " + why);
                continue;
            }
            const size_t firstChange = res.changes.size();
            Value mv = Value::Map();
            mv.Set("op", Value::Str("move-ref"));
            mv.Set("form", Value::Str(formText));
            mv.Set("position", Value::List({Value::Float(h.pos[0]), Value::Float(h.pos[1]), Value::Float(h.pos[2])}));
            if (!OpMoveRef(mv)) return false;
            for (size_t i = firstChange; i < res.changes.size(); ++i)
                if (res.changes[i].what == "copy-as-override") e.facts_.rehomeCopies.insert(RecordIdentity(cell));
            // The cell it left: a copy a re-home made, now empty and as the master has it, goes again (a cell the
            // input had, or one the user copied or made, stays).
            DropVacatedCell(h.from);
            // The re-home's changes belong to the op that moved the reference.
            for (size_t i = firstChange; i < res.changes.size(); ++i) {
                Change& ch = res.changes[i];
                if (ch.what == "move-ref") {
                    ch.what = "re-home";
                    ch.field = "cell (its position lies there)";
                } else if (ch.what == "copy-as-override") {
                    ch.what = "re-home";
                    ch.field = "cell copied from its master";
                } else if (ch.what == "remove-override") {
                    ch.what = "re-home";
                    ch.field = "emptied cell copy removed";
                } else {
                    ch.field = "re-home: " + ch.field;
                }
            }
            res.notes.push_back(formText + " is now in cell " + NameOf(cell) + " " + GridText(h.gx, h.gy) + " of " + NameOf(h.world) +
                                ", where its position lies");
        }
        return true;
    }

    // The cells of a world in this plugin whose XCLC says (x, y), wherever they sit among the world's blocks.
    std::vector<Path> GridClaimsIn(uint32_t world, int32_t x, int32_t y) {
        std::vector<Path> out;
        Path kids;
        if (!WorldKidsIn(doc, world, &kids)) return out;
        std::function<void(const Node&, Path&)> walk = [&](const Node& n, Path& at) {
            for (uint32_t i = 0; i < n.children.size(); ++i) {
                const Node& c = *n.children[i];
                at.push_back(i);
                if (c.isGroup && (c.groupType() == 4 || c.groupType() == 5)) {
                    walk(c, at);
                } else if (!c.isGroup && SigIs(c.sig(), "CELL")) {
                    int32_t cx, cy;
                    if (GridOf(c, &cx, &cy) && cx == x && cy == y) out.push_back(at);
                }
                at.pop_back();
            }
        };
        Path at = kids;
        walk(*doc.At(kids), at);
        return out;
    }

    // A stored FormID of the plugin now as an identity (owner file, object ID), and an identity as the input stores
    // it (UINT32_MAX: the input has no such owner among its masters, nor is it the plugin).
    Editor::Identity RecordIdentity(uint32_t stored) const {
        const uint32_t idx = stored >> 24;
        return {Lower(idx < e.masters_.size() ? e.masters_[idx] : doc.name()), stored & 0xFFFFFF};
    }
    uint32_t InputStored(const Editor::Identity& id) const {
        for (size_t i = 0; i < e.inputMasters_.size(); ++i)
            if (Lower(e.inputMasters_[i]) == id.first) return static_cast<uint32_t>(i) << 24 | id.second;
        if (Lower(doc.name()) == id.first) return static_cast<uint32_t>(e.inputMasters_.size()) << 24 | id.second;
        return UINT32_MAX;
    }
    // A stored FormID now -> the stored FormID of the same record in the input (through renumberings and master-list
    // changes).
    uint32_t InputStoredOf(uint32_t stored) const {
        Editor::Identity k = RecordIdentity(stored);
        auto it = e.facts_.inputIds.find(k);
        if (it != e.facts_.inputIds.end()) k = it->second;
        return InputStored(k);
    }

    // Removes the override of a CELL this session made (the input has no record with its FormID) when it holds no
    // children and its record is as its master has it: what a re-home leaves behind when it moves a reference on.
    void DropVacatedCell(uint32_t cell) {
        if (!cell || cell >> 24 >= SelfIndex() || !e.facts_.rehomeCopies.count(RecordIdentity(cell))) return;
        bool inInput = false;
        const uint32_t inputCell = InputStoredOf(cell);
        std::function<void(const Node&)> find = [&](const Node& n) {
            for (const auto& c : n.children) {
                if (inInput) return;
                if (c->isGroup) find(*c);
                else if (c->formId() == inputCell) inInput = true;
            }
        };
        if (inputCell != UINT32_MAX) find(*e.original_);
        if (inInput) return;
        const auto* f = doc.Find(cell);
        if (!f || f->size() != 1) return;
        const Path path = (*f)[0];
        std::vector<const Node*> chain;
        const Node& node = *doc.At(path, &chain);
        const Node& parent = *chain[chain.size() - 2];
        const size_t k = path.back() + 1;
        if (k < parent.children.size() && parent.children[k]->isGroup && parent.children[k]->groupType() == 6 && parent.children[k]->groupLabel() == cell)
            return;  // it has children
        MasterHit hit;
        if (FindInMasters(cell, &hit) != 1) return;
        const Node& master = *hit.d->At(hit.path);
        Bytes a, b;
        const uint8_t *pa, *pb;
        size_t na, nb;
        if (node.flags() != master.flags() || !Document::PlainBody(node, &a, &pa, &na) || !Document::PlainBody(master, &b, &pb, &nb) || na != nb ||
            std::memcmp(pa, pb, na) != 0) {
            return;  // changed here
        }
        Value op = Value::Map();
        op.Set("op", Value::Str("remove-override"));
        op.Set("form", Value::Str(FormKey(cell)));
        const OpResult keep = res;
        if (!OpRemoveOverride(op)) res = keep;  // left as it is when it can't go
        else e.facts_.rehomeCopies.erase(RecordIdentity(cell));
    }

    static std::string NoPeriod(std::string s) {
        while (!s.empty() && s.back() == '.') s.pop_back();
        return s;
    }

    // persistence_needed / make_persistent (persistence.h), judged on what the op changed. A placed reference that
    // loses its Persistent flag while it has a reason asks persistence_needed (refused unless confirmed). A field that
    // now points at a temporary placed reference in a way the Creation Kit makes persistent (a linked reference, an
    // enable parent, a script property, a forced alias, ...) offers make_persistent: confirmed, the reference is made
    // persistent (a master's copied here first); else the op is written with a warning. Both put the question, its four
    // answers and the reasons in res.persistence.
    bool CheckPersistenceRules(const NodePtr& before, const std::string& opName, bool force) {
        const Node* oldRoot = before.get();
        if (!oldRoot || oldRoot == &doc.root()) return true;
        if (opName == "renumber" || opName == "compact-light" || opName == "change-formid" || opName == "apply-map") return true;
        struct Ch {
            const Node* node;
            const Node* old;
        };
        std::vector<Ch> changed;
        std::function<void(const Node&, const Node*)> walk = [&](const Node& n, const Node* o) {
            for (uint32_t i = 0; i < n.children.size(); ++i) {
                const Node* c = n.children[i].get();
                const Node* oc = o && i < o->children.size() ? o->children[i].get() : nullptr;
                if (c == oc) continue;
                if (c->isGroup) {
                    walk(*c, oc && oc->isGroup ? oc : nullptr);
                } else if (!(c->flags() & kFlagDeleted) && !SigIs(c->sig(), "TES4")) {
                    const bool same = oc && !oc->isGroup && oc->formId() == c->formId() && oc->sig() == c->sig();
                    changed.push_back({c, same ? oc : nullptr});
                }
            }
        };
        walk(doc.root(), oldRoot);
        if (changed.empty()) return true;
        // A FormID as a record's identity (owner file, object ID), so a master-list op (add-master, sort-masters, ...)
        // that shifts indexes makes no link new. The old tree's own master list reads the old copies.
        std::vector<std::string> oldMasters;
        {
            Bytes scratch;
            const uint8_t* body;
            size_t size;
            if (!oldRoot->children.empty() && Document::PlainBody(*oldRoot->children.front(), &scratch, &body, &size))
                for (const SubView& v : ParseBody(body, size).subs)
                    if (SigIs(v.sig, "MAST")) oldMasters.emplace_back(reinterpret_cast<const char*>(v.data), strnlen(reinterpret_cast<const char*>(v.data), v.size));
        }
        auto identity = [&](const std::vector<std::string>& dm, const std::string& self, uint32_t v) {
            const uint32_t h = v >> 24;
            return Lower(h < dm.size() ? dm[h] : self) + "|" + Hex6(v);
        };
        // The same record in the old tree: its FormID as the old master list stores it.
        auto toOld = [&](uint32_t v) -> uint32_t {
            const uint32_t h = v >> 24;
            const std::string owner = Lower(h < e.masters_.size() ? e.masters_[h] : doc.name());
            for (size_t i = 0; i < oldMasters.size(); ++i)
                if (Lower(oldMasters[i]) == owner) return static_cast<uint32_t>(i) << 24 | (v & 0xFFFFFF);
            if (owner == Lower(doc.name())) return static_cast<uint32_t>(oldMasters.size()) << 24 | (v & 0xFFFFFF);
            return UINT32_MAX;
        };
        std::unordered_map<uint32_t, const Node*> olds;
        for (const Ch& c : changed)
            if (!c.old) olds[toOld(c.node->formId())] = nullptr;
        if (!olds.empty()) {
            std::function<void(const Node&)> find = [&](const Node& n) {
                for (const auto& ch : n.children) {
                    if (ch->isGroup) find(*ch);
                    else if (auto it = olds.find(ch->formId()); it != olds.end() && !it->second) it->second = ch.get();
                }
            };
            find(*oldRoot);
        }
        std::vector<uint32_t> cleared;
        std::vector<uint32_t> targets;
        std::set<uint32_t> targetSet;
        for (Ch& c : changed) {
            if (!c.old) c.old = olds[toOld(c.node->formId())];
            const std::string rt = TypeOf(*c.node);
            // The copy before the op: the old tree's, else (an override new to the plugin) the master's.
            const Node* was = c.old;
            const Document* wasDoc = &doc;
            std::vector<std::string> wasMasters = e.masters_;
            MasterHit hit;
            if (!was && c.node->formId() >> 24 < SelfIndex() && FindInMasters(c.node->formId(), &hit) == 1) {
                was = hit.d->At(hit.path);
                wasDoc = hit.d;
                wasMasters = hit.masters;
            }
            if (IsPlacedType(rt) && was && (was->flags() & 0x400) && !(c.node->flags() & 0x400)) cleared.push_back(c.node->formId());
            std::vector<Editor::FormRef> now, then;
            if (!e.FormRefsOf(*c.node, &now)) continue;
            std::multiset<std::tuple<std::string, std::string, std::string>> old;
            if (was && e.FormRefsOf(*was, &then)) {
                for (const auto& r : then)
                    old.insert({SigText(r.sig), r.path,
                                wasDoc == &doc ? identity(oldMasters, doc.name(), r.value) : identity(wasMasters, wasDoc->name(), r.value)});
            }
            Bytes scratch;
            const uint8_t* body = nullptr;
            size_t size = 0;
            ParsedBody pb;
            bool parsed = false;
            if (Document::PlainBody(*c.node, &scratch, &body, &size)) {
                pb = ParseBody(body, size);
                parsed = true;
            }
            for (const auto& r : now) {
                auto it = old.find({SigText(r.sig), r.path, identity(e.masters_, doc.name(), r.value)});
                if (it != old.end()) {
                    old.erase(it);
                    continue;
                }
                if (r.value == 0 || r.value == c.node->formId() || targetSet.count(r.value)) continue;
                Editor::Located at;
                if (e.Locate(r.value, &at) != 1) continue;
                const Node& t = *at.doc->At(at.path);
                if (!IsPlacedType(TypeOf(t)) || (t.flags() & (0x400 | kFlagDeleted))) continue;
                if (LinkReason(rt, SigText(r.sig), r.path, r.value, parsed ? &pb.subs : nullptr).empty()) continue;
                targetSet.insert(r.value);
                targets.push_back(r.value);
            }
        }
        if (!cleared.empty()) {
            std::vector<PersistenceResult> need;
            for (uint32_t f : cleared) {
                PersistenceResult pr = PersistenceReasonsOf(e, f, PersistenceScope{});
                if (pr.ok && !pr.reasons.empty()) need.push_back(std::move(pr));
            }
            if (!need.empty()) {
                std::string msg;
                for (const auto& pr : need)
                    msg += (msg.empty() ? "" : "; ") + pr.ref + " has " + std::to_string(pr.reasons.size()) + " reason(s) to stay persistent: " +
                           NoPeriod(pr.reasons[0].whyShort);
                res.persistence = PersistencePayload("persistence_needed", "Clear the Persistent flag anyway? " + msg, need);
                // Only the question's own answer passes it: force stays for structural overrides.
                (void)force;
                if (!Confirm("persistence_needed", msg, false)) return false;
            }
        }
        if (!targets.empty()) {
            if (confirmed_.count("make_persistent")) {
                for (uint32_t t : targets) {
                    const std::string key = FormKey(t);
                    const auto* f = doc.Find(t >> 24 >= SelfIndex() ? (SelfIndex() << 24 | (t & 0xFFFFFF)) : t);
                    std::vector<uint32_t> copiedCells;
                    if (!f || f->empty()) {
                        MasterHit hit;
                        if (FindInMasters(t, &hit) != 1) return Fail("needs_data", key + ": its master's file was not found (give --data), so it can't be made persistent");
                        const size_t firstChange = res.changes.size();
                        if (!CopyFromMaster(hit, key)) return false;
                        for (size_t i = firstChange; i < res.changes.size(); ++i) {
                            uint32_t cell;
                            if (res.changes[i].what != "copy-as-override" || res.changes[i].form == key || !ResolveForm(res.changes[i].form, &cell, true)) continue;
                            const auto* cf = doc.Find(cell);
                            if (cf && !cf->empty() && TypeOf(*doc.At((*cf)[0])) == "CELL") {
                                e.facts_.rehomeCopies.insert(RecordIdentity(cell));
                                copiedCells.push_back(cell);
                            }
                        }
                    }
                    Value op = Value::Map();
                    op.Set("op", Value::Str("set-flags"));
                    op.Set("form", Value::Str(key));
                    op.Set("set", Value::Str("0x400"));
                    if (!OpSetFlags(op)) return false;
                    // The grid cell it was copied through, now empty and as its master has it, goes again.
                    for (uint32_t cell : copiedCells) DropVacatedCell(cell);
                    res.notes.push_back(key + " is now persistent (make_persistent confirmed)");
                }
            } else {
                std::vector<PersistenceResult> refs;
                std::string msg;
                for (uint32_t t : targets) {
                    PersistenceResult pr = PersistenceReasonsOf(e, t, PersistenceScope{});
                    if (!pr.ok) continue;
                    msg += (msg.empty() ? "" : "; ") + (pr.reasons.empty() ? pr.ref + " is temporary" : NoPeriod(pr.reasons[0].whyShort));
                    refs.push_back(std::move(pr));
                }
                if (!refs.empty()) {
                    Warn(msg + ": it should be persistent (confirm make_persistent to set its Persistent flag)");
                    res.persistence = PersistencePayload("make_persistent", "Make it persistent? " + msg, refs);
                }
            }
        }
        return true;
    }

    // A cell's LAND: a LAND record in the cell's children group (any of its subgroups) in d.
    static bool HasLandIn(const Document& d, const Path& cellPath) {
        Path up(cellPath.begin(), cellPath.end() - 1);
        const Node& parent = *d.At(up);
        const size_t k = cellPath.back() + 1;
        if (k >= parent.children.size()) return false;
        const Node& kids = *parent.children[k];
        if (!kids.isGroup || kids.groupType() != 6 || kids.groupLabel() != d.At(cellPath)->formId()) return false;
        for (const auto& g : kids.children) {
            if (!g->isGroup) continue;
            for (const auto& r : g->children)
                if (!r->isGroup && SigIs(r->sig(), "LAND")) return true;
        }
        return false;
    }

    // The world whose land a world shows: its parent (WNAM) when PNAM has Use Land Data (bit 0), else itself. Read
    // from this plugin's WRLD record, else the masters'. As this plugin stores FormIDs.
    uint32_t LandWorldOf(uint32_t world) {
        Bytes pnam, wnam;
        if (const auto* f = doc.Find(world); f && !f->empty()) {
            const Node& w = *doc.At((*f)[0]);
            if (SubOf(w, "PNAM", &pnam) && !pnam.empty() && (pnam[0] & 1) && SubOf(w, "WNAM", &wnam) && wnam.size() >= 4) return U32(wnam.data());
            return world;
        }
        MasterHit hit;
        if (FindInMasters(world, &hit) == 1) {
            const Node& w = *hit.d->At(hit.path);
            if (SubOf(w, "PNAM", &pnam) && !pnam.empty() && (pnam[0] & 1) && SubOf(w, "WNAM", &wnam) && wnam.size() >= 4) {
                uint32_t ours = OursFrom(*hit.d, hit.masters, U32(wnam.data()));
                if (ours != UINT32_MAX) return ours;
            }
        }
        return world;
    }

    // Whether a world's cell at a grid has land, here or in any master: 1 yes, 0 no (no cell there, or none with
    // LAND), -1 no and a master's file could not be read.
    int GridHasLand(uint32_t world, int32_t x, int32_t y) {
        Path p;
        if (GridCellIn(doc, world, x, y, &p) && HasLandIn(doc, p)) return 1;
        if (world >> 24 >= SelfIndex()) return 0;
        bool found = false;
        bool all = EachMasterFile(world >> 24, [&](Document& d, const std::vector<std::string>& dm) {
            uint32_t local = TheirsOf(d, dm, world);
            Path mp;
            if (local != UINT32_MAX && GridCellIn(d, local, x, y, &mp) && HasLandIn(d, mp)) return found = true;
            return false;
        });
        return found ? 1 : all ? 0 : -1;
    }

    // A reference of an exterior grid cell moved to (nx, ny): true when that is its own cell's grid, or a cell with
    // land (the world's, or its parent's when the world uses the parent's land data). Else false with *why: the move
    // leaves the known area of the world. Can't tell (a master's file not found): true, with a warning.
    // Whether a world's grid has land (the world's, or its parent's when the world uses the parent's land data): true;
    // can't tell (a master's file not found): true with a warning; else false with *why (the position leaves the known
    // area of the world).
    bool LandAt(uint32_t world, int32_t gx, int32_t gy, const std::string& formText, std::string* why) {
        const uint32_t landWorld = LandWorldOf(world);
        const int has = GridHasLand(landWorld, gx, gy);
        if (has == 1) return true;
        if (has < 0) {
            Warn(formText + ": the masters' files were not found (give --data), so whether " + GridText(gx, gy) + " has land could not be told");
            return true;
        }
        *why = "this would move the reference out of the known area of " + NameOf(world) + ": no cell with land at " + GridText(gx, gy) +
               (landWorld != world ? " (" + NameOf(world) + " uses the land of " + NameOf(landWorld) + ")" : std::string());
        return false;
    }

    // set with "type" in place of "form": the same set on every record of that type in the plugin, in file order (an
    // override of a master's form is changed in this plugin, as it is). A record without the subrecord is passed by
    // (skipped); the first failure stops it all and nothing changes. Changes list only the records whose value changed.
    bool OpSetEveryRecord(const Value& op) {
        if (op.Find("form")) return Fail("bad_op", "set takes form (one record) or type (every record of it), not both");
        Sig type;
        if (!SigFrom(op.Find("type"), &type)) return Fail("bad_op", "set: type is a record type, four characters (NPC_)");
        {
            // A type the catalogue does not know is a typo (npc_ for NPC_), not "no records".
            const std::string t = SigText(type);
            bool known = false;
            for (const std::string& k : e.data_->catalog->Keys()) {
                if (k.size() > 5 && k.compare(0, 5, t + ".") == 0) {
                    known = true;
                    break;
                }
            }
            if (!known) {
                std::string upper = t;
                for (char& ch : upper) ch = static_cast<char>(ch >= 'a' && ch <= 'z' ? ch - 32 : ch);
                return Fail("bad_type", "set: no record type " + t + (upper != t ? " (record types are upper case: " + upper + ")" : std::string()));
            }
        }
        const std::string& fieldText = StrOr(op, "field", "");
        FieldPath fp;
        if (!ParseFieldPath(fieldText, &fp)) return Fail("bad_field", "cannot read field path " + fieldText);
        std::vector<Path> paths;
        Path at;
        std::function<void(const Node&)> walk = [&](const Node& n) {
            for (uint32_t i = 0; i < n.children.size(); ++i) {
                at.push_back(i);
                const Node& c = *n.children[i];
                if (c.isGroup) walk(c);
                else if (c.sig() == type) paths.push_back(at);
                at.pop_back();
            }
        };
        walk(doc.root());
        uint64_t changed = 0, unchanged = 0, without = 0;
        const size_t firstWarning = res.warnings.size();
        std::vector<size_t> warningsAt;  // where each record's warnings start
        for (const Path& p : paths) {
            const Node& node = *doc.At(p);
            const uint32_t stored = node.formId();
            const std::string formText = FormKey(stored);
            OwnedBody b;
            if (!LoadBody(node, &b)) return false;
            if (std::none_of(b.subs.begin(), b.subs.end(), [&](const SubView& s) { return s.sig == fp.sig; })) {
                ++without;
                res.skipped.push_back(formText + ": no " + SigText(fp.sig));
                continue;
            }
            uint32_t named = 0;
            const std::vector<Path>* same = ResolveForm(formText, &named, true) && named == stored ? doc.Find(stored) : nullptr;
            if (!same) return Fail("bad_form", formText + ": its stored FormID cannot be named by a set of one record");
            Value sub = Value::Map();
            for (const auto& m : op.Members())
                if (m.first != "type" && m.first != "nth") sub.Set(m.first, m.second);
            sub.Set("form", Value::Str(formText));
            if (same->size() > 1) sub.Set("nth", Value::Int(std::find(same->begin(), same->end(), p) - same->begin()));
            const size_t first = res.changes.size();
            warningsAt.push_back(res.warnings.size());
            if (!OpSet(sub)) {
                res.message = formText + ": " + res.message;
                return false;
            }
            bool any = false;
            for (size_t i = first; i < res.changes.size(); ++i) any = any || res.changes[i].what != "unchanged";
            res.changes.erase(std::remove_if(res.changes.begin() + static_cast<std::ptrdiff_t>(first), res.changes.end(),
                                             [](const Change& c) { return c.what == "unchanged"; }),
                              res.changes.end());
            ++(any ? changed : unchanged);
        }
        warningsAt.push_back(res.warnings.size());
        // The same warning from many records is listed once, with how many records gave it.
        std::vector<std::pair<std::string, size_t>> seen;
        for (size_t r = 0; r + 1 < warningsAt.size(); ++r) {
            std::set<std::string> once(res.warnings.begin() + static_cast<std::ptrdiff_t>(warningsAt[r]),
                                       res.warnings.begin() + static_cast<std::ptrdiff_t>(warningsAt[r + 1]));
            for (size_t i = warningsAt[r]; i < warningsAt[r + 1]; ++i) {
                if (!once.erase(res.warnings[i])) continue;  // a second copy from the same record
                auto it = std::find_if(seen.begin(), seen.end(), [&](const auto& w) { return w.first == res.warnings[i]; });
                if (it == seen.end()) seen.emplace_back(res.warnings[i], 1);
                else ++it->second;
            }
        }
        res.warnings.resize(firstWarning);
        for (const auto& w : seen) res.warnings.push_back(w.second > 1 ? w.first + " (" + std::to_string(w.second) + " records)" : w.first);
        if (paths.empty()) Warn("no " + SigText(type) + " record in this plugin: nothing set");
        res.counts["records"] = paths.size();
        res.counts["changed"] = changed;
        res.counts["unchanged"] = unchanged;
        if (without) res.counts["without_field"] = without;
        return true;
    }

    bool OpSet(const Value& op) {
        if (op.Find("type")) return OpSetEveryRecord(op);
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
        if (fieldText.rfind("Record Header", 0) == 0)
            return Fail("bad_field", fieldText + " is the record header, not a field: set its flags with set-flags (\"set\" / \"clear\")");
        FieldPath fp;
        if (!ParseFieldPath(fieldText, &fp)) return Fail("bad_field", "cannot read field path " + fieldText);
        // A navmesh vertex goes through the geometry ops' code: the same guards, the same stale report.
        if (rt == "NAVM" && SigIs(fp.sig, "NVNM") && fp.inner.rfind("vertices", 0) == 0) return OpSetNavVertex(op, fp.inner);
        if (rt == "NAVM" && SigIs(fp.sig, "NVNM") && (fp.inner == "triangles" || fp.inner.rfind("triangles[", 0) == 0)) {
            // A triangle's vertex indices (and a whole triangle or list, which holds them): the geometry guards. Its other
            // members are plain values.
            const bool member = fp.inner.find("].") != std::string::npos;
            const bool corner = member && (fp.inner.compare(fp.inner.size() - 3, 3, ".v0") == 0 || fp.inner.compare(fp.inner.size() - 3, 3, ".v1") == 0 || fp.inner.compare(fp.inner.size() - 3, 3, ".v2") == 0);
            if (!member || corner) return OpSetNavTriangle(op, fp.inner);
        }
        if (rt == "NAVM" && SigIs(fp.sig, "NVNM") && fp.inner.empty() && op.Find("raw")) {
            // The whole subrecord by its bytes: refused when it does not decode, judged as the geometry ops judge a move.
            Bytes rawBytes;
            if (!SubBytesFrom(rt, fp.sig, op, &rawBytes)) return false;
            return OpSetNavRaw(op, rawBytes);
        }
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

        // A list's length is the list's: it follows add-item / remove-item / add-sub / remove-sub on its own. Judged
        // where the new bytes are known (linkedCount), so a set to the value it holds stays "unchanged".
        std::string linkedList;
        for (const CountedList& c : kCounted) {
            if (AppliesTo(c.rt, rt) && SigIs(fp.sig, c.count) && FindSub(b, c.list) != SIZE_MAX) linkedList = c.list;
        }
        auto linkedCount = [&]() {
            if (linkedList.empty()) return true;
            if (!force) return Fail("linked_subrecord", sigText + " holds the length of " + linkedList + ", which other data depends on: edit the list, or force");
            Warn(sigText + " now disagrees with the length of " + linkedList);
            return true;
        };
        const Value* val = op.Find("value");
        if (SigIs(fp.sig, "EDID") && inner.empty() && val && val->IsString()) {
            const std::string& edid = val->AsString();
            if (!EditorIdText(edid)) return false;
            if (rt == "GMST" && !force) {
                const SubView& now = b.subs[target];
                std::string before(reinterpret_cast<const char*>(now.data), strnlen(reinterpret_cast<const char*>(now.data), now.size));
                if (!GmstEditorId(edid, &before, stored >> 24 < SelfIndex())) {
                    res.message += "; force to do it anyway";
                    return false;
                }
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
            if (!linkedList.empty()) {
                if (bytes.size() == b.subs[target].size && (bytes.empty() || std::memcmp(bytes.data(), b.subs[target].data, bytes.size()) == 0)) {
                    Changed(formText, "unchanged", fieldText, before, before);
                    return true;
                }
                if (!CountSetFixes(rt, node, b.subs, target, bytes) && !linkedCount()) return false;
            }
            if (bytes.empty() && IsPlacedReferenceType(rt) && SigIs(fp.sig, "XRGD") && !force) {
                // The last bone gone: an XRGD with no bones is never written (the game divides by the bone count).
                Warn(formText + ": XRGD has no bone left: the subrecord is removed");
                Value rm = Value::Map();
                for (const auto& m : op.Members())
                    if (m.first != "op" && m.first != "field" && m.first != "raw" && m.first != "value") rm.Set(m.first, m.second);
                rm.Set("sig", Value::Str("XRGD"));
                if (fp.occurrence >= 0) rm.Set("occurrence", Value::Int(fp.occurrence));
                return OpRemoveSub(rm);
            }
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
            if (!KeepsCellPlace(path, oldSubs, b.subs, force, formText)) return false;
            if (rt == "WRLD" && SigIs(fp.sig, "WNAM") && b.subs[target].size >= 4 && U32(b.subs[target].data) &&
                !CheckWorldParent(stored, U32(b.subs[target].data))) {
                return false;
            }
            if (e.localized_ && !cat.LstringClass(rt, sigText).empty()) {
                bool text = false;
                for (const TraceLeaf& l : afterTrace[target].leaves) text = text || (l.pattern && LeafTypeName(*l.pattern) == "lstring");
                if ((text && b.subs[target].size != 4) || (!afterTrace[target].decoded && afterTrace[target].hasPattern)) {
                    if (!force) return Fail("localized_damage", fieldText + ": under the localized flag a text field holds a 4-byte string ID, not " + std::to_string(b.subs[target].size) + " byte(s) (force to write it anyway)");
                    Warn(fieldText + ": " + std::to_string(b.subs[target].size) + " byte(s) where a 4-byte string ID belongs (forced)");
                }
            }
            if (!KeepsCountInField(rt, oldSubs, b, target, force)) return false;
            if (!LvloStaysSorted(rt, fp.sig, oldSubs, b.subs, force)) return false;
            // A list that changed its length: the count that holds it follows (not when the subrecord is a count itself).
            if (linkedList.empty() && !SyncCounts(rt, b, fp.sig)) return false;
            if (!CrashGuard(rt, oldSubs, b.subs, force, formText, SIZE_MAX, lvloInternal_ > 0)) return false;
            PutRecord(path, WithBody(node, b));
            Changed(formText, "set", fieldText, before, after);
            return true;
        }
        if (!val) return Fail("bad_op", "set needs value (or raw for a whole subrecord)");
        if (SigIs(fp.sig, "CTDA") && (inner == "type_flags" || inner == "run_on")) {
            return SetConditionKey(op, formText, fieldText, path, node, rt, b, target, inner, *val, force);
        }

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
        if (!e.localized_ && LeafTypeName(*leaf->pattern) == "lstring" && IsStringId(*val)) {
            return Fail("bad_value", fieldText + ": " + doc.name() + " is not localized: its text fields hold text, not string IDs");
        }
        if (e.localized_ && LeafTypeName(*leaf->pattern) == "lstring" && !(val->IsString() && val->AsString().rfind("raw:", 0) == 0)) {
            return SetLocalized(op, formText, fieldText, rt, sigText, path, node, b, target, *leaf, *val, force);
        }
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
        // The input, read by its value kind's one syntax (field_model.h), the same for every field of that kind.
        const LeafSpec spec = SpecFor(rt, b.subs, target, *leaf, path);
        Value input;
        {
            std::string why;
            if (!ParseLeafInput(spec, *asked, b.subs[target].data + leaf->offset, leaf->size, &input, &why)) {
                return Fail("bad_value", fieldText + ": " + why);
            }
        }
        // Flag forms and a dictionary's enumeration read back as the number they were written as.
        Value canonical;
        if (spec.kind == "flags" || (spec.kind == "int" && asked->kind() == Value::Kind::Map) || (spec.kind == "enum" && spec.from != "catalogue")) {
            canonical = input;
            asked = &canonical;
        }
        if (!ResolveInput(*leaf->pattern, &input)) return false;
        std::vector<std::string> conditionTypes;
        const std::vector<std::string>* allowed = nullptr;
        if (SigIs(fp.sig, "CTDA")) allowed = ConditionLeafTypes(b.subs[target].data, b.subs[target].size, leaf->path, &conditionTypes);
        if (!CheckFormTarget(rt, fp.sig, leaf->path, *leaf->pattern, input, *val, force, allowed)) return false;
        if (allowed && LeafIsFormId(*leaf->pattern)) {
            int64_t nullCheck;
            if (input.ToInt(&nullCheck) && nullCheck == 0) Warn(fieldText + ": NULL, the condition names no form here");
        }
        if (rt == "WRLD" && SigIs(fp.sig, "WNAM") && LeafIsFormId(*leaf->pattern)) {
            int64_t v;
            if (input.ToInt(&v) && v && !CheckWorldParent(stored, static_cast<uint32_t>(v))) return false;
        }
        const uint8_t* curBytes = b.subs[target].data + leaf->offset;

        // Asking for what it already shows changes nothing, even where the
        // display rounds (degrees, colours): those bytes stay exact.
        if (ValuesEqual(leaf->value, input)) {
            Changed(formText, "unchanged", fieldText, JsonOf(leaf->value), JsonOf(leaf->value));
            return true;
        }
        {
            // A bool takes true / false (or 1 / 0). Another number is what a byte the game reads as true can hold
            // (and what such a byte shows as: asking for the value it shows is "unchanged" above), so it is written
            // only with force: a typo is not stored silently.
            const std::string lt = LeafTypeName(*leaf->pattern);
            int64_t n;
            if ((lt == "bool" || lt == "bool32") && input.kind() != Value::Kind::Bool && input.ToInt(&n) && n != 0 && n != 1 &&
                !force) {
                return Fail("bad_value", fieldText + ": a bool takes true or false; " + std::to_string(n) +
                                             " is stored only with force");
            }
        }
        // The rules that apply to this value (cell_crossing, unknown_area, validation rules): an error refuses (force:
        // a warning); a question (rule.confirm) refuses unless the op confirms it.
        for (const LeafRule& rule : spec.rules) {
            std::string why;
            if (!rule.check || rule.check(input, &why)) continue;
            if (rule.severity == "error" && rule.confirm) {
                if (!Confirm(rule.id.c_str(), formText + " " + fieldText + ": " + why + (rule.remedy.empty() ? "" : "; " + rule.remedy), force)) return false;
            } else if (rule.severity == "error") {
                if (!force) {
                    return Fail(rule.id.c_str(), formText + " " + fieldText + ": " + why + (rule.remedy.empty() ? "" : "; " + rule.remedy) + " (or force)");
                }
                Warn(formText + " " + fieldText + ": " + why + " (written: force)");
            } else if (rule.severity == "warning") {
                Warn(formText + " " + fieldText + ": " + why);
            }
        }
        Bytes encoded;
        std::string err;
        if (!EncodeLeaf(*leaf->pattern, input, curBytes, leaf->size, e.localized_, &encoded, &err, true, TranslatableZstring(rt, sigText))) {
            return Fail("bad_value", fieldText + ": " + err);
        }
        // A fixed-size leaf keeps its size: raw bytes (or hex) of another length would move or grow what follows it.
        if (LeafHasFixedSize(*leaf->pattern) && encoded.size() != leaf->size) {
            const std::string why = fieldText + " is " + std::to_string(leaf->size) + " bytes; the value gives " +
                                    std::to_string(encoded.size());
            if (!force) return Fail("bad_value", why + "; use raw on the whole subrecord, or force");
            Warn(why + " (force)");
        }
        if (encoded.size() == leaf->size && (encoded.empty() || std::memcmp(encoded.data(), curBytes, encoded.size()) == 0)) {
            Changed(formText, "unchanged", fieldText, JsonOf(leaf->value), JsonOf(leaf->value));
            return true;
        }
        // A number outside the enumeration (decided here, once the bytes are known to differ: the value a field holds is
        // never refused).
        if (!CheckEnumValue(spec, rt, sigText, leaf->path, input, fieldText, force)) return false;
        // A value that fills a fixed-length window (STAT MNAM: four paths of 260 bytes) keeps the window: the text,
        // then zeros to its end.
        const bool inSlot = leaf->slot && leaf->slot >= leaf->size && !LeafHasFixedSize(*leaf->pattern);
        if (inSlot) {
            if (encoded.size() > leaf->slot) {
                return Fail("bad_value", fieldText + " takes at most " + std::to_string(leaf->slot) + " bytes; the value gives " +
                                             std::to_string(encoded.size()));
            }
            encoded.resize(leaf->slot, 0);
        }
        std::string beforeJson = JsonOf(leaf->value);
        std::string leafPath = leaf->path;
        size_t leafOffset = leaf->offset, leafSize = inSlot ? leaf->slot : leaf->size;

        Bytes newSub;
        const SubView oldSub = b.subs[target];
        newSub.insert(newSub.end(), oldSub.data, oldSub.data + leafOffset);
        newSub.insert(newSub.end(), encoded.begin(), encoded.end());
        newSub.insert(newSub.end(), oldSub.data + leafOffset + leafSize, oldSub.data + oldSub.size);
        // A count is derived: set refuses it, unless the value it writes is the list's length where it was wrong.
        if (!CountSetFixes(rt, node, b.subs, target, newSub)) {
            if (const std::string counted = DerivedCountOf(rt, sigText, *leaf); !counted.empty()) {
                if (!force) {
                    return Fail("linked_subrecord", fieldText + " holds how many " + counted + ", which other data depends on: edit the list, or force");
                }
                Warn(fieldText + " now disagrees with " + counted + " (force)");
            }
            if (!linkedCount()) return false;
        }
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
            // An enum alias (an earlier name) is shown by the current name: it reads back when the same leaf that
            // encoded it reads the bytes back as the value they were written for. Every other input goes through
            // ReadsBackAs (a write the catalogue reads as something else, another union arm, is refused).
            Bytes again;
            std::string ignored;
            const bool sameBytes = l.pattern && l.pattern == leaf->pattern && IsEnumAlias(*l.pattern, *asked) &&
                                   EncodeLeaf(*l.pattern, l.value, b.subs[target].data + l.offset, l.size, e.localized_,
                                              &again, &ignored) &&
                                   again == encoded;
            // Radians shown as degrees read back as 0..360: a negative degree comes back 360 more.
            Value inputRead = input, askedRead = *asked;
            if (l.pattern && l.pattern == leaf->pattern) {
                const std::string lt = LeafTypeName(*l.pattern);
                if (lt == "float_rad2deg" || lt == "float_default_rad2deg") {
                    double d = 0;
                    bool have = IsNum(input);
                    if (have) {
                        d = Num(input);
                    } else if (input.IsString()) {
                        char* end = nullptr;
                        d = std::strtod(input.AsString().c_str(), &end);
                        have = end != input.AsString().c_str() && !*end;
                    }
                    if (have && d < 0) inputRead = askedRead = Value::Float(d + 360.0);
                }
            }
            if (!sameBytes && !ReadsBackAs(l.value, inputRead, askedRead)) {
                return Fail("readback", fieldText + ": wrote " + JsonOf(*asked) + " but it reads back as " + afterJson);
            }
            // The bytes read back through another kind of value (a union that picks its arm from the bytes: a number
            // whose bytes are printable read as text) are not the value that was written.
            const bool rawIn = input.IsString() && input.AsString().rfind("raw:", 0) == 0;
            if (!rawIn && l.pattern && leaf->pattern && LeafTypeName(*l.pattern) != LeafTypeName(*leaf->pattern)) {
                const std::string why = fieldText + ": written as " + LeafTypeName(*leaf->pattern) + " " + JsonOf(*asked) +
                                        ", but the bytes now read as " + LeafTypeName(*l.pattern) + " " + afterJson;
                if (!force) return Fail("readback", why + "; use raw for exact bytes, or force");
                Warn(why + " (force)");
            }
        }
        if (!KeepsCountInField(rt, oldSubs, b, target, force)) return false;
        if (!KeepsCellPlace(path, oldSubs, b.subs, force, formText)) return false;
        // A condition's reference goes with run on 2 (Reference) only, as add-condition requires; run on 5 / 6 / 7
        // keep their index in param3.
        if (SigIs(fp.sig, "CTDA") && leafPath == "reference" && b.subs[target].size >= 28) {
            uint32_t runOn = U32(b.subs[target].data + 20);
            if (runOn != 2 && runOn <= 7 && U32(b.subs[target].data + 24)) {
                std::string why = fieldText + ": a reference with run on " + std::to_string(runOn) + " (only Reference, 2, holds one" +
                                  (runOn >= 5 ? "; run on " + std::to_string(runOn) + " keeps its index in param3" : std::string()) + ")";
                if (!force) return Fail("bad_value", why + "; force");
                Warn(why + " (force)");
            }
        }
        if (!LvloStaysSorted(rt, fp.sig, oldSubs, b.subs, force)) return false;
        if (!CrashGuard(rt, oldSubs, b.subs, force, formText, SIZE_MAX, lvloInternal_ > 0)) return false;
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
        if (IsNum(shown) && IsNum(in)) {
            // -0.0 and +0.0 are different stored bits: not the same value to leave alone.
            if (Num(shown) == 0 && Num(in) == 0) return std::signbit(Num(shown)) == std::signbit(Num(in));
            return Num(shown) == Num(in);
        }
        return shown.kind() == in.kind() && JsonOf(shown) == JsonOf(in);
    }

    // Numbers come back within the stored type's precision; a FormID, enum or
    // flag input is written as asked and shows as its own spelling.
    static bool ReadsBackAs(const Value& shown, const Value& input, const Value& asked) {
        if (input.IsString() && input.AsString().rfind("raw:", 0) == 0) return true;
        // A number given as text ("0x5555", "12") is judged as the number it was read as: a value the catalogue then reads
        // as another type (a union that picks its arm by the value) is not what was asked.
        if (IsNum(shown) && IsNum(input) && asked.IsString()) return ReadsBackAs(shown, input, input);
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
        const bool entryKey = op.Find("entry") != nullptr;
        if (entryKey && (op.Find("after") || op.Find("before") || op.Find("occurrence"))) {
            return Fail("bad_op", "entry names the place itself: give entry, or after / before with occurrence, not both");
        }
        Path path;
        uint32_t stored;
        if (!FindUnique(formText, op, &path, &stored)) return false;
        const Node& node = *doc.At(path);
        std::string rt = TypeOf(node);
        if (entryKey && !(SigIs(sig, "COED") && IsLeveledList(rt))) {
            return Fail("bad_op", "entry names the leveled-list entry a COED belongs to; it means nothing for " + rt + " " + SigText(sig) +
                                        " (give after / before with occurrence to place it)");
        }
        // A navmesh's geometry is one subrecord that the geometry rules judge when it is set (raw bytes, a vertex, a triangle
        // index): adding it whole would write it past them.
        if (rt == "NAVM" && SigIs(sig, "NVNM")) {
            if (!BoolOr(op, "force", false)) {
                return Fail("navmesh_geometry", formText + ": add-sub of NVNM would write a navmesh's geometry past the geometry rules (a NAVM has one NVNM; set NVNM with raw bytes, move-vertex, move-edge "
                                                    "and snap-edge-to-cell-border change it under those rules; force adds it)");
            }
            Warn(formText + ": NVNM added (forced): the geometry rules did not judge it");
        }
        // (an inner call of this op, for the bytes it settled on, was checked by the outer one: loadOnlyChecked_,
        // which an op can't set)
        if (!loadOnlyChecked_ && !CheckLoadOnly(rt, sig, op, formText)) return false;
        OwnedBody b;
        if (!LoadBody(node, &b)) return false;
        if (const Value* val = op.Find("value"); val && !op.Find("raw") &&
            (val->kind() == Value::Kind::Map || val->kind() == Value::Kind::List)) {
            const Pattern* pat = cat.Find(rt, SigText(sig));
            if (pat && !PatternIsLeaf(*pat)) return AddSubStructured(op, formText, sig, rt, node, b);
        }
        if (SigIs(sig, "VMAD") && !op.Find("value") && !op.Find("raw")) {
            // An empty script list as the Creation Kit writes it: version 5, object format 2, no scripts. A type whose
            // VMAD goes on with a fragment part has no empty form to write here.
            if (rt == "QUST" || rt == "INFO" || rt == "PACK" || rt == "PERK" || rt == "SCEN") {
                return Fail("bad_value", rt + " VMAD holds script fragments after its scripts: add it with vmad-add-script, or give raw bytes");
            }
            Value empty = op;
            empty.Set("raw", Value::Str("050002000000"));
            return OpAddSub(empty);
        }
        if (IsPlacedReferenceType(rt) && SigIs(sig, "XRGD") && !op.Find("value") && !op.Find("raw")) {
            // No bones given: one bone, zeroed (28 bytes). An XRGD with none is never written (the game divides by the count).
            Value one = op;
            one.Set("raw", Value::Str(std::string(56, '0')));
            InnerStep checked(loadOnlyChecked_);
            Warn(formText + ": XRGD added with one bone, all zero (28 bytes); set its bone values");
            return OpAddSub(one);
        }
        if (!op.Find("value") && !op.Find("raw") && cat.Find(rt, SigText(sig))) {
            // No value for a text field: the empty text, one NUL, as the Creation Kit writes it (in a localized plugin
            // a text field holds a string ID instead: left to the layout below).
            const Pattern* pat = cat.Find(rt, SigText(sig));
            if (PatternIsLeaf(*pat) && (LeafTypeName(*pat) == "zstring" || (LeafTypeName(*pat) == "lstring" && !e.localized_))) {
                Value nul = op;
                nul.Set("raw", Value::Str("00"));
                InnerStep checked(loadOnlyChecked_);
                return OpAddSub(nul);
            }
            // No value: the catalog's smallest layout, zero-filled, as add-sub with values makes it (a marker, or a
            // list that may be empty, stays empty).
            size_t at = 0;
            if (!PlaceNew(rt, b, sig, op, &at, true)) return false;
            std::vector<std::string> leftZero;
            size_t n = SmallestLayout(rt, node, b, at, sig, {}, &leftZero);
            if (n == SIZE_MAX) {
                return Fail("not_found", rt + "." + SigText(sig) + ": no layout of the catalog reads from zero bytes; give values or raw bytes");
            }
            if (n > 0) {
                Value zeros = op;
                zeros.Set("raw", Value::Str(std::string(n * 2, '0')));
                {
                    InnerStep checked(loadOnlyChecked_);
                    if (!OpAddSub(zeros)) return false;
                }
                if (!leftZero.empty()) {
                    std::string names;
                    for (const auto& z : leftZero) names += (names.empty() ? "" : ", ") + z;
                    Warn(formText + " " + SigText(sig) + ": no value given, left at zero: " + names);
                }
                return true;
            }
        }
        Bytes bytes;
        if (!NewSubBytes(rt, sig, op, formText, &bytes)) return false;
        bool text = false;  // a string ID of a localized plugin, for the index
        if (e.localized_ && !op.Find("raw") && op.Find("value")) {
            const Pattern* pat = cat.Find(rt, SigText(sig));
            text = pat && PatternIsLeaf(*pat) && LeafTypeName(*pat) == "lstring";
        }
        size_t at = 0;
        if (!PlaceNew(rt, b, sig, op, &at, true)) return false;
        std::vector<SubView> oldSubs = b.subs;
        std::string after = JsonText(HexOf(bytes.data(), bytes.size()));
        b.Insert(at, sig, std::move(bytes));
        if (!CheckNeighbours(rt, node, oldSubs, b, BoolOr(op, "force", false))) return false;
        if (!SyncCounts(rt, b, sig)) return false;
        if (!CrashGuard(rt, oldSubs, b.subs, BoolOr(op, "force", false), formText, at, SigIs(sig, "LVLO"))) return false;
        if (!KeepsCellPlace(path, oldSubs, b.subs, BoolOr(op, "force", false), formText)) return false;
        if (rt == "WRLD" && SigIs(sig, "WNAM") && b.subs[at].size >= 4 && U32(b.subs[at].data) && !CheckWorldParent(stored, U32(b.subs[at].data))) {
            return false;
        }
        bool indexValid = text && e.indexedRoot_ && e.indexedRoot_ == doc.rootPtr();
        PutRecord(path, WithBody(node, b));
        if (text) IndexMoved(indexValid, StringsClassIndex(cat.LstringClass(rt, SigText(sig))), 0, U32(b.subs[at].data));
        Changed(formText, "add-sub", SigText(sig), "", after);
        // An item made of several subrecords needs all of them, or the parallel runs no longer line up.
        std::string parts;
        for (const Follower& f : kFollowers)
            if (f.rt && AppliesTo(f.rt, rt) && SigIs(sig, f.leader)) parts += (parts.empty() ? "" : " ") + std::string(f.follower, 4);
        if (!parts.empty() && BlockEnd(rt, b.subs, at) == at + 1) {
            Warn(rt + " " + SigText(sig) + " starts an item that also has " + parts + ": add those right after it (after: \"" + SigText(sig) + "\")");
        }
        if (const GroupItem* g = EndMarkedGroup(rt, sig)) {
            size_t k = at + 1;
            while (k < b.subs.size() && !SigIs(b.subs[k].sig, g->end) && !EndMarkedGroup(rt, b.subs[k].sig)) ++k;
            if (k == b.subs.size() || !SigIs(b.subs[k].sig, g->end)) {
                Warn(rt + " " + SigText(sig) + " opens an item that ends with " + std::string(g->end, 4) + " and this one has none yet: add its fields, then " +
                     std::string(g->end, 4) + " with after naming its last field (check reports ITEM_NOT_CLOSED until then)");
            }
        }
        if (SigIs(sig, "LVLO")) {
            size_t k = 0;
            for (size_t i = 0; i < at; ++i) k += SigIs(b.subs[i].sig, "LVLO");
            if (!LvloPlaceNew(path, rt, k, op.Find("after") || op.Find("before"), LvloSorted(oldSubs), BoolOr(op, "force", false), formText)) return false;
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
                // A packed integer's unnamed bits are not a value to give: 0 is what a new one holds.
                if (!named && LeafTypeName(*l.pattern) != "packed_rest") leftZero->push_back(l.path);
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
        if (!PlaceNew(rt, b, sig, op, &at, true)) return false;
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
        // A leveled list's entry is judged by its order once its level is in (LvloPlaceNew below).
        struct Inner {
            int& n;
            explicit Inner(int& c) : n(c) { ++n; }
            ~Inner() { --n; }
        };
        {
            Inner inner(lvloInternal_);
            InnerStep checked(loadOnlyChecked_);
            if (!OpAddSub(zeros)) return false;
        }
        std::string field = SigText(sig);
        if (total > 1 || cat.IsMulti(rt, field)) field += "[" + std::to_string(before) + "]";
        Value set = Value::Map();
        set.Set("op", Value::Str("set"));
        set.Set("form", Value::Str(formText));
        if (const Value* nth = op.Find("nth")) set.Set("nth", *nth);
        if (const Value* f = op.Find("force")) set.Set("force", *f);
        set.Set("field", Value::Str(field));
        set.Set("value", val);
        {
            Inner inner(lvloInternal_);
            if (!OpSet(set)) return false;
        }
        if (SigIs(sig, "LVLO")) {
            Path now;
            uint32_t stored;
            if (!FindUnique(formText, op, &now, &stored)) return false;
            if (!LvloPlaceNew(now, rt, before, op.Find("after") || op.Find("before"), LvloSorted(b.subs), BoolOr(op, "force", false), formText)) return false;
        }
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
        // A navmesh's geometry is one subrecord: taking it out leaves a navmesh with none, which none of the geometry
        // rules judge. delete-record removes a navmesh; set NVNM (raw bytes, or a vertex) is guarded.
        if (rt == "NAVM" && SigIs(sig, "NVNM")) {
            if (!force) {
                return Fail("navmesh_geometry", formText + ": remove-sub of NVNM would leave the navmesh without geometry, which no geometry rule judges (delete-record deletes a navmesh; "
                                                    "set NVNM with raw bytes, move-vertex, move-edge and snap-edge-to-cell-border change it under the geometry rules; force removes it)");
            }
            Warn(formText + ": NVNM removed (forced): the navmesh has no geometry");
        }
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
        if (IsPairCloser(rt, b.subs, first)) {
            return Fail("bad_op", SigText(sig) + " occurrence " + std::to_string(which) + " closes the item that occurrence " + std::to_string(which - 1) +
                                      " opens: remove that one");
        }
        // A leader takes its followers along (an effect its conditions, a marker its parts).
        size_t last = BlockEnd(rt, b.subs, first);
        std::string before = JsonText(HexOf(b.subs[first].data, b.subs[first].size));
        std::vector<SubView> oldSubs = b.subs;
        // What names the item (VMAD fragments, indexes, counts) follows it, or the removal is refused.
        ItemEdit links;
        links.rt = rt;
        links.formText = formText;
        links.self = stored;
        links.force = force;
        if (!ItemLinks(links, b, first, last)) return false;
        std::vector<size_t> gone;
        for (size_t i = first; i < last; ++i) gone.push_back(i);
        gone.insert(gone.end(), links.alsoRemove.begin(), links.alsoRemove.end());
        std::sort(gone.begin(), gone.end());
        gone.erase(std::unique(gone.begin(), gone.end()), gone.end());
        std::string removed;
        std::vector<Sig> removedSigs;
        for (size_t i : gone) {
            removed += (removed.empty() ? "" : " ") + SigText(b.subs[i].sig);
            if (std::find(removedSigs.begin(), removedSigs.end(), b.subs[i].sig) == removedSigs.end()) removedSigs.push_back(b.subs[i].sig);
        }
        for (size_t k = gone.size(); k-- > 0;) b.subs.erase(b.subs.begin() + static_cast<std::ptrdiff_t>(gone[k]));
        for (const Sig& s : removedSigs)
            if (!SyncCounts(rt, b, s)) return false;
        if (!CrashGuard(rt, oldSubs, b.subs, force, formText, SIZE_MAX)) return false;
        if (!KeepsCellPlace(path, oldSubs, b.subs, force, formText)) return false;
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
        // A placed object's base. SPEL: Skyrim.esm places one (REFR 0A9D18).
        static const std::vector<std::string> kRefrBase = {"ACTI", "ADDN", "ALCH", "AMMO", "APPA", "ARMO", "ARTO", "ASPC", "BOOK", "CONT",
                                                           "DOOR", "FLOR", "FURN", "IDLM", "INGR", "KEYM", "LIGH", "MISC", "MSTT", "SCOL",
                                                           "SCRL", "SLGM", "SOUN", "SPEL", "STAT", "TACT", "TREE", "TXST", "WEAP"};
        static const std::vector<std::string> kProjectileBase = {"HAZD", "PROJ"};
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
            {"LVLN.LVLO.reference", {"NPC_", "LVLN"}}, {"LVSP.LVLO.reference", {"SPEL", "LVSP"}},
            // placed references, worlds, encounter zones
            {"REFR.NAME", kRefrBase}, {"ACHR.NAME", {"NPC_"}}, {"PGRE.NAME", kProjectileBase}, {"PMIS.NAME", kProjectileBase},
            {"PARW.NAME", kProjectileBase}, {"PBEA.NAME", kProjectileBase}, {"PFLA.NAME", kProjectileBase},
            {"PCON.NAME", kProjectileBase}, {"PBAR.NAME", kProjectileBase}, {"PHZD.NAME", kProjectileBase},
            {"WRLD.WNAM", {"WRLD"}}, {"*.XEZN", {"ECZN"}}};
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
            std::string kinds;
            if (allowed) {
                for (const auto& t : *allowed) kinds += (kinds.empty() ? "" : ", ") + t;
                kinds = allowed->size() == 1 ? " and is a " + kinds : " and is one of " + kinds;
            }
            Warn(itemText + ": not checked that it exists" + kinds + " (" + owner + " is not in the data folder; give --data)");
        } else if (allowed && std::find(allowed->begin(), allowed->end(), type) == allowed->end()) {
            std::string list;
            for (const auto& t : *allowed) list += (list.empty() ? "" : " or ") + t;
            return Fail("wrong_type", itemText + " is a " + type + "; " + fieldName + " holds " + list);
        }
        return true;
    }

    // set / add-sub of one FormID value. NULL and raw: bytes are not looked up. An index past the master list
    // names no file: what such a FormID means is not decided (the game and the Creation Kit read it as the
    // plugin's own), so it is refused (index_past_masters, as add-item refuses it), unless force writes it as given.
    bool CheckFormTarget(const std::string& rt, const Sig& sig, const std::string& leafPath, const Pattern& leaf,
                         const Value& input, const Value& asked, bool force = false,
                         const std::vector<std::string>* allowed = nullptr) {
        if (!LeafIsFormId(leaf)) return true;
        int64_t v;
        if (!input.ToInt(&v) || v == 0) return true;
        uint32_t stored = static_cast<uint32_t>(v);
        if (stored >> 24 > SelfIndex()) {
            std::string text = asked.IsString() ? asked.AsString() : JsonOf(asked);
            if (!force) {
                return Fail("index_past_masters", text + ": its index " + Hex6(stored >> 24).substr(4) + " is past the master list (" + std::to_string(SelfIndex()) +
                                                      " masters); give the owner's name, or force to write it as given");
            }
            Warn(text + ": index past the master list, written as given (force)");
            return true;
        }
        std::string fieldName = rt + "." + SigText(sig) + (leafPath.empty() ? "" : leafPath[0] == '[' ? leafPath : "." + leafPath);
        return CheckFormExists(stored, allowed ? allowed : FieldItemTypes(rt, sig, leafPath), fieldName,
                               asked.IsString() ? asked.AsString() : JsonOf(asked));
    }

    // A master's file in the data folder, opened once; null when there is no data folder or it can't be read.
    Document* MasterDocument(uint32_t h) {
        if (h >= e.masters_.size()) return nullptr;
        return DataDocument(e.masters_[h]);
    }

    // The plugin's copy in an overlay folder (SetOverlayFolders): the first that has it, or "".
    std::wstring InOverlay(const std::string& name) const {
        for (const std::wstring& dir : e.overlayDirs_) {
            const std::filesystem::path p = std::filesystem::path(dir) / skqe::platform::FromUtf8(name);
            if (skqe::platform::Exists(p)) return p.wstring();
        }
        return {};
    }

    // A plugin's path in the data folder ("" when there is no data folder).
    std::wstring DataPath(const std::string& name) const {
        if (std::wstring over = InOverlay(name); !over.empty()) return over;
        if (e.dataDir_.empty()) return {};
        std::wstring path = e.dataDir_;
        if (path.back() != L'\\' && path.back() != L'/') path += L'\\';
        std::wstring w = skqe::platform::FromUtf8(name);
        return path + w;
    }

    // A plugin of the data folder, opened once; null when there is no data folder or it can't be read.
    Document* DataDocument(const std::string& name) {
        const std::wstring path = DataPath(name);
        if (path.empty()) return nullptr;
        if (IsBaseMasterName(name)) {
            std::lock_guard<std::mutex> lock(g_sharedMutex);
            if (g_shareBase) {
                if (auto it = g_sharedDocs.find(path); it != g_sharedDocs.end()) return it->second.get();
                std::string why;
                auto opened = Document::Open(path, &why);
                if (!opened) return nullptr;
                Document* d = opened.get();
                g_sharedDocs[path] = std::move(opened);
                return d;
            }
        }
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
        // The last master that defines the FormID wins (it loads last): from the last master down to the owner.
        for (uint32_t m = SelfIndex(); m-- > h;) {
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

    // --- cells, worlds and placed references ---------------------------------

    // A FormID as document d stores it (its own master list dm) -> as this plugin stores it; UINT32_MAX when this
    // plugin can't name the owner.
    uint32_t OursFrom(const Document& d, const std::vector<std::string>& dm, uint32_t v) const {
        uint32_t h = v >> 24;
        std::string owner = Lower(h < dm.size() ? dm[h] : d.name());
        for (size_t i = 0; i < e.masters_.size(); ++i)
            if (Lower(e.masters_[i]) == owner) return static_cast<uint32_t>(i) << 24 | (v & 0xFFFFFF);
        if (owner == Lower(doc.name())) return SelfIndex() << 24 | (v & 0xFFFFFF);
        return UINT32_MAX;
    }

    // The other way: this plugin's stored FormID as d stores it; UINT32_MAX when d can't name the owner.
    uint32_t TheirsOf(const Document& d, const std::vector<std::string>& dm, uint32_t stored) const {
        uint32_t h = stored >> 24;
        std::string owner = Lower(h < e.masters_.size() ? e.masters_[h] : doc.name());
        for (size_t i = 0; i < dm.size(); ++i)
            if (Lower(dm[i]) == owner) return static_cast<uint32_t>(i) << 24 | (stored & 0xFFFFFF);
        if (owner == Lower(d.name())) return static_cast<uint32_t>(dm.size()) << 24 | (stored & 0xFFFFFF);
        return UINT32_MAX;
    }

    struct MasterHit {
        Document* d = nullptr;
        std::vector<std::string> masters;
        Path path;
    };

    // The masters' files, last master first (the one that wins among them) down to `owner`'s index, each with
    // its master list. fn returns true to stop. Returns false when a file was missing (no data folder, or it
    // can't be read).
    bool EachMasterFile(uint32_t owner, const std::function<bool(Document&, const std::vector<std::string>&)>& fn) {
        bool all = true;
        for (uint32_t m = SelfIndex(); m-- > owner;) {
            Document* d = MasterDocument(m);
            if (!d) {
                all = false;
                continue;
            }
            if (fn(*d, MastersOf(*d))) return all;
        }
        return all;
    }

    // A master's record (this plugin's stored FormID) in the masters' files: the last master holding it.
    // 1 found, 0 in none of them, -1 not found and a file could not be read.
    int FindInMasters(uint32_t stored, MasterHit* hit) {
        if (stored >> 24 >= SelfIndex()) return 0;
        bool found = false;
        bool all = EachMasterFile(stored >> 24, [&](Document& d, const std::vector<std::string>& dm) {
            uint32_t local = TheirsOf(d, dm, stored);
            const auto* f = local == UINT32_MAX ? nullptr : d.Find(local);
            if (!f || f->empty()) return false;
            *hit = MasterHit{&d, dm, (*f)[0]};
            return found = true;
        });
        return found ? 1 : all ? 0 : -1;
    }

    static std::string Utf8Of(const std::wstring& w) {
        return skqe::platform::ToUtf8(w);
    }

    // A subrecord's bytes (the first of its signature).
    static bool SubOf(const Node& n, const char* sig, Bytes* out) {
        Bytes scratch;
        const uint8_t* body;
        size_t size;
        if (n.isGroup || !Document::PlainBody(n, &scratch, &body, &size)) return false;
        ParsedBody p = ParseBody(body, size);
        for (const SubView& s : p.subs) {
            if (SigIs(s.sig, sig)) {
                out->assign(s.data, s.data + s.size);
                return true;
            }
        }
        return false;
    }

    static uint32_t PackedGrid(int64_t x, int64_t y, int shift) {
        return static_cast<uint32_t>((static_cast<uint32_t>(x >> shift) << 16) | (static_cast<uint32_t>(y >> shift) & 0xFFFF));
    }

    static bool GridOf(const Node& cell, int32_t* x, int32_t* y) {
        Bytes xclc;
        if (!SubOf(cell, "XCLC", &xclc) || xclc.size() < 8) return false;
        *x = static_cast<int32_t>(U32(xclc.data()));
        *y = static_cast<int32_t>(U32(xclc.data() + 4));
        return true;
    }

    // A placed reference's position: the first three floats of DATA.
    static bool PositionOf(const Node& ref, float pos[3]) {
        Bytes data;
        if (!SubOf(ref, "DATA", &data) || data.size() < 12) return false;
        std::memcpy(pos, data.data(), 12);
        return true;
    }

    // The exterior cell grid a position lies in: 4096 units a cell.
    // Clamped to +-2^28 cells (a position that far is far outside any world; NaN counts as far): no overflow.
    static constexpr int32_t kFarGrid = 1 << 28;
    static int32_t GridAt(float v) {
        const double g = std::floor(static_cast<double>(v) / 4096.0);
        if (!(g < kFarGrid)) return kFarGrid;
        if (!(g > -kFarGrid)) return -kFarGrid;
        return static_cast<int32_t>(g);
    }

    // A world's children group (type 1) in d.
    static bool WorldKidsIn(const Document& d, uint32_t world, Path* kids) {
        const auto* f = d.Find(world);
        if (!f || f->empty()) return false;
        Path wp = (*f)[0];
        Path up(wp.begin(), wp.end() - 1);
        const Node& p = *d.At(up);
        size_t k = wp.back() + 1;
        if (k >= p.children.size() || !p.children[k]->isGroup || p.children[k]->groupType() != 1 || p.children[k]->groupLabel() != world) return false;
        *kids = up;
        kids->push_back(static_cast<uint32_t>(k));
        return true;
    }

    // The world's persistent cell in d: the CELL directly in its children group.
    static bool PersistentCellIn(const Document& d, uint32_t world, Path* cell) {
        Path kids;
        if (!WorldKidsIn(d, world, &kids)) return false;
        const Node& g = *d.At(kids);
        for (uint32_t i = 0; i < g.children.size(); ++i) {
            const Node& c = *g.children[i];
            if (!c.isGroup && SigIs(c.sig(), "CELL")) {
                *cell = kids;
                cell->push_back(i);
                return true;
            }
        }
        return false;
    }

    // The world's cell at a grid in d, found through the block and sub-block its grid is labelled with.
    static bool GridCellIn(const Document& d, uint32_t world, int32_t x, int32_t y, Path* cell) {
        Path kids;
        if (!WorldKidsIn(d, world, &kids)) return false;
        const Node& g = *d.At(kids);
        for (uint32_t i = 0; i < g.children.size(); ++i) {
            const Node& b = *g.children[i];
            if (!b.isGroup || b.groupType() != 4 || b.groupLabel() != PackedGrid(x, y, 5)) continue;
            for (uint32_t j = 0; j < b.children.size(); ++j) {
                const Node& s = *b.children[j];
                if (!s.isGroup || s.groupType() != 5 || s.groupLabel() != PackedGrid(x, y, 3)) continue;
                for (uint32_t k = 0; k < s.children.size(); ++k) {
                    const Node& c = *s.children[k];
                    int32_t cx, cy;
                    if (c.isGroup || !SigIs(c.sig(), "CELL") || !GridOf(c, &cx, &cy) || cx != x || cy != y) continue;
                    *cell = kids;
                    cell->insert(cell->end(), {i, j, k});
                    return true;
                }
            }
        }
        return false;
    }

    // The same two in the masters' files (the last master holding one wins): 1 found (*cell as this plugin
    // stores it), 0 none, -1 none found and a file could not be read.
    int PersistentCellInMasters(uint32_t world, MasterHit* hit, uint32_t* cell) {
        bool found = false;
        bool all = EachMasterFile(world >> 24, [&](Document& d, const std::vector<std::string>& dm) {
            uint32_t local = TheirsOf(d, dm, world);
            Path p;
            if (local == UINT32_MAX || !PersistentCellIn(d, local, &p)) return false;
            uint32_t ours = OursFrom(d, dm, d.At(p)->formId());
            if (ours == UINT32_MAX) return false;
            *hit = MasterHit{&d, dm, p};
            *cell = ours;
            return found = true;
        });
        return found ? 1 : all ? 0 : -1;
    }

    int GridCellInMasters(uint32_t world, int32_t x, int32_t y, MasterHit* hit, uint32_t* cell) {
        bool found = false;
        bool all = EachMasterFile(world >> 24, [&](Document& d, const std::vector<std::string>& dm) {
            uint32_t local = TheirsOf(d, dm, world);
            Path p;
            if (local == UINT32_MAX || !GridCellIn(d, local, x, y, &p)) return false;
            uint32_t ours = OursFrom(d, dm, d.At(p)->formId());
            if (ours == UINT32_MAX) return false;
            *hit = MasterHit{&d, dm, p};
            *cell = ours;
            return found = true;
        });
        return found ? 1 : all ? 0 : -1;
    }

    // The CELL a cell child belongs to: the record right before its type 6 group.
    bool CellOfChild(const Path& path, Path* cellPath) const {
        std::vector<const Node*> chain;
        if (!doc.At(path, &chain) || chain.size() < 4) return false;
        const Node* kids = chain[chain.size() - 3];
        if (!kids->isGroup || kids->groupType() != 6) return false;
        Path kidsPath(path.begin(), path.end() - 2);
        if (kidsPath.back() == 0) return false;
        Path cp = kidsPath;
        cp.back() -= 1;
        const Node* c = doc.At(cp);
        if (!c || c->isGroup || c->formId() != kids->groupLabel()) return false;
        *cellPath = cp;
        return true;
    }

    enum class CellKind { Interior, Grid, Persistent, Unknown };

    // What a CELL is by where it sits: an interior block, an exterior sub-block, or directly in a world's
    // children group (the world's persistent cell). *world: the world of an exterior one.
    CellKind KindOfCell(const Path& cellPath, uint32_t* world = nullptr) const {
        std::vector<const Node*> chain;
        if (!doc.At(cellPath, &chain) || chain.size() < 2) return CellKind::Unknown;
        const Node* g = chain[chain.size() - 2];
        if (!g->isGroup) return CellKind::Unknown;
        if (g->groupType() == 2 || g->groupType() == 3) return CellKind::Interior;
        for (size_t i = chain.size() - 1; i-- > 0;) {
            if (chain[i]->isGroup && chain[i]->groupType() == 1) {
                if (world) *world = chain[i]->groupLabel();
                if (g->groupType() == 5) return CellKind::Grid;
                if (g->groupType() == 1) return CellKind::Persistent;
                break;
            }
        }
        return CellKind::Unknown;
    }

    // A master's record copied here as an override (copy-as-override from the master's file that holds it last),
    // with its parents. formText: as this plugin names it.
    bool CopyFromMaster(const MasterHit& hit, const std::string& formText) {
        Value op = Value::Map();
        op.Set("op", Value::Str("copy-as-override"));
        op.Set("from", Value::Str(Utf8Of(hit.d->path())));
        op.Set("form", Value::Str(formText));
        return OpCopy(op);
    }

    // The world's persistent cell in this plugin: the one here, else the masters' (copied), else a new one, as the
    // Creation Kit keeps one per world. Its FormID text.
    bool PersistentCellFor(const std::string& worldText, std::string* cellText) {
        uint32_t world;
        if (!ResolveForm(worldText, &world)) return false;
        Path cp;
        if (PersistentCellIn(doc, world, &cp)) {
            *cellText = FormKey(doc.At(cp)->formId());
            return true;
        }
        if (world >> 24 < SelfIndex()) {
            MasterHit hit;
            uint32_t cell = 0;
            int found = PersistentCellInMasters(world, &hit, &cell);
            if (found < 0) {
                return Fail("needs_data", worldText + " is a master's world: its persistent cell is in the masters' files, which were not found; give --data");
            }
            if (found > 0) {
                std::string text = FormKey(cell);
                if (!CopyFromMaster(hit, text)) return false;
                *cellText = text;
                return true;
            }
        }
        Value op = Value::Map();
        op.Set("op", Value::Str("add-record"));
        op.Set("type", Value::Str("CELL"));
        op.Set("parent", Value::Str(worldText));
        op.Set("persistentCell", Value::Bool(true));
        Value data = Value::Map();
        data.Set("sig", Value::Str("DATA"));
        data.Set("raw", Value::Str("0200"));  // Has Water: as the Creation Kit writes a world's persistent cell
        Value xclc = Value::Map();
        xclc.Set("sig", Value::Str("XCLC"));
        xclc.Set("raw", Value::Str("000000000000000000000000"));
        op.Set("subs", Value::List({data, xclc}));
        std::string keep = res.newForm;
        size_t warnings = res.warnings.size();
        if (!OpAddRecord(op)) return false;
        res.warnings.resize(warnings);  // the new cell's missing-fields note is not the caller's
        *cellText = res.newForm;
        res.newForm = keep;
        Warn(worldText + " had no persistent cell: made " + *cellText);
        return true;
    }

    // The world's cell at a grid in this plugin: the one here, else the masters' (copied). None anywhere: refused.
    bool GridCellFor(const std::string& worldText, int32_t x, int32_t y, std::string* cellText) {
        uint32_t world;
        if (!ResolveForm(worldText, &world)) return false;
        Path cp;
        if (GridCellIn(doc, world, x, y, &cp)) {
            *cellText = FormKey(doc.At(cp)->formId());
            return true;
        }
        std::string grid = "(" + std::to_string(x) + ", " + std::to_string(y) + ")";
        if (world >> 24 < SelfIndex()) {
            MasterHit hit;
            uint32_t cell = 0;
            int found = GridCellInMasters(world, x, y, &hit, &cell);
            if (found < 0) {
                return Fail("needs_data", worldText + " is a master's world: its cell at grid " + grid + " may be in the masters' files, which were not found; give --data");
            }
            if (found > 0) {
                std::string text = FormKey(cell);
                if (!CopyFromMaster(hit, text)) return false;
                *cellText = text;
                return true;
            }
        }
        return Fail("no_cell", "no cell at grid " + grid + " of " + worldText + " in " + doc.name() + (world >> 24 < SelfIndex() ? " or its masters" : "") +
                                   ": add one first (add-record CELL with parent " + worldText + " and grid [" + std::to_string(x) + ", " + std::to_string(y) + "])");
    }

    // A placed reference under a cell's persistent (8) or temporary (9) group, with its record flags and, when
    // given, a new position; groups emptied on the way out go. Forms by their text: a copy made just before may
    // have added a master and moved every index.
    bool PlaceRefUnder(const std::string& formText, const std::string& cellText, uint32_t kind, uint32_t flags, const float* pos) {
        Path path;
        uint32_t stored;
        if (!FindUnique(formText, Value::Map(), &path, &stored)) return false;
        NodePtr keepAlive = doc.rootPtr();
        const Node& node = *doc.At(path);
        std::string rt = TypeOf(node);
        std::shared_ptr<Node> rec;
        if (pos) {
            OwnedBody b;
            if (!LoadBody(node, &b)) return false;
            size_t i = FindSub(b, "DATA");
            Bytes data = i == SIZE_MAX ? Bytes(24, 0) : Bytes(b.subs[i].data, b.subs[i].data + b.subs[i].size);
            if (data.size() < 12) data.resize(24, 0);
            std::memcpy(data.data(), pos, 12);
            if (i == SIZE_MAX) {
                size_t at = b.subs.size();
                if (e.data_->order.Of(rt) && !PlaceNew(rt, b, MakeSig("DATA"), Value::Map(), &at)) return false;
                b.Insert(at, MakeSig("DATA"), std::move(data));
            } else {
                b.Replace(i, std::move(data));
            }
            rec = std::const_pointer_cast<Node>(WithBody(node, b));
        } else {
            rec = std::make_shared<Node>(node);
            rec->span = nullptr;
            rec->spanSize = 0;
        }
        SetU32(rec.get(), 8, flags);
        Path group(path.begin(), path.end() - 1);
        doc.SetRoot(doc.Replaced(path, nullptr));
        PruneEmpty(group);
        uint32_t cell;
        Path cp;
        if (!FindUnique(cellText, Value::Map(), &cp, &cell)) return false;
        Path kids = OwnedGroup(cp, 6, cell);
        AppendRecord(ChildGroup(kids, kind, cell), rec);
        return RefreshHedr();
    }

    // A world's parent chain (WNAM) must not come back to it.
    bool CheckWorldParent(uint32_t world, uint32_t parent) {
        uint32_t at = parent;
        for (int step = 0; at && step < 256; ++step) {
            if (at == world) {
                return Fail("circular_parent", FormKey(world) + ": WNAM " + FormKey(parent) +
                                                   (step ? " has it as a parent world itself" : " is the world itself") + "; a world cannot be its own parent");
            }
            Bytes w;
            uint32_t next = 0;
            if (const auto* f = doc.Find(at); f && !f->empty()) {
                if (SubOf(*doc.At((*f)[0]), "WNAM", &w) && w.size() >= 4) next = U32(w.data());
            } else {
                MasterHit hit;
                if (FindInMasters(at, &hit) == 1 && SubOf(*hit.d->At(hit.path), "WNAM", &w) && w.size() >= 4) {
                    next = OursFrom(*hit.d, hit.masters, U32(w.data()));
                    if (next == UINT32_MAX) next = 0;
                }
            }
            at = next;
        }
        return true;
    }

    // set, add-sub, remove-sub on a CELL: the interior bit of DATA and an exterior cell's XCLC grid say where the
    // cell belongs (the CELL top group or a world, and which block); an edit may not make them disagree with where
    // it is. force: written, with a warning.
    bool KeepsCellPlace(const Path& path, const std::vector<SubView>& before, const std::vector<SubView>& after, bool force,
                        const std::string& formText) {
        const Node& node = *doc.At(path);
        if (TypeOf(node) != "CELL") return true;
        struct Place {
            bool interiorBit = false, hasGrid = false;
            int32_t x = 0, y = 0;
        };
        auto placeOf = [](const std::vector<SubView>& subs) {
            Place p;
            for (const SubView& s : subs) {
                if (SigIs(s.sig, "DATA") && s.size >= 1) p.interiorBit = (s.data[0] & 1) != 0;
                if (SigIs(s.sig, "XCLC") && s.size >= 8) {
                    p.hasGrid = true;
                    p.x = static_cast<int32_t>(U32(s.data));
                    p.y = static_cast<int32_t>(U32(s.data + 4));
                }
            }
            return p;
        };
        Place a = placeOf(before), b = placeOf(after);
        CellKind kind = KindOfCell(path);
        std::string why;
        if (a.interiorBit != b.interiorBit && (kind == CellKind::Interior) != b.interiorBit && kind != CellKind::Unknown) {
            why = std::string("the interior bit of DATA would say ") + (b.interiorBit ? "interior" : "exterior") + " for a cell that sits in " +
                  (kind == CellKind::Interior ? "the CELL top group" : "a world") + "; moving a cell between them is not a field edit";
        } else if (kind == CellKind::Interior && b.hasGrid && !a.hasGrid) {
            why = "an interior cell has no grid (XCLC)";
        } else if (kind == CellKind::Grid && (a.hasGrid != b.hasGrid || a.x != b.x || a.y != b.y)) {
            std::vector<const Node*> chain;
            doc.At(path, &chain);
            uint32_t subBlock = chain[chain.size() - 2]->groupLabel();
            if (!b.hasGrid || a.hasGrid || PackedGrid(b.x, b.y, 3) != subBlock) {
                why = "XCLC holds the grid the cell's block and sub-block are labelled with; a cell does not move by it (references move with move-ref)";
            }
        }
        if (why.empty()) return true;
        if (!force) return Fail("cell_placement", formText + ": " + why + "; force writes it and leaves the cell where it is");
        Warn(formText + ": " + why + "; written, the cell stays where it is");
        return true;
    }

    // --- move-ref ----------------------------------------------------------

    // A placed reference to another cell: named, or the one holding a position (exterior). Persistent references
    // in a world live in its persistent cell, temporary ones in the grid cell of their position.
    bool OpMoveRef(const Value& op) {
        const std::string formText = StrOr(op, "form", "");
        const bool force = BoolOr(op, "force", false);
        Path path;
        uint32_t stored;
        if (!FindUnique(formText, op, &path, &stored)) return false;
        NodePtr keepAlive = doc.rootPtr();
        const Node& node = *doc.At(path);
        const std::string rt = TypeOf(node);
        if (rt == "LAND" || rt == "NAVM") return Fail("bad_op", formText + " is a " + rt + ": its geometry belongs to its cell, it does not move");
        if (!IsPlacedType(rt)) return Fail("bad_op", formText + " is a " + rt + ", not a placed reference");
        Path fromCell;
        if (!CellOfChild(path, &fromCell)) return Fail("bad_source", formText + " is not in a cell's children group");
        uint32_t fromWorld = 0;
        const CellKind fromKind = KindOfCell(fromCell, &fromWorld);
        const std::string fromWorldText = fromWorld ? FormKey(fromWorld) : "";
        const bool persistent = (node.flags() & 0x400) != 0;
        const uint32_t flags = node.flags();
        const uint32_t kind = persistent ? 8 : 9;
        float cur[3] = {0, 0, 0}, pos[3] = {0, 0, 0};
        const bool hasCur = PositionOf(node, cur);
        bool hasPos = false;
        if (const Value* pv = op.Find("position")) {
            if (pv->kind() != Value::Kind::List || pv->Items().size() != 3) return Fail("bad_op", "position is [x, y, z]");
            for (size_t i = 0; i < 3; ++i) {
                const Value& v = pv->Items()[i];
                int64_t n;
                if (v.kind() == Value::Kind::Float) pos[i] = static_cast<float>(v.AsFloat());
                else if (v.ToInt(&n)) pos[i] = static_cast<float>(n);
                else return Fail("bad_op", "position is [x, y, z], three numbers");
                if (!std::isfinite(pos[i])) return Fail("bad_value", "position: not a finite number");
            }
            hasPos = true;
        }
        const std::string cellText = StrOr(op, "cell", "");
        const std::string worldText = StrOr(op, "world", "");
        if (cellText.empty() && !hasPos) return Fail("bad_op", "move-ref needs cell, or position (with world for a reference not in a world)");
        if (!cellText.empty() && !worldText.empty()) return Fail("bad_op", "give cell or world, not both: a cell names its world");
        auto gridText = [](int32_t x, int32_t y) { return "(" + std::to_string(x) + ", " + std::to_string(y) + ")"; };
        std::string target;
        if (!cellText.empty()) {
            uint32_t cell;
            if (!ResolveForm(cellText, &cell)) return false;
            const auto* f = doc.Find(cell);
            if (!f || f->empty()) {
                if (cell >> 24 >= SelfIndex()) return Fail("not_found", cellText + " is not in " + doc.name());
                MasterHit hit;
                int found = FindInMasters(cell, &hit);
                if (found < 0) return Fail("needs_data", cellText + " is not in " + doc.name() + " and the masters' files were not found to copy it from; give --data");
                if (found == 0) return Fail("not_found", cellText + " is in neither " + doc.name() + " nor its masters");
                std::string ty = TypeOf(*hit.d->At(hit.path));
                if (ty != "CELL") return Fail("bad_parent", cellText + " is a " + ty + ", not a CELL");
                if (!CopyFromMaster(hit, cellText)) return false;
                if (!ResolveForm(cellText, &cell)) return false;
                f = doc.Find(cell);
                if (!f || f->empty()) return Fail("internal", cellText + " did not copy");
            }
            Path cp = (*f)[0];
            if (TypeOf(*doc.At(cp)) != "CELL") return Fail("bad_parent", cellText + " is a " + TypeOf(*doc.At(cp)) + ", not a CELL");
            uint32_t tw = 0;
            CellKind tk = KindOfCell(cp, &tw);
            if (tk == CellKind::Interior) {
                target = cellText;
            } else if (tk == CellKind::Persistent) {
                if (!persistent) {
                    return Fail("bad_op", cellText + " is its world's persistent cell, and " + formText +
                                              " is temporary: temporary references belong to the grid cell of their position");
                }
                target = cellText;
            } else if (tk == CellKind::Grid) {
                if (persistent) {
                    if (!PersistentCellFor(FormKey(tw), &target)) return false;
                    Warn(formText + " is persistent: in a world it lives in the world's persistent cell " + target + ", not in " + cellText);
                } else {
                    int32_t gx = 0, gy = 0;
                    GridOf(*doc.At(cp), &gx, &gy);
                    if (hasPos && (GridAt(pos[0]) != gx || GridAt(pos[1]) != gy)) {
                        std::string why = "the position lies in grid " + gridText(GridAt(pos[0]), GridAt(pos[1])) + ", not in " + cellText + "'s " + gridText(gx, gy);
                        if (!force) return Fail("bad_op", why + " (move by position alone, or force)");
                        Warn(why);
                    } else if (!hasPos && !hasCur) {
                        Warn(formText + " has no DATA position");
                    }
                    target = cellText;
                }
            } else {
                return Fail("bad_parent", cellText + " is a CELL in neither an interior block nor a world");
            }
        } else {
            std::string wt = fromWorldText;
            if (!worldText.empty()) {
                uint32_t w;
                if (!ResolveForm(worldText, &w)) return false;
                std::string ty;
                int there = FormTypeOf(w, &ty);
                if (there == 0) return Fail("not_found", worldText + " is in neither " + doc.name() + " nor its masters");
                if (there > 0 && ty != "WRLD") return Fail("bad_parent", worldText + " is a " + ty + ", not a WRLD");
                wt = worldText;
            } else if (fromKind != CellKind::Grid && fromKind != CellKind::Persistent) {
                return Fail("bad_op", formText + " is not in a world: give cell, or world with the position");
            }
            if (persistent) {
                if (!PersistentCellFor(wt, &target)) return false;
            } else if (!GridCellFor(wt, GridAt(pos[0]), GridAt(pos[1]), &target)) {
                return false;
            }
        }
        // Where it is now (a copy may have moved paths and indexes).
        if (!FindUnique(formText, Value::Map(), &path, &stored)) return false;
        Path nowCell;
        if (!CellOfChild(path, &nowCell)) return Fail("internal", formText + " lost its cell");
        uint32_t nowCellId = doc.At(nowCell)->formId();
        uint32_t targetId;
        if (!ResolveForm(target, &targetId)) return false;
        std::vector<const Node*> chain;
        doc.At(path, &chain);
        bool samePlace = nowCellId == targetId && chain[chain.size() - 2]->groupType() == kind;
        bool samePos = !hasPos || (hasCur && std::memcmp(pos, cur, 12) == 0);
        if (samePlace && samePos) {
            Changed(formText, "unchanged", "cell");
            return true;
        }
        if (!samePlace) {
            Bytes xtel;
            if (SubOf(*doc.At(path), "XTEL", &xtel)) {
                Warn(formText + " is a door with a teleport (XTEL): its partner's XTEL and this one are kept; check the teleport markers' positions");
            }
            size_t children = EnableChildrenOf(stored);
            if (children) Warn(std::to_string(children) + " references here have " + formText + " as their enable parent (XESP); they stay where they are");
        }
        std::string fromText = FormKey(nowCellId);
        if (!PlaceRefUnder(formText, target, kind, flags, hasPos ? pos : nullptr)) return false;
        if (!samePlace) Changed(formText, "move-ref", "cell", fromText, target);
        if (hasPos && !samePos) {
            char a[96], b[96];
            snprintf(a, sizeof(a), "[%g, %g, %g]", cur[0], cur[1], cur[2]);
            snprintf(b, sizeof(b), "[%g, %g, %g]", pos[0], pos[1], pos[2]);
            Changed(formText, "set", "DATA.position", hasCur ? a : "", b);
        }
        return true;
    }

    // This plugin's placed references whose enable parent (XESP) is `stored`.
    size_t EnableChildrenOf(uint32_t stored) {
        size_t n = 0;
        std::function<void(const Node&)> walk = [&](const Node& x) {
            for (const auto& c : x.children) {
                if (c->isGroup) {
                    walk(*c);
                    continue;
                }
                if (!IsPlacedType(TypeOf(*c))) continue;
                Bytes xesp;
                if (SubOf(*c, "XESP", &xesp) && xesp.size() >= 4 && U32(xesp.data()) == stored) ++n;
            }
        };
        walk(doc.root());
        return n;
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
            if (counted && counted->width >= 4 && !(at > 0 && SigIs(b.subs[at - 1].sig, counted->count))) {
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
        if (scoped && counted && counted->width >= 4) {
            // The count right before this list.
            size_t c = at - 1;
            uint64_t n = gone ? 0 : b.subs[at].size / 4;
            if (counted->width < 8 && n >> (8 * counted->width)) {
                // not said, never wrapped; the list's length is judged by R-SHARED-002 (the op is refused if it grew)
            } else if (gone && !counted->keepZero) {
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
        if (!insertAt && (type == 2 || type == 3 || type == 4 || type == 5)) {
            // Interior blocks and sub-blocks are written in label order, 0 to 9, whatever order the cells came in.
            // Exterior ones too, by the unsigned label (x in the high word, y in the low word): the order of every
            // world of the five base masters (328 of 328 runs of more than one block or sub-block).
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

    // A new record into its group: appended, except a world's persistent cell (a CELL directly in the world's
    // children group), which goes first, before the blocks, where the Creation Kit and the Bethesda files have it.
    bool InsertInGroup(const Path& group, NodePtr rec) {
        const Node& g = *doc.At(group);
        if (g.groupType() == 1 && SigIs(rec->sig(), "CELL")) {
            doc.SetRoot(doc.Inserted(group, 0, std::move(rec)));
            return true;
        }
        return AppendRecord(group, std::move(rec));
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
            const bool masterWorld = wrld >> 24 < SelfIndex();
            if (BoolOr(op, "persistentCell", false)) {
                if (op.Find("grid")) return Fail("bad_op", "a persistent cell has no grid: give persistentCell or grid, not both");
                // A world has one persistent cell, directly under it: this plugin's, or its masters'.
                Path there;
                if (PersistentCellIn(doc, wrld, &there)) {
                    return Fail("persistent_cell_exists", parentText + " already has its persistent cell " + FormKey(doc.At(there)->formId()));
                }
                if (masterWorld) {
                    MasterHit hit;
                    uint32_t cell = 0;
                    int found = PersistentCellInMasters(wrld, &hit, &cell);
                    if (found > 0) {
                        return Fail("persistent_cell_exists", parentText + " already has its persistent cell " + FormKey(cell) + " (in " + hit.d->name() +
                                                                  "): copy-as-override it");
                    }
                    if (found < 0) Warn("not checked whether " + parentText + " already has a persistent cell in a master (give --data)");
                }
                *group = OwnedGroup(wp, 1, wrld);
                return true;
            }
            const Value* grid = op.Find("grid");
            if (!grid || grid->kind() != Value::Kind::List || grid->Items().size() != 2) {
                return Fail("bad_op", "an exterior CELL needs grid: [x, y]");
            }
            int64_t x = 0, y = 0;
            grid->Items()[0].ToInt(&x);
            grid->Items()[1].ToInt(&y);
            // One cell at a grid of a world: this plugin's, or its masters'.
            {
                std::string at = "(" + std::to_string(x) + ", " + std::to_string(y) + ")";
                Path there;
                if (GridCellIn(doc, wrld, static_cast<int32_t>(x), static_cast<int32_t>(y), &there)) {
                    return Fail("cell_exists", parentText + " already has a cell at grid " + at + ": " + FormKey(doc.At(there)->formId()));
                }
                if (masterWorld) {
                    MasterHit hit;
                    uint32_t cell = 0;
                    int found = GridCellInMasters(wrld, static_cast<int32_t>(x), static_cast<int32_t>(y), &hit, &cell);
                    if (found > 0) {
                        return Fail("cell_exists", parentText + " already has a cell at grid " + at + ": " + FormKey(cell) + " (in " + hit.d->name() +
                                                       "): copy-as-override it instead");
                    }
                    if (found < 0) Warn("not checked whether a master already has a cell at grid " + at + " of " + parentText + " (give --data)");
                }
            }
            Path kids = OwnedGroup(wp, 1, wrld);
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

    // An object ID asked for ("objectId", hex text or a number), as the rules on a plugin's own IDs allow it.
    bool ParseObjectId(const Value* want, uint32_t* id) {
        int64_t v = 0;
        if (want->IsString()) {
            const std::string& s = want->AsString();
            char* end = nullptr;
            v = strtoll(s.c_str(), &end, 16);
            while (*end == ' ' || *end == '\t') ++end;
            if (s.empty() || end != s.c_str() + s.size()) return Fail("bad_op", "objectId is not a hex object ID: " + JsonOf(*want));
        } else if (!OpInt(*want, &v)) {
            return Fail("bad_op", "objectId is a number or hex text, not " + JsonOf(*want));
        }
        if (v <= 0 || v > 0xFFFFFF) return Fail("bad_op", "objectId out of range");
        *id = static_cast<uint32_t>(v);
        return true;
    }

    bool CheckOwnId(uint32_t id) {
        if (id < 0x800 && e.version_ < kHedr171) return Fail("low_id_needs_171", "object IDs below 0x800 need HEDR 1.71");
        if (id < 0x800 && e.masters_.empty()) return Fail("low_id_needs_master", "a plugin with no masters reads IDs below 0x800 as the engine's own");
        if (IsLightSelf() && id > 0xFFF) {
            return Fail("light_full", doc.name() + " is light: object ID " + Hex6(id) + " is past 0xFFF");
        }
        return true;
    }

    // An object ID for a new record: the one asked for (objectId), or the next free one at or above 0x800 (0x001
    // in a light plugin with HEDR 1.71 and a master).
    // newNext: HEDR's next object ID afterwards, when it moves.
    bool AllocateId(const Value& op, uint32_t* out, std::optional<uint32_t>* newNext) {
        const auto& index = doc.Index();
        std::set<uint32_t> used;
        uint32_t self = SelfIndex();
        for (const auto& en : index)
            if (en.first >> 24 >= self) used.insert(en.first & 0xFFFFFF);
        uint32_t id;
        // HEDR's next object ID: the counter is its low 24 bits. The high byte is kept as found (the Bethesda
        // masters store FF there). Past FFFFFF nothing is left: no wrapping back to 0x800.
        const uint32_t nextStored = NextObjectId();
        const uint32_t nextHigh = nextStored & 0xFF000000u;
        const uint32_t next = nextStored & 0xFFFFFF;
        auto nextAfter = [&](uint32_t used1) { return nextHigh | std::min<uint32_t>(used1 + 1, 0xFFFFFF); };
        if (const Value* want = op.Find("objectId")) {
            if (!ParseObjectId(want, &id)) return false;
            if (used.count(id)) return Fail("id_in_use", "object ID " + Hex6(id) + " is already used here");
            if (id < 0x800 && e.version_ < kHedr171) return Fail("low_id_needs_171", "object IDs below 0x800 need HEDR 1.71");
            if (id < 0x800 && e.masters_.empty()) return Fail("low_id_needs_master", "a plugin with no masters reads IDs below 0x800 as the engine's own");
            if (id >= next) *newNext = nextAfter(id);
        } else {
            // From 0x800 up; a light plugin with HEDR 1.71 and a master from 0x001 up (its next object ID may sit below
            // 0x800, and the Creation Kit gives that ID out).
            id = std::max<uint32_t>(next, Light171() ? 0x001 : 0x800);
            // Past IDs records hold and IDs broken references here name (a new record there would be what they name).
            const std::set<uint32_t>& named = DanglingCached();
            while (id <= 0xFFFFFF && (used.count(id) || named.count(id))) ++id;
            if (id > 0xFFFFFF) return Fail("id_exhausted", "no object IDs left: every ID from HEDR's next object ID to FFFFFF is used");
            *newNext = nextAfter(id);
        }
        if (IsLightSelf() && id > 0xFFF) {
            return Fail("light_full", doc.name() + " is light: object ID " + Hex6(id) + " is past 0xFFF");
        }
        *out = id;
        return true;
    }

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
        if (edidValue && edidValue->IsString() && !EditorIdText(edidValue->AsString())) return false;
        if (t == "GMST" && !GmstEditorId(edidValue && edidValue->IsString() ? edidValue->AsString() : "", nullptr, false)) return false;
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
        if ((t == "LAND" || t == "NAVM") && (flags & 0x400)) return Fail("bad_op", t + " is never persistent: it sits in its cell's temporary group");
        // Where a cell child goes in a world: the persistent cell takes persistent references only (a reference
        // added there is persistent), and a persistent reference given a grid cell goes to the world's persistent
        // cell, made or copied first when needed (before this record's ID is taken).
        Value placed = op;
        if (IsCellChildType(t) && !StrOr(op, "parent", "").empty()) {
            const std::string parentText = StrOr(op, "parent", "");
            uint32_t cell;
            const std::vector<Path>* found = ResolveForm(parentText, &cell, true) ? doc.Find(cell) : nullptr;
            if (found && found->size() == 1 && TypeOf(*doc.At((*found)[0])) == "CELL") {
                uint32_t world = 0;
                CellKind kind = KindOfCell((*found)[0], &world);
                if (kind == CellKind::Persistent) {
                    if (!IsPlacedType(t)) return Fail("bad_parent", parentText + " is its world's persistent cell: a " + t + " belongs to a grid cell");
                    if (!(flags & 0x400)) {
                        flags |= 0x400;
                        Warn(t + " added to the world's persistent cell " + parentText + ": made persistent, as everything there is");
                    }
                } else if (kind == CellKind::Grid && IsPlacedType(t) && (flags & 0x400)) {
                    std::string pc;
                    if (!PersistentCellFor(FormKey(world), &pc)) return false;
                    placed.Set("parent", Value::Str(pc));
                    Warn(t + " is persistent: placed in the world's persistent cell " + pc + ", not in the grid cell " + parentText);
                }
            }
        }
        // An ID: the one asked for, or the next free one at or above 0x800 (AllocateId, shared with the record ops).
        uint32_t id;
        std::optional<uint32_t> newNext;
        if (!AllocateId(op, &id, &newNext)) return false;
        uint32_t self = SelfIndex();
        uint32_t formId = self << 24 | id;

        // Subrecords in order; add-sub's placing rules apply.
        OwnedBody b;
        const std::string newText = doc.name() + ":" + Hex6(formId);
        std::vector<Sig> placedSigs;  // the counts follow once every sub is in, whatever order they were given in
        auto addSub = [&](const Value& given) {
            Sig sig;
            if (!SigFrom(given.Find("sig"), &sig)) return Fail("bad_op", "each sub needs sig, four characters");
            // The op's language and force hold for its subs (a sub may give its own).
            Value spec = given;
            for (const char* k : {"language", "force"})
                if (!spec.Find(k) && op.Find(k)) spec.Set(k, *op.Find(k));
            if (!CheckLoadOnly(t, sig, spec, newText)) return false;
            Bytes bytes;
            if (!NewSubBytes(t, sig, spec, newText, &bytes)) return false;
            size_t at = b.subs.size();
            const OpResult before = res;
            if (e.data_->order.Of(t) && !PlaceNew(t, b, sig, spec, &at)) {
                // A subrecord the type holds at several places (PACK ANAM): the list is the record's order, so it goes
                // after the subs given before it, unless after / before says otherwise.
                if (res.code != "ambiguous_position" || spec.Find("after") || spec.Find("before")) return false;
                res = before;
                at = b.subs.size();
            }
            b.Insert(at, sig, std::move(bytes));
            if (std::find(placedSigs.begin(), placedSigs.end(), sig) == placedSigs.end()) placedSigs.push_back(sig);
            return true;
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

        // The Creation Kit stops on saving an exterior or persistent cell that has no DATA: such a cell is written with
        // the flags it is saved with (0x02, "has water"); an interior cell is written as given.
        if (t == "CELL" && !StrOr(op, "parent", "").empty() && FindSub(b, "DATA") == SIZE_MAX) {
            Value spec = Value::Map();
            spec.Set("sig", Value::Str("DATA"));
            spec.Set("raw", Value::Str("0200"));
            if (!addSub(spec)) return false;
        }

        for (const Sig& placed : placedSigs)
            if (!SyncCounts(t, b, placed)) return false;
        // A leveled list is written sorted by level, as add-sub keeps it (each entry with its COED).
        {
            bool moved = false;
            if (!SortLvloItems(t, b, &moved)) return Fail("order_semantic", t + " LVLO: the entries are not one run; give them one after another");
            if (moved) Changed(doc.name() + ":" + Hex6(formId), "add-record", "LVLO", "", "entries sorted by level");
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
        if (!GroupForNew(type, formId, flags, placed, &group)) return false;
        const bool danglingCurrent = e.danglingRoot_ && e.danglingRoot_ == doc.rootPtr();
        InsertInGroup(group, rec);
        if (t == "CELL" && StrOr(op, "parent", "").empty()) BumpIncc(+1);
        if (!RefreshHedr(newNext ? std::optional<uint32_t>(*newNext) : std::nullopt)) return false;
        // The broken-reference IDs AllocateId skips, kept current without a scan of the whole plugin: the new record
        // holds its own ID now, and adds the own IDs it names that no record holds. A COED +4 is a Global's FormID
        // only when its owner is an NPC_ (the ops' rule, through RemapTree), which FormIdsOf does not know: a new
        // NPC_ (it can make an earlier COED's +4 a Global) or a new record with a COED whose +4 is not none drops
        // the kept list, so the next AllocateId scans the whole plugin with that rule.
        bool coedNamesOne = t == "NPC_";
        for (const SubView& sv : b.subs) {
            if (coedNamesOne) break;
            if (SigIs(sv.sig, "COED") && sv.size >= kCoedGlobalOrRankOffset + 4 &&
                !CoedSecondIsNone(U32(sv.data + kCoedGlobalOrRankOffset)))
                coedNamesOne = true;
        }
        if (coedNamesOne) {
            e.danglingRoot_.reset();
        } else if (danglingCurrent) {
            e.dangling_.erase(id);
            std::vector<std::pair<Sig, uint32_t>> refs;
            const uint32_t lowest = (self == 0 || e.version_ < kHedr171) ? 0x800 : 0x001;
            if (e.FormIdsOf(*rec, &refs)) {
                for (const auto& [s, v] : refs) {
                    const uint32_t oid = v & 0xFFFFFF;
                    if (v == 0 || v >> 24 < self || oid < lowest) continue;
                    const std::vector<Path>* held = doc.Find(self << 24 | oid);
                    if (!held || held->empty()) e.dangling_.insert(oid);
                }
            }
            e.danglingRoot_ = doc.rootPtr();
        }
        res.newForm = doc.name() + ":" + Hex6(formId);
        Changed(res.newForm, "add-record", t, "", "");
        MissingFieldsWarning(t, b);
        return true;
    }

    // Editor IDs: one rule for every op that writes one (add-record, set, copy-as-new, duplicate). The text is
    // printable ASCII (bad_value); a game setting's (gmst_edid) is there, names a new setting only where the op makes
    // one, and keeps its first letter, which is the setting's value type; it is unique in the plugin (duplicate_edid,
    // CheckEditorIdFree).
    bool EditorIdText(const std::string& edid) {
        for (unsigned char ch : edid)
            if (ch < 0x20 || ch > 0x7E) return Fail("bad_value", "edid: printable ASCII only");
        return true;
    }
    // `before`: the editor ID the setting has now (set) or its source's (a copy); null for a new record. `override_`:
    // the record overrides a master's setting, which its editor ID names.
    bool GmstEditorId(const std::string& edid, const std::string* before, bool override_) {
        if (edid.empty()) return Fail("gmst_edid", "a game setting is named by its editor ID: it needs one (edid)");
        if (override_ && before && Lower(edid) != Lower(*before)) {
            return Fail("gmst_edid", "a game setting override is named by its editor ID (" + *before + "): renaming it makes another setting");
        }
        if (before && !before->empty() && tolower(static_cast<unsigned char>(edid[0])) != tolower(static_cast<unsigned char>((*before)[0]))) {
            return Fail("gmst_edid", "a game setting's first letter is its value type (" + before->substr(0, 1) + "): keep it");
        }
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

    // Subrecords the record lacks that field_order.csv marks `always`: a static read of the CK's save code showed no
    // condition on them. That is not proof a save writes them (base master records lack some), so the text says no
    // more. Only a warning: values for them are the caller's to choose.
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
        if (!missing.empty()) Warn(t + ": this record lacks these, which the Creation Kit's save code appears to write without a condition "
                                   "(some base game records lack such fields too): " + missing);
    }

    // --- FormID remapping --------------------------------------------------

    using ByteMap = std::function<uint32_t(uint32_t)>;

    struct RemapStats {
        bool undecodable = false;
        int unscanned = 0;  // subrecords with no decode, so no FormIDs found in them
        std::vector<std::string> possible;
        // COED +4 values that may be FormIDs, left as numbers because their owner's type could not be found (see
        // RemapRecord).
        std::vector<std::string> coedUnknown;
    };

    // A COED owner's record type, as found: found 1 (type set), 0 (no record holds it), -1 (can't tell); `why` says
    // what was missing when it is not 1.
    struct CoedOwner {
        std::string type;
        int found = 0;
        std::string why;
    };
    // COED owners (stored FormIDs) -> what was found (see CoedOwnerTypes).
    using CoedTypes = std::unordered_map<uint32_t, CoedOwner>;
    // Which unknown COED +4 values a real pass names in its warning (empty: none, as in a probe).
    using CoedNameIf = std::function<bool(uint32_t)>;
    static CoedNameIf ChangedBy(const ByteMap& map) {
        return [&map](uint32_t v) { return map(v) != v; };
    }

    // A plugin file's record types (FileTypes), read once per run. A file this editor already holds open is used as it
    // is; one opened here is let go once its types are read.
    std::shared_ptr<const FileTypes> TypesOfFile(const std::wstring& path) {
        skqe::platform::FileInfo fa;
        if (!skqe::platform::Stat(std::filesystem::path(path), &fa)) return nullptr;
        const uint64_t size = fa.size;
        const int64_t time = fa.writeTime;
        const std::wstring key = FileTypesKey(path);
        {
            std::lock_guard<std::mutex> lock(g_fileTypesMu);
            auto it = g_fileTypes.find(key);
            if (it != g_fileTypes.end() && it->second->size == size && it->second->time == time) return it->second;
        }
        const Document* d = nullptr;
        std::unique_ptr<Document> opened;
        if (auto it = e.sources_.find(path); it != e.sources_.end()) {
            d = it->second.get();
        } else {
            std::string why;
            opened = Document::Open(path, &why);
            if (!opened) return nullptr;
            d = opened.get();
        }
        auto ft = std::make_shared<FileTypes>();
        ft->size = size;
        ft->time = time;
        ft->masters = MastersOf(*d);
        std::function<void(const Node&)> walk = [&](const Node& n) {
            for (const auto& c : n.children) {
                if (c->isGroup) walk(*c);
                else if (!SigIs(c->sig(), "TES4")) ft->types.emplace(c->formId(), SigText(c->sig()));
            }
        };
        walk(d->root());
        std::lock_guard<std::mutex> lock(g_fileTypesMu);
        g_fileTypes[key] = ft;
        return ft;
    }
    std::wstring InDataFolder(const std::string& name) const {
        if (std::wstring over = InOverlay(name); !over.empty()) return over;
        if (e.dataDir_.empty()) return {};
        std::wstring path = e.dataDir_;
        if (path.back() != L'\\' && path.back() != L'/') path += L'\\';
        return path + WidenUtf8(name);
    }

    // apply-map on a dependent: an owner in the map's plugin (master index t). One the map renumbers is found by the
    // map row's type; without one, in a copy of the target that is identified: its CRC32 is the map's compacted one
    // (new ID) or original one (old ID), or it is the op's target_file (new ID: the copy the user names as the
    // compacted one, which apply-map then checks). A copy that can't be identified (a map without CRC32s and the data
    // folder's copy) gives no type: it may be either. One the map doesn't move has the same ID in both copies.
    struct CoedMapTarget {
        uint32_t t = UINT32_MAX;
        const std::unordered_map<uint32_t, uint32_t>* renum = nullptr;
        const MapDocument* m = nullptr;
        std::wstring copy;        // target_file, else the data folder's copy
        bool explicitFile = false;  // copy is target_file
        int copyIs = -2;          // -2 not looked at yet, 1 compacted, 0 original, -1 can't tell, -3 does not read
        std::unordered_map<uint32_t, std::string> rowTypes;  // old ID -> the map row's type
    } coedTarget_;

    // What the target's copy is (CoedMapTarget::copyIs), worked out once per op.
    int CoedTargetCopy() {
        CoedMapTarget& ct = coedTarget_;
        if (ct.copyIs != -2) return ct.copyIs;
        FileIdentity fid;
        if (ct.copy.empty() || !IdentityOf(ct.copy, &fid)) return ct.copyIs = -3;
        if (ct.m->compacted.known && fid.crc32 == ct.m->compacted.crc32) return ct.copyIs = 1;
        if (ct.m->original.known && fid.crc32 == ct.m->original.crc32) return ct.copyIs = 0;
        if (ct.explicitFile && (ct.m->compacted.known || ct.m->original.known)) {
            Warn("target_file " + Utf8Of(ct.copy) + " (CRC32 " + fid.crc32 + ") is neither the map's compacted nor its original copy: COED owners the map "
                 "moves are read in it at their new IDs, as the compacted copy it is given as");
        }
        return ct.copyIs = ct.explicitFile ? 1 : -1;
    }

    // A plugin file's master list, from its header record alone (cached for the run with the same key and checks as
    // FileTypes); null when it does not read.
    const std::vector<std::string>* MastersOfFile(const std::wstring& path) {
        struct Entry {
            uint64_t size = 0;
            int64_t time = 0;
            std::vector<std::string> masters;
        };
        static std::mutex mu;
        static std::map<std::wstring, std::unique_ptr<Entry>> cache;
        skqe::platform::FileInfo fa;
        if (!skqe::platform::Stat(std::filesystem::path(path), &fa)) return nullptr;
        const uint64_t size = fa.size;
        const int64_t time = fa.writeTime;
        const std::wstring key = FileTypesKey(path);
        std::lock_guard<std::mutex> lock(mu);
        auto& slot = cache[key];
        if (slot && slot->size == size && slot->time == time) return &slot->masters;
        // The header record: its 24-byte record header, then its data size of bytes.
        std::ifstream in(skqe::platform::FsPath(path), std::ios::binary);
        Bytes head(24);
        if (!in.read(reinterpret_cast<char*>(head.data()), 24)) return nullptr;
        const uint32_t dataSize = U32(head.data() + 4);
        if (dataSize > (64u << 20)) return nullptr;
        head.resize(24 + dataSize);
        if (!in.read(reinterpret_cast<char*>(head.data() + 24), dataSize)) return nullptr;
        std::string err;
        auto d = Document::FromMemory(head.data(), head.size(), "header", &err);
        if (!d) return nullptr;
        slot = std::make_unique<Entry>();
        slot->size = size;
        slot->time = time;
        slot->masters = MastersOf(*d);
        return &slot->masters;
    }

    // The type of the form `id` of a plugin file, as that file stores its own forms.
    static const std::string* OwnTypeIn(const FileTypes& ft, uint32_t id) {
        auto it = ft.types.find(static_cast<uint32_t>(ft.masters.size()) << 24 | id);
        return it == ft.types.end() ? nullptr : &it->second;
    }

    // A COED owner's record type: this plugin's own form (or its override of a master's), the map's plugin through the
    // map (coedTarget_), else the last of its masters in the data folder that holds it (the copy the game uses, as
    // build-db takes the last copy in load order). HEDR below 1.71: an object ID below 0x800 that is no form of the
    // map's plugin is Skyrim.esm's whatever its index (read from the data folder when Skyrim.esm is no master).
    CoedOwner CoedOwnerTypeOf(uint32_t stored) {
        CoedOwner out;
        uint32_t h = stored >> 24, id = stored & 0xFFFFFF;
        const uint32_t self = SelfIndex();
        auto found = [&](const std::string& type) {
            out.type = type;
            out.found = 1;
            return out;
        };
        if (h < self) {
            if (const auto* f = doc.Find(stored); f && !f->empty()) return found(TypeOf(*doc.At((*f)[0])));
        } else if (const auto* f = doc.Find(self << 24 | id); f && !f->empty()) {
            return found(TypeOf(*doc.At((*f)[0])));  // this plugin's own record, before the HEDR rule looks elsewhere
        }
        // The map's plugin first, by the stored index (as the FormID map itself reads the owner).
        if (h == coedTarget_.t && coedTarget_.renum) {
            CoedMapTarget& ct = coedTarget_;
            const std::string& name = e.masters_[h];
            auto moved = ct.renum->find(id);
            if (moved != ct.renum->end()) {
                if (auto rt = ct.rowTypes.find(id); rt != ct.rowTypes.end()) return found(rt->second);
                const int is = CoedTargetCopy();
                if (is == -3) {
                    out.found = -1;
                    out.why = "the map moves it and gives no type, and no copy of " + name + " to look in (give --data or --target-file)";
                    return out;
                }
                if (is == -1) {
                    out.found = -1;
                    const bool crcs = ct.m->compacted.known || ct.m->original.known;
                    out.why = "the map moves it and gives no type, and the copy of " + name + " in the data folder " +
                              (crcs ? std::string("matches neither the map's compacted nor its original CRC32 (another version of it)")
                                    : std::string("can't be told from the original (the map has no CRC32s; give --target-file with the compacted copy)"));
                    return out;
                }
                auto ft = TypesOfFile(ct.copy);
                if (!ft) {
                    out.found = -1;
                    out.why = "the map moves it and gives no type, and " + name + " does not read";
                    return out;
                }
                const uint32_t look = is == 1 ? moved->second : id;
                if (const std::string* t = OwnTypeIn(*ft, look)) return found(*t);
                out.why = "no record of " + name + " holds it (" + (is == 1 ? "new" : "old") + " ID " + Hex6(look) + ")";
                return out;
            }
            if (!ct.copy.empty()) {
                if (auto ft = TypesOfFile(ct.copy)) {
                    if (const std::string* t = OwnTypeIn(*ft, id)) return found(*t);
                }
            }
        }
        if (e.version_ < kHedr171 && id != 0 && id < 0x800) {
            uint32_t sky = UINT32_MAX;
            for (uint32_t i = 0; i < e.masters_.size(); ++i)
                if (Lower(e.masters_[i]) == "skyrim.esm") sky = i;
            if (sky == UINT32_MAX) {
                if (id == 0x14) return found("ACHR");
                std::wstring path = InDataFolder("Skyrim.esm");
                auto ft = path.empty() ? nullptr : TypesOfFile(path);
                if (!ft) {
                    out.found = -1;
                    out.why = "HEDR below 1.71 reads it as Skyrim.esm's, and " +
                              std::string(e.dataDir_.empty() ? "there is no data folder to read Skyrim.esm from (give --data)" : "Skyrim.esm is not in the data folder");
                    return out;
                }
                if (const std::string* t = OwnTypeIn(*ft, id)) return found(*t);
                out.why = "HEDR below 1.71 reads it as Skyrim.esm's, and no record of Skyrim.esm holds it";
                return out;
            }
            h = sky;
            stored = h << 24 | id;
            if (const auto* f = doc.Find(stored); f && !f->empty()) return found(TypeOf(*doc.At((*f)[0])));
        }
        if (h >= self) {
            const auto* f = doc.Find(self << 24 | id);
            if (!f || f->empty()) {
                out.why = "no record of " + doc.name() + " holds it";
                return out;
            }
            return found(TypeOf(*doc.At((*f)[0])));
        }
        if (id == 0x14 && Lower(e.masters_[h]) == "skyrim.esm") return found("ACHR");
        // The last master that holds it (its own file, or a later master overriding it).
        std::string missing;
        for (uint32_t m = self; m-- > h;) {
            std::wstring path = InDataFolder(e.masters_[m]);
            if (m != h && !path.empty()) {
                // A later master that doesn't have the owner's plugin as a master can't hold it: read by its header alone.
                const std::vector<std::string>* listed = MastersOfFile(path);
                bool lists = false;
                if (listed)
                    for (const auto& x : *listed) lists = lists || Lower(x) == Lower(e.masters_[h]);
                if (listed && !lists) continue;
            }
            auto ft = path.empty() ? nullptr : TypesOfFile(path);
            if (!ft) {
                if (missing.empty() || m == h) missing = e.masters_[m];
                continue;
            }
            // The owner's index in that file's own master list (the owner's own file: its own index).
            uint32_t index = static_cast<uint32_t>(ft->masters.size());
            if (m != h) {
                index = UINT32_MAX;
                for (size_t i = 0; i < ft->masters.size(); ++i)
                    if (Lower(ft->masters[i]) == Lower(e.masters_[h])) index = static_cast<uint32_t>(i);
                if (index == UINT32_MAX) continue;
            }
            auto it = ft->types.find(index << 24 | id);
            if (it == ft->types.end()) continue;
            return found(it->second);
        }
        if (!missing.empty()) {
            out.found = -1;
            out.why = e.dataDir_.empty() ? "no data folder to read " + missing + " from (give --data)" : missing + " is not in the data folder or does not read";
        } else {
            out.why = "no record of " + e.masters_[h] + " (or of a later master) holds it";
        }
        return out;
    }

    // The record type of every COED owner in this plugin whose +4 is not "none" (0, -1). COED +4 is a Global's FormID
    // when the owner is an NPC_, else a rank (skqe::CoedSecondKind). Worked out once per state of the plugin: every
    // probe and pass of an op on the same tree shares it.
    NodePtr coedRoot_;
    CoedTypes coedTypes_;
    const CoedTypes& CoedOwnerTypes() {
        if (coedRoot_ && coedRoot_ == doc.rootPtr()) return coedTypes_;
        CoedTypes types;
        std::function<void(const Node&)> walk = [&](const Node& n) {
            for (const auto& c : n.children) {
                if (c->isGroup) {
                    walk(*c);
                    continue;
                }
                const std::string rt = SigText(c->sig());
                if (!cat.Find(rt, "COED")) continue;
                Bytes scratch;
                const uint8_t* body;
                size_t size;
                if (!Document::PlainBody(*c, &scratch, &body, &size)) continue;
                ParsedBody parsed = ParseBody(body, size);
                if (parsed.issue != BodyIssue::None) continue;
                for (const SubView& sv : parsed.subs) {
                    if (!SigIs(sv.sig, "COED") || sv.size < kCoedGlobalOrRankOffset + 4) continue;
                    uint32_t owner = U32(sv.data + kCoedOwnerOffset);
                    if (owner == 0 || CoedSecondIsNone(U32(sv.data + kCoedGlobalOrRankOffset)) || types.count(owner)) continue;
                    types[owner] = CoedOwnerTypeOf(owner);
                }
            }
        };
        walk(doc.root());
        coedTypes_ = std::move(types);
        coedRoot_ = doc.rootPtr();
        return coedTypes_;
    }
    // Forget the owner types (the lookup rules changed, e.g. coedTarget_ was set).
    void ResetCoedOwnerTypes() { coedRoot_.reset(); }

    // Editor::CoedGlobalRefs: each record's COED whose +4 CoedSecondKind calls a Global, with the owner types above.
    std::unordered_map<const Node*, std::vector<FormRef>> CoedGlobalRefs() {
        const CoedTypes& types = CoedOwnerTypes();
        std::unordered_map<const Node*, std::vector<FormRef>> out;
        std::function<void(const Node&)> walk = [&](const Node& n) {
            for (const auto& c : n.children) {
                if (c->isGroup) {
                    walk(*c);
                    continue;
                }
                if (!cat.Find(SigText(c->sig()), "COED")) continue;
                Bytes scratch;
                const uint8_t* body;
                size_t size;
                if (!Document::PlainBody(*c, &scratch, &body, &size)) continue;
                ParsedBody parsed = ParseBody(body, size);
                if (parsed.issue != BodyIssue::None) continue;
                for (const SubView& sv : parsed.subs) {
                    if (!SigIs(sv.sig, "COED") || sv.size < kCoedGlobalOrRankOffset + 4) continue;
                    const uint32_t owner = U32(sv.data + kCoedOwnerOffset);
                    const uint32_t second = U32(sv.data + kCoedGlobalOrRankOffset);
                    if (owner == 0 || CoedSecondIsNone(second)) continue;
                    auto it = types.find(owner);
                    const std::string type = it != types.end() && it->second.found == 1 ? it->second.type : std::string();
                    if (CoedSecondKind(owner, type, second) != CoedSecond::Global) continue;
                    FormRef r;
                    r.sig = sv.sig;
                    r.path = "global_variable_or_rank";
                    r.value = second;
                    r.typed = true;
                    r.types = {"GLOB"};
                    out[c.get()].push_back(std::move(r));
                }
            }
        };
        walk(doc.root());
        return out;
    }

    // The same for one record copied from `src` (whose FormIDs `toHere` turns into this plugin's): the source's own
    // record (or its override) first, else the owner as this plugin will store it.
    CoedTypes CoedOwnerTypesOfCopy(const Node& rec, const Document& src, const ByteMap& toHere) {
        CoedTypes types;
        if (!cat.Find(SigText(rec.sig()), "COED")) return types;
        Bytes scratch;
        const uint8_t* body;
        size_t size;
        if (!Document::PlainBody(rec, &scratch, &body, &size)) return types;
        ParsedBody parsed = ParseBody(body, size);
        if (parsed.issue != BodyIssue::None) return types;
        for (const SubView& sv : parsed.subs) {
            if (!SigIs(sv.sig, "COED") || sv.size < kCoedGlobalOrRankOffset + 4) continue;
            uint32_t owner = U32(sv.data + kCoedOwnerOffset);
            if (owner == 0 || CoedSecondIsNone(U32(sv.data + kCoedGlobalOrRankOffset)) || types.count(owner)) continue;
            if (const auto* f = src.Find(owner); f && !f->empty()) {
                types[owner] = CoedOwner{TypeOf(*src.At((*f)[0])), 1, ""};
                continue;
            }
            types[owner] = CoedOwnerTypeOf(toHere(owner));
        }
        return types;
    }

    // A COED owner of a record about to be copied from `src` (its FormIDs as src stores them), before the masters the
    // copy needs are added: the source's own record (or override), the owner as copied when this plugin can name it,
    // else its plugin's file in the data folder.
    template <typename Mapped>
    CoedOwner SourceOwnerType(const Document& src, const std::vector<std::string>& srcMasters, uint32_t owner, Mapped& mapped) {
        if (const auto* f = src.Find(owner); f && !f->empty()) return CoedOwner{TypeOf(*src.At((*f)[0])), 1, ""};
        uint32_t here = owner;
        if (mapped(owner, &here)) return CoedOwnerTypeOf(here);
        const uint32_t h = owner >> 24;
        const std::string name = h < srcMasters.size() ? srcMasters[h] : src.name();
        std::wstring path = InDataFolder(name);
        auto ft = path.empty() ? nullptr : TypesOfFile(path);
        if (!ft) return CoedOwner{"", -1, e.dataDir_.empty() ? "no data folder to read " + name + " from (give --data)" : name + " is not in the data folder"};
        if (const std::string* t = OwnTypeIn(*ft, owner & 0xFFFFFF)) return CoedOwner{*t, 1, ""};
        return CoedOwner{"", 0, "no record of " + name + " holds it"};
    }

    // The warning for COED +4 values kept as numbers (RemapStats::coedUnknown), once per op.
    std::set<std::string> coedWarned_;
    void WarnCoedUnknown(std::vector<std::string> list) {
        list.erase(std::remove_if(list.begin(), list.end(), [&](const std::string& x) { return !coedWarned_.insert(x).second; }), list.end());
        if (list.empty()) return;
        std::sort(list.begin(), list.end());
        std::string some;
        for (size_t k = 0; k < list.size() && k < 10; ++k) some += (k ? "; " : "") + list[k];
        if (list.size() > 10) some += "; ...";
        Warn(std::to_string(list.size()) + " COED value(s) at +4 kept as numbers: +4 is a Global's FormID when the owner is an NPC_ and a "
             "faction rank otherwise, and the owner's type was not found: " + some);
    }

    // A record's FormIDs rewritten through `map`. Returns null when nothing
    // changed: the node, and its compressed bytes, stay as they are.
    // `coed`: COED owners' types (CoedOwnerTypes); without it every COED +4 stays a number. `nameIf`: which COED +4
    // values kept as numbers (owner's type not found) go into stats->coedUnknown; null in a probe, which names none.
    NodePtr RemapRecord(const Node& n, const std::string& rt, const ByteMap& map, bool localized,
                        const std::vector<uint32_t>* selfIds, uint32_t selfByte, RemapStats* stats,
                        const CoedTypes* coed = nullptr, const CoedNameIf* nameIf = nullptr) const {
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
            // COED +4: a Global's FormID when the owner is an NPC_ (the catalog can only call it a number).
            if (SigIs(s.sig, "COED") && st.decoded && s.size >= kCoedGlobalOrRankOffset + 4) {
                const uint32_t owner = U32(s.data + kCoedOwnerOffset);
                const uint32_t v = U32(s.data + kCoedGlobalOrRankOffset);
                const CoedOwner* found = nullptr;
                if (coed) {
                    auto it = coed->find(owner);
                    if (it != coed->end()) found = &it->second;
                }
                const CoedSecond kind = CoedSecondKind(owner, found && found->found == 1 ? found->type : std::string(), v);
                if (kind == CoedSecond::Global) {
                    formOffsets.insert(kCoedGlobalOrRankOffset);
                    uint32_t m = map(v);
                    if (m != v) {
                        if (copy.empty()) copy.assign(s.data, s.data + s.size);
                        PutU32(copy.data() + kCoedGlobalOrRankOffset, m);
                    }
                } else if (kind == CoedSecond::Unknown && nameIf && *nameIf && (*nameIf)(v)) {
                    char buf[64];
                    snprintf(buf, sizeof(buf), " COED owner %08X: +4 = %08X", owner, v);
                    stats->coedUnknown.push_back(rt + " " + Hex6(oldId) + buf + " (" +
                                                 (found && !found->why.empty() ? found->why : std::string("owner not looked up")) + ")");
                }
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
                        if (Coded().Coded(rt, SigText(s.sig), l.path)) continue;  // flags or an enumeration: no FormID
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
    // `nameIf` as RemapRecord's: set for a real renumbering (not a probe). COED +4 values kept as numbers because
    // their owner's type is not known, and that nameIf picks, are named in a warning (once per op: Impl lives for one).
    NodePtr RemapTree(const ByteMap& map, const std::vector<uint32_t>& selfIds, uint32_t selfByte, RemapStats* stats,
                      const CoedNameIf& nameIf = {}) {
        const CoedTypes& coed = CoedOwnerTypes();
        std::vector<const Node*> records;
        std::function<void(const Node&)> walk = [&](const Node& n) {
            for (const auto& c : n.children) {
                if (c->isGroup) {
                    walk(*c);
                } else {
                    records.push_back(c.get());
                    remapKeep_.push_back(c);  // (the pairs name it after the remap has replaced it)
                }
            }
        };
        walk(doc.root());
        std::vector<NodePtr> results(records.size());
        // Possible FormIDs are kept per record and joined in file order (at most 200 in all), so the list and its
        // length are the same on every run whatever thread read which record.
        std::vector<std::vector<std::string>> possible(records.size());
        std::vector<RemapStats> perThread(std::max(1u, std::thread::hardware_concurrency()));
        std::atomic<size_t> next{0};
        bool localized = e.localized_;
        auto work = [&](size_t slot) {
            RemapStats& s = perThread[slot];
            for (size_t i; (i = next++) < records.size();) {
                s.possible.clear();
                results[i] = RemapRecord(*records[i], SigText(records[i]->sig()), map, localized, &selfIds, selfByte, &s, &coed,
                                         &nameIf);
                if (!s.possible.empty()) possible[i] = std::move(s.possible);
            }
            s.possible.clear();
        };
        std::vector<std::thread> pool;
        for (size_t t = 1; t < perThread.size(); ++t) pool.emplace_back(work, t);
        work(0);
        for (auto& t : pool) t.join();
        for (const auto& s : perThread) stats->undecodable = stats->undecodable || s.undecodable;
        std::vector<std::string> coedUnknown;
        for (const auto& s : perThread) coedUnknown.insert(coedUnknown.end(), s.coedUnknown.begin(), s.coedUnknown.end());
        WarnCoedUnknown(std::move(coedUnknown));
        for (auto& p : possible) {
            for (auto& line : p) {
                if (stats->possible.size() >= 200) break;
                stats->possible.push_back(std::move(line));
            }
        }
        // The FormID each node had before the op, read before the moves below are written (a record an earlier remap of this op made
        // goes on with its origin).
        for (size_t i = 0; i < records.size(); ++i)
            if (results[i]) {
                auto was = remapOriginId_.find(records[i]);
                remapOriginId_[results[i].get()] = was != remapOriginId_.end() ? was->second : OriginOf(records[i]->formId());
            }
        if (nameIf) {  // (a real remap, not a probe whose result is thrown away)
            // Who is who after the remap: read from the origins before it, written at once (a swap of two FormIDs).
            std::map<uint32_t, uint32_t> moved;
            std::set<uint32_t> left;
            for (size_t i = 0; i < records.size(); ++i)
                if (results[i] && results[i]->formId() != records[i]->formId()) {
                    moved[results[i]->formId()] = OriginOf(records[i]->formId());
                    left.insert(records[i]->formId());
                }
            for (uint32_t id : left) idOrigin_.erase(id);
            idLeft_.insert(left.begin(), left.end());
            for (const auto& [now, was] : moved) idOrigin_[now] = was;
        }
        std::unordered_map<const Node*, NodePtr> replaced;
        for (size_t i = 0; i < records.size(); ++i)
            if (results[i]) {
                replaced[records[i]] = results[i];
                remapKeep_.push_back(results[i]);

                auto from = remapPairs_.find(records[i]);  // remapped before in this op: the first one it was
                remapPairs_[results[i].get()] = from == remapPairs_.end() ? records[i] : from->second;
            }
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
        std::wstring w = skqe::platform::FromUtf8(name);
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
    bool InMastersGroup() const { return InMasterGroup(doc); }

    // `start` as a master of this plugin, followed through the masters' own masters (their files in `dir`): a chain
    // that comes back to this plugin, or to a plugin already on it, is a circle, and no load order puts every master
    // before its dependents (master_order, force or not). A file that can't be read ends its chain unjudged.
    bool RefuseMasterCircle(const std::string& start, const std::wstring& dir) {
        std::vector<std::string> chain{doc.name()};
        std::set<std::string> done;
        std::function<bool(const std::string&)> visit = [&](const std::string& n) -> bool {
            const std::string low = Lower(n);
            for (size_t k = 0; k < chain.size(); ++k) {
                if (Lower(chain[k]) != low) continue;
                std::string text;
                for (size_t j = k; j < chain.size(); ++j) text += chain[j] + " -> ";
                return Fail("master_order", "masters in a circle: " + text + n + " (each has the next as a master): no load order puts every "
                                                "master before the plugins that depend on it");
            }
            if (done.count(low)) return true;
            MasterFacts f;
            std::string why;
            if (!FactsOf(n, dir, &f, &why)) {
                done.insert(low);
                return true;
            }
            chain.push_back(n);
            for (const auto& m : f.masters)
                if (!visit(m)) return false;
            chain.pop_back();
            done.insert(low);
            return true;
        };
        return visit(start);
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
        if (!RefuseMasterCircle(name, dir)) return false;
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
    bool AddMaster(const std::string& name, bool force, const std::wstring& dir, bool atEnd, bool fileSize = false) {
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
                return Fail("needs_data", "add-master needs the folder that holds the masters (data, or --data) to place " + name +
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
        NodePtr root = RemapTree(map, selfIds, oldSelf, &stats, ChangedBy(map));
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
                // 0: what shipped files hold; with fileSize, the master's file size (as an older Creation Kit wrote it).
                Bytes size(8, 0);
                if (fileSize && !dir.empty()) {
                    std::wstring w = skqe::platform::FromUtf8(name);
                    std::wstring file = dir;
                    if (!file.empty() && file.back() != L'\\' && file.back() != L'/') file += L'\\';
                    file += w;
                    skqe::platform::FileInfo fa;
                    if (skqe::platform::Stat(std::filesystem::path(file), &fa)) {
                        uint64_t s = fa.size;
                        for (int k = 0; k < 8; ++k) size[k] = static_cast<uint8_t>(s >> (8 * k));
                    }
                }
                b.Insert(at + 1, MakeSig("DATA"), std::move(size));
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
        std::wstring w = skqe::platform::FromUtf8(d);
        return w;
    }

    // Clean masters: every master nothing in the plugin points at leaves the list, the last first, and the
    // indexes above it move down. "Points at" = a FormID the catalog marks (record and group-label FormIDs
    // included); a null FormID points at nothing.
    bool OpCleanMasters(const Value& op) {
        if (IsLeFormat()) return Fail("le_format", doc.name() + " has HEDR 0.94, the older (Legendary Edition) format: convert it before editing its masters");
        bool force = BoolOr(op, "force", false);
        // keep: masters that stay even when nothing points at them.
        std::set<std::string> keep;
        if (const Value* k = op.Find("keep")) {
            if (k->kind() != Value::Kind::List) return Fail("bad_op", "keep is a list of master names");
            for (const Value& name : k->Items()) {
                if (name.kind() != Value::Kind::String) return Fail("bad_op", "keep is a list of master names");
                keep.insert(Lower(name.AsString()));
            }
        }
        // Masters nothing points at that the plugin still needs: by the winners of what it overrides or links into (ops_masters.inc).
        const bool report = BoolOr(op, "report", false);
        masterKeeps_.clear();
        std::map<size_t, MasterKeepNote> needed;
        std::map<size_t, std::string> unjudged;
        std::map<size_t, std::string> byPointer;  // report: the first use of a master a FormID points at
        {
            std::set<size_t> candidates;
            for (size_t m = 0; m < e.masters_.size(); ++m) {
                if (keep.count(Lower(e.masters_[m]))) continue;
                if (MasterUsed(static_cast<uint32_t>(m))) {
                    if (report) {
                        std::vector<std::string> first;
                        UsesOf(static_cast<uint32_t>(m), &first, 1);
                        byPointer[m] = first.empty() ? std::string() : first.front();
                    }
                    continue;
                }
                candidates.insert(m);
            }
            if (BoolOr(op, "winners", true)) {
                if (!MasterWinnerNeeds(op, candidates, &needed, &unjudged)) return false;
                // The masters left to take out may hold the copies the plugin's own road path list was routed over (nvpp_route).
                std::set<size_t> removable;
                for (size_t m : candidates)
                    if (!needed.count(m) && !unjudged.count(m)) removable.insert(m);
                if (!MasterRouteNeeds(op, removable, &needed, &unjudged)) return false;
            }
        }
        if (report) {
            for (size_t m = 0; m < e.masters_.size(); ++m) {
                if (byPointer.count(m)) masterKeeps_.push_back({e.masters_[m], 1, byPointer[m]});
                else if (needed.count(m)) masterKeeps_.push_back(needed[m]);
            }
        }
        std::vector<std::string> removed;
        // Removing from the end keeps the lower indexes the ones judged above.
        for (int m = static_cast<int>(e.masters_.size()) - 1; m >= 0; --m) {
            uint32_t mm = static_cast<uint32_t>(m);
            if (keep.count(Lower(e.masters_[mm]))) continue;
            if (MasterUsed(mm)) continue;
            if (auto n = needed.find(mm); n != needed.end()) {
                res.notes.push_back(e.masters_[mm] + " is kept although nothing points at it (" + (n->second.reason.empty() ? "rule " + std::to_string(n->second.rule) : n->second.reason) + "): " + n->second.example);
                continue;
            }
            if (auto u = unjudged.find(mm); u != unjudged.end()) {
                Warn(e.masters_[mm] + " is kept although nothing points at it: " + u->second +
                     "; give --data (and --load-order) so it can be judged, name it in keep, or take it out with remove-master");
                continue;
            }
            std::string name = e.masters_[m];
            std::string low;
            if (e.masters_.size() == 1 && !(low = OwnLowIdUse()).empty()) {
                // The last master stays while an own object ID below 0x800 is in use (as remove-master refuses).
                Warn(name + " is kept although nothing points at it: " + low + ", and with no masters left it would read as one of the engine's own forms");
                continue;
            }
            if (!RemoveMasterAt(mm, force)) return false;
            removed.push_back(name);
            Changed(doc.name(), "clean-masters", name, std::to_string(mm), "");
        }
        if (removed.empty()) Changed(doc.name(), "unchanged", "masters", "", "");
        return true;
    }

    // A stored FormID points at master `mm`: its index is mm, or (HEDR below 1.71, where every object ID below
    // 0x800 reads as Skyrim.esm's whatever index it is stored under) mm is Skyrim.esm and the object ID is below
    // 0x800. A null FormID points at nothing.
    struct MasterPointer {
        uint32_t mm;
        bool lowToSkyrim;
        bool operator()(uint32_t v) const {
            if (v == 0) return false;
            if (v >> 24 == mm) return true;
            uint32_t id = v & 0xFFFFFF;
            return lowToSkyrim && id != 0 && id < 0x800;
        }
    };
    MasterPointer PointsAt(uint32_t mm) const {
        return MasterPointer{mm, e.version_ < kHedr171 && mm < e.masters_.size() && Lower(e.masters_[mm]) == "skyrim.esm"};
    }

    // Anything in the plugin points at master `mm`: a FormID the catalog marks (record and group-label FormIDs
    // included), as PointsAt reads it.
    bool MasterUsed(uint32_t mm) {
        std::atomic<bool> used{false};
        MasterPointer at = PointsAt(mm);
        ByteMap probe = [&used, at](uint32_t v) {
            if (at(v)) used = true;
            return v;
        };
        RemapStats probeStats;
        RemapTree(probe, {}, SelfIndex(), &probeStats);
        return used;
    }

    // An own object ID below 0x800 in use: a record of this plugin, or a FormID stored under its own index (or past the
    // master list, which the game reads as its own). Empty: none. With no masters left the game would read any of them
    // as one of the engine's own forms.
    std::string OwnLowIdUse() {
        std::vector<uint32_t> own = SelfObjectIds();
        if (!own.empty() && own.front() < 0x800) return "own record " + Hex6(own.front()) + " is below 0x800";
        const uint32_t self = SelfIndex();
        std::mutex mu;
        uint32_t first = 0;
        ByteMap probe = [&](uint32_t v) {
            uint32_t id = v & 0xFFFFFF;
            if (v >> 24 >= self && id != 0 && id < 0x800) {
                std::lock_guard<std::mutex> lock(mu);
                if (!first || id < first) first = id;
            }
            return v;
        };
        RemapStats probeStats;
        RemapTree(probe, {}, self, &probeStats);
        return first ? "a FormID names own object ID " + Hex6(first) + ", below 0x800" : "";
    }

    // Master `mm` leaves the list (nothing may point at it any more) and the indexes above it move down. The last
    // master never leaves while an own object ID below 0x800 is in use (low_id_needs_master).
    bool RemoveMasterAt(uint32_t mm, bool force) {
        if (e.masters_.size() == 1) {
            std::string low = OwnLowIdUse();
            if (!low.empty()) {
                return Fail("low_id_needs_master", low + ": with no masters left it would read as one of the engine's own forms");
            }
        }
        uint32_t oldSelf = SelfIndex();
        ByteMap down = [mm, oldSelf](uint32_t v) {
            uint32_t h = v >> 24;
            if (h <= mm || h > oldSelf) return v;
            return (h - 1) << 24 | (v & 0xFFFFFF);
        };
        std::vector<uint32_t> selfIds = SelfObjectIds();
        RemapStats stats;
        // An unknown-owner +4 pointing into the removed master is named; under index 0 only from 0x20 up, as a rank (a
        // small number) reads as index 0 and no Global of Skyrim.esm is below 0x35.
        NodePtr root = RemapTree(down, selfIds, oldSelf, &stats,
                                 [&down, mm](uint32_t v) { return (v >> 24 == mm && (mm != 0 || v >= 0x20)) || down(v) != v; });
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
        MasterPointer at = PointsAt(mm);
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
                bool overrides = !tes4 && at(c->formId());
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
                                if (at(v)) sigs.insert(SigText(parsed.subs[i].sig));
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
        if (!RemoveMasterAt(mm, force)) return false;
        Changed(doc.name(), "remove-master", stored, std::to_string(mm), "");
        return true;
    }

    // Every FormID of master `mm` points at the same object ID in `target` instead. With the masters' files
    // (data, or --data), each such form must exist in the target's file with the same record type (force: a
    // warning). Overrides of mm's forms become overrides of the target's.
    static bool IsBaseMaster(const std::string& name) {
        const std::string low = Lower(name);
        return low == "skyrim.esm" || low == "update.esm" || low == "dawnguard.esm" || low == "hearthfires.esm" || low == "dragonborn.esm";
    }

    bool RedirectMaster(uint32_t mm, const std::string& target, const Value& op) {
        bool force = BoolOr(op, "force", false);
        std::string from = e.masters_[mm];
        if (Lower(target) == Lower(from)) return Fail("bad_op", "redirect names the master being removed");
        if (Lower(target) == Lower(doc.name())) return Fail("bad_op", "a plugin cannot be its own master");
        if (IsBaseMaster(from)) {
            if (!force) {
                return Fail("base_master", from + " is a base master of the game (Skyrim.esm, Update.esm and the three DLCs load first, in a "
                                                  "fixed order, and their forms are their own): its FormIDs are not another file's; force to redirect anyway");
            }
            Warn(from + " is a base master: its FormIDs now point at " + target + " (force)");
        }
        std::wstring dir = DataDir(op);
        bool listed = false;
        for (const auto& m : e.masters_) listed = listed || Lower(m) == Lower(target);
        if (listed && !dir.empty() && !RefuseMasterCircle(target, dir)) return false;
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
            // Without the target's file nothing says the redirected forms exist there, or are of the same type.
            if (!force) {
                return Fail("needs_data", "the forms of " + from + " can't be checked against " + target +
                                              " (its file is not in the data folder): give data or --data, or force to redirect unchecked");
            }
            Warn("the forms were not checked against " + target + " (its file is not in the data folder; forced)");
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
        NodePtr root = RemapTree(map, idList, mm, &stats, ChangedBy(map));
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
        std::wstring w = skqe::platform::FromUtf8(name);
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
        if (dir.empty()) return Fail("needs_data", "sort-masters needs the folder that holds the masters (data, or --data)");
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
        for (size_t i = 0; i < n; ++i)
            if (!RefuseMasterCircle(e.masters_[i], dir)) return false;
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
        NodePtr root = RemapTree(map, SelfObjectIds(), self, &stats, ChangedBy(map));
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
        return AddMaster(StrOr(op, "name", ""), BoolOr(op, "force", false), DataDir(op), at == "end", BoolOr(op, "fileSize", false));
    }

    // --- copy-as-override --------------------------------------------------

    Document* Source(const std::string& utf8Path) {
        std::wstring w = skqe::platform::FromUtf8(utf8Path);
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

    // copy-as-new: the new record's object ID (the plugin's own index is added once the masters are settled).
    struct AsNew {
        uint32_t objectId = 0;
        std::optional<uint32_t> newNext;
        uint32_t* formId = nullptr;  // out: the new FormID
    };

    // Copies a source record here, group chain and parents included. With asNew, the record becomes a new form of
    // this plugin at asNew->objectId instead of an override; its parents still come as overrides.
    bool CopyOne(const Document& src, const Path& srcPath, const std::vector<std::string>& srcMasters, bool localizedSrc,
                 const std::string& asked, bool replace, bool force, bool parentOnly, const AsNew* asNew = nullptr) {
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
        if (!asNew) needOwner(rec->formId());  // a new form is this plugin's own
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
                // COED +4 of an NPC_ owner is a Global's FormID: its plugin is needed too.
                const SubView& s = parsed.subs[i];
                if (SigIs(s.sig, "COED") && traces[i].decoded && s.size >= kCoedGlobalOrRankOffset + 4) {
                    const uint32_t owner = U32(s.data + kCoedOwnerOffset), v = U32(s.data + kCoedGlobalOrRankOffset);
                    if (owner != 0 && !CoedSecondIsNone(v) &&
                        CoedSecondKind(owner, SourceOwnerType(src, srcMasters, owner, mapped).type, v) == CoedSecond::Global)
                        needOwner(v);
                }
            }
        }
        for (const std::string& m : needed) {
            if (!AddMaster(m, force, copyMasterDir, false)) return false;
        }

        uint32_t targetId = 0;
        if (asNew) {
            targetId = SelfIndex() << 24 | asNew->objectId;
            *asNew->formId = targetId;
        } else if (!mapped(rec->formId(), &targetId)) {
            return Fail("master_missing", "cannot map " + asked);
        }
        if (asNew && rt == "CELL") {
            // An interior cell: the block and sub-block of its new ID, as add-record places one; no children.
            Path group;
            if (!GroupForNew(rec->sig(), targetId, rec->flags(), Value::Map(), &group)) return false;
            NodePtr copy = BuildCopy(src, *rec, rt, srcMasters, mapped, localizedSrc, targetId);
            if (!copy) return false;
            auto c = std::make_shared<Node>(*copy);
            SetU32(c.get(), 12, targetId);
            AppendRecord(group, c);
            BumpIncc(+1);
            if (!RefreshHedr(asNew->newNext)) return false;
            Changed(doc.name() + ":" + Hex6(targetId), "copy-as-new", rt, asked);
            return true;
        }
        if (const auto* there = asNew ? nullptr : doc.Find(targetId)) {
            if (parentOnly) return true;  // the parent is already here
            if (!replace) return Fail("already_here", asked + " is already in " + doc.name() + "; give replace to overwrite it");
            if (there->size() != 1) return Fail("duplicate_form", asked + " occurs several times here");
            NodePtr copy = BuildCopy(src, *rec, rt, srcMasters, mapped, localizedSrc);
            if (!copy) return false;
            PutRecord((*there)[0], copy);
            copiedFrom_[targetId] = rec;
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
                const std::string parentKey = FormKeyIn(src, srcMasters, g.groupLabel());
                CopySource alt;
                const Value mine = preparedOp_;  // (the hook prepares another source: this one's state goes back after it)
                const bool hooked = parentSource_ && parentSource_(parentKey, &alt);
                if (parentRefused_) {  // (the hook refused: a winner it could not read)
                    parentRefused_ = false;
                    return false;
                }
                const bool other = hooked && alt.doc != &src;
                // the winning copy of the parent, with its own masters and text state
                const bool ok = other ? CopyOne(*alt.doc, alt.path, alt.masters, alt.localized, parentKey, false, force, true)
                                      : CopyOne(src, ownerPath, srcMasters, localizedSrc, parentKey, false, force, true);
                if (other && !ok && res.code == "master_not_found")
                    res.message = alt.doc->name() + " wins " + parentKey + " (a parent of " + asked + ") and needs a master that is not available: " + res.message;
                if (hooked) {
                    CopySource back;
                    const bool failed = !res.ok;
                    if (!failed && !PrepareSource(mine, "copy-as-override", &back)) return false;
                }
                if (!ok) return false;
                // Masters may have been added: labels and paths move.
                if (!mapped(g.groupLabel(), &label)) return Fail("master_missing", "cannot map a group label");
                const std::vector<Path>* owners = doc.Find(label);
                if (!owners || owners->empty()) return Fail("bad_source", "parent record did not copy");
                group = OwnedGroup((*owners)[0], type, label);
                continue;
            }
            group = ChildGroup(group, type, label);
        }
        NodePtr copy = BuildCopy(src, *rec, rt, srcMasters, mapped, localizedSrc, asNew ? targetId : 0);
        if (!copy) return false;
        if (asNew) {
            auto c = std::make_shared<Node>(*copy);
            SetU32(c.get(), 12, targetId);
            InsertInGroup(group, c);
            if (!RefreshHedr(asNew->newNext)) return false;
            Changed(doc.name() + ":" + Hex6(targetId), "copy-as-new", rt, asked);
            return true;
        }
        InsertInGroup(group, copy);
        if (rt == "CELL" && chain.size() >= 2 && chain[chain.size() - 2]->isGroup && chain[chain.size() - 2]->groupType() == 3) BumpIncc(+1);
        if (!RefreshHedr()) return false;
        if (!SyncOnam(rt, rec->flags(), targetId, true)) return false;
        copiedFrom_[targetId] = rec;  // (every record a copy writes, the parents that come with it too)
        Changed(asked, "copy-as-override", rt);
        return true;
    }

    std::string FormKeyIn(const Document& d, const std::vector<std::string>& masters, uint32_t v) const {
        uint32_t h = v >> 24;
        return (h < masters.size() ? masters[h] : d.name()) + ":" + Hex6(v);
    }

    template <typename Mapped>
    NodePtr BuildCopy(const Document& src, const Node& rec, const std::string& rt, const std::vector<std::string>&, Mapped& mapped,
                      bool localizedSrc, uint32_t newFormId = 0) {
        ByteMap map = [&](uint32_t v) {
            uint32_t out = v;
            mapped(v, &out);
            return out;
        };
        RemapStats stats;
        // COED +4 follows its Global when the owner is an NPC_ (looked up in the source, else here); an owner whose
        // type is not found leaves a value the copy changes (or can't place: its index means another plugin here)
        // named in a warning. A Global whose plugin this plugin can't name is said too (CopyOne adds that master, so
        // only a refused master gets here).
        const CoedTypes coed = CoedOwnerTypesOfCopy(rec, src, map);
        const CoedNameIf nameIf = [&mapped](uint32_t v) {
            uint32_t o = v;
            return !mapped(v, &o) || o != v;
        };
        NodePtr changed = RemapRecord(rec, rt, map, localizedSrc, nullptr, 0, &stats, &coed, &nameIf);
        WarnCoedUnknown(std::move(stats.coedUnknown));
        {
            Bytes scratch;
            const uint8_t* body;
            size_t size;
            if (Document::PlainBody(rec, &scratch, &body, &size)) {
                ParsedBody parsed = ParseBody(body, size);
                for (const SubView& s : parsed.subs) {
                    if (!SigIs(s.sig, "COED") || s.size < kCoedGlobalOrRankOffset + 4) continue;
                    const uint32_t owner = U32(s.data + kCoedOwnerOffset), v = U32(s.data + kCoedGlobalOrRankOffset);
                    auto it = coed.find(owner);
                    uint32_t o = v;
                    if (it == coed.end() || CoedSecondKind(owner, it->second.found == 1 ? it->second.type : std::string(), v) != CoedSecond::Global ||
                        mapped(v, &o))
                        continue;
                    char buf[96];
                    snprintf(buf, sizeof(buf), "COED owner %08X: +4 = %08X", owner, v);
                    Warn(rt + " " + Hex6(rec.formId()) + " " + buf + " is a Global of a plugin that is no master of " + doc.name() +
                         ": copied as it was, so it names another plugin's form here");
                }
            }
        }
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
        if (newFormId) SetU32(c.get(), 12, newFormId);  // a new form: its text changes are listed under it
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
    bool fromOwnTables = false;                // duplicate: the source is this plugin, its tables as the ops left them
    bool copyTablesChecked = false;

    // This plugin's tables of copyLanguage can take a copy's text: checked when the first text needs them, so a copy
    // with no text needs no tables (copy-as-override, copy-as-new and duplicate alike).
    bool CopyTablesWritable() {
        if (copyTablesChecked) return true;
        if (!CheckTablesForWrite(copyLanguage)) return false;
        NoteWrites(copyLanguage);
        copyTablesChecked = true;
        return true;
    }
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
                // The field's own table only: text in another table is not this field's (MissingSourceText names it).
                if (const std::string* found = inlineFrom->FindOwn(id, cls)) text = *found;
                else if (!MissingSourceText(*inlineFrom, where, std::max(StringsClassIndex(cls), 0), id)) return false;
            }
            // The table's bytes as they are (a Windows-1252 entry too), then the NUL.
            std::string hex = "raw:";
            for (unsigned char ch : text) {
                char two[3];
                snprintf(two, sizeof(two), "%02X", ch);
                hex += two;
            }
            hex += "00";
            std::string err;
            if (!EncodeLeaf(*l->pattern, Value::Str(hex), nullptr, 0, false, out, &err, true)) return Fail("bad_value", err);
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
            bool id0FromOwn = false;  // text from this plugin's own table: its bytes are already in its encoding
            if (localizedSrc) {
                if (s.size != 4 || l->offset != 0) {
                    return Fail("localized_damage", "the source's " + where + " is " + std::to_string(s.size) +
                                                        " byte(s), not a 4-byte string ID (text written inline under the flag)");
                }
                uint32_t id = U32(s.data);
                if (id && fromOwnTables) {
                    // duplicate: the text the record shows now, from this plugin's tables as the ops left them.
                    id0FromOwn = true;
                    if (!CopyTablesWritable()) return false;
                    const LanguageTables& t = Tables(copyLanguage);
                    auto it = t.raw[cls].find(id);
                    bool twice = t.found[cls].conflicts.count(id) != 0;
                    if (it == t.raw[cls].end() || twice) {
                        std::string why = twice ? "is listed twice with different text in " + t.found[cls].Where()
                                                : "has no text in the " + std::string(StringsExt(cls)) + " table";
                        if (!forceMissingText) {
                            return Fail(twice ? "strings_damaged" : "string_missing",
                                        where + ": string ID " + std::to_string(id) + " " + why + "; force to write it empty");
                        }
                        Warn(where + ": string ID " + std::to_string(id) + " " + why + ": written empty");
                    } else {
                        text = it->second;
                    }
                } else if (id) {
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
            if (!CopyTablesWritable()) return false;
            if (!(localizedSrc && id0FromOwn)) {
                // Text from inline bytes (UTF-8 now) or another plugin's table: in this table's encoding.
                std::string utf8 = localizedSrc ? TextToUtf8(reinterpret_cast<const uint8_t*>(text.data()), text.size()) : text;
                if (!TextForTable(copyLanguage, cls, utf8, where, &text)) return false;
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

    // The source of a copy: the plugin, its masters, and the record asked for.
    struct CopySource {
        Document* doc = nullptr;
        std::vector<std::string> masters;
        bool localized = false;
        Path path;
    };

    // A form named as a source names it (Owner.esm:XXXXXX, or the stored FormID in hex), as that source stores it.
    static bool StoredIn(const std::string& srcName, const std::vector<std::string>& srcMasters, const std::string& formText, uint32_t* stored) {
        size_t colon = formText.rfind(':');
        if (colon == std::string::npos) {
            *stored = static_cast<uint32_t>(strtoul(formText.c_str(), nullptr, 16));
            return true;
        }
        std::string owner = Lower(formText.substr(0, colon));
        uint32_t id = static_cast<uint32_t>(strtoul(formText.c_str() + colon + 1, nullptr, 16));
        // (a source that lists one master twice: the last of them, as the lookup always took it)
        bool found = false;
        for (size_t i = 0; i < srcMasters.size(); ++i) {
            if (Lower(srcMasters[i]) == owner) {
                *stored = static_cast<uint32_t>(i) << 24 | id;
                found = true;
            }
        }
        if (found) return true;
        if (owner == Lower(srcName)) {
            *stored = static_cast<uint32_t>(srcMasters.size()) << 24 | id;
            return true;
        }
        return false;
    }

    // finalize-navmesh only: where the parent record (a cell, a world) of a copied door or navmesh comes from. Given the parent's
    // form (Owner.esm:XXXXXX), it names the plugin that wins it among the plugins the finalize reads, as the Creation Kit takes it,
    // not the plugin the door came from. Empty outside finalize-navmesh: the parent comes from the record's own plugin.
    std::function<bool(const std::string&, CopySource*)> parentSource_;
    Value preparedOp_;
    bool parentRefused_ = false;  // the hook refused the copy (res says why)

    // Puts a parent-source hook in place for a scope and takes it out again (the one that was there before comes back).
    struct ParentSourceScope {
        std::function<bool(const std::string&, CopySource*)>* slot;
        std::function<bool(const std::string&, CopySource*)> prev;
        ParentSourceScope(std::function<bool(const std::string&, CopySource*)>* s, std::function<bool(const std::string&, CopySource*)> fn) : slot(s), prev(*s) { *slot = std::move(fn); }
        ~ParentSourceScope() { *slot = std::move(prev); }
        ParentSourceScope(const ParentSourceScope&) = delete;
        ParentSourceScope& operator=(const ParentSourceScope&) = delete;
    };

    bool PrepareSource(const Value& op, const char* opName, CopySource* cs) {
        const std::string& fromPath = StrOr(op, "from", "");
        const std::string& formText = StrOr(op, "form", "");
        if (fromPath.empty()) return Fail("bad_op", std::string(opName) + " needs from, a plugin path");
        Document* src = Source(fromPath);
        if (!src) return false;
        // What an earlier copy of the same op set (another source, localized or not) must not leak into this one: an op that copies
        // from several plugins (drop-navmesh) would otherwise write a plain source's text through a localized source's rules.
        inlineFrom = nullptr;
        fromTables = nullptr;
        localizeInto = false;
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
            localizeInto = true;
            copyLanguage = language;
        }
        // The form is named as the source names it.
        uint32_t stored = 0;
        if (!StoredIn(src->name(), srcMasters, formText, &stored)) return Fail("not_found", formText + ": not in " + src->name() + "'s masters");
        preparedOp_ = op;  // (a copy that takes a parent from another plugin puts this source's state back by it)
        const auto* paths = src->Find(stored);
        if (!paths || paths->empty()) return Fail("not_found", formText + " is not in " + src->name());
        cs->doc = src;
        cs->masters = std::move(srcMasters);
        cs->localized = localizedSrc;
        cs->path = (*paths)[0];
        return true;
    }

    bool OpCopy(const Value& op) {
        CopySource cs;
        if (!PrepareSource(op, "copy-as-override", &cs)) return false;
        // (CopyOne notes each record it writes in copiedFrom_)
        return CopyOne(*cs.doc, cs.path, cs.masters, cs.localized, StrOr(op, "form", ""), BoolOr(op, "replace", false),
                       BoolOr(op, "force", false), false);
    }

    // --- copy-as-new, duplicate ---------------------------------------------

    // Types a copy as a new form is refused for: the header, one-per-master or engine records, and records whose
    // copy would be a second one of something there can only be one of (a cell's landscape; a navmesh with no
    // entry in the navmesh info map).
    bool RefuseNewCopyOf(const std::string& rt, const char* opName) {
        if (rt == "TES4" || rt == "NAVI" || rt == "PLYR") return Fail("bad_type", std::string(opName) + ": a " + rt + " can't be copied as a new form");
        if (rt == "LAND") return Fail("bad_type", std::string(opName) + ": a cell holds one LAND; a new one needs a new cell");
        if (rt == "NAVM") return Fail("bad_type", std::string(opName) + ": a new navmesh needs its navmesh info map entry, which is not kept here");
        return true;
    }

    // The new form's editor ID: "edid" when given ("" drops it), else the source's. Refused when it is the editor ID
    // of a record already in this plugin. A game setting's editor ID names it and its value type: a copy needs a
    // new one with the same first letter.
    bool NewEdid(const Value& op, const std::string& rt, const std::string& srcEdid, std::optional<std::string>* set,
                 std::string* final) {
        if (const Value* v = op.Find("edid")) {
            if (!v->IsString()) return Fail("bad_op", "edid must be text");
            *set = v->AsString();
            *final = v->AsString();
            if (!EditorIdText(*final)) return false;
        } else {
            *final = srcEdid;
        }
        if (rt == "GMST") {
            if (!set->has_value() || final->empty() || Lower(*final) == Lower(srcEdid)) {
                return Fail("gmst_edid", "a game setting is named by its editor ID: a copy needs a new one (edid)");
            }
            if (!GmstEditorId(*final, &srcEdid, false)) return false;
        }
        // One rule for every op that writes an editor ID (add-record, set, the copies): duplicate_edid.
        if (!final->empty() && !CheckEditorIdFree(*final, 0)) {
            res.message += "; give edid (a new one, or \"\" for none)";
            return false;
        }
        return true;
    }

    // `n` with its EDID replaced ("" removes it).
    NodePtr WithEdid(const Node& n, const std::string& edid) {
        OwnedBody b;
        if (!LoadBody(n, &b)) return nullptr;
        size_t i = FindSub(b, "EDID");
        if (edid.empty()) {
            if (i != SIZE_MAX) b.subs.erase(b.subs.begin() + i);
        } else {
            Bytes raw(edid.begin(), edid.end());
            raw.push_back(0);
            if (i != SIZE_MAX) b.Replace(i, std::move(raw));
            else b.Insert(0, MakeSig("EDID"), std::move(raw));
        }
        return WithBody(n, b);
    }

    bool ApplyNewEdid(uint32_t formId, const std::optional<std::string>& set) {
        if (!set) return true;
        const auto* paths = doc.Find(formId);
        if (!paths || paths->size() != 1) return Fail("internal", "the new record is not where it was put");
        NodePtr c = WithEdid(*doc.At((*paths)[0]), *set);
        if (!c) return false;
        PutRecord((*paths)[0], c);
        return true;
    }

    // The group a record sits in, by the chain from the root ([root, ..., group, record]).
    static uint32_t ParentGroupType(const std::vector<const Node*>& chain) {
        return chain.size() >= 2 && chain[chain.size() - 2]->isGroup ? chain[chain.size() - 2]->groupType() : UINT32_MAX;
    }

    bool OpCopyAsNew(const Value& op) {
        CopySource cs;
        if (!PrepareSource(op, "copy-as-new", &cs)) return false;
        const std::string& formText = StrOr(op, "form", "");
        if (Lower(cs.doc->name()) == Lower(doc.name())) {
            // The source is this plugin's own file (by file ID, so a hard link counts): a duplicate, from the record
            // as it is now. Another file of the same name is refused: its own forms and this plugin's carry one name,
            // so "Name.esp:XXXXXX" can't say which plugin's record is meant, and the remapping can't tell them apart.
            skqe::platform::FileIdentity a{}, b{};
            const bool same = !doc.path().empty() && FileIdOf(doc.path(), &a) && FileIdOf(cs.doc->path(), &b) && a.volume == b.volume && a.index == b.index;
            if (!same) {
                return Fail("same_name_source", StrOr(op, "from", "") + " is another file named " + doc.name() +
                                                    ", like the plugin being edited: its records and this plugin's can't be told apart; rename one, "
                                                    "or name this plugin's own file to duplicate its record");
            }
            Value dup = op;
            dup.Set("op", Value::Str("duplicate"));
            return OpDuplicate(dup);
        }
        std::vector<const Node*> chain;
        const Node* rec = cs.doc->At(cs.path, &chain);
        std::string rt = TypeOf(*rec);
        if (!RefuseNewCopyOf(rt, "copy-as-new")) return false;
        if (rec->flags() & kFlagDeleted) return Fail("deleted_source", formText + " is deleted in " + cs.doc->name() + ": there is nothing to copy");
        if (rt == "CELL" && ParentGroupType(chain) != 3) {
            return Fail("exterior_cell", formText + " is an exterior or persistent world cell: a copy would be a second cell at its place in the world");
        }
        std::string srcEdid = EditorIdOf(*rec);
        std::optional<std::string> set;
        std::string finalEdid;
        if (!NewEdid(op, rt, srcEdid, &set, &finalEdid)) return false;
        AsNew an;
        if (!AllocateId(op, &an.objectId, &an.newNext)) return false;
        uint32_t formId = 0;
        an.formId = &formId;
        if (!CopyOne(*cs.doc, cs.path, cs.masters, cs.localized, formText, false, BoolOr(op, "force", false), false, &an)) return false;
        if (!ApplyNewEdid(formId, set)) return false;
        res.newForm = doc.name() + ":" + Hex6(formId);
        // The source's own editor ID, kept, while its plugin is a master here: two forms of one name in a load order.
        if (!set && !finalEdid.empty()) {
            uint32_t h = rec->formId() >> 24;
            const std::string& owner = h < cs.masters.size() ? cs.masters[h] : cs.doc->name();
            for (const auto& m : e.masters_) {
                if (Lower(m) == Lower(owner)) {
                    Warn("editor ID \"" + finalEdid + "\" kept: " + formText + " in " + owner + ", a master of this plugin, has it too (two forms with one editor ID in the load order); give edid to choose another");
                    break;
                }
            }
        }
        if (rt == "INFO" || rt == "DIAL") Warn(rt + ": the topic's INFO count (TIFC) is left as it was");
        return true;
    }

    // Editor IDs for duplicate's naming: the name with ASCII a-z upper-cased (the Creation Kit's string pool folds
    // only these and compares with _stricmp) -> the name's bytes as stored.
    using EdidSet = std::unordered_map<std::string, std::string>;

    static std::string AsciiFold(std::string s) {
        for (char& c : s)
            if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        return s;
    }

    // A record's EDID bytes as stored, up to the first NUL (never re-encoded); "" when none.
    static std::string RawEditorIdOf(const Node& n) {
        Bytes scratch;
        const uint8_t* body;
        size_t size;
        if (!Document::PlainBody(n, &scratch, &body, &size)) return {};
        ParsedBody parsed = ParseBody(body, size);
        for (const auto& sub : parsed.subs)
            if (SigIs(sub.sig, "EDID")) return std::string(reinterpret_cast<const char*>(sub.data), strnlen(reinterpret_cast<const char*>(sub.data), sub.size));
        return {};
    }

    // Every editor ID of a file (the first record holding a name keeps it).
    static void CollectEditorIds(const Node& n, EdidSet* out) {
        for (const auto& c : n.children) {
            if (c->isGroup) {
                CollectEditorIds(*c, out);
            } else if (!SigIs(c->sig(), "TES4")) {
                std::string id = RawEditorIdOf(*c);
                if (!id.empty()) out->emplace(AsciiFold(id), id);
            }
        }
    }

    // The editor IDs of every master the Creation Kit loads with this plugin: its masters and theirs, read from the
    // data folder (each file once a run), in load order: the masters in the plugin's list order, each after its own
    // masters (they load first), each file once. `unread`: masters that could not be read (no data folder, or not
    // there).
    void MasterEditorIds(std::vector<const EdidSet*>* sets, std::vector<std::string>* unread) {
        std::set<std::string> seen;
        std::function<void(const std::string&)> visit = [&](const std::string& name) {
            if (!seen.insert(Lower(name)).second) return;
            Document* d = DataDocument(name);
            if (!d) {
                unread->push_back(name);
                return;
            }
            for (const std::string& m : MastersOf(*d)) visit(m);
            const std::wstring path = DataPath(name);
            auto it = e.fileEdids_.find(path);
            if (it == e.fileEdids_.end()) {
                EdidSet names;
                CollectEditorIds(d->root(), &names);
                it = e.fileEdids_.emplace(path, std::move(names)).first;
            }
            sets->push_back(&it->second);
        };
        for (const std::string& m : e.masters_) visit(m);
    }

    // The Creation Kit's EditorID__StripInvalidChars: every byte outside A-Z a-z 0-9 _ & % removed.
    static std::string StripEditorId(const std::string& s) {
        std::string out;
        for (char c : s)
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '&' || c == '%') out += c;
        return out;
    }

    // The editor ID the Creation Kit gives a duplicate of a record whose EDID bytes are `src`:
    // 1. MakeUniqueEditorID on the source's name: trailing digits (from the second byte on) come off and their value
    //    n is kept (else n = 0); "DUPLICATE" follows the stem unless the name holds that word (ASCII case ignored);
    //    then n + 1, n + 2, ... as at least 3 digits, up to the first name no loaded file has.
    // 2. SetEditorID on the copy strips every byte outside A-Z a-z 0-9 _ & %. When the stripped name is taken, the
    //    name of the form holding it goes through step 1 instead, and that is the copy's name.
    // Loaded files: this plugin (copies made earlier included), its masters and theirs. Names compare as the
    // string pool compares them (ASCII case folded only). The Creation Kit's buffer holds 259 bytes.
    bool DuplicateName(const std::string& src, std::string* out) {
        EdidSet own;
        CollectEditorIds(doc.root(), &own);
        std::vector<const EdidSet*> masters;
        std::vector<std::string> unread;
        MasterEditorIds(&masters, &unread);
        // The name a loaded file holds `name` under (the first loaded keeps it in the Creation Kit's map); null: free.
        auto holder = [&](const std::string& name) -> const std::string* {
            const std::string key = AsciiFold(name);
            for (const EdidSet* m : masters)
                if (auto it = m->find(key); it != m->end()) return &it->second;
            if (auto it = own.find(key); it != own.end()) return &it->second;
            return nullptr;
        };
        // A name as stored, for a message (its bytes read as the plugin's text, Windows-1252).
        auto shown = [](const std::string& s) { return TextToUtf8(reinterpret_cast<const uint8_t*>(s.data()), s.size()); };
        auto makeUnique = [&](const std::string& s, std::string* name) {
            // The Creation Kit copies the name, and writes each candidate, into a 260-byte buffer: 259 bytes and the
            // NUL, counted before stripping.
            if (s.size() > 259) {
                return Fail("edid_too_long", "editor ID " + shown(s) + " is " + std::to_string(s.size()) +
                                                 " bytes: the Creation Kit's duplicate copies it into a 260-byte buffer (259 bytes and the end mark), "
                                                 "so it can't make a name from it; give edid");
            }
            size_t start = std::string::npos;
            for (size_t i = s.size(); i-- > 1;) {
                if (s[i] < '0' || s[i] > '9') break;
                start = i;
            }
            long long n = 0;
            std::string stem = s;
            if (start != std::string::npos) {
                std::string digits = s.substr(start);
                const size_t nz = digits.find_first_not_of('0');
                digits = nz == std::string::npos ? "0" : digits.substr(nz);
                if (digits.size() > 10 || std::stoll(digits) >= INT_MAX) {
                    return Fail("edid_number_too_large", "editor ID " + shown(s) + ": its number is too large to count on from; give edid");
                }
                n = std::stoll(digits);
                stem = s.substr(0, start);
            }
            const bool addWord = AsciiFold(s).find("DUPLICATE") == std::string::npos;
            for (;;) {
                if (++n > INT_MAX) return Fail("edid_number_too_large", "editor ID " + shown(s) + ": no free number left; give edid");
                std::string num = std::to_string(n);
                if (num.size() < 3) num.insert(0, 3 - num.size(), '0');
                *name = stem + (addWord ? "DUPLICATE" : "") + num;
                if (name->size() > 259) {
                    return Fail("edid_too_long", "editor ID " + shown(s) + " (" + std::to_string(s.size()) + " bytes) gives " + shown(*name) +
                                                     ", " + std::to_string(name->size()) +
                                                     " bytes before the Creation Kit strips it: over the 259 bytes its 260-byte name buffer holds "
                                                     "(with the end mark), so the Creation Kit can't make it; give edid");
                }
                if (!holder(*name)) return true;
            }
        };
        std::string made;
        if (!makeUnique(src, &made)) return false;
        std::string name = StripEditorId(made);
        if (const std::string* h = holder(name)) {
            const std::string held = *h;
            if (!makeUnique(held, &name)) return false;
        }
        if (!unread.empty()) {
            std::string list;
            for (const std::string& m : unread) list += (list.empty() ? "" : ", ") + m;
            Warn("editor ID " + name + " chosen from this plugin's names only: the masters' editor IDs were not read (" + list +
                 (e.dataDir_.empty() ? ": no data folder" : ": not in the data folder, or unreadable") + "); a master may have it");
        }
        *out = name;
        return true;
    }

    bool OpDuplicate(const Value& op) {
        const std::string& formText = StrOr(op, "form", "");
        Path path;
        uint32_t stored;
        if (!FindUnique(formText, op, &path, &stored)) return false;
        std::vector<const Node*> chain;
        const Node& node = *doc.At(path, &chain);
        NodePtr keepAlive = doc.rootPtr();  // chain views the current tree
        std::string rt = TypeOf(node);
        if (!RefuseNewCopyOf(rt, "duplicate")) return false;
        if (node.flags() & kFlagDeleted) return Fail("deleted_record", formText + " is a deleted record: there is nothing to copy");
        bool cell = rt == "CELL";
        if (cell && ParentGroupType(chain) != 3) {
            return Fail("exterior_cell", formText + " is an exterior or persistent world cell: a copy would be a second cell at its place in the world");
        }
        std::string srcEdid = EditorIdOf(node);
        std::optional<std::string> set;
        std::string finalEdid;
        if (!op.Find("edid") && rt != "GMST" && !srcEdid.empty()) {
            // No edid: named as the Creation Kit names a duplicate. (A game setting still needs edid; a record with
            // no editor ID gives a copy with none.)
            if (!DuplicateName(RawEditorIdOf(node), &finalEdid)) return false;
            set = finalEdid;
        } else if (!NewEdid(op, rt, srcEdid, &set, &finalEdid)) {
            return false;
        }
        uint32_t id;
        std::optional<uint32_t> newNext;
        if (!AllocateId(op, &id, &newNext)) return false;
        uint32_t formId = SelfIndex() << 24 | id;
        // The same bytes under a new FormID; nothing in it is remapped (same plugin, same masters).
        auto c = std::make_shared<Node>(node);
        c->span = nullptr;
        c->spanSize = 0;
        SetU32(c.get(), 12, formId);
        if (e.localized_) {
            // As copy-as-override and copy-as-new into a localized plugin: each text field gets a new string ID
            // holding the same text, so an edit of one record's text never shows in the other.
            std::string lang;
            if (!LanguageOf(op, &lang)) return false;
            copyLanguage = lang;
            forceMissingText = BoolOr(op, "force", false);
            fromOwnTables = true;
            bool done = LocalizeCopy(c.get(), rt, true);
            fromOwnTables = false;
            if (!done) return false;
        }
        NodePtr rec = c;
        if (set) {
            rec = WithEdid(*c, *set);
            if (!rec) return false;
        }
        Path group(path.begin(), path.end() - 1);
        if (cell && !GroupForNew(node.sig(), formId, node.flags(), Value::Map(), &group)) return false;
        AppendRecord(group, rec);
        if (cell) BumpIncc(+1);
        if (!RefreshHedr(newNext)) return false;
        res.newForm = doc.name() + ":" + Hex6(formId);
        res.reportEditorId = true;
        res.newEditorId = finalEdid;
        Changed(res.newForm, "duplicate", rt, formText);
        if (rt == "INFO" || rt == "DIAL") Warn(rt + ": the topic's INFO count (TIFC) is left as it was");
        return true;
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
        const bool withChildren = BoolOr(op, "withChildren", false), force = BoolOr(op, "force", false);
        if (hasKids && !withChildren) {
            return Fail("has_children", formText + " has a child group; give withChildren to remove it too");
        }
        // The child group goes whole (withChildren): overrides in it leave the plugin (their masters' records show
        // again) and leave ONAM; own records in it go only while nothing outside the group points at them (as
        // remove-override; force removes them anyway).
        std::vector<std::tuple<std::string, uint32_t, uint32_t>> kidsGone;
        if (hasKids) {
            const uint32_t self = SelfIndex();
            std::set<const Node*> removed{&node};
            std::set<uint32_t> ownKids;
            std::map<uint32_t, std::string> ownText;
            std::function<void(const Node&)> walk = [&](const Node& n) {
                for (const auto& c : n.children) {
                    if (c->isGroup) {
                        walk(*c);
                        continue;
                    }
                    removed.insert(c.get());
                    kidsGone.emplace_back(TypeOf(*c), c->flags(), c->formId());
                    if (c->formId() >> 24 >= self) {
                        ownKids.insert(c->formId() & 0xFFFFFF);
                        ownText[c->formId() & 0xFFFFFF] = TypeOf(*c) + " " + FormKey(c->formId());
                    }
                }
            };
            walk(*parent.children[idx + 1]);
            if (!ownKids.empty()) {
                int unscanned = 0;
                auto refs = ReferencersOf(ownKids, removed, &unscanned);
                if (!refs.empty()) {
                    res.referencedBy.clear();
                    for (const auto& [who, targets] : refs) {
                        std::string line = who + " ->";
                        for (uint32_t t : targets) line += " " + ownText[t];
                        res.referencedBy.push_back(line);
                    }
                    if (!force) {
                        return Fail("referenced", std::to_string(refs.size()) + " record(s) here point at own records of " + formText +
                                                      "'s child group (see referencedBy, \"referencer -> target\"): removing them would leave those "
                                                      "pointing at nothing. Repoint or remove them first, or force");
                    }
                    Warn(std::to_string(refs.size()) + " record(s) here still point at own records removed with the child group (forced; see referencedBy)");
                }
                if (unscanned) Warn(std::to_string(unscanned) + " subrecord(s) here could not be read, so references in them were not looked for");
            }
        }
        auto dropKids = [&](const Path& up) {
            if (!hasKids) return;
            Path kids = up;
            kids.push_back(static_cast<uint32_t>(idx + 1));
            doc.SetRoot(doc.Replaced(kids, nullptr));
        };
        if (own) {
            Path up(path.begin(), path.end() - 1);
            dropKids(up);
            doc.SetRoot(doc.Replaced(path, nullptr));
            PruneEmpty(up);
            if (interior) BumpIncc(-1);
            if (!RefreshHedr()) return false;
            // A freed ID at or above the next object ID that references here still name: the counter goes past it
            // (a light 1.71 plugin: to its lowest free ID past every such ID), so no new record takes it.
            {
                const uint32_t now = NextObjectId(), freed = stored & 0xFFFFFF;
                if (freed >= (now & 0xFFFFFF)) {
                    std::set<uint32_t> named = DanglingOwnRefs();
                    if (named.count(freed)) {
                        uint32_t want = Light171() ? LightNextId(named, SelfObjectIds()) : std::min<uint32_t>(freed + 1, 0xFFFFFF);
                        if (want > (now & 0xFFFFFF)) {
                            if (!RefreshHedr((now & 0xFF000000u) | want)) return false;
                            Changed(doc.name(), "delete-record", "HEDR next object ID", Hex6(now & 0xFFFFFF), Hex6(want));
                        }
                    }
                }
            }
            for (const auto& [t, f, id] : kidsGone)
                if (!SyncOnam(t, f, id, false)) return false;
            Changed(formText, "remove-record", rt);
            if (!kidsGone.empty()) Changed(formText, "remove-children", rt, "", std::to_string(kidsGone.size()) + " record(s)");
            Warn("references to " + formText + " elsewhere are not touched");
            return true;
        }
        // An override: it stays as a deleted record. What the Creation Kit
        // writes: placed references keep EDID, VMAD, NAME; CELL, WRLD and DIAL
        // keep their bodies; anything else is a header.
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
        if (hasKids) {
            // The child group goes; the deleted record keeps its place (children are after it).
            Path up(path.begin(), path.end() - 1);
            dropKids(up);
            if (!RefreshHedr()) return false;
            for (const auto& [t, f, id] : kidsGone)
                if (!SyncOnam(t, f, id, false)) return false;
            Changed(formText, "remove-children", rt, "", std::to_string(kidsGone.size()) + " record(s)");
            Warn(formText + ": a master's " + rt + " deleted with its children here: the master's own children stay in the master, under a "
                                                     "deleted parent (unsafe in game; the overrides of them here were removed, their masters' records show again)");
        }
        if (!SyncOnam(rt, node.flags(), stored, false)) return false;
        Changed(formText, "delete-override", rt);
        if (IsPlacedType(rt)) Warn(formText + ": deleting a placed reference breaks anything that reaches it at runtime; marking it Initially Disabled is the safe form");
        return true;
    }

    // Every record of this plugin outside `skip` with one of the own object IDs `targets` in a field the catalog
    // marks as a FormID, or in a COED +4 that is a Global's FormID or may be one (owner's type not found): ("TYPE
    // Owner:XXXXXX EditorID", the targets it points at). unscanned: subrecords nothing could be read from.
    std::vector<std::pair<std::string, std::vector<uint32_t>>> ReferencersOf(const std::set<uint32_t>& targets, const std::set<const Node*>& skip,
                                                                              int* unscanned) {
        const uint32_t self = SelfIndex();
        std::vector<const Node*> records;
        std::function<void(const Node&)> walk = [&](const Node& n) {
            for (const auto& c : n.children) {
                if (c->isGroup) walk(*c);
                else if (!SigIs(c->sig(), "TES4") && !skip.count(c.get())) records.push_back(c.get());
            }
        };
        walk(doc.root());
        std::vector<std::set<uint32_t>> hit(records.size());
        std::vector<char> maybeHit(records.size(), 0);
        std::vector<RemapStats> perThread(std::max(1u, std::thread::hardware_concurrency()));
        std::atomic<size_t> next{0};
        bool localized = e.localized_;
        const CoedTypes& coed = CoedOwnerTypes();  // a COED Global of an NPC_ owner points at its GLOB too
        auto work = [&](size_t slot) {
            for (size_t i; (i = next++) < records.size();) {
                std::set<uint32_t> found;
                ByteMap probe = [&](uint32_t v) {
                    if (v != 0 && v >> 24 >= self && targets.count(v & 0xFFFFFF)) found.insert(v & 0xFFFFFF);
                    return v;
                };
                // A COED +4 whose owner's type is not known and that equals a target may be a Global's FormID: counted
                // as a reference, as it is when the owner is known to be an NPC_.
                const CoedNameIf maybe = [&](uint32_t v) {
                    if (v >> 24 >= self && targets.count(v & 0xFFFFFF)) {
                        found.insert(v & 0xFFFFFF);
                        maybeHit[i] = 1;
                    }
                    return false;
                };
                RemapRecord(*records[i], SigText(records[i]->sig()), probe, localized, nullptr, 0, &perThread[slot], &coed, &maybe);
                hit[i] = std::move(found);
            }
        };
        std::vector<std::thread> pool;
        for (size_t t = 1; t < perThread.size(); ++t) pool.emplace_back(work, t);
        work(0);
        for (auto& t : pool) t.join();
        *unscanned = 0;
        for (const auto& s : perThread) *unscanned += s.unscanned + (s.undecodable ? 1 : 0);
        std::vector<std::pair<std::string, std::vector<uint32_t>>> out;
        for (size_t i = 0; i < records.size(); ++i) {
            if (hit[i].empty()) continue;
            std::string edid = EditorIdOf(*records[i]);
            out.emplace_back(SigText(records[i]->sig()) + " " + FormKey(records[i]->formId()) + (edid.empty() ? "" : " " + edid) +
                                 (maybeHit[i] ? " (a COED +4 that equals it; its owner's type was not found, so it may be a Global's FormID)" : ""),
                             std::vector<uint32_t>(hit[i].begin(), hit[i].end()));
        }
        return out;
    }

    // remove-override: the record leaves the plugin entirely (no deleted stub), with groups left empty. Meant for
    // overrides: the master's record shows through again. Own records go the same way (the form itself, or with
    // withChildren every own record in its child group) only when nothing else in the plugin points at them.
    bool OpRemoveOverride(const Value& op) {
        const std::string& formText = StrOr(op, "form", "");
        Path path;
        uint32_t stored;
        if (!FindUnique(formText, op, &path, &stored)) return false;
        std::vector<const Node*> chain;
        const Node& node = *doc.At(path, &chain);
        NodePtr keepAlive = doc.rootPtr();  // chain views the current tree
        std::string rt = TypeOf(node);
        const uint32_t self = SelfIndex();
        bool own = stored >> 24 >= self;
        const Node& parent = *chain[chain.size() - 2];
        size_t idx = path.back();
        bool hasKids = idx + 1 < parent.children.size() && parent.children[idx + 1]->isGroup &&
                       parent.children[idx + 1]->groupLabel() == stored &&
                       (parent.children[idx + 1]->groupType() == 1 || parent.children[idx + 1]->groupType() == 6 ||
                        parent.children[idx + 1]->groupType() == 7);
        bool interior = rt == "CELL" && ParentGroupType(chain) == 3;
        bool withChildren = hasKids && BoolOr(op, "withChildren", false);
        if (hasKids && !withChildren && !own) {
            return Fail("has_children", formText + " has a child group; give withChildren to remove it too");
        }
        // Every record that goes, and the own ones among them: what points at those must not be left dangling.
        std::set<const Node*> removed{&node};
        std::vector<std::tuple<std::string, uint32_t, uint32_t>> gone{{rt, node.flags(), stored}};
        std::set<uint32_t> ownGone;
        std::map<uint32_t, std::string> ownText;
        auto noteOwn = [&](const Node& r) {
            if (r.formId() >> 24 < self) return;
            ownGone.insert(r.formId() & 0xFFFFFF);
            ownText[r.formId() & 0xFFFFFF] = TypeOf(r) + " " + FormKey(r.formId());
        };
        noteOwn(node);
        if (withChildren) {
            std::function<void(const Node&)> walk = [&](const Node& n) {
                for (const auto& c : n.children) {
                    if (c->isGroup) {
                        walk(*c);
                        continue;
                    }
                    removed.insert(c.get());
                    gone.emplace_back(TypeOf(*c), c->flags(), c->formId());
                    noteOwn(*c);
                }
            };
            walk(*parent.children[idx + 1]);
        }
        if (!ownGone.empty()) {
            int unscanned = 0;
            // References from records that go too don't count.
            auto refs = ReferencersOf(ownGone, removed, &unscanned);
            if (!refs.empty()) {
                bool onlySelf = true;
                for (const auto& [who, targets] : refs)
                    for (uint32_t t : targets)
                        if (!own || t != (stored & 0xFFFFFF)) onlySelf = false;
                res.referencedBy.clear();
                for (const auto& [who, targets] : refs) {
                    std::string line = who;
                    if (!onlySelf) {
                        line += " ->";
                        for (uint32_t t : targets) line += " " + ownText[t];
                    }
                    res.referencedBy.push_back(line);
                }
                if (onlySelf) {
                    return Fail("referenced", formText + " is this plugin's own record, not an override, and " + std::to_string(refs.size()) +
                                                  " record(s) here point at it (see referencedBy): removing it would leave them pointing at nothing. "
                                                  "Repoint or remove them first; delete-record removes an own record regardless.");
                }
                return Fail("referenced", std::to_string(refs.size()) + " record(s) here point at own records that would go with " + formText +
                                              " (see referencedBy, \"referencer -> target\"): removing them would leave those pointing at nothing. "
                                              "Repoint or remove them first; delete-record removes an own record regardless.");
            }
            if (unscanned) Warn(std::to_string(unscanned) + " subrecord(s) here could not be read, so references in them were not looked for");
            if (own) Warn(formText + " is this plugin's own record: removed (nothing here points at it; other plugins are not checked)");
            size_t kidsOwn = ownGone.size() - (own ? 1 : 0);
            if (kidsOwn)
                Warn(std::to_string(kidsOwn) + " own record(s) of its child group removed with it (nothing else here points at them; other plugins are not checked)");
        }
        if (hasKids && !withChildren) {
            return Fail("has_children", formText + " has a child group; give withChildren to remove it too");
        }
        // ONAM loses the overrides that go.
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
        for (const auto& [t, f, id] : gone)
            if (!SyncOnam(t, f, id, false)) return false;
        Changed(formText, own ? "remove-record" : "remove-override", rt);
        if (gone.size() > 1) Changed(formText, "remove-children", rt, "", std::to_string(gone.size() - 1) + " record(s)");
        return true;
    }

    // change-formid: an own record takes a new object ID. Every FormID here that points at it follows (fields,
    // group labels), as apply-map renumbers; an interior cell moves to its new block and sub-block. Writes a FormID
    // map (see the CLI) so that plugins made against the old ID can follow with apply-map.
    bool OpChangeFormId(const Value& op) {
        const std::string& formText = StrOr(op, "form", "");
        Path path;
        uint32_t stored;
        if (!ResolveForm(formText, &stored)) return false;
        const std::vector<Path>* found = doc.Find(stored);
        if (!found) return Fail("not_found", formText + " is not in " + doc.name());
        if (found->size() != 1) return Fail("duplicate_form", formText + " occurs " + std::to_string(found->size()) + " times in this file: references to it can't be told apart");
        path = (*found)[0];
        const uint32_t self = SelfIndex();
        if (stored >> 24 < self) {
            return Fail("not_own", formText + " is an override: its FormID is " + e.masters_[stored >> 24] + "'s. Only this plugin's own records can change ID");
        }
        const Value* want = op.Find("objectId");
        if (!want) return Fail("bad_op", "change-formid needs objectId, the new object ID (hex)");
        uint32_t id;
        if (!ParseObjectId(want, &id)) return false;
        const uint32_t old = stored & 0xFFFFFF;
        const Node& node = *doc.At(path);
        const std::string rt = TypeOf(node);
        if (id == old) {
            Changed(formText, "unchanged", "FormID", "", "already " + Hex6(id));
            return true;
        }
        std::vector<uint32_t> own = SelfObjectIds();
        if (std::binary_search(own.begin(), own.end(), id)) return Fail("id_in_use", "object ID " + Hex6(id) + " is already used here");
        // A reference here to the new ID, which no record holds yet, would name this record once it moves there.
        if (DanglingOwnRefs().count(id)) {
            if (!BoolOr(op, "force", false)) {
                return Fail("dangling_references", "references here point at " + doc.name() + ":" + Hex6(id) +
                                                       ", which no record holds: moved there, " + formText + " would be what they name. Force to move it anyway");
            }
            Warn("references here to " + Hex6(id) + ", which no record held, now name " + formText + " (forced)");
        }
        if (!CheckOwnId(id)) return false;
        const uint32_t newForm = self << 24 | id;
        ByteMap map = [=](uint32_t v) {
            if (v >> 24 < self || (v & 0xFFFFFF) != old) return v;
            return newForm;
        };
        RemapStats stats;
        NodePtr root = RemapTree(map, {old}, self, &stats, ChangedBy(map));
        if (!stats.possible.empty()) {
            res.possibleMisses = stats.possible;
            if (!BoolOr(op, "force", false)) {
                return Fail("possible_formids", std::to_string(stats.possible.size()) +
                                                    " value(s) hold the old ID where the catalog marks no FormID, so they would keep it. Listed in possibleMisses; force keeps them as they are.");
            }
            Warn(std::to_string(stats.possible.size()) + " possible FormIDs left as they were");
        }
        std::string edid = EditorIdOf(node);
        doc.SetRoot(root);
        // An interior cell sits in the block and sub-block of its object ID: it moves, its child group with it
        // (the same placement apply-map, compact-light and renumber use).
        if (rt == "CELL" && MoveRenumberedInteriorCells(self, {id}, "change-formid") && !RefreshHedr()) return false;
        // HEDR's next object ID stays past every ID handed out: the counter is the low 24 bits, the high byte is
        // kept as found (the add-record rule), and past FFFFFF it stays at FFFFFF (the next add is refused).
        uint32_t next = NextObjectId();
        if ((next & 0xFFFFFF) <= id) {
            if (!RefreshHedr((next & 0xFF000000u) | std::min<uint32_t>(id + 1, 0xFFFFFF))) return false;
        }
        e.LoadHeaderFacts();

        // The map: every own record, this one renumbered.
        auto applied = std::make_shared<MapApplied>();
        applied->asTarget = true;
        applied->renumbering = "change-formid";
        MapDocument& m = applied->source;
        m.plugin = doc.name();
        m.mapSource = "skqe-w change-formid";
        std::vector<const Node*> records;
        std::function<void(const Node&)> walk = [&](const Node& n) {
            for (const auto& c : n.children) {
                if (c->isGroup) walk(*c);
                else records.push_back(c.get());
            }
        };
        walk(doc.root());
        std::set<uint32_t> seen;
        for (const Node* r : records) {
            if (SigIs(r->sig(), "TES4") || r->formId() >> 24 < self) continue;
            uint32_t o = r->formId() & 0xFFFFFF;
            if (!seen.insert(o).second) continue;
            MapRow row;
            row.type = SigText(r->sig());
            row.editorId = EditorIdOf(*r);
            if (o == id) {
                row.oldId = old;
                row.newId = id;
                row.how = "change-formid";
            } else {
                row.oldId = row.newId = o;
                row.how = "unchanged";
            }
            m.rows.push_back(std::move(row));
        }
        std::sort(m.rows.begin(), m.rows.end(), [](const MapRow& a, const MapRow& b) { return a.oldId < b.oldId; });
        res.mapApplied = applied;
        res.newForm = doc.name() + ":" + Hex6(newForm);
        Changed(res.newForm, "change-formid", rt, FormKey(stored), res.newForm);
        Warn("plugins that have " + doc.name() + " as a master and point at " + Hex6(old) + " need apply-map with the FormID map written beside the output" +
             (edid.empty() ? std::string() : " (" + edid + ")"));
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
        if (!op.Find("set") && !op.Find("clear")) return Fail("bad_op", "set-flags needs \"set\" or \"clear\" (record header flags as a number, such as \"0x400\")");
        for (const auto& k : {std::make_pair("set", &set), std::make_pair("clear", &clear)}) {
            const Value* v = op.Find(k.first);
            if (v && !FlagBitsOf(*v, k.second)) {
                return Fail("bad_op", std::string("set-flags: \"") + k.first + "\" is not a number of flag bits: " + JsonOf(*v) +
                                          " (give the bits as a number up to 32 bits, such as \"0x400\"; flag names are not taken)");
            }
        }
        uint32_t bits = static_cast<uint32_t>(set | clear);
        if (bits & kFlagDeleted) return Fail("bad_op", "use delete-record for the deleted flag");
        uint32_t before = node.flags();
        uint32_t after = (before | static_cast<uint32_t>(set)) & ~static_cast<uint32_t>(clear);
        if (before == after) {
            Changed(formText, "unchanged", "flags");
            return true;
        }
        const bool force = BoolOr(op, "force", false);
        std::string rt = TypeOf(node);
        if ((before ^ after) & 0x400) {
            if ((rt == "LAND" || rt == "NAVM") && (after & 0x400)) {
                return Fail("bad_op", formText + " is a " + rt + ": never persistent, it sits in its cell's temporary group");
            }
            if (rt == "CELL") {
                std::string why = (after & 0x400) ? " Persistent marks a world's persistent cell (the one directly under the world, without a grid); "
                                                    "setting it does not make this cell that one"
                                                  : " Persistent marks a world's persistent cell; clearing it does not make it a grid cell";
                if (!force) return Fail("bad_op", formText + ":" + why + "; force sets the bit anyway");
                Warn(formText + ":" + why + "; set anyway");
            }
            Path cp;
            uint32_t world = 0;
            CellKind kind = IsPlacedType(rt) && CellOfChild(path, &cp) ? KindOfCell(cp, &world) : CellKind::Unknown;
            if (kind == CellKind::Grid || kind == CellKind::Persistent) {
                return SetPersistentExterior(op, formText, path, before, after, world, force);
            }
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

    // persist-refs: each form of the list gets the Persistent flag and the place that goes with it: the persistent group
    // of its interior cell, or of its world's persistent cell. Unlike set-flags it also moves a reference that has the
    // flag and sits in the wrong group. One that is right already is left alone.
    bool OpPersistRefs(const Value& op) {
        const Value* forms = op.Find("forms");
        if (!forms || forms->kind() != Value::Kind::List || forms->Items().empty()) return Fail("bad_op", "persist-refs needs forms: a list of references (Owner.esm:XXXXXX)");
        // A new persistent cell may be needed. A light plugin's next object ID is often past the light range, or in use, while IDs in it
        // are free: it goes to a free one (no record's, and none that a broken reference names), before and after.
        auto freeLightNext = [&] {
            if (!IsLightSelf()) return true;
            const uint32_t stored = NextObjectId();
            const std::vector<uint32_t> ids = SelfObjectIds();
            const std::set<uint32_t>& named = DanglingCached();
            auto taken = [&](uint32_t n) { return std::binary_search(ids.begin(), ids.end(), n) || named.count(n) != 0; };
            uint32_t next = stored & 0xFFFFFF;
            if (next <= 0xFFF && !taken(next)) return true;
            next = ids.empty() ? 0x800 : std::max<uint32_t>(0x800, ids.back() + 1);
            while (next <= 0xFFF && taken(next)) ++next;
            if (next > 0xFFF)
                for (next = 0x800; next <= 0xFFF && taken(next);) ++next;
            return next > 0xFFF || RefreshHedr((stored & 0xFF000000u) | next);  // (none free: adding a record says so)
        };
        const size_t records = doc.Index().size();
        if (!freeLightNext()) return false;
        size_t done = 0;
        for (const Value& f : forms->Items()) {
            if (!f.IsString()) return Fail("bad_op", "persist-refs: forms must be texts (Owner.esm:XXXXXX)");
            const std::string& formText = f.AsString();
            Path path, cp;
            uint32_t stored, world = 0;
            if (!FindUnique(formText, Value::Map(), &path, &stored)) return false;
            const std::string rt = TypeOf(*doc.At(path));
            if (!IsPlacedType(rt)) return Fail("bad_op", formText + " is a " + rt + ", not a placed reference");
            const CellKind kind = CellOfChild(path, &cp) ? KindOfCell(cp, &world) : CellKind::Unknown;
            if (kind == CellKind::Unknown) return Fail("bad_op", formText + " is not in a cell's children: nowhere to put a persistent reference");
            std::vector<const Node*> chain;
            doc.At(path, &chain);
            const uint32_t before = doc.At(path)->flags(), after = before | 0x400;
            const bool placed = chain[chain.size() - 2]->groupType() == 8 && kind != CellKind::Grid;
            if (placed && before == after) continue;
            if (kind == CellKind::Grid || kind == CellKind::Persistent) {
                std::string target;
                if (!PersistentCellFor(FormKey(world), &target)) return false;
                if (!PlaceRefUnder(formText, target, 8, after, nullptr)) return false;
            } else {
                auto c = std::make_shared<Node>(*doc.At(path));
                c->span = nullptr;
                c->spanSize = 0;
                SetU32(c.get(), 8, after);
                if (!MovePlaced(path, c, true, false, formText)) return false;
            }
            if (before != after && !SyncOnam(rt, before, stored, false)) return false;
            char a[16], b[16];
            snprintf(a, sizeof(a), "%08X", before);
            snprintf(b, sizeof(b), "%08X", after);
            Changed(formText, "persist-refs", before == after ? "place" : "flags", a, b);
            ++done;
        }
        if (!done) Changed(doc.name(), "unchanged", "flags");
        if (doc.Index().size() != records && !freeLightNext()) return false;
        res.counts["persisted"] = done;
        return true;
    }

    // set-flags Persistent on a reference in a world: a persistent one lives in the world's persistent cell (the
    // one here, the masters' copied, or a new one), a temporary one in the grid cell its position lies in (here, or
    // the masters' copied; none anywhere: refused). The cell it leaves stays. force: when no place can be had,
    // the flag alone, with a warning.
    bool SetPersistentExterior(const Value& op, const std::string& formText, const Path& path, uint32_t before, uint32_t after,
                               uint32_t world, bool force) {
        NodePtr start = doc.rootPtr();
        size_t changes = res.changes.size(), warnings = res.warnings.size();
        const bool toPersistent = (after & 0x400) != 0;
        const std::string worldText = FormKey(world);
        const std::string rt = TypeOf(*doc.At(path));
        auto place = [&]() {
            std::string target;
            if (toPersistent) {
                if (!PersistentCellFor(worldText, &target)) return false;
            } else {
                float pos[3];
                if (!PositionOf(*doc.At(path), pos)) {
                    return Fail("bad_op", formText + " has no DATA position, so the grid cell it belongs to is unknown; move it with move-ref and a cell");
                }
                if (!GridCellFor(worldText, GridAt(pos[0]), GridAt(pos[1]), &target)) return false;
            }
            return PlaceRefUnder(formText, target, toPersistent ? 8 : 9, after, nullptr);
        };
        if (!place()) {
            if (!force) return false;
            std::string why = res.message;
            doc.SetRoot(start);
            e.LoadHeaderFacts();
            res.ok = true;
            res.code.clear();
            res.message.clear();
            res.changes.resize(changes);
            res.warnings.resize(warnings);
            Path p;
            uint32_t s;
            if (!FindUnique(formText, op, &p, &s)) return false;
            auto c = std::make_shared<Node>(*doc.At(p));
            c->span = nullptr;
            c->spanSize = 0;
            SetU32(c.get(), 8, after);
            PutRecord(p, c);
            Warn(formText + ": the flag changed, the record stays in its group (" + why + ")");
        }
        uint32_t stored;
        if (!ResolveForm(formText, &stored)) return false;
        if (!SyncOnam(rt, toPersistent ? before : after, stored, !toPersistent)) return false;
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
        // A group may have come (the other kind was there already) or gone (it held only this record): HEDR counts both.
        return RefreshHedr();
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

    // The header's own counts made true again: the HEDR record count (groups and records, TES4 not counted), the
    // next object ID raised past the highest object ID of the plugin's own records and past the own IDs broken
    // references name (never lowered; its high byte kept; a light plugin with HEDR 1.71 and a master instead gets
    // the lowest free ID past those broken references' IDs, when the stored one is past 0xFFF or below one of
    // them), and, in a plugin of the masters group, ONAM rebuilt as Bethesda's masters hold it (OnamExpected: the
    // required entries, plus the accepted ones already listed). Each
    // part runs unless the op says "count", "next" or "onam":
    // false. Only what differs is written.
    bool OpRefreshHeader(const Value& op) {
        const std::string self = doc.name();
        bool doCount = BoolOr(op, "count", true), doNext = BoolOr(op, "next", true), doOnam = BoolOr(op, "onam", true);
        uint32_t count = doc.CountForHedr();
        std::vector<uint32_t> ids = SelfObjectIds();
        const bool light171 = Light171();
        const std::set<uint32_t> dangling = doNext ? DanglingOwnRefs() : std::set<uint32_t>{};
        std::vector<uint32_t> required, accepted;
        bool onamApplies = doOnam && InMasterGroup(doc);
        if (onamApplies) OnamExpected(doc, SelfIndex(), &required, &accepted);
        bool any = false;
        if (!EditTes4([&](OwnedBody& b) {
                size_t i = FindSub(b, "HEDR");
                if (i == SIZE_MAX || b.subs[i].size < 12) return Fail("bad_header", "no usable HEDR");
                Bytes h(b.subs[i].data, b.subs[i].data + b.subs[i].size);
                uint32_t oldCount = U32(h.data() + 4), oldNext = U32(h.data() + 8);
                if (doCount && oldCount != count) {
                    PutU32(h.data() + 4, count);
                    Changed(self, "refresh-header", "HEDR.count", std::to_string(oldCount), std::to_string(count));
                }
                if (doNext) {
                    const uint32_t old = oldNext & 0xFFFFFF;
                    uint32_t want = old;
                    if (light171) {
                        // The lowest free ID past the broken references' IDs; moved there when the stored one is past
                        // 0xFFF (and a free ID is left) or a broken reference's ID is at or above it.
                        uint32_t lightNext = LightNextId(dangling, ids);
                        uint32_t bound = 1;
                        for (uint32_t d : dangling)
                            if (d <= 0xFFE) bound = std::max(bound, d + 1);
                        if ((old > 0xFFF && lightNext <= 0xFFF) || old < bound) want = lightNext;
                    } else {
                        // Raised past the highest own record and past every own ID a broken reference names (in a
                        // light plugin, up to 0xFFF); never lowered.
                        uint64_t past = ids.empty() ? 0 : static_cast<uint64_t>(ids.back()) + 1;
                        for (uint32_t d : dangling)
                            if (!IsLightSelf() || d <= 0xFFF) past = std::max<uint64_t>(past, static_cast<uint64_t>(d) + 1);
                        if (past > old) want = static_cast<uint32_t>(std::min<uint64_t>(past, 0xFFFFFF));
                    }
                    if (want != old) {
                        uint32_t next = (oldNext & 0xFF000000) | want;
                        PutU32(h.data() + 8, next);
                        Changed(self, "refresh-header", "HEDR.next", JsonText(Hex6(oldNext)), JsonText(Hex6(next)));
                    }
                }
                if (!std::equal(h.begin(), h.end(), b.subs[i].data)) {
                    b.Replace(i, std::move(h));
                    any = true;
                }
                if (!onamApplies) return true;
                size_t o = FindSub(b, "ONAM");
                std::vector<uint32_t> have;
                if (o != SIZE_MAX)
                    for (size_t k = 0; k + 4 <= b.subs[o].size; k += 4) have.push_back(U32(b.subs[o].data + k));
                std::vector<uint32_t> want = required;
                for (uint32_t v : have)
                    if (std::binary_search(accepted.begin(), accepted.end(), v)) want.push_back(v);
                std::sort(want.begin(), want.end());
                want.erase(std::unique(want.begin(), want.end()), want.end());
                std::vector<uint32_t> haveSorted = have;
                std::sort(haveSorted.begin(), haveSorted.end());
                haveSorted.erase(std::unique(haveSorted.begin(), haveSorted.end()), haveSorted.end());
                if (want == haveSorted) return true;  // the same set: an old unsorted order is left alone
                Bytes raw(want.size() * 4);
                for (size_t k = 0; k < want.size(); ++k) PutU32(raw.data() + k * 4, want[k]);
                if (o != SIZE_MAX) {
                    if (raw.empty()) b.subs.erase(b.subs.begin() + o);
                    else b.Replace(o, std::move(raw));
                } else {
                    size_t at = 0;
                    for (size_t k = 0; k < b.subs.size(); ++k) {
                        if (SigIs(b.subs[k].sig, "HEDR") || SigIs(b.subs[k].sig, "CNAM") || SigIs(b.subs[k].sig, "SNAM") ||
                            SigIs(b.subs[k].sig, "MAST") || SigIs(b.subs[k].sig, "DATA")) {
                            at = k + 1;
                        }
                    }
                    b.Insert(at, MakeSig("ONAM"), std::move(raw));
                }
                Changed(self, "refresh-header", "ONAM", std::to_string(have.size()) + " entries", std::to_string(want.size()) + " entries");
                any = true;
                return true;
            })) {
            return false;
        }
        if (!any) Changed(self, "unchanged", "header", "", "");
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
                // The author and description are translatable text in xEdit's definitions: UTF-8; the text the header
                // already shows keeps its stored bytes (Windows-1252 or UTF-8), input that is no UTF-8 is refused.
                std::string enc;
                if (i != SIZE_MAX) {
                    const std::string stored(reinterpret_cast<const char*>(b.subs[i].data), strnlen(reinterpret_cast<const char*>(b.subs[i].data), b.subs[i].size));
                    if (!stored.empty() && TextToUtf8(reinterpret_cast<const uint8_t*>(stored.data()), stored.size()) == t) enc = stored;
                }
                if (enc.empty() && !t.empty()) {
                    if (!IsValidUtf8(reinterpret_cast<const uint8_t*>(t.data()), t.size())) return Fail("bad_value", std::string(key) + ": not UTF-8 text (save the ops file as UTF-8)");
                    enc = t;
                }
                Bytes raw(enc.begin(), enc.end());
                raw.push_back(0);
                if (i != SIZE_MAX && !t.empty() && b.subs[i].size == raw.size() && std::memcmp(b.subs[i].data, raw.data(), raw.size()) == 0) {
                    Changed(self, "unchanged", sig);
                    return true;
                }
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
                // Below 0x800 the Creation Kit would hand out object IDs that are not this plugin's own: with HEDR
                // 1.70 they read as Skyrim.esm's, with no masters as the engine's (the rule an objectId follows).
                if ((next & 0xFFFFFF) < 0x800 && HedrVersion() < kHedr171) {
                    return Fail("low_id_needs_171", "next object ID " + Hex6(next & 0xFFFFFF) +
                                                        " is below 0x800: with HEDR 1.70 new forms there would read as Skyrim.esm's (needs 1.71)");
                }
                if ((next & 0xFFFFFF) < 0x800 && e.masters_.empty()) {
                    return Fail("low_id_needs_master", "next object ID " + Hex6(next & 0xFFFFFF) +
                                                           " is below 0x800: a plugin with no masters reads those IDs as the engine's own forms");
                }
                // A light plugin with HEDR 1.71 and a master may count from a free ID below its highest record (new
                // forms step past the IDs records hold); only an ID a record holds is refused there.
                const bool clash = Light171() ? std::binary_search(ids.begin(), ids.end(), next & 0xFFFFFF) : !ids.empty() && (next & 0xFFFFFF) <= ids.back();
                if (clash) {
                    if (!BoolOr(op, "force", false)) {
                        return Fail("id_in_use", "next object ID " + Hex6(next) + " is at or below " + Hex6(ids.back()) +
                                                     ", an object ID this plugin already uses: new forms would collide with it; force to set it anyway");
                    }
                    Warn("next object ID " + Hex6(next) + " is at or below the highest own object ID " + Hex6(ids.back()));
                }
                if ((doc.tes4()->flags() & 0x200) && (next & 0xFFFFFF) > 0xFFF) {
                    Warn("next object ID " + Hex6(next) + " is past 0xFFF in a light plugin (common in real plugins; add-record then refuses new forms with light_full until the next object ID is set back into the light range)");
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
            if (!ids.empty() && ids.front() < 0x800 && e.version_ < kHedr171) {
                return Fail("low_id_needs_171", "object ID " + Hex6(ids.front()) +
                                                    " is below 0x800, which a light plugin with HEDR 1.70 can't hold: set version 1.71 first (same op is fine)");
            }
        }
        if (!setFlag("esm", 0x1) || !setFlag("esl", 0x200)) return false;
        // Flagged light (HEDR 1.71, a master) without a next object ID given: one past 0xFFF (a renumbering of a plugin
        // that was not light yet leaves 0x1000 when a kept record holds 0xFFF) goes to the lowest free ID, as
        // refresh-header does, so new forms stay in the light range.
        if (const Value* v = op.Find("esl"); v && v->kind() == Value::Kind::Bool && v->AsBool() && !op.Find("nextObjectId") && Light171()) {
            uint32_t now = NextObjectId();
            uint32_t lightNext = LightNextId(DanglingOwnRefs(), SelfObjectIds());
            if ((now & 0xFFFFFF) > 0xFFF && lightNext <= 0xFFF) {
                uint32_t next = (now & 0xFF000000u) | lightNext;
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
    static TargetRecordUse ClassifyTargetRecords(const Node& root, uint32_t t, const MapDocument& m, bool updatedCopy, bool oldHeader = false) {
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
                // A plugin with HEDR below 1.71 reads every object ID below 0x800 as Skyrim.esm's, whatever master index it
                // carries: such a record is an override of Skyrim.esm's, not an injection into the target.
                if (oldHeader && o < 0x800) continue;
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
        std::wstring w = skqe::platform::FromUtf8(s);
        return w;
    }

    // apply-map on the map's own plugin, by its records: each renumbered row of the map (not injected) is at its old
    // ID, at its new ID (with the map's type and editor ID where the map gives them, and nothing at the old), or
    // neither. All at the new IDs with the map's types: renumbered already, left as it is (1). None at a new ID: the
    // original, go on (0). Anything between (some moved, a new ID holding another record, no types to confirm it):
    // refused, map_mismatch (-1).
    int RenumberedByContent(const MapDocument& m, uint32_t self) {
        std::map<uint32_t, std::pair<std::string, std::string>> own;
        std::function<void(const Node&)> walk = [&](const Node& n) {
            for (const auto& c : n.children) {
                if (c->isGroup) walk(*c);
                else if (!SigIs(c->sig(), "TES4") && c->formId() >> 24 >= self)
                    own.emplace(c->formId() & 0xFFFFFF, std::make_pair(SigText(c->sig()), EditorIdOf(*c)));
            }
        };
        walk(doc.root());
        size_t moved = 0, atOld = 0, atNew = 0, otherAtNew = 0;
        bool typed = true;
        std::string first;
        for (const auto& r : m.rows) {
            if (!r.placed || r.newId == r.oldId || IsInjectedRow(r)) continue;
            ++moved;
            typed = typed && !r.type.empty();
            if (own.count(r.oldId)) {
                ++atOld;
                continue;
            }
            auto f = own.find(r.newId);
            if (f == own.end()) continue;
            if ((r.type.empty() || f->second.first == r.type) && (r.editorId.empty() || f->second.second == r.editorId)) {
                ++atNew;
            } else {
                ++otherAtNew;
                if (first.empty()) {
                    first = Hex6(r.newId) + " holds " + f->second.first + (f->second.second.empty() ? "" : " " + f->second.second) + ", the map puts " +
                            r.type + (r.editorId.empty() ? "" : " " + r.editorId) + " there";
                }
            }
        }
        if (!atNew && !otherAtNew) return 0;
        if (typed && atNew == moved) {
            Changed(doc.name(), "unchanged", "apply-map", "",
                    "already renumbered: all " + std::to_string(moved) + " renumbered records of the map are at their new IDs with its type and editor ID");
            return 1;
        }
        std::string why;
        if (otherAtNew) {
            why = std::to_string(otherAtNew) + " of the map's new IDs hold another record (first: " + first + ")";
        } else if (atOld) {
            why = "it is partly renumbered: " + std::to_string(atNew) + " of the map's " + std::to_string(moved) + " renumbered records are at their new IDs, " +
                  std::to_string(atOld) + " at their old";
        } else if (!typed) {
            why = std::to_string(atNew) + " of the map's " + std::to_string(moved) +
                  " renumbered IDs are records here and none of the old IDs is: it looks renumbered already, and the map gives no record types to confirm it";
        } else {
            why = std::to_string(atNew) + " of the map's " + std::to_string(moved) + " renumbered records are at their new IDs, the rest at neither";
        }
        Fail("map_mismatch", doc.name() + " is not the copy this map renumbers: " + why + ". Renumbering it again would move the wrong records");
        return -1;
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
        if (!ApplyMapDocument(op, applied, StrOr(op, "target", applied->source.plugin), forceIdentity, forcePossible)) return false;
        // The target of a compact-light --dependents run: its next object ID and ESL flag as compact-light leaves them.
        if (applied->asTarget && BoolOr(op, "esl", false)) return LightFinish(true);
        return true;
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
        // the plugin itself; for a dependent 0x001 is the floor. A plugin itself with no masters has 0x800 too: its
        // own IDs below 0x800 read as the engine's hard-coded forms (index 00), as renumber and add-record refuse.
        // A renumbering (the map source or the row says "renumber") may give IDs past 0xFFF, unless the plugin is light.
        const bool lowFloor = applied->asTarget && (e.version_ < kHedr171 || self == 0);
        const uint32_t floor = lowFloor ? 0x800 : 0x001;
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
            if (r.newId < floor) {
                return Fail("bad_map", row + ": below 0x800, which " + doc.name() + " can't hold (HEDR 1.70" + std::string(self ? "" : ", or no masters") +
                                           "; HEDR 1.71 with a master allows 0x001 up)");
            }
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

        // COED owners in the target (dependent): looked up through the map (CoedOwnerTypeOf), never at their old ID in
        // a copy that may be renumbered already. For this call only.
        struct CoedTargetScope {
            Impl& im;
            ~CoedTargetScope() {
                im.coedTarget_ = CoedMapTarget{};
                im.ResetCoedOwnerTypes();
            }
        } coedScope{*this};
        if (!applied->asTarget) {
            coedTarget_.t = t;
            coedTarget_.renum = &renum;
            coedTarget_.m = &m;
            const std::string& tf = StrOr(op, "target_file", "");
            coedTarget_.explicitFile = !tf.empty();
            coedTarget_.copy = !tf.empty() ? WidenUtf8(tf) : InDataFolder(target);
            for (const auto& r : m.rows)
                if (r.placed && !r.type.empty()) coedTarget_.rowTypes.emplace(r.oldId, r.type);
            ResetCoedOwnerTypes();
        }

        // The map's plugin against the map: the renumbered copy is left alone, another copy is refused.
        if (applied->asTarget) {
            FileIdentity tid;
            const bool haveId = !doc.path().empty() && IdentityOf(doc.path(), &tid);
            if (haveId && m.compacted.known && tid.crc32 == m.compacted.crc32) {
                Changed(doc.name(), "unchanged", "apply-map", "", "already renumbered (CRC32 matches the map's compacted copy)");
                return true;
            }
            // By content: a file that already holds the map's records at their new IDs is a renumbered copy, never
            // the original (edited since, so no CRC32 matched, or a map without CRC32s).
            int byContent = RenumberedByContent(m, self);
            if (byContent < 0) return false;
            if (byContent > 0) return true;
            if (haveId) {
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
        std::set<uint32_t> danglingOwn;  // the plugin's own IDs that references here name and no record holds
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
            // The plugin's own references to IDs no record of it holds stay as stored; one the map gives to a record
            // would then name that record. Refused, as for a dependent (force-identity: written, with a warning).
            std::vector<std::string> retargeted;
            danglingOwn = DanglingOwnRefs();
            for (uint32_t u : danglingOwn)
                if (!renum.count(u) && newIds.count(u)) retargeted.push_back(doc.name() + ":" + Hex6(u));
            if (!retargeted.empty()) {
                res.possibleMisses = retargeted;
                if (!forceIdentity) {
                    return Fail("dangling_references", doc.name() + " points at " + std::to_string(retargeted.size()) +
                                                           " of its own ID(s) that no record holds, and the map gives them to records (first: " + retargeted[0] +
                                                           "): renumbered, those references would name those records. Listed in possibleMisses; force-identity "
                                                           "applies the map anyway.");
                }
                Warn(std::to_string(retargeted.size()) + " broken own reference(s) now name the records the map put at their IDs (forced; see possibleMisses)");
            }
        }

        // A dependent: its records with the target's index (see ClassifyTargetRecords). Injected records are never
        // kept silently, and a plugin made for a compacted copy of the target is never "updated" a second time:
        // both are refused, always (left as they were; --dependents reports them and updates the rest).
        bool updatedCopy = false;
        if (!applied->asTarget) {
            updatedCopy = IsUpdatedCopy(doc.path(), doc.name(), m);
            TargetRecordUse use = ClassifyTargetRecords(doc.root(), t, m, updatedCopy, e.version_ < kHedr171);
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
            // A COED +4 kept as a number (owner's type not found) that the map would change is named here, where the op
            // may still end as "uses none of the renumbered records".
            RemapTree(probe, {}, self, &probeStats, [&renum, t](uint32_t v) { return v >> 24 == t && renum.count(v & 0xFFFFFF) != 0; });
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
                     ": FaceGen or voice files this plugin's mod ships for them are named by the old IDs; rename them (skqe-w does not). Listed in files_to_rename.");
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
        NodePtr root = RemapTree(map, oldIds, t, &stats, ChangedBy(map));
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
        // ONAM is kept sorted where a renumbered entry is in it (renumbered IDs of one master can change places);
        // an ONAM no entry of which was renumbered keeps its order, as SyncOnam does.
        if (HasOnam()) {
            std::set<uint32_t> movedTo;
            for (const auto& [o, n] : renum) movedTo.insert(t << 24 | n);
            if (!EditTes4([&](OwnedBody& b) {
                    size_t i = FindSub(b, "ONAM");
                    std::vector<uint32_t> ids;
                    bool renumbered = false;
                    for (size_t k = 0; k + 4 <= b.subs[i].size; k += 4) {
                        ids.push_back(U32(b.subs[i].data + k));
                        renumbered = renumbered || movedTo.count(ids.back());
                    }
                    if (!renumbered || std::is_sorted(ids.begin(), ids.end())) return true;
                    Changed(doc.name(), "apply-map", "ONAM", "", "re-sorted (renumbered entries)");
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
        // compaction tools set it); here it also steps past an ID a record already holds. The counter is the low
        // 24 bits and the high byte is kept as found (the add-record rule). Past FFFFFF nothing is left: the
        // counter stays at FFFFFF, so the next add is refused rather than wrapped back to 0x800.
        if (isTarget) {
            uint32_t top = 0;
            for (const auto& r : m.rows)
                if (r.placed && r.newId != r.oldId && !IsInjectedRow(r)) top = std::max(top, r.newId);
            // ... and past every own record (one the map kept above the IDs it gave out included), as check and
            // set-header require.
            std::vector<uint32_t> own = SelfObjectIds();
            uint64_t past = own.empty() ? 0 : static_cast<uint64_t>(own.back()) + 1;
            // ... and past every own ID that a reference here names with no record holding it (kept free above): new
            // records count up from this value (add-record here, the Creation Kit too), and the one that took such an
            // ID would be what the broken reference names. A light map counts the IDs up to 0xFFF only (a light
            // plugin never gives out more); a renumbering past 0xFFF of a plugin that is not light counts them all.
            const bool wide = !IsLightSelf() && (renumberMap || top > 0xFFF);
            uint64_t pastDangling = 0;
            std::vector<uint32_t> beyond;
            for (uint32_t u : danglingOwn) {
                if (renum.count(u)) continue;  // an ID of the map: the references to it follow the map
                if (u > 0xFFF && !wide) {
                    beyond.push_back(u);
                    continue;
                }
                pastDangling = std::max<uint64_t>(pastDangling, static_cast<uint64_t>(u) + 1);
            }
            const uint64_t without = std::max<uint64_t>({static_cast<uint64_t>(top) + 1, 0x800, past});
            uint32_t next = static_cast<uint32_t>(std::min<uint64_t>(std::max(without, pastDangling), 0xFFFFFF));
            size_t above = 0;
            for (uint32_t u : beyond) above += u >= next;
            const bool light171 = Light171();
            bool raisedByDangling = pastDangling > without;
            if (light171) {
                // A light plugin with HEDR 1.71 and a master: the lowest free ID past the broken references' IDs, from
                // 0x001 up (the Creation Kit steps past the IDs records hold), not past the highest record.
                std::set<uint32_t> named;
                for (uint32_t u : danglingOwn)
                    if (!renum.count(u)) named.insert(u);
                next = LightNextId(named, own);
                raisedByDangling = next != LightNextId({}, own);
                above = 0;  // a light plugin never gives out an ID past 0xFFF
                if (next > 0xFFF) {
                    Warn("note: " + doc.name() + " is full: every object ID from " + Hex6(pastDangling > 1 ? static_cast<uint32_t>(pastDangling) : 1) +
                         " to 0xFFF is held by a record; HEDR's next object ID is " + Hex6(next) + ", past the light range");
                }
            }
            if (raisedByDangling) {
                Warn("HEDR's next object ID " + Hex6(next) + " is past the own ID(s) that broken references here name (highest " +
                     Hex6(static_cast<uint32_t>(pastDangling - 1)) + "), so no new record takes one of them");
            }
            if (above) {
                Warn(std::to_string(above) + " own ID(s) above 0xFFF that broken references here name stay above the next object ID: a light plugin "
                                             "never gives them out; kept as a full plugin, new records would reach them in time");
            }
            uint32_t before = NextObjectId();
            uint32_t stored = (before & 0xFF000000u) | next;
            if (stored != before) {
                if (!RefreshHedr(stored)) return false;
                Changed(doc.name(), "apply-map", "HEDR next object ID", Hex6(before & 0xFFFFFF), Hex6(next));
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
                     "; skqe-w does not. Listed in files_to_rename (and in the map document, when one is written).");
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
    size_t MoveRenumberedInteriorCells(uint32_t t, const std::set<uint32_t>& newIds, const char* opName = "apply-map") {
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
            Changed(FormKey(form), opName, "cell block", "",
                    "block " + std::to_string(id % 10) + ", sub-block " + std::to_string((id / 10) % 10));
        }
        return moving.size();
    }

    // compact-light: this plugin's own records renumbered into the light range, as a FormID map that apply-map's
    // work then applies (and that the tool writes as the map document). The range depends on how many own records
    // there are: 2,048 or fewer always take 0x800-0xFFF (even when the header would allow 0x001, so that no
    // dependent needs HEDR 1.71); 2,049-4,095 take 0x001-0xFFF, only with HEDR 1.709 or later and at least one
    // master (else refused: "resave in the Creation Kit first" for an old header, "does not fit" without a master);
    // more are refused. Own records: records injected under a master's index are not own, and with HEDR below 1.71
    // records below 0x800 are not (the game reads those as Skyrim.esm's), so they are neither counted nor moved.
    // Records already in the range keep their IDs; the rest, in old-ID order, take the lowest free IDs from the
    // bottom of the range upward. "reserve" names IDs not to give out (with --dependents: IDs that patches inject
    // into this plugin, which the patches still use). "esl":true sets the ESL flag after a successful compact
    // (never on a file named .esl, which needs none).
    // The plugin's own references to its own object IDs that no record of it holds: FormIDs stored under its own
    // index (or past the master list, which the game reads as its own) naming nothing. Renumbering must not hand
    // those IDs out, or the references would name whatever record takes them.
    // Below 0x800 a plugin without masters names the engine's own forms (the player 000014), and the game reads a
    // HEDR 1.70 plugin's own IDs there as Skyrim.esm's: neither is a broken reference, and neither is counted.
    std::set<uint32_t> DanglingOwnRefs() {
        const uint32_t self = SelfIndex();
        const uint32_t lowest = (self == 0 || e.version_ < kHedr171) ? 0x800 : 0x001;
        std::vector<uint32_t> own = SelfObjectIds();
        std::mutex mu;
        std::set<uint32_t> out;
        ByteMap probe = [&](uint32_t v) {
            uint32_t id = v & 0xFFFFFF;
            if (v != 0 && v >> 24 >= self && id >= lowest && !std::binary_search(own.begin(), own.end(), id)) {
                std::lock_guard<std::mutex> lock(mu);
                out.insert(id);
            }
            return v;
        };
        RemapStats probeStats;
        RemapTree(probe, {}, self, &probeStats);
        return out;
    }
    // DanglingOwnRefs of the current tree, kept while the tree is the same.
    const std::set<uint32_t>& DanglingCached() {
        if (e.danglingRoot_ != doc.rootPtr()) {
            e.dangling_ = DanglingOwnRefs();
            e.danglingRoot_ = doc.rootPtr();
        }
        return e.dangling_;
    }
    void WarnDanglingKept(const std::set<uint32_t>& dangling) {
        if (dangling.empty()) return;
        std::string some;
        size_t k = 0;
        for (uint32_t id : dangling) {
            if (k++ == 20) {
                some += ", ...";
                break;
            }
            some += (some.empty() ? "" : ", ") + Hex6(id);
        }
        Warn(std::to_string(dangling.size()) + " own object ID(s) that references here point at but no record holds were not given out (the "
                                                "references stay broken, never repointed): " + some);
    }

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
    // as apply-map does; the map's rows say "skqe-w renumber" (a map that may go past 0xFFF).
    bool OpRenumber(const Value& op) {
        const bool forceIdentity = BoolOr(op, "force-identity", false) || BoolOr(op, "force", false);
        const bool forcePossible = BoolOr(op, "force-possible", false);
        const uint32_t self = SelfIndex();
        const uint32_t floor = (e.version_ >= kHedr171 && self > 0) ? 0x000 : 0x800;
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
        const std::set<uint32_t> dangling = DanglingOwnRefs();
        taken.insert(dangling.begin(), dangling.end());
        for (uint32_t id : reserved)
            if (own.count(id) && own.find(id)->first >= floor)
                return Fail("reserved_id", "record " + Hex6(id) + " (" + own.find(id)->second.first + ") holds an ID that is reserved: another plugin injects a record with it");
        auto applied = std::make_shared<MapApplied>();
        MapDocument& m = applied->source;
        m.plugin = doc.name();
        m.mapSource = "skqe-w renumber";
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
                r.how = "skqe-w renumber";
                ++moved;
            }
            m.rows.push_back(std::move(r));
        }
        if (!ApplyMapDocument(op, applied, doc.name(), forceIdentity, forcePossible)) return false;
        WarnDanglingKept(dangling);
        Changed(doc.name(), "renumber", "window", "", Hex6(start) + "-" + Hex6(static_cast<uint32_t>(last)) + ", " + std::to_string(moved) + " of " +
                                                          std::to_string(own.size()) + " record(s) renumbered");
        return true;
    }

    // After compact-light (and apply-map with "esl"): the next object ID and the ESL flag of a plugin that is or becomes
    // light (HEDR 1.71 and a master). The next object ID is always computed, whether or not a record moved: the lowest
    // free ID from 0x800 (see LightNextObjectId), so a new record stays in the light range. When every ID is taken it
    // is 0x1000 and the plugin can take no new records as light. The ESL flag is set when wantEsl, except on a file
    // named .esl (it needs none) or one that has it.
    bool LightFinish(bool wantEsl) {
        const uint32_t self = SelfIndex();
        const bool lightNow = IsLightSelf();
        if ((lightNow || wantEsl) && self > 0 && e.version_ >= kHedr171) {
            std::vector<uint32_t> ids = SelfObjectIds();
            const std::set<uint32_t> dangling = DanglingOwnRefs();
            uint32_t next = LightNextObjectId(dangling, ids);
            if (next > 0xFFF) {
                next = 0x1000;
                Warn(doc.name() + " is full: every object ID in the light range is held by a record; HEDR's next object ID is 0x1000 and the "
                                  "plugin can take no new records as light");
            }
            if (dangling.count(0xFFF)) {
                Warn("own object ID 000FFF is named by a broken reference and no record holds it: the next object ID stays below it, so "
                     "after enough new records one would take it");
            }
            uint32_t before = NextObjectId();
            uint32_t stored = (before & 0xFF000000u) | next;
            if (stored != before) {
                if (!RefreshHedr(stored)) return false;
                Changed(doc.name(), "compact-light", "HEDR next object ID", Hex6(before & 0xFFFFFF), Hex6(next));
            }
        }
        if (!wantEsl) return true;
        std::string lowName = Lower(doc.name());
        if (lowName.size() >= 4 && lowName.compare(lowName.size() - 4, 4, ".esl") == 0) {
            res.notes.push_back(doc.name() + " is an .esl file: it needs no ESL flag, none was set");
            return true;
        }
        if (doc.tes4()->flags() & 0x200) return true;
        std::vector<uint32_t> ids = SelfObjectIds();
        if (!ids.empty() && ids.back() > 0xFFF) return Fail("light_full", "object ID " + Hex6(ids.back()) + " is past 0xFFF: it can't be flagged light");
        if (!ids.empty() && ids.front() < 0x800 && e.version_ < kHedr171) {
            return Fail("low_id_needs_171", "object ID " + Hex6(ids.front()) + " is below 0x800: with HEDR 1.70 it names a Skyrim.esm form, which a light plugin "
                                            "can't hold; resave in the Creation Kit first (header 1.71)");
        }
        auto c = std::make_shared<Node>(*doc.tes4());
        c->span = nullptr;
        c->spanSize = 0;
        SetU32(c.get(), 8, c->flags() | 0x200);
        PutRecord(Path{0}, c);
        Changed(doc.name(), "compact-light", "esl", "", "true");
        e.LoadHeaderFacts();
        return true;
    }

    bool OpCompactLight(const Value& op) {
        // "force" passes the one refusal compact-light names (already_light), nothing else: the identity checks and the
        // unmarked-value check have their own keys (force-identity, force-possible).
        const bool forceIdentity = BoolOr(op, "force-identity", false);
        const bool forcePossible = BoolOr(op, "force-possible", false);
        const uint32_t self = SelfIndex();
        const bool oldHeader = e.version_ < kHedr171;
        const bool wantEsl = BoolOr(op, "esl", false);
        // An ESL-flagged plugin is light already: nothing to compact. force goes ahead.
        if (doc.tes4()->flags() & 0x200) {
            if (!BoolOr(op, "force", false)) {
                return Fail("already_light", doc.name() + " already has the ESL flag: it is light, there is nothing to compact (renumbering it would break "
                                             "saves, FaceGen and voice files and patches made for its IDs); force to renumber it anyway");
            }
            Warn("already light: " + doc.name() + " has the ESL flag; its records were renumbered inside the light range (force)");
        }
        std::set<uint32_t> reserved;
        if (const Value* rv = op.Find("reserve")) {
            if (rv->kind() != Value::Kind::List) return Fail("bad_op", "reserve is a list of object IDs");
            for (const Value& x : rv->Items()) {
                uint32_t id = 0;
                if (x.IsString()) {
                    const std::string& t = x.AsString();
                    char* end = nullptr;
                    unsigned long v = strtoul(t.c_str(), &end, 16);
                    if (t.empty() || *end || t.find('-') != std::string::npos) return Fail("bad_op", "reserve: not a hex object ID: " + t);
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
        // Below 0x800 a plugin with an old header names Skyrim.esm forms and one without masters the engine's own
        // forms: those records are not this plugin's, not counted, not moved.
        const uint32_t ownFloor = (oldHeader || self == 0) ? 0x800 : 0;
        size_t counted = 0;
        for (const auto& [id, f] : own)
            if (id >= ownFloor) ++counted;
        if (counted > 4095) {
            return Fail("too_many_records", std::to_string(counted) + " own records: more than 4095 can't be a light plugin");
        }
        const bool wide = counted > 2048;
        if (wide) {
            if (self == 0) {
                return Fail("too_many_records", std::to_string(counted) + " own records: this plugin has no master, so it does not fit 0x001-0xFFF; it can only use 0x800-0xFFF "
                                                "(2,048 records), as 0x001-0x7FF would read as the engine's own forms");
            }
            if (oldHeader) {
                return Fail("too_many_records", std::to_string(counted) + " own records need 0x001-0xFFF, which needs header 1.71: resave in the Creation Kit first (header 1.71), then compact");
            }
        }
        const std::set<uint32_t> dangling = DanglingOwnRefs();
        std::vector<MapRow> rows;
        size_t moved = 0, navm = 0;
        std::string why, failCode;
        // 0: assigned; 1: does not fit (why); 2: refused (failCode, why).
        // spill: 0x800-0xFFF is filled first and only the overflow goes below 0x800 (the fallback range, 0x001-0xFFF);
        // records already anywhere in 0x001-0xFFF keep their IDs.
        auto assign = [&](uint32_t lo, bool spill) -> int {
            rows.clear();
            moved = navm = 0;
            std::set<uint32_t> taken = reserved;
            for (const auto& [id, f] : own)
                if (id >= std::max(lo, ownFloor) && id <= 0xFFF) taken.insert(id);
            taken.insert(dangling.begin(), dangling.end());
            uint32_t next = spill ? 0x800 : lo;
            uint32_t low = 1;  // spill: the next candidate below 0x800, once 0x800-0xFFF is full
            // The next free ID for a moved record, 0 when none is left.
            auto slot = [&]() -> uint32_t {
                while (next <= 0xFFF && taken.count(next)) ++next;
                if (next <= 0xFFF) return next++;
                if (!spill) return 0;
                while (low <= 0x7FF && taken.count(low)) ++low;
                return low <= 0x7FF ? low++ : 0;
            };
            for (const auto& [id, f] : own) {
                MapRow r;
                r.oldId = r.newId = id;
                r.type = f.first;
                r.editorId = f.second;
                if (id < ownFloor) {
                    r.how = "unchanged";
                } else if (id >= lo && id <= 0xFFF) {
                    if (reserved.count(id)) {
                        failCode = "reserved_id";
                        why = "record " + Hex6(id) + " (" + f.first + ") holds an ID that is reserved: another plugin injects a record with it";
                        return 2;
                    }
                    r.how = "unchanged";
                } else {
                    const uint32_t got = slot();
                    if (!got) {
                        size_t outside = 0, dang = 0;
                        for (const auto& o : own)
                            if (o.first >= ownFloor && (o.first < lo || o.first > 0xFFF)) ++outside;
                        for (uint32_t d : dangling)
                            if (d >= lo && d <= 0xFFF) ++dang;
                        why = std::to_string(counted) + " records (" + std::to_string(outside) + " outside the range) don't fit in " + Hex6(lo) + "-000FFF" +
                              (reserved.empty() ? "" : " with " + std::to_string(reserved.size()) + " reserved ID(s)") +
                              (dang ? std::string(reserved.empty() ? " with " : " and ") + std::to_string(dang) +
                                          " dangling own ID(s) kept free (references name them, no record holds them)"
                                    : std::string());
                        return 1;
                    }
                    r.newId = got;
                    r.how = "skqe-w compact-light";
                    ++moved;
                    if (f.first == "NAVM") ++navm;
                }
                rows.push_back(std::move(r));
            }
            return 0;
        };
        uint32_t lo = wide ? 0x001 : 0x800;
        int rc = assign(lo, false);
        if (rc == 1 && lo == 0x800 && self > 0 && !oldHeader) {
            // The reserved or dangling IDs took the room: 0x001-0xFFF is allowed (HEDR 1.71 and a master). 0x800-0xFFF is
            // filled first; only the overflow goes below 0x800.
            lo = 0x001;
            rc = assign(lo, true);
            if (rc == 0) {
                Warn("the records did not fit in 0x800-0xFFF beside the IDs kept free (reserved or dangling); 0x800-0xFFF was filled first and the "
                     "overflow went below 0x800 (0x001-0xFFF: HEDR 1.71 and a master allow it)");
            }
        }
        if (rc == 2) return Fail(failCode.c_str(), why);
        if (rc == 1) {
            std::string more;
            if (lo == 0x800) more = oldHeader ? "; resave in the Creation Kit first (header 1.71) to use 0x001-0xFFF" : "; with no master 0x001-0x7FF is not available";
            return Fail("too_many_records", why + more);
        }
        auto applied = std::make_shared<MapApplied>();
        MapDocument& m = applied->source;
        m.plugin = doc.name();
        m.mapSource = "skqe-w compact-light";
        m.rows = rows;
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
        WarnDanglingKept(dangling);
        Changed(doc.name(), "compact-light", "range", "", Hex6(lo) + "-000FFF, " + std::to_string(moved) + " of " + std::to_string(counted) + " record(s) renumbered");
        return LightFinish(wantEsl);
    }

    // --- upgrade-le ---------------------------------------------------------

    bool OpUpgradeLe(const Value& op) {
        LeUpgradeOptions o;
        o.ckDrops = BoolOr(op, "ck_drops", false);
        o.keepOrder = BoolOr(op, "keep_order", false);
        o.dataDir = DataDir(op);
        LeUpgradeResult r;
        std::string err;
        if (!UpgradeLe(doc, cat, e.data_->order, o, &r, &err)) return Fail(r.errorCode.empty() ? "upgrade_refused" : r.errorCode.c_str(), err);
        for (const auto& [now, was] : r.idMoves) idOrigin_[now] = was;  // the index fix gave these records other FormIDs
        e.LoadHeaderFacts();
        // Masters of masters, placed by the load order rules as the Creation Kit inserts them.
        for (const auto& m : r.addMasters) {
            if (!AddMaster(m, true, o.dataDir, false)) return false;
            r.applied["master_of_master_added"].count++;
            r.applied["master_of_master_added"].examples.push_back(m);
            for (const auto& p : res.possibleMisses) Warn("after adding " + m + ": " + p);
            res.possibleMisses.clear();
        }
        if (!r.addMasters.empty() && !RefreshHedr()) return false;
        auto list = [](const LeUpgradeRule& rule) {
            std::string ex;
            for (const auto& x : rule.examples) ex += (ex.empty() ? "" : "; ") + x;
            return ex;
        };
        for (const auto& [name, rule] : r.applied) Changed(doc.name(), "upgrade-le", name, list(rule), std::to_string(rule.count));
        for (const auto& [name, rule] : r.notDone) {
            Warn("not done: " + name + " (" + std::to_string(rule.count) + "): " + list(rule));
        }
        for (const auto& w : r.warnings) Warn(w);
        return true;
    }

#include "edit/ops_conditions.inc"
#include "edit/ops_crash.inc"
#include "edit/ops_scripts.inc"
#include "edit/ops_clean.inc"
#include "edit/ops_items.inc"
#include "edit/ops_cycles.inc"
#include "edit/ops_navgeom.inc"
#include "edit/ops_navfinalize.inc"
#include "edit/ops_regen.inc"
#include "edit/ops_regen_loc.inc"
#include "edit/ops_navops.inc"
#include "edit/ops_masters.inc"
#include "edit/ops_navprims.inc"
#include "edit/ops_restore.inc"

    // A key whose value has the wrong type must not be read as its default (a flag as off, a number as 0, a choice as
    // the default one) with the op reported done: it is refused before anything changes. null is "not given". Only the
    // keys an op reads are looked at; values inside lists and maps are checked where they are read.
    bool TypeGate(const Value& op, const std::string& name) {
        auto given = [&](const char* k) -> const Value* {
            const Value* v = op.Find(k);
            return v && v->kind() != Value::Kind::Null ? v : nullptr;
        };
        auto bad = [&](const char* k, const char* wants) {
            return Fail("bad_op", name + ": \"" + k + "\" " + wants + ", not " + JsonOf(*op.Find(k)));
        };
        static const std::map<std::string, std::vector<const char*>> kBools = {
            {"rebuild-onam", {"deleted"}},
            {"copy-as-override", {"replace"}},
            {"add-master", {"fileSize"}},
            {"clean-masters", {"report", "winners", "winners_among_masters"}},
            {"add-record", {"persistentCell"}},
            {"apply-map", {"esl", "force-identity", "force-possible", "check_target"}},
            {"compact-light", {"esl", "force-identity", "force-possible", "check_target"}},
            {"renumber", {"force-identity", "force-possible", "check_target"}},
            {"delete-record", {"withChildren"}},
            {"remove-override", {"withChildren"}},
            {"refresh-header", {"count", "next", "onam"}},
            {"upgrade-le", {"ck_drops", "keep_order"}},
            {"finalize-navmesh", {"plan"}},
            {"add-navmesh", {"compressed", "navi"}},
            {"remove-triangles", {"prune-vertices", "prune_vertices"}},
            {"set-navmesh-geometry", {"safe-grid"}},
            {"regenerate", {"keep_rnam_ofst"}},
            {"regenerate-locations", {"keep_rnam_ofst"}},
            {"vmad-remove-fragment", {"dropEmpty"}},
        };
        if (auto it = kBools.find(name); it != kBools.end())
            for (const char* k : it->second)
                if (const Value* v = given(k); v && v->kind() != Value::Kind::Bool) return bad(k, "is true or false");
        // force: the navmesh geometry ops (and set of a navmesh's NVNM) also take the names of questions (NavReadForce).
        if (const Value* v = given("force"); v && v->kind() != Value::Kind::Bool) {
            static const std::set<std::string> kNamed = {"move-vertex", "move-edge", "snap-edge-to-cell-border", "add-triangles",
                                                         "remove-triangles", "flip-triangle", "set-navmesh-geometry"};
            const bool named = kNamed.count(name) || (name == "set" && Lower(StrOr(op, "field", "")).rfind("nvnm", 0) == 0);
            if (!named) return bad("force", "is true or false");
        }
        std::vector<const char*> numbers = {"nth", "occurrence"};
        if (name == "add-condition") numbers.push_back("index");
        if (name == "move-condition") numbers.push_back("condition");
        if (name == "move-sub") numbers.push_back("to");
        if (name == "set-form-version") numbers.push_back("version");
        if (name == "add-record") numbers.push_back("flags");
        if (name == "convert-text-utf8") numbers.push_back("codepage");
        if (name.rfind("vmad-", 0) == 0) numbers.insert(numbers.end(), {"index", "phase", "stage", "log", "format"});
        int64_t n = 0;
        for (const char* k : numbers)
            if (const Value* v = given(k); v && !OpInt(*v, &n)) return bad(k, "is a whole number");
        // Choices read as text: any other type would be read as the default choice.
        std::vector<const char*> texts;
        if (name == "finalize-navmesh" || name == "drop-navmesh" || name == "undelete-navmesh" || name == "delete-navmesh")
            texts = {"split-tjunctions", "splitTjunctions", "empty-navmeshes", "emptyNavmeshes", "clockwise", "grid"};
        if (name == "drop-navmesh" || name == "undelete-navmesh") texts.insert(texts.end(), {"patch", "scope", "door-markers"});
        if (name == "flip-triangle") texts.push_back("mode");
        if (name == "trim-navi") texts.push_back("nvpp");
        if (name == "add-master") texts.push_back("at");
        for (const char* k : texts)
            if (const Value* v = given(k); v && !v->IsString()) return bad(k, "is text");
        if (name == "drop-navmesh" || name == "undelete-navmesh")
            if (const Value* v = given("esl"); v && v->kind() != Value::Kind::Bool && !v->IsString()) return bad("esl", "is auto, yes or no");
        if (name == "add-record")
            if (const Value* g = given("grid")) {
                if (g->kind() != Value::Kind::List || g->Items().size() != 2 || !OpInt(g->Items()[0], &n) || !OpInt(g->Items()[1], &n))
                    return bad("grid", "is [x, y], two whole numbers");
            }
        if (name == "move-ref")
            if (const Value* p = given("position"); p && p->kind() == Value::Kind::List)
                for (const Value& c : p->Items())
                    if (c.kind() == Value::Kind::Bool) return bad("position", "is [x, y, z], three numbers");
        if (name == "add-record")
            if (const Value* subs = given("subs"); subs && subs->kind() == Value::Kind::List)
                for (const Value& s : subs->Items())
                    if (const Value* f = s.kind() == Value::Kind::Map ? s.Find("force") : nullptr;
                        f && f->kind() != Value::Kind::Bool && f->kind() != Value::Kind::Null)
                        return Fail("bad_op", name + ": a sub's \"force\" is true or false, not " + JsonOf(*f));
        return true;
    }

    bool Dispatch(const Value& op) {
        if (op.kind() != Value::Kind::Map) return Fail("bad_op", "an op is a JSON object");
        const std::string& name = StrOr(op, "op", "");
        if (const Value* c = op.Find("confirm")) {
            // A list of kinds, or one string (the CLI's --confirm a,b).
            std::vector<std::string> kinds;
            if (c->IsString()) {
                const std::string& t = c->AsString();
                size_t p = 0;
                while (p <= t.size()) {
                    size_t q = t.find(',', p);
                    if (q == std::string::npos) q = t.size();
                    std::string k = t.substr(p, q - p);
                    while (!k.empty() && k.front() == ' ') k.erase(0, 1);
                    while (!k.empty() && k.back() == ' ') k.pop_back();
                    if (!k.empty()) kinds.push_back(k);
                    p = q + 1;
                }
            } else if (c->kind() == Value::Kind::List) {
                for (const Value& k : c->Items()) {
                    if (!k.IsString()) return Fail("bad_op", "confirm: a list of kinds (strings)");
                    kinds.push_back(k.AsString());
                }
            } else {
                return Fail("bad_op", "confirm: a list of kinds, e.g. [\"cell_crossing\"]");
            }
            for (const std::string& k : kinds) {
                bool known = false;
                std::string all;
                for (const ConfirmKind& ck : ConfirmKinds()) {
                    known = known || k == ck.kind;
                    all += (all.empty() ? "" : ", ") + std::string(ck.kind);
                }
                if (!known) return Fail("bad_op", "confirm: no question is called " + k + " (there are: " + all + ")");
                confirmed_.insert(k);
            }
        }
        {
            std::vector<std::string> damage = HeaderDamageOf(doc, name == "upgrade-le");
            if (!damage.empty()) {
                std::string list;
                for (const auto& d : damage) list += (list.empty() ? "" : "; ") + d;
                return Fail("bad_header", doc.name() + ": the header (TES4) is damaged: " + list +
                                              ". What the game makes of it is not known and no op can keep it straight: nothing was done");
            }
        }
        {
            const auto& known = EditOpNames();
            if (std::find(known.begin(), known.end(), name) == known.end()) return Fail("unknown_op", "no op named " + name);
        }
        if (!TypeGate(op, name)) return false;
        if (!DamageGate(op, name)) return false;
        if (name == "localize") return OpLocalize(op);
        if (name == "delocalize") return OpDelocalize(op);
        if (name == "convert-text-utf8") return OpConvertTextUtf8(op);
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
        if (name == "persist-refs") return OpPersistRefs(op);
        if (name == "move-ref") return OpMoveRef(op);
        if (name == "set-form-version") return OpSetFormVersion(op);
        if (name == "set-header") return OpSetHeader(op);
        if (name == "apply-map") return OpApplyMap(op);
        if (name == "compact-light") return OpCompactLight(op);
        if (name == "renumber") return OpRenumber(op);
        if (name == "copy-as-new") return OpCopyAsNew(op);
        if (name == "duplicate") return OpDuplicate(op);
        if (name == "change-formid") return OpChangeFormId(op);
        if (name == "remove-override") return OpRemoveOverride(op);
        if (name == "upgrade-le") return OpUpgradeLe(op);
        if (name == "restore") return OpRestore(op);
        if (name == "refresh-header") return OpRefreshHeader(op);
        if (name == "regenerate") return OpRegenerate(op);
        if (name == "add-condition") return OpAddCondition(op);
        if (name == "move-condition") return OpMoveCondition(op);
        if (name == "move-sub") return OpMoveSub(op);
        if (name == "move-vertex") return OpMoveVertex(op);
        if (name == "move-edge") return OpMoveEdge(op);
        if (name == "snap-edge-to-cell-border") return OpSnapEdge(op);
        if (name == "finalize-navmesh") return OpFinalizeNavmesh(op);
        if (name == "regenerate-locations") return OpRegenerateLocations(op);
        if (name == "drop-navmesh") return OpDropNavmesh(op, false);
        if (name == "undelete-navmesh") return OpDropNavmesh(op, true);
        if (name == "delete-navmesh") return OpDeleteNavmesh(op);
        if (name == "repair-nvpp") return OpRepairNvpp(op);
        if (name == "add-triangles") return OpAddTriangles(op);
        if (name == "remove-triangles") return OpRemoveTriangles(op);
        if (name == "flip-triangle") return OpFlipTriangle(op);
        if (name == "set-navmesh-geometry") return OpSetNavGeometry(op);
        if (name == "add-navmesh") return OpAddNavmesh(op);
        if (name == "trim-navi") return OpTrimNavi(op);
        if (name == "remove-navi") return OpRemoveNavi(op);
        if (name == "move-record") return OpMoveRecord(op);
        if (name == "undelete-refs") return OpClean(op, true, false);
        if (name == "clean-itm") return OpClean(op, false, true);
        if (name == "clean") return OpClean(op, true, true);
        if (name.rfind("vmad-", 0) == 0) return OpVmad(name, op);
        return Fail("unknown_op", "no op named " + name);
    }
};

Editor::Editor(Document* doc, const EditData* data) : doc_(doc), data_(data), original_(doc->rootPtr()), countBase_(doc->rootPtr()) {
    LoadHeaderFacts();
    inputMasters_ = masters_;
}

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
    std::ifstream in(skqe::platform::FsPath(path), std::ios::binary);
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
    float version = 0;
    {
        Bytes scratch;
        const uint8_t* body;
        size_t size;
        if (Document::PlainBody(*d.tes4(), &scratch, &body, &size)) {
            ParsedBody p = ParseBody(body, size);
            for (const SubView& sv : p.subs)
                if (SigIs(sv.sig, "HEDR") && sv.size >= 4) {
                    std::memcpy(&version, sv.data, 4);
                    break;
                }
        }
    }
    return Editor::Impl::ClassifyTargetRecords(d.root(), t, m, Editor::Impl::IsUpdatedCopy(d.path(), d.name(), m), version < kHedr171).injected;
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

bool Editor::FormIdsOf(const Node& record, std::vector<std::pair<Sig, uint32_t>>* out) const {
    Bytes scratch;
    const uint8_t* body;
    size_t size;
    if (!Document::PlainBody(record, &scratch, &body, &size)) return false;
    ParsedBody parsed = ParseBody(body, size);
    if (parsed.issue != BodyIssue::None) return false;
    auto traces = TraceSubs(SigText(record.sig()), record.formVersion(), localized_, parsed.subs, *data_->catalog);
    for (size_t i = 0; i < parsed.subs.size(); ++i) {
        for (const TraceLeaf& l : traces[i].leaves) {
            if (!l.pattern || !LeafIsFormId(*l.pattern) || l.size != 4) continue;
            out->emplace_back(parsed.subs[i].sig, U32(parsed.subs[i].data + l.offset));
        }
    }
    return true;
}

namespace {
// Every FormID leaf of a record, with its path; false when the body won't inflate or split.
bool RefsOfRecord(const Node& record, bool localized, const PatternCatalog& cat, std::vector<Editor::FormRef>* out, std::vector<size_t>* undecoded = nullptr) {
    Bytes scratch;
    const uint8_t* body;
    size_t size;
    if (!Document::PlainBody(record, &scratch, &body, &size)) return false;
    ParsedBody parsed = ParseBody(body, size);
    if (parsed.issue != BodyIssue::None) return false;
    auto traces = TraceSubs(SigText(record.sig()), record.formVersion(), localized, parsed.subs, cat);
    for (size_t i = 0; i < parsed.subs.size(); ++i) {
        if (undecoded && traces[i].hasPattern && !traces[i].decoded) undecoded->push_back(i);
        for (const TraceLeaf& l : traces[i].leaves) {
            if (!l.pattern || !LeafIsFormId(*l.pattern) || l.size != 4) continue;
            Editor::FormRef r{parsed.subs[i].sig, l.path, U32(parsed.subs[i].data + l.offset)};
            std::vector<std::string> storage;
            const std::vector<std::string>* types = Editor::FieldFormTypesIn(SigText(record.sig()), r.sig, r.path, parsed.subs[i].data,
                                                                              parsed.subs[i].size, &storage, &r.typed);
            if (r.typed && types) r.types = *types;
            out->push_back(std::move(r));
        }
    }
    return true;
}
}  // namespace

bool Editor::FormRefsOf(const Node& record, std::vector<FormRef>* out, std::vector<size_t>* undecoded) const {
    return RefsOfRecord(record, localized_, *data_->catalog, out, undecoded);
}

std::unordered_map<const Node*, std::vector<Editor::FormRef>> Editor::CoedGlobalRefs() {
    Impl im(*this);
    return im.CoedGlobalRefs();
}

const std::vector<std::string>* Editor::FieldFormTypes(const std::string& recordType, const Sig& sig, const std::string& path) {
    return Impl::FieldItemTypes(recordType, sig, path);
}

const std::vector<std::string>* Editor::FieldFormTypesIn(const std::string& recordType, const Sig& sig, const std::string& path,
                                                         const uint8_t* data, size_t size, std::vector<std::string>* storage,
                                                         bool* typed) {
    *typed = false;
    if (SigIs(sig, "CTDA") && size >= 32) {
        *typed = true;
        return Impl::ConditionLeafTypes(data, size, path, storage);
    }
    return Impl::FieldItemTypes(recordType, sig, path);
}

int Editor::FormTypeOf(uint32_t stored, std::string* type) {
    Impl im(*this);
    return im.FormTypeOf(stored, type);
}

std::string Editor::FormKeyOf(uint32_t stored) {
    Impl im(*this);
    return im.FormKey(stored);
}

Document* Editor::MasterFile(uint32_t index) {
    Impl im(*this);
    return im.MasterDocument(index);
}

int Editor::Locate(uint32_t stored, Located* out) {
    Impl im(*this);
    *out = Located{};
    const uint32_t h = stored >> 24;
    const uint32_t key = h >= im.SelfIndex() ? (im.SelfIndex() << 24 | (stored & 0xFFFFFF)) : stored;
    if (const auto* f = doc_->Find(key); f && !f->empty()) {
        *out = Located{doc_, masters_, (*f)[0], true};
        return 1;
    }
    if (h >= im.SelfIndex()) return 0;
    Impl::MasterHit hit;
    const int r = im.FindInMasters(stored, &hit);
    if (r == 1) *out = Located{hit.d, hit.masters, hit.path, false};
    return r;
}

uint32_t Editor::StoredFrom(const Document& d, const std::vector<std::string>& dm, uint32_t v) {
    Impl im(*this);
    return im.OursFrom(d, dm, v);
}

uint32_t Editor::StoredIn(const Document& d, const std::vector<std::string>& dm, uint32_t stored) {
    Impl im(*this);
    return im.TheirsOf(d, dm, stored);
}

int Editor::GridLand(uint32_t world, int32_t gx, int32_t gy, uint32_t* landWorld) {
    Impl im(*this);
    *landWorld = im.LandWorldOf(world);
    return im.GridHasLand(*landWorld, gx, gy);
}

int Editor::SeenListOf(uint32_t stored, SeenList* out, bool mastersOnly) {
    Impl im(*this);
    *out = SeenList{};
    auto fill = [&](const Document& d, const Node& n, const std::vector<std::string>& dm, bool own) {
        out->type = SigText(n.sig());
        out->editorId = Impl::EditorIdOf(n);
        out->flags = n.flags();
        out->own = own;
        CycleFields cf;
        if (!CycleKindOf(out->type) || !ReadCycleFields(n, &cf)) return;
        out->chanceNone = cf.chanceNone;
        out->listFlags = cf.listFlags;
        out->useParent = cf.useParent;
        if (cf.chanceGlobal) {
            const uint32_t g = own ? cf.chanceGlobal : im.OursFrom(d, dm, cf.chanceGlobal);
            out->chanceGlobal = g == UINT32_MAX ? 0 : g;
        }
        for (size_t i = 0; i < cf.targets.size(); ++i) {
            uint32_t ours = own ? cf.targets[i] : im.OursFrom(d, dm, cf.targets[i]);
            if (ours == UINT32_MAX) continue;
            out->entries.push_back(ours);
            if (i < cf.counts.size()) out->counts.push_back(cf.counts[i]);
        }
    };
    uint32_t h = stored >> 24;
    uint32_t key = h >= im.SelfIndex() ? (im.SelfIndex() << 24 | (stored & 0xFFFFFF)) : stored;
    if (!mastersOnly) {
        if (const auto* found = doc_->Find(key); found && !found->empty()) {
            if (const Node* n = doc_->At((*found)[0])) {
                fill(*doc_, *n, masters_, true);
                return 1;
            }
        }
    }
    if (h >= im.SelfIndex()) return 0;
    bool hit = false;
    bool all = im.EachMasterFile(h, [&](Document& d, const std::vector<std::string>& dm) {
        uint32_t theirs = im.TheirsOf(d, dm, stored);
        if (theirs == UINT32_MAX) return false;
        const auto* found = d.Find(theirs);
        if (!found || found->empty()) return false;
        const Node* n = d.At((*found)[0]);
        if (!n) return false;
        fill(d, *n, dm, false);
        hit = true;
        return true;
    });
    if (hit) return 1;
    return all ? 0 : -1;
}

std::string Editor::EditorIdOfRecord(const Node& record) { return Impl::EditorIdOf(record); }

bool Editor::MasterFactsOf(const std::string& name, const std::wstring& dir, bool* masterGroup, std::vector<std::string>* masters,
                           std::string* why) {
    Impl im(*this);
    Impl::MasterFacts f;
    if (!im.FactsOf(name, dir, &f, why)) return false;
    *masterGroup = f.masterGroup;
    *masters = f.masters;
    return true;
}

std::vector<std::string> HeaderDamageOf(const Document& doc, bool leRepairs) {
    std::vector<std::string> out;
    Bytes scratch;
    const uint8_t* body;
    size_t size;
    if (!Document::PlainBody(*doc.tes4(), &scratch, &body, &size)) {
        out.push_back("the header record will not inflate");
        return out;
    }
    ParsedBody p = ParseBody(body, size);
    if (p.issue != BodyIssue::None) {
        out.push_back("its subrecords can't be split exactly");
        return out;
    }
    auto nulText = [](const SubView& v) {
        return v.size >= 1 && v.data[v.size - 1] == 0 && std::memchr(v.data, 0, v.size) == v.data + v.size - 1;
    };
    size_t hedr = 0, cnam = 0, snam = 0;
    std::set<std::string> seen;
    const std::string self = Lower(doc.name());
    for (size_t i = 0; i < p.subs.size(); ++i) {
        const SubView& v = p.subs[i];
        std::string sig = SigText(v.sig);
        if (sig == "HEDR") {
            if (++hedr == 2) out.push_back("HEDR is there twice");
            if (i != 0 && hedr == 1) out.push_back("HEDR is not the first subrecord");
            if (v.size != 12) out.push_back("HEDR is " + std::to_string(v.size) + " bytes, not 12");
        } else if (sig == "MAST") {
            if (!nulText(v)) {
                out.push_back("a MAST name is not one NUL-terminated text");
            } else if (v.size == 1) {
                out.push_back("a MAST name is empty");
            } else {
                std::string name = Lower(std::string(reinterpret_cast<const char*>(v.data), v.size - 1));
                if (!seen.insert(name).second) out.push_back("master " + std::string(reinterpret_cast<const char*>(v.data)) + " is listed twice");
                if (name == self) out.push_back("the plugin lists itself (" + doc.name() + ") as a master");
            }
            if (!leRepairs && (i + 1 >= p.subs.size() || !SigIs(p.subs[i + 1].sig, "DATA"))) {
                out.push_back("MAST " + std::to_string(seen.size()) + " has no DATA after it");
            }
        } else if (sig == "DATA") {
            const bool afterMast = i > 0 && SigIs(p.subs[i - 1].sig, "MAST");
            size_t back = i;
            while (back > 0 && SigIs(p.subs[back - 1].sig, "DATA")) --back;
            const bool secondData = back < i && back > 0 && SigIs(p.subs[back - 1].sig, "MAST");  // a DATA after a master's DATA
            if (!afterMast && !(leRepairs && secondData)) {
                out.push_back("a DATA is not right after a MAST");
            } else if (afterMast && v.size != 8 && !leRepairs) {
                out.push_back("a master's DATA is " + std::to_string(v.size) + " bytes, not 8");
            }
        } else if (sig == "CNAM" || sig == "SNAM") {
            size_t& n = sig == "CNAM" ? cnam : snam;
            if (++n == 2) out.push_back(sig + " is there twice");
            if (!nulText(v) && !(leRepairs && v.size > 0 && std::memchr(v.data, 0, v.size) == nullptr)) {
                out.push_back(sig + " is not one NUL-terminated text");
            }
        }
    }
    if (hedr == 0) out.push_back("HEDR is missing");
    return out;
}

// The rows of a renumbering (own records, or the target's in a dependent) as full stored FormIDs; each now points to
// the FormID its record had in the input.
void Editor::RecordRenumbering(const MapApplied& m) {
    const std::string owner = Lower(m.asTarget ? doc_->name() : m.source.plugin);
    std::vector<std::pair<Identity, Identity>> moves;  // old, new
    for (const MapRow& r : m.source.rows)
        if (r.placed && r.oldId != r.newId) moves.push_back({{owner, r.oldId & 0xFFFFFF}, {owner, r.newId & 0xFFFFFF}});
    std::vector<std::pair<Identity, Identity>> origin;  // new, input
    for (const auto& [o, n] : moves) {
        auto it = facts_.inputIds.find(o);
        origin.push_back({n, it == facts_.inputIds.end() ? o : it->second});
    }
    for (const auto& mv : moves) facts_.inputIds.erase(mv.first);
    for (const auto& [n, in] : origin) {
        if (n == in) facts_.inputIds.erase(n);
        else facts_.inputIds[n] = in;
    }
}

OpResult Editor::Apply(const Value& op) {
    NodePtr before = doc_->rootPtr();
    const std::vector<std::string> mastersBefore = masters_;
    const bool localizedBefore = localized_;
    StringsState stringsBefore = strings_;
    SessionFacts factsBefore = facts_;
    const auto inheritedBefore = countsInherited_;
    const auto forcedBefore = countsForced_;
    const auto crashAllowedBefore = crashAllowed_;
    const auto wideWarnedBefore = wideWarned_;
    // What a restore vouched for covers the result of that op alone: any later op starts again.
    restoreVouched_ = false;
    restoreWhole_ = false;
    Impl impl(*this);
    bool ok = false;
    try {
        // A restore puts back bytes of a state that was whole once: none of an edit rules is checked (the op checks the file, the
        // record types and what it restores to).
        const bool isRestore = StrOr(op, "op", "") == "restore";
        ok = impl.Dispatch(op) &&
             (isRestore || (impl.RaiseEcznVersions(before) && impl.CheckCycles(before, StrOr(op, "op", ""), BoolOr(op, "force", false)) &&
                            impl.CheckCounts(before, op, BoolOr(op, "force", false)) &&
                            impl.CheckCrashShapes(before, op, BoolOr(op, "force", false)) &&
                            impl.CheckPlacedRefs(before, StrOr(op, "op", ""), BoolOr(op, "force", false)) &&
                            impl.CheckPersistenceRules(before, StrOr(op, "op", ""), BoolOr(op, "force", false))));
    } catch (const std::exception& ex) {
        impl.Fail("internal", ex.what());
    }
    impl.res.ok = ok;
    if (!ok) {
        doc_->SetRoot(before);  // nothing happened
        strings_ = stringsBefore;
        facts_ = factsBefore;
        countsInherited_ = inheritedBefore;
        countsForced_ = forcedBefore;
        crashAllowed_ = crashAllowedBefore;
        wideWarned_ = wideWarnedBefore;
        LoadHeaderFacts();
        impl.res.changes.clear();
        impl.res.ripples.clear();
        return impl.res;
    }
    if (impl.res.mapApplied) RecordRenumbering(*impl.res.mapApplied);
    if (StrOr(op, "op", "") != "restore") otherOps_ = true;
    if (doc_->rootPtr() != before || !impl.writable_.empty()) {
        // The journal record of the op: the trees before and after it, and what the op itself reported.
        auto jc = std::make_shared<JournalCapture>();
        jc->op = op;
        jc->before = before;
        jc->after = doc_->rootPtr();
        jc->mastersBefore = mastersBefore;
        jc->mastersAfter = masters_;
        jc->stringsBefore = stringsBefore;
        jc->stringsAfter = strings_;
        jc->localizedBefore = localizedBefore;
        jc->localizedAfter = localized_;
        jc->changes = impl.res.changes;
        jc->ripples = impl.res.ripples;
        jc->newForm = impl.res.newForm;
        jc->warnings = impl.res.warnings;
        jc->opId = JournalNewId();
        undo_.push_back({before, stringsBefore, factsBefore, jc, crashAllowedBefore, inheritedBefore, forcedBefore, wideWarnedBefore});
        redo_.clear();
        pending_.push_back(std::move(jc));
    }
    return impl.res;
}

std::vector<size_t> Editor::MembersOutsideItems(const std::string& rt, const std::vector<SubView>& subs) const {
    std::vector<size_t> out;
    const auto* order = data_->order.Of(rt);
    if (!order) return out;
    for (size_t i = 0; i < subs.size(); ++i)
        if (Impl::OnlyInsideEndMarkedItems(rt, *order, subs[i].sig) && !Impl::InsideEndMarkedItem(rt, subs, i)) out.push_back(i);
    return out;
}

std::vector<size_t> Editor::UnclosedItems(const std::string& rt, const std::vector<SubView>& subs) const {
    std::vector<size_t> out;
    for (size_t i = 0; i < subs.size(); ++i) {
        const GroupItem* g = Impl::EndMarkedGroup(rt, subs[i].sig);
        if (!g) continue;
        size_t k = i + 1;
        while (k < subs.size() && !SigIs(subs[k].sig, g->end) && !Impl::EndMarkedGroup(rt, subs[k].sig)) ++k;
        if (k == subs.size() || !SigIs(subs[k].sig, g->end)) out.push_back(i);
    }
    return out;
}

size_t Editor::PlacementOf(const std::string& rt, const std::vector<Sig>& sigs, const Sig& sig, std::string* why) {
    Impl impl(*this);
    OwnedBody b;
    b.subs.reserve(sigs.size());
    for (const Sig& s : sigs) b.Insert(b.subs.size(), s, Bytes{});
    size_t at = 0;
    if (!impl.PlaceNew(rt, b, sig, Value::Map(), &at, true)) {
        *why = impl.res.code + ": " + impl.res.message;
        return SIZE_MAX;
    }
    return at;
}

namespace {
// The capture of an undo or a redo: what the journal needs when the op it takes back was written already.
std::shared_ptr<JournalCapture> StepCapture(const char* what, const JournalCapture& of, NodePtr before, NodePtr after, const std::vector<std::string>& mastersBefore,
                                            const std::vector<std::string>& mastersAfter, const StringsState& stringsBefore, const StringsState& stringsAfter,
                                            bool locBefore, bool locAfter) {
    auto c = std::make_shared<JournalCapture>();
    Value op = Value::Map();
    op.Set("op", Value::Str(what));
    op.Set("undone", Value::Str(of.opId));
    if (const Value* name = of.op.Find("op")) op.Set("undone_op", *name);
    c->op = op;
    c->before = std::move(before);
    c->after = std::move(after);
    c->mastersBefore = mastersBefore;
    c->mastersAfter = mastersAfter;
    c->stringsBefore = stringsBefore;
    c->stringsAfter = stringsAfter;
    c->localizedBefore = locBefore;
    c->localizedAfter = locAfter;
    c->opId = JournalNewId();
    c->undoOf = &of;
    return c;
}
}  // namespace

bool Editor::Undo() {
    if (undo_.empty()) return false;
    const NodePtr rootBefore = doc_->rootPtr();
    const std::vector<std::string> mastersBefore = masters_;
    const StringsState stringsBefore = strings_;
    const bool locBefore = localized_;
    const std::shared_ptr<JournalCapture> cap = undo_.back().cap;
    redo_.push_back({doc_->rootPtr(), strings_, facts_, cap, crashAllowed_, countsInherited_, countsForced_, wideWarned_});
    doc_->SetRoot(undo_.back().root);
    strings_ = undo_.back().strings;
    facts_ = undo_.back().facts;
    crashAllowed_ = undo_.back().crashAllowed;
    countsInherited_ = undo_.back().countsInherited;
    countsForced_ = undo_.back().countsForced;
    wideWarned_ = undo_.back().wideWarned;
    restoreVouched_ = false;  // what a restore vouched for was the state it made, not this one
    restoreWhole_ = false;
    undo_.pop_back();
    LoadHeaderFacts();
    if (cap) {
        if (!cap->journaled && !pending_.empty() && pending_.back() == cap) {
            pending_.pop_back();  // never written: as if it had not happened
        } else {
            pending_.push_back(StepCapture("undo", *cap, rootBefore, doc_->rootPtr(), mastersBefore, masters_, stringsBefore, strings_, locBefore, localized_));
        }
    }
    return true;
}

bool Editor::Redo() {
    if (redo_.empty()) return false;
    const NodePtr rootBefore = doc_->rootPtr();
    const std::vector<std::string> mastersBefore = masters_;
    const StringsState stringsBefore = strings_;
    const bool locBefore = localized_;
    const std::shared_ptr<JournalCapture> cap = redo_.back().cap;
    undo_.push_back({doc_->rootPtr(), strings_, facts_, cap, crashAllowed_, countsInherited_, countsForced_, wideWarned_});
    doc_->SetRoot(redo_.back().root);
    strings_ = redo_.back().strings;
    facts_ = redo_.back().facts;
    crashAllowed_ = redo_.back().crashAllowed;
    countsInherited_ = redo_.back().countsInherited;
    countsForced_ = redo_.back().countsForced;
    wideWarned_ = redo_.back().wideWarned;
    restoreVouched_ = false;
    restoreWhole_ = false;
    redo_.pop_back();
    LoadHeaderFacts();
    if (cap) {
        if (!pending_.empty() && pending_.back()->undoOf == cap.get()) {
            pending_.pop_back();  // the undo had not been written: both go
        } else if (!cap->journaled && std::find(pending_.begin(), pending_.end(), cap) == pending_.end()) {
            pending_.push_back(cap);  // it was dropped by its undo before any save: it is back
        } else {
            pending_.push_back(StepCapture("redo", *cap, rootBefore, doc_->rootPtr(), mastersBefore, masters_, stringsBefore, strings_, locBefore, localized_));
        }
    }
    return true;
}

std::vector<const JournalCapture*> Editor::JournalPending() const {
    std::vector<const JournalCapture*> out;
    for (const auto& c : pending_) out.push_back(c.get());
    return out;
}

void Editor::MarkJournaled() {
    for (auto& c : pending_) c->journaled = true;
    pending_.clear();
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

const std::vector<std::string>& Editor::LocalizedDamage() {
    Impl impl(*this);
    return impl.InlineDamage();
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
// A field filter: "" every value, "SPIT" a subrecord's, "SPIT.cast_type" one (and the values below it).
bool FieldMatches(const std::string& field, const std::string& filter) {
    if (filter.empty() || field == filter) return true;
    if (field.size() <= filter.size() || field.compare(0, filter.size(), filter) != 0) return false;
    const char next = field[filter.size()];
    return next == '.' || next == '[';
}

// "[2]" -> "[n]": a list's items as StaticLeaves names them.
std::string AnyIndex(const std::string& path) {
    std::string out;
    for (size_t i = 0; i < path.size(); ++i) {
        if (path[i] == '[') {
            size_t close = path.find(']', i);
            if (close != std::string::npos && close > i + 1 &&
                std::all_of(path.begin() + static_cast<std::ptrdiff_t>(i) + 1, path.begin() + static_cast<std::ptrdiff_t>(close), [](char c) { return c >= '0' && c <= '9'; })) {
                out += "[n]";
                i = close;
                continue;
            }
        }
        out.push_back(path[i]);
    }
    return out;
}
}  // namespace

OpResult Editor::DescribeFields(const std::string& form, const std::string& field, bool full, Value* out, std::string* text) {
    Impl impl(*this);
    Path path;
    uint32_t stored = 0;
    Value none = Value::Map();
    if (!impl.FindUnique(form, none, &path, &stored)) return impl.res;
    const Node& node = *doc_->At(path);
    OwnedBody b;
    if (!impl.LoadBody(node, &b)) return impl.res;
    const std::string rt = SigText(node.sig());
    auto traces = TraceSubs(rt, node.formVersion(), localized_, b.subs, *data_->catalog);
    Value leaves = Value::List();
    std::string lines;
    std::map<std::string, size_t> seen, total;
    for (const SubView& s : b.subs) ++total[SigText(s.sig)];
    for (size_t i = 0; i < b.subs.size(); ++i) {
        const std::string sig = SigText(b.subs[i].sig);
        const size_t nth = seen[sig]++;
        // A subrecord that occurs more than once is named by its occurrence, as set names it.
        const std::string base = total[sig] > 1 || data_->catalog->IsMulti(rt, sig) ? sig + "[" + std::to_string(nth) + "]" : sig;
        auto add = [&](LeafSpec spec) {
            if (!FieldMatches(spec.field, field)) return;
            leaves.Items().push_back(SpecJson(spec, full));
            lines += "  " + SpecText(spec, full) + "\n";
        };
        if (!traces[i].hasPattern || !traces[i].decoded) {
            LeafSpec spec;
            spec.field = base;
            spec.kind = "bytes";
            spec.type = "bytes";
            spec.note = traces[i].hasPattern ? "does not decode (" + traces[i].failure + "): set it with raw" : "no pattern: set it with raw";
            add(spec);
            continue;
        }
        for (const TraceLeaf& l : traces[i].leaves) {
            LeafSpec spec = impl.SpecFor(rt, b.subs, i, l, path);
            spec.field = l.path.empty() ? base : l.path[0] == '[' ? base + l.path : base + "." + l.path;
            add(std::move(spec));
        }
    }
    if (!field.empty() && leaves.Items().empty()) {
        impl.Fail("not_found", "no value at " + field + " in " + rt + " " + form);
        return impl.res;
    }
    Value o = Value::Map();
    o.Set("ok", Value::Bool(true));
    o.Set("form", Value::Str(impl.FormKey(stored)));
    o.Set("type", Value::Str(rt));
    const std::string edid = Impl::EditorIdOf(node);
    if (!edid.empty()) o.Set("edid", Value::Str(edid));
    o.Set("leaves", std::move(leaves));
    *out = std::move(o);
    *text = rt + " " + (edid.empty() ? std::string() : edid + " ") + impl.FormKey(stored) + "\n" + lines;
    impl.res.ok = true;
    return impl.res;
}

bool Editor::DescribeTypeField(const PatternCatalog& catalog, const std::string& type, const std::string& field, bool full, Value* out,
                               std::string* text, std::string* error) {
    if (type.size() != 4) {
        *error = "a record type is four characters (NPC_)";
        return false;
    }
    if (field.size() < 4) {
        *error = "give --field: a subrecord (ACBS) or a value in it (ACBS.flags)";
        return false;
    }
    const std::string sig = field.substr(0, 4);
    const Pattern* pat = catalog.Find(type, sig);
    if (!pat) {
        *error = "the catalogue has no pattern for " + type + "." + sig;
        return false;
    }
    std::string inner = field.substr(4);
    std::string base = sig;
    if (!inner.empty() && inner[0] == '[') {
        // An occurrence ("CTDA[2].run_on"): every occurrence reads alike; the field is printed as named.
        size_t close = inner.find(']');
        if (close != std::string::npos) {
            base = sig + inner.substr(0, close + 1);
            inner = inner.substr(close + 1);
        }
    }
    if (!inner.empty() && inner[0] == '.') inner = inner.substr(1);
    const std::string want = AnyIndex(inner);
    std::vector<std::pair<std::string, const Pattern*>> all;
    StaticLeaves(*pat, &all, type);
    Value leaves = Value::List();
    std::string lines, names;
    Sig s;
    std::memcpy(s.data(), sig.data(), 4);
    for (const auto& l : all) {
        names += (names.empty() ? "" : ", ") + (l.first.empty() ? std::string("(whole)") : l.first);
        if (!want.empty() && !FieldMatches(l.first, want)) continue;
        LeafSpec spec = SpecOfPattern(type, sig, l.first, l.second);
        Impl::AddFieldFacts(type, s, l.first, &spec);
        spec.field = FieldText(base, l.first);
        leaves.Items().push_back(SpecJson(spec, full));
        lines += "  " + SpecText(spec, full) + "\n";
    }
    if (leaves.Items().empty()) {
        *error = "no value at " + field + " in " + type + "; values of " + sig + ": " + names;
        return false;
    }
    Value o = Value::Map();
    o.Set("ok", Value::Bool(true));
    o.Set("type", Value::Str(type));
    o.Set("leaves", std::move(leaves));
    *out = std::move(o);
    *text = type + " (catalogue)\n" + lines;
    return true;
}

namespace {

std::wstring FullPath(const std::wstring& p) { return skqe::platform::FullPath(p); }

// What a write to `p` reaches (links resolved, `link/..` the way the kernel reads it): the path the output guards look at.
std::wstring KernelPath(const std::wstring& p) { return skqe::platform::KernelPath(p); }

// A full path in the extended form when it is long (names past MAX_PATH only work so, on Windows); shorter ones stay as they are.
std::wstring LongForm(const std::wstring& full) { return full.size() < 240 ? full : skqe::platform::ExtendedPath(full); }

// Where a folder really is, past junctions and symlinks.
std::wstring FinalPath(const std::wstring& p) { return skqe::platform::FinalPath(p); }

bool FileIdOf(const std::wstring& p, skqe::platform::FileIdentity* info) { return skqe::platform::IdentityOf(std::filesystem::path(p), info); }

// A folder the game's files live in, where nothing is written: any Skyrim Special Edition\Data folder (by name); the
// game's folder itself (the one holding SkyrimSE.exe; not its other subfolders, such as an MO2 instance kept there);
// and the Data folder beside SkyrimSE.exe with everything below it. \\?\, \\?\UNC\ and \\.\ forms are read as the
// paths they name.
bool InGameData(std::wstring folder) {
    for (auto& c : folder)
        if (c == L'/') c = L'\\';
    if (folder.rfind(L"\\\\?\\UNC\\", 0) == 0) folder = L"\\\\" + folder.substr(8);
    else if (folder.rfind(L"\\\\?\\", 0) == 0 || folder.rfind(L"\\\\.\\", 0) == 0) folder = folder.substr(4);
    std::wstring lower = folder;
    for (auto& c : lower) c = towlower(c);
    if ((lower + L"\\").find(L"\\skyrim special edition\\data\\") != std::wstring::npos) return true;
    while (!folder.empty() && folder.back() == L'\\' && folder.size() > 3) folder.pop_back();
    auto hasExe = [](const std::wstring& dir) { return skqe::platform::Exists(std::filesystem::path(dir + L"\\SkyrimSE.exe")); };
    if (hasExe(folder)) return true;  // the game's folder itself
    std::wstring at = folder;
    while (true) {
        const size_t slash = at.find_last_of(L'\\');
        if (slash == std::wstring::npos || slash < 2) break;
        std::wstring name = at.substr(slash + 1);
        for (auto& c : name) c = towlower(c);
        const std::wstring up = at.substr(0, slash);
        if (name == L"data" && hasExe(up)) return true;  // the game's Data folder, or below it
        at = up;
    }
    return false;
}

}  // namespace

const char* const kGameFolderRefusal = "never writes into the game's folder (beside SkyrimSE.exe) or a game Data folder";

bool InGameFolder(const std::wstring& path) {
    std::wstring full = KernelPath(path);
    size_t slash = full.find_last_of(L"\\/");
    std::wstring folder = slash == std::wstring::npos ? L"." : full.substr(0, slash);
    std::wstring existing = folder;
    while (!skqe::platform::Exists(std::filesystem::path(existing))) {
        size_t up = existing.find_last_of(L"\\/");
        if (up == std::wstring::npos || up < skqe::platform::kMinFolderUp) break;
        existing.resize(up);
    }
    return InGameData(folder) || InGameData(FinalPath(existing));
}

bool CanWriteOutput(const std::wstring& path, bool overwrite, const std::vector<std::wstring>& inputs, std::string* why) {
    std::wstring full = KernelPath(path);
    size_t slash = full.find_last_of(L"\\/");
    std::wstring folder = slash == std::wstring::npos ? L"." : full.substr(0, slash);
    // The nearest folder that exists: the output's own, or the one its missing folders would be made in.
    std::wstring existing = folder;
    while (!skqe::platform::Exists(std::filesystem::path(existing))) {
        size_t up = existing.find_last_of(L"\\/");
        if (up == std::wstring::npos || up < skqe::platform::kMinFolderUp) break;
        existing.resize(up);
    }
    if (InGameData(folder) || InGameData(FinalPath(existing))) {
        *why = "never writes into the game's folder (beside SkyrimSE.exe) or a game Data folder";
        return false;
    }
    if (!skqe::platform::IsDir(std::filesystem::path(existing))) {
        *why = "the output folder can't be made (no existing folder above it)";
        return false;
    }
    skqe::platform::FileIdentity out{};
    if (FileIdOf(full, &out)) {
        if (out.isDir) {
            *why = "the output is a folder";
            return false;
        }
        for (const auto& src : inputs) {
            skqe::platform::FileIdentity in{};
            if (!src.empty() && FileIdOf(src, &in) && in.volume == out.volume && in.index == out.index) {
                *why = "the output is an input file (or a hard link of it)";
                return false;
            }
        }
        if (IsLoadOrderFileName(full)) {
            *why = "the output is a load order file";
            return false;
        }
        if (!overwrite) {
            *why = "the output exists (overwrite to replace it)";
            return false;
        }
    }
    return true;
}

std::filesystem::path LongPathOf(const std::filesystem::path& p);  // eslify.cpp

bool CommitFiles(const std::vector<std::pair<std::wstring, std::wstring>>& movesIn, std::string* error, bool* intact) {
    namespace pl = skqe::platform;
    if (intact) *intact = true;
    // A path near or past MAX_PATH is used in the extended form for every call below (a long out folder); the others are left as given.
    auto longForm = [](const std::wstring& w) { return w.size() >= 240 ? LongPathOf(std::filesystem::path(w)).wstring() : w; };
    std::vector<std::pair<std::wstring, std::wstring>> moves;
    for (const auto& m : movesIn) moves.emplace_back(longForm(m.first), longForm(m.second));
    auto narrow = [](const std::wstring& w0) { return pl::ToUtf8(pl::ShownPath(w0)); };  // messages name the path without a prefix
    auto P = [](const std::wstring& w) { return std::filesystem::path(w); };
    auto dropTemps = [&] {
        for (const auto& m : moves) pl::RemoveFile(P(m.first));
    };
    // Every existing final must be replaceable before anything moves.
    for (const auto& [temp, final_] : moves) {
        pl::FileInfo fi;
        if (!pl::Stat(P(final_), &fi)) continue;
        std::string why;
        if (fi.isDir) why = "is a folder";
        else if (fi.readOnly) why = "is read-only";
        else {
            const uint32_t err = pl::ProbeWritable(P(final_));
            if (err != 0 && pl::ErrorIsNotFound(err)) continue;  // moved away since by another run saving beside this one
            if (err != 0) why = "can't be written (error " + std::to_string(err) + ")";
        }
        if (!why.empty()) {
            *error = narrow(final_) + " " + why + ": nothing was replaced";
            dropTemps();
            return false;
        }
    }
    // The temps reach the disk before any rename: after a power loss a final is the old file or the whole new one.
    for (const auto& m : moves) pl::FlushFile(P(m.first));  // (a temp that cannot be opened is checked by the rename below)
    std::vector<std::pair<std::wstring, std::wstring>> backups;  // final, its backup
    std::vector<std::wstring> placed;
    // Puts every file back; what it could not is listed (an empty text: everything is as it was).
    auto rollback = [&]() -> std::string {
        std::string left;
        auto note = [&](const std::string& s) { left += (left.empty() ? "" : "; ") + s; };
        std::set<std::wstring> backedUp;
        for (const auto& b : backups) backedUp.insert(b.first);
        for (const auto& p : placed) {
            // A placed final with a backup is replaced by the backup below; a new one is deleted.
            if (backedUp.count(p)) continue;
            if (!pl::RemoveFile(P(p)) && !pl::ErrorIsNotFound(pl::LastError()))
                note(narrow(p) + " (new) could not be deleted (error " + std::to_string(pl::LastError()) + ")");
        }
        for (const auto& [final_, bak] : backups) {
            uint32_t err = 0;
            if (!pl::MoveFileRetrying(P(bak), P(final_), true, &err))
                note(narrow(final_) + " could not be put back (error " + std::to_string(err) + "): the old file is " + narrow(bak));
        }
        dropTemps();
        if (!left.empty() && intact) *intact = false;
        return left;
    };
    auto rolledBack = [&](const std::string& what) {
        std::string left = rollback();
        return left.empty() ? what + ": every file was put back as it was" : what + "; NOT put back: " + left;
    };
    for (const auto& [temp, final_] : moves) {
        if (!pl::Exists(P(final_))) continue;
        // Per process: two runs saving beside one another (a shared map document) never take the same backup name.
        std::wstring bak = final_ + L".skqe-w.bak" + std::to_wstring(pl::ProcessId());
        pl::RemoveFile(P(bak));
        uint32_t err = 0;
        if (!pl::MoveFileRetrying(P(final_), P(bak), false, &err)) {
            if (pl::ErrorIsNotFound(err)) continue;  // gone since (another run moved it): nothing to keep
            std::string what = narrow(final_) + " could not be moved aside (error " + std::to_string(err) + ")";
            std::string left = rollback();
            *error = left.empty() ? what + ": nothing was replaced" : what + "; NOT put back: " + left;
            return false;
        }
        backups.emplace_back(final_, bak);
    }
    for (const auto& [temp, final_] : moves) {
        // replace: another run may have put a file there since (last writer wins, as before).
        uint32_t err = 0;
        if (!pl::MoveFileRetrying(P(temp), P(final_), true, &err)) {
            *error = rolledBack("cannot rename " + narrow(final_) + " into place (error " + std::to_string(err) + ")");
            return false;
        }
        placed.push_back(final_);
    }
    for (const auto& b : backups) pl::RemoveFile(P(b.second));
    return true;
}

std::vector<std::string> Editor::CountProblems() const {
    std::vector<std::string> out;
    if (doc_->rootPtr() == original_) return out;
    if (restoreWhole_ && !otherOps_) return out;  // a rollback to a state it vouched for: judged as a whole
    std::vector<const Node*> now;
    Impl::EditedRecords(doc_->root(), &now);
    Impl::NodesById oldById;
    bool indexed = false;
    for (const Node* rec : now) {
        std::vector<CountMismatch> m = Impl::MismatchesOf(localized_, *data_->catalog, *rec);
        if (m.empty()) continue;
        if (!indexed) {
            indexed = true;
            Impl::IndexById(*countBase_, &oldById);
        }
        // What the record itself held in the first tree: found by the FormID it had in the input (through renumberings and master-list
        // changes), and not at all for a record a copy put in another one's place. What an op noted for it (countsInherited_) is by the
        // FormID it holds now.
        std::vector<CountMismatch> old;
        {
            const uint32_t nowId = rec->formId();
            const uint32_t idx = nowId >> 24;
            Identity k{Lower(idx < masters_.size() ? masters_[idx] : doc_->name()), nowId & 0xFFFFFF};
            if (auto it = facts_.inputIds.find(k); it != facts_.inputIds.end()) k = it->second;
            uint32_t inputId = UINT32_MAX;
            for (size_t i = 0; i < inputMasters_.size() && inputId == UINT32_MAX; ++i)
                if (Lower(inputMasters_[i]) == k.first) inputId = static_cast<uint32_t>(i) << 24 | k.second;
            if (inputId == UINT32_MAX && Lower(doc_->name()) == k.first) inputId = static_cast<uint32_t>(inputMasters_.size()) << 24 | k.second;
            bool replaced = false;
            if (auto fk = countsForced_.find(nowId); fk != countsForced_.end()) replaced = fk->second.count(Impl::kReplacedMark) != 0;
            if (!replaced && inputId != UINT32_MAX)
                if (auto it = oldById.find(inputId); it != oldById.end())
                    for (const Node* o : it->second)
                        if (o->sig() == rec->sig())
                            for (CountMismatch& y : Impl::MismatchesOf(localized_, *data_->catalog, *o)) old.push_back(std::move(y));
            if (auto inh = countsInherited_.find(nowId); inh != countsInherited_.end())
                for (const std::string& key : inh->second) old.push_back({"", key, ""});
        }
        for (const CountMismatch& x : NewCountMismatches(m, &old)) {
            // (a list longer than its count can say, with its count left alone, was inherited when the op was checked)
            char id[16];
            snprintf(id, sizeof(id), "%08X", rec->formId());
            out.push_back(doc_->name() + ":" + std::string(id).substr(2) + " " + SigText(rec->sig()) + ": " + x.what);
        }
    }
    for (const CountMismatch& x : FileCountMismatches(FileCountsOf(doc_->root()), FileCountsOf(*countBase_))) out.push_back("TES4: " + x.what);
    return out;
}

// The records that hold a list longer than its count can say (R-SHARED-002) and that no op warned about, as warnings: a
// plugin with one is opened or saved as it is.
std::vector<std::string> Editor::WideListWarnings(bool includeWarned) const {
    std::vector<std::string> out;
    std::vector<const Node*> all;
    Impl::AllRecords(doc_->root(), &all);
    for (const Node* rec : all) {
        if ((!includeWarned && wideWarned_.count(rec->formId())) || !CountRuleTypeNamed(SigText(rec->sig()))) continue;
        Bytes scratch;
        const uint8_t* body;
        size_t size;
        if (!Document::PlainBody(*rec, &scratch, &body, &size)) continue;
        // The smallest record over a limit: 256 IDLA entries are 1024 bytes (an LVLO, a DSTD, an XLRM or an ESCE with its 6-byte header is more,
        // for more entries). A second LLCT / IDLC needs no long list: the records that hold those lists are read whatever their size.
        const std::string type = SigText(rec->sig());
        if (size < 1024 && type != "LVLI" && type != "LVLN" && type != "LVSP" && type != "IDLM" && type != "PACK") continue;
        ParsedBody pb = ParseBody(body, size);
        if (pb.issue != BodyIssue::None && pb.issue != BodyIssue::TrailingBytes) continue;
        for (const CountOverflow& o : CountOverflows(SigText(rec->sig()), pb.subs)) {
            char id[16];
            snprintf(id, sizeof(id), "%06X", rec->formId() & 0xFFFFFF);
            const uint32_t h = rec->formId() >> 24;
            const std::string& owner = h < masters_.size() ? masters_[h] : doc_->name();
            out.push_back(owner + ":" + id + " " + SigText(rec->sig()) + ": " + o.what + " (R-SHARED-002; the plugin holds it as it came)");
        }
    }
    return out;
}

std::vector<std::string> Editor::CrashProblems() const {
    std::vector<std::string> out;
    if (doc_->rootPtr() == original_) return out;
    if (restoreVouched_ && !otherOps_) return out;  // a rollback whose result matched the plan's SHA-256: judged as a whole
    std::vector<const Node*> now;
    Impl::EditedRecords(doc_->root(), &now);
    for (const Node* rec : now) {
        std::vector<CrashIssue> issues;
        if (Impl::CrashCountsOf(*rec, &issues).empty()) continue;
        std::map<std::string, size_t> accepted;
        if (auto al = crashAllowed_.find(rec->formId()); al != crashAllowed_.end()) accepted = al->second;
        std::map<std::string, size_t> seen;
        for (const CrashIssue& i : issues) {
            const auto amt = accepted.find(std::string(kCrashAmountKey) + i.key);
            const bool more = i.amount && (amt == accepted.end() || i.amount > amt->second);  // more than was accepted
            if (++seen[i.key] <= (accepted.count(i.key) ? accepted.at(i.key) : size_t{0}) && !more) continue;
            char id[16];
            snprintf(id, sizeof(id), "%06X", rec->formId() & 0xFFFFFF);
            const uint32_t h = rec->formId() >> 24;
            const std::string& owner = h < masters_.size() ? masters_[h] : doc_->name();  // as set names it
            out.push_back(owner + ":" + id + " " + SigText(rec->sig()) + ": " + i.what + " (" + i.rule + ")");
        }
    }
    return out;
}

std::string Editor::CrashRefusalText(const std::vector<std::string>& problems) {
    std::vector<std::string> shapes, wide, second;
    for (const std::string& x : problems) {
        if (x.find("(R-SHARED-002)") == std::string::npos) shapes.push_back(x);
        else if (x.find("the list has one count") != std::string::npos) second.push_back(x);
        else wide.push_back(x);
    }
    auto join = [](const std::vector<std::string>& v) {
        std::string list;
        for (size_t i = 0; i < v.size() && i < 5; ++i) list += (list.empty() ? "" : "; ") + v[i];
        return list + (v.size() > 5 ? "; ..." : "");
    };
    std::string text;
    auto add = [&](const std::string& s) { text += std::string(text.empty() ? "" : " ") + s; };
    if (!shapes.empty())
        add("refused: " + std::to_string(shapes.size()) +
            " record(s) are left in a shape the game breaks on (finish the group, or take out an empty XRGD: force does not pass the save for these), nothing was written: " + join(shapes));
    if (!wide.empty())
        add("refused: " + std::to_string(wide.size()) +
            " record(s) hold a list longer than its count can say (shorten the list: force does not pass the save for these), nothing was written: " + join(wide));
    if (!second.empty())
        add("refused: " + std::to_string(second.size()) +
            " record(s) hold a second count for a list that has one (remove it: remove-sub of the second LLCT / IDLC with force, then edit the list), nothing was written: " + join(second));
    return text;
}

std::string Editor::CountRefusal() const {
    std::vector<std::string> bad = CountProblems();
    std::string all;
    for (size_t i = 0; i < bad.size() && i < 5; ++i) all += (all.empty() ? "" : "; ") + bad[i];
    std::string text;
    if (!bad.empty()) text = "refused: " + std::to_string(bad.size()) + " count(s) do not match their lists, nothing was written: " + all + (bad.size() > 5 ? "; ..." : "");
    text += std::string(text.empty() ? "" : " ") + CrashRefusalText(CrashProblems());
    while (!text.empty() && text.back() == ' ') text.pop_back();
    return text;
}

bool Editor::Save(const std::wstring& path, const SaveOptions& opt, std::string* error) {
    {
        // the file written now may have been read for COED owners
        std::lock_guard<std::mutex> lock(g_fileTypesMu);
        g_fileTypes.erase(FileTypesKey(path));
    }
    // The Strings folder made here goes again when the save fails (only while it is empty: nothing else is touched).
    struct MadeFolder {
        std::wstring path;
        bool keep = false;
        ~MadeFolder() {
            if (!path.empty() && !keep) skqe::platform::RemoveDir(std::filesystem::path(path));
        }
    } madeFolder;
    // A count that does not match its list is never written.
    if (std::string bad = CountRefusal(); !bad.empty()) {
        *error = bad;
        return false;
    }
    std::wstring full = FullPath(path);
    size_t slash = full.find_last_of(L"\\/");
    std::wstring folder = slash == std::wstring::npos ? L"." : full.substr(0, slash);
    if (InGameData(folder) || InGameData(FinalPath(folder))) {
        *error = "refused: never writes into the game's folder (beside SkyrimSE.exe) or a game Data folder";
        return false;
    }
    skqe::platform::FileIdentity out{};
    const bool outExists = FileIdOf(LongForm(full), &out);
    if (outExists) {
        // A plugin is never saved over a load order list, overwrite or not.
        if (IsLoadOrderFileName(full)) {
            *error = "refused: the output is a load order file";
            return false;
        }
        if (!opt.overwrite) {
            *error = "refused: the output exists (overwrite to replace it)";
            return false;
        }
    }
    // The file this document maps, or a hard link of it, must not be replaced,
    // whatever overwrite says. Also a source copied from.
    std::vector<std::wstring> inputs{doc_->path()};
    for (const auto& s : sources_) inputs.push_back(s.first);
    if (outExists) {
        for (const auto& src : inputs) {
            skqe::platform::FileIdentity in{};
            if (!src.empty() && FileIdOf(src, &in) && in.volume == out.volume && in.index == out.index) {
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
        std::wstring stringsDir = folder + std::wstring(1, skqe::platform::kSep) + L"Strings";
        // Another plugin of the same base name in the folder reads the same tables.
        std::wstring name = full.substr(slash + 1);
        std::wstring base = name.substr(0, name.find_last_of(L'.'));
        for (const wchar_t* ext : {L".esm", L".esp", L".esl"}) {
            std::wstring sibling = folder + std::wstring(1, skqe::platform::kSep) + base + ext;
            std::wstring a = sibling, b = full;
            for (auto& ch : a) ch = towlower(ch);
            for (auto& ch : b) ch = towlower(ch);
            if (a != b && skqe::platform::Exists(std::filesystem::path(sibling))) {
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
                skqe::platform::FileIdentity ti{};
                if (FileIdOf(o.path, &ti)) {
                    if (!opt.overwrite) {
                        *error = "refused: a string table exists at the output (overwrite to replace it)";
                        return false;
                    }
                    // Never the tables read, or a hard link of them.
                    for (const auto& [lang2, t2] : strings_) {
                        for (int c2 = 0; c2 < 3; ++c2) {
                            skqe::platform::FileIdentity in{};
                            if (t2->found[c2].found && !t2->found[c2].inBsa && FileIdOf(t2->found[c2].path, &in) &&
                                in.volume == ti.volume && in.index == ti.index) {
                                *error = "refused: a string table at the output is one the plugin was read with (or a hard link of it)";
                                return false;
                            }
                        }
                    }
                }
            }
        }
        if (InGameData(stringsDir) || InGameData(FinalPath(folder))) {
            *error = "refused: never writes into the game's folder (beside SkyrimSE.exe) or a game Data folder";
            return false;
        }
        if (skqe::platform::MakeDir(std::filesystem::path(stringsDir))) madeFolder.path = stringsDir;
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
        std::ofstream f(skqe::platform::ResolveCase(std::filesystem::path(temp)), std::ios::binary | std::ios::trunc);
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
    // Per process: two runs never share a temp name.
    const std::wstring tmpTag = L".skqe-w.tmp" + std::to_wstring(skqe::platform::ProcessId());
    std::wstring temp = LongForm(full) + tmpTag;
    std::vector<std::wstring> temps;
    auto dropTemps = [&] {
        for (const auto& t : temps) skqe::platform::RemoveFile(std::filesystem::path(t));
    };
    for (const TableOut& t : tables) {
        temps.push_back(LongForm(t.path) + tmpTag);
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
    // Staged: every file is written and checked, and the caller moves them into place (tables first, then the
    // plugin) after what must exist before them.
    if (opt.staged) {
        if (!tables.empty() && !opt.stagedTables) {
            dropTemps();
            *error = "internal: a staged save with string tables needs stagedTables";
            return false;
        }
        for (size_t i = 0; i < tables.size(); ++i) opt.stagedTables->emplace_back(temps[i], tables[i].path);
        if (opt.stagedNewFolder) {
            *opt.stagedNewFolder = madeFolder.path;
            madeFolder.keep = true;
        }
        *opt.staged = temp;
        original_ = doc_->rootPtr();
        savedStrings_ = strings_;
        return true;
    }
    // Renames, never a write into an old file: a hard link (Vortex) is
    // replaced here rather than written through into Data. The tables and the
    // plugin move as one (CommitFiles): all of them, or none.
    std::vector<std::pair<std::wstring, std::wstring>> moves;
    for (size_t i = 0; i < tables.size(); ++i) moves.emplace_back(temps[i], LongForm(tables[i].path));
    moves.emplace_back(temp, LongForm(full));
    if (!CommitFiles(moves, error)) return false;
    madeFolder.keep = true;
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
    // A plugin no longer localized (delocalize after a text edit) reads no table: none is written beside it.
    if (!localized_) return out;
    for (const auto& [lang, t] : strings_) {
        if (!t->changed) continue;
        for (int c = 0; c < 3; ++c) {
            std::wstring l(lang.begin(), lang.end()), ext;
            for (const char* p = StringsExt(c); *p; ++p) ext.push_back(static_cast<wchar_t>(*p));
            const std::wstring sep(1, skqe::platform::kSep);
            out.push_back(folder + sep + L"Strings" + sep + base + L"_" + l + L"." + ext);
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
                    if (!id || tables.FindOwn(id, cls)) continue;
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
            RecordContext rc(rt, child->formVersion(), localized);
            for (size_t i = 0; i < parsed.subs.size(); ++i) {
                const SubView& s = parsed.subs[i];
                const SubTrace& t = traces[i];
                ++c.subs;
                std::string fs = SigText(s.sig);
                const DecodeContext& ctx = rc.Next(fs, s.data, s.size);
                if (!t.hasPattern) continue;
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
                        // A packed integer's unnamed bits are in the value only when one is set.
                        const bool absentRest = found.empty() && LeafTypeName(*l.pattern) == "packed_rest" && want == "0";
                        if (!pathOk && !absentRest) report(&c.leafPathWrong, l.path);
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
    return R"(Ops (JSON objects; `skqe-w apply` takes a list of them):

  {"op":"set","form":F,"field":"DATA.damage","value":9}
  {"op":"set","form":F,"field":"QNAM","value":{"Red":198,"Green":176,"Blue":168}}
      Several values of one subrecord at once: an object by name, or a list by
      position. Each is set with all the checks of a single set; one failure
      stops the whole op.
      One value. Field paths are skqe's: DATA.damage, CTDA[2].func_idx, EDID, KWDA[0]
      ("skqe-w show" lists every path of a record with its bytes); one
      component of a colour: CNAM[2] (or CNAM.[2]). A FormID value is
      Owner.esm:XXXXXX: the record must exist, and be of the kind the field
      holds where that is known (form_missing, wrong_type); a master's form is
      checked in its file in data (--data), else written with a warning. Enum
      names in any case. Flags: a list of names, or {"add":[..],"remove":[..]}.
      Any value: "raw:<hex>" for exact bytes. Asking for the value it already
      shows changes nothing. An enumeration takes the values it lists: another number
      is refused (bad_value, the allowed values named; force writes it with a warning),
      here and in add-sub with a value. The values the game itself takes decide where the
      catalog has none or a shorter list: MGEF archetype 0 to 46, WEAP animation type 0 to 9,
      WEAP / PROJ VNAM 0 to 4. Two leaves whose catalog list Bethesda's plugins go beyond
      (a scroll's SPIT cast type, an AVIF CNAM) take other numbers with a warning. Refused: a change of a value later data depends on
      that gives that data another layout (a union's key, a size; a change that
      keeps the layout is made), a catalog row whose layout is in question, a
      list's count (KSIZ ...) while the list is there; force accepts these.
      true / false only fit a bool value. EDID:
      printable ASCII (bad_value), unique in the plugin (duplicate_edid), ""
      removes it; a GMST's is never removed or given another first letter
      (its value type), a GMST override's is not changed (gmst_edid; force). WRLD WNAM: no world its own parent, no loop
      (circular_parent). A cycle: a leveled list that reaches itself through its entries, an NPC_ template (TPLT)
      chain, a world's use-parent bits (PNAM) that close a loop of WNAM parents, a location's PNAM or a perk's NNAM
      chain that returns to its start (also by add-sub, add-record, duplicate, copy-as-new, copy-as-override) is
      refused: cycle, the cycle named; force writes it with a warning. CELL: the interior bit of DATA and a grid cell's
      XCLC x / y say where it sits and are not changed (cell_placement, also
      by add-sub / remove-sub; force).
  {"op":"set","form":F,"field":"ACBS.flags","value":{"remove":["Is CharGen Face Preset"]}}
      Bits of an integer: {"add":[..],"remove":[..]} sets and clears the bits
      given as names (when the data dictionary links the field to a flag
      list, as NPC_ ACBS.flags; in any case, spelled as the dictionary
      labels them), bit numbers (0 = lowest) or "0x.." masks; a field with
      no flag list takes numbers and masks only, an enumeration none. Every
      other bit, named or not, stays. An unknown name is bad_value and the
      message lists the names. Removing a bit that is already clear changes
      nothing (unchanged).
  {"op":"set","type":"NPC_","field":"ACBS.flags","value":{"remove":["Is CharGen Face Preset"]}}
      "type" in place of "form": the same set on every record of that type in
      the plugin, overrides of a master's forms included (changed in this
      plugin). changes lists only the records whose value changed; counts
      gives records / changed / unchanged (and without_field: records with
      no such subrecord, listed in skipped). The first failure stops it and
      nothing changes. From the command line:
        skqe-w set X.esp --type NPC_ --field ACBS.flags --value '{"remove":["Is CharGen Face Preset"]}' --out Y.esp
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
  {"op":"add-sub","form":F,"sig":"XRGD"}
      A placed reference's ragdoll: one zeroed 28-byte bone. An XRGD is never empty nor a size
      that is not a multiple of 28 (the game divides by the bone count): set / add-sub of one
      are refused (bad_value, R-REFR-001; force writes it with a warning), and a set of the
      raw bytes to nothing (the last bone gone) removes the subrecord.
      Record shapes the game reads by position are guarded in set, add-sub and remove-sub: a
      change that makes a record break one of the R- rules of check that it did not break
      before is refused (linked_subrecord for a leader and its follower, bad_value for a
      value), and force writes it with a warning. Adding a follower with no leader is
      refused: a quest alias's ALRT, ALFD, ALEA, ALCA / ALCL, ALNT without its ALFA, ALFE,
      ALEQ, ALCO, ALNA (R-QUST-001; removing the leader takes them along); XPPA with no XPRD
      (R-REFR-005); XWCU with no XWCN (R-REFR-003); XCZA with no XCZC / XCZR (R-REFR-002). A
      leader added alone (XCZC / XCZR, XWCN, the XPPA of a patrol before its topic, a CTDA on a
      function with a text parameter) is a warning to add the rest, not a refusal, but only the
      leader itself may be left bare (an add that splits a pair is refused), and the save refuses
      the record until the group is whole, even when the add was forced (force lets the op through in
      memory, never the save; a value force wrote, not a group, is saved, except an empty XRGD). Every op that changes
      a record is judged the same way (add-record, add-condition, move-sub, ...); bytes are judged
      like values (set raw, add-sub raw), so HDPT NAM0, SCEN ANAM, LAND quadrant, MGEF archetype
      (R-HDPT-001, R-SCEN-001, R-LAND-001, R-MGEF-001) and the lower WEAP / PROJ / BPTD ones hold
      for them too. add-condition on a function with a text parameter needs cis1 / cis2 (force). Taking a follower
      away from its leader is refused: XCZA from XCZC / XCZR, the last topic (PDTO) of a
      patrol, a CTDA's CIS1 / CIS2 (R-SHARED-001: functions 425, 447, 629, 630, 675 and the
      other text ones in ctda_param_types.inc); removing the leader takes the follower. XWCU
      and XWCN go together (removing the velocities removes the count). A room marker's
      XRMR bit 15 / 14 follows LNAM / INAM (added or removed: the bit is set or cleared);
      a set of the bit that leaves it out of step with them is refused (R-REFR-004). Also:
      MHDT only on an exterior cell (R-CELL-001), WTHR DALC at most four (R-WTHR-001), a
      PERK entry's PRKC below its DATA tab_count, whichever of the two is set (R-PERK-001),
      a PACK procedure's input (PKC2) among the first PKCU data inputs (R-PACK-001).
  {"op":"add-sub","form":F,"sig":"QNAM","value":{"Red":198,"Green":176,"Blue":168}}
      A structure from named values: the smallest layout that has them all,
      values not given left at zero (listed in a warning). With no value nor
      raw: the smallest layout, all zero (a marker stays empty; a text
      field: one NUL, the empty text); a VMAD: an
      empty script list (05 00 02 00 00 00), refused for QUST, INFO, PACK,
      PERK, SCEN (fragments follow: use vmad-add-script).
      At its place in the Creation Kit's order (after the last one of its run,
      and after that item's followers), or "after"/"before":"SIG" ("after" an
      item: past its followers); with "occurrence":n, the n-th (from 0) SIG
      (occurrence without after / before: bad_op). Nothing else moves. A list's count follows
      (KSIZ, COCT, SPCT, LLCT, CITC, PRKZ, IDLC, SMQN QNAM, MGEF ESCE in
      DATA.counter_effect_count); one that would not
      fit (LLCT, IDLC: 255) is refused (count_overflow, forced or not: R-SHARED-002). Leveled lists
      (LVLI, LVLN, LVSP) stay sorted by level: a new LVLO goes after the
      entries of its level; an "after"/"before" that would unsort the list is
      refused (order_semantic; force: a warning), as is a set of an LVLO's
      level that would. A field the Creation Kit reads but never writes
      (INFO QSTI, NPC_ ENAM / HEAD, RACE INAM / JNAM / XNAM) is refused
      (load_only; force adds it with a warning), here and in add-record.
  {"op":"remove-sub","form":F,"sig":"KWDA"[,"occurrence":n]}
      Takes its followers along (CNTO+COED, CTDA+CIS1/2, MODL+MODT/MODS, an
      effect's EFIT and conditions, the parts of a FURN marker, HDPT extra
      part, REGN area, MESG button, AVIF perk node, DEBR model, a placed
      reference's map marker XMRK, patrol XPRD, room marker XRMR and water
      current XCVL / XCZC, QUST created object ALCO, PERK entry point function
      EPFT, NPC_ tint layer TINI and sound type CSDT / CSDI, WEAP enchantment
      EITM; the same table add-sub places followers by), and a list
      item's whole run: FACT rank (RNAM), QUST stage (INDX), log entry
      (QSDT), objective (QOBJ), alias (ALST / ALLS to ALED), INFO response
      (TRDT), PERK entry (PRKE to PRKF), SCEN phase (HNAM to HNAM), action
      (ANAM to ANAM), actor (ALID), PACK data input or procedure branch
      (ANAM), input name (UNAM), on begin / end / change (POBA, POEA, POCA),
      RACE body or head part (INDX), tint (TINI), tint preset (TINC), morph
      (MPAI). A closing marker (an odd HNAM / ANAM of a SCEN) is refused.
      What names the item follows it: a quest stage's, log entry's or alias's
      VMAD fragments / alias entry; a perk entry's fragment (EPF3 indexes
      above it move down); a scene phase's fragments (later phases move down
      in the actions and fragments) and an action's; a package input's ID,
      name entry and PKCU count; a branch's subtree and its parent's PRCB
      count. Refused (linked_subrecord; force does it and leaves the rest):
      two stages with one number, two entries with one fragment, a phase an
      action starts or ends in, an actor an action names, an input a
      procedure uses or of a package with a template, the tree's root, a
      UNAM input ID alone. A VMAD that does not read: vmad_opaque.
  {"op":"add-item","form":F,"sig":"KWDA","item":"Skyrim.esm:01E718"}, {"op":"remove-item",...}
      A FormID in or out of a list held in one subrecord (a FormID list, not
      structures or a fixed length: not_a_list); its count follows. The item
      must be a record, of the kind the list holds where that is known
      (form_missing, wrong_type); a master's form is checked in its file in
      data (--data), else written with a warning. Several lists of the kind in
      one record (alias keywords): give "occurrence".
)"
           R"(  {"op":"add-record","type":"WEAP","edid":"MySword","subs":[{"sig":"FULL","value":"x"},..]
                     [,"parent":CELL|DIAL|WRLD][,"flags":n][,"objectId":"000900"]
                     [,"grid":[x,y]][,"persistentCell":true]}
      A new form at the next free object ID (HEDR's next object ID: its low 24
      bits count, its high byte is kept; none past FFFFFF: id_exhausted).
      Records under a CELL, DIAL or WRLD name it in parent; other types take
      none. An exterior CELL gets XCLC from grid; one cell per grid of a world
      (cell_exists, checked in the masters' files too with --data).
      persistentCell (no grid) makes the world's one persistent cell, flagged
      Persistent, written before the world's blocks (persistent_cell_exists
      when the plugin or a master has it). A reference added to the persistent
      cell is persistent; a persistent reference given a grid cell goes to the
      world's persistent cell (made, or copied from a master, first).
      Refused: PLYR, NAVI, a GMST without edid (gmst_edid), an edid that isn't
      printable ASCII (bad_value), a second LAND in a cell or one
      in an interior or the persistent cell, LAND / NAVM with Persistent, an
      editor ID another record has. edid "" writes no EDID. Result: newForm.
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
  {"op":"copy-as-new","from":"path\\Source.esm","form":"Skyrim.esm:012EB7"[,"edid":"New"][,"objectId":"000900"]}
      A record from another plugin as a NEW form of this one, at the next free
      object ID (or objectId; the light and HEDR rules of add-record apply).
      FormIDs remapped and masters added as copy-as-override does; a placed
      reference or an INFO goes into an override of its cell or topic, brought
      along. An interior cell gets the block of its new ID, without children.
      Body, flags, form version and record header bytes are the source's.
      Editor ID: the source's, unless edid gives one ("" for none); refused when
      a record of this plugin already has it (a game setting always needs a new
      one). Refused: a deleted source, LAND, NAVM, NAVI, PLYR, exterior cells.
      ONAM is not touched. Text: as copy-as-override (into a localized plugin,
      new string IDs). Result: newForm. A source that is this plugin's own file
      is a duplicate (auto-named as duplicate names it, newEditorId reported);
      another file with this plugin's name is refused (same_name_source).
  {"op":"duplicate","form":F[,"edid":"New"][,"objectId":"000900"]}
      A record of this plugin (own or override) copied as a new form of it,
      into the same group (same cell, topic, persistent or temporary group); an
      interior cell into the block of its new ID, without children. Same bytes
      but the editor ID: without edid it is named as the Creation Kit names a
      duplicate: trailing digits come off and their number counts on, the stem
      gets DUPLICATE (unless the name has that word in any case) and the first
      free number of 3 digits or more: IronDagger -> IronDaggerDUPLICATE001,
      IronDaggerDUPLICATE001 -> IronDaggerDUPLICATE002, Sword01 ->
      SwordDUPLICATE002. Free means no record of this plugin (copies made
      before included) or of its masters and theirs (read from --data; when
      they can't be read a warning says so) has it, ASCII case ignored. Built
      from the EDID's bytes as stored; then, as the Creation Kit does, every
      byte outside A-Z a-z 0-9 _ & % is removed (My-Sword ->
      MySwordDUPLICATE001), and if that name is taken the name holding it is
      counted on instead. Over 259 bytes: refused (edid_too_long); a number too
      large to count on: refused (edid_number_too_large). No editor ID: the
      copy has none.
      edid: that name instead ("" for none; refused when this plugin has it).
      A game setting always needs edid (same first letter). In a localized
      plugin each text field gets a new string ID holding the same text
      ("language", default english), as the copies do. Result: newForm,
      newEditorId ("" when none).
  {"op":"change-formid","form":F,"objectId":"000900"[,"force":true]}
      An own record takes a new object ID: every FormID in the plugin that
      points at it follows (fields and group labels), an interior cell moves to
      the block and sub-block of its new ID, HEDR's next object ID stays past it.
      Refused: an override, an ID in use, out of range or past what the plugin
      may hold (light 0xFFF, below 0x800 without HEDR 1.71 or masters); values
      holding the old ID where the catalog marks no FormID (possibleMisses)
      unless force. Writes a FormID map document like apply-map (by default
      skqe-ESLification\<plugin>.json/.csv beside the output, or the next free
      <plugin>.change-formid-N name when one is there), for apply-map on the
      plugins that depend on it. Result: newForm.
  {"op":"remove-override","form":F[,"withChildren":true]}
      The record leaves the plugin entirely (no deleted stub: the master's record
      shows through), with the groups left empty; ONAM and INCC follow. A child
      group needs withChildren. An own record goes the same way only when
      nothing in the plugin points at it, else refused with referencedBy;
      with withChildren that holds for every own record of the child group
      too (references from inside the removed group don't count).
  {"op":"delete-record","form":F[,"withChildren":true][,"force":true]}
      A form this plugin owns goes away. An override stays, marked deleted, in
      the shape the Creation Kit writes. A CELL / WRLD / DIAL with a child
      group needs withChildren (has_children): the group goes whole, its
      overrides leave ONAM, and its own records go only while nothing outside
      the group points at them (referenced, with referencedBy; force removes
      them anyway).
  {"op":"add-master","name":"Other.esm"[,"data":"<folder>"][,"at":"end"][,"fileSize":true]}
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
      possibleMisses and refuse the op unless force. COED +4 (every op that
      rewrites FormIDs, copies included): a Global's FormID when the owner is
      an NPC_ (looked up here, in a copy's source, or in --data; through the
      map for apply-map on a dependent), a rank otherwise; 0 and -1 are none.
      An owner whose type can't be found leaves it a number, with a warning.
      The master's DATA holds 0 (as shipped plugins do); fileSize: its
      file's size in data.
      Refused: a plugin of the masters group (.esm, .esl or ESM-flagged) taking
      an .esp without the ESM flag as a master (not_a_master); a HEDR 0.94
      target (le_format); a master that has this plugin, or a master of its
      chain, among its own masters, followed through the files in data
      (master_order: masters in a circle fit no load order).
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
      Redirecting a base master (Skyrim.esm, Update.esm, the three DLCs) is
      refused unless force (base_master); a redirect into a master whose chain
      of masters comes back to this plugin is refused (master_order).
  {"op":"sort-masters"[,"data":"<folder>"]}
      Sorts the masters under the load order rules: the masters group first,
      every master before the plugins that depend on it, then --load-order (or
      the current order). FormIDs pointing at moved masters are rewritten.
      Masters in a circle (through their own masters, this plugin included):
      refused (master_order).
  {"op":"clean-masters"[,"keep":["Skyrim.esm"]][,"force":true][,"winners":false]}
      Every master the plugin does not need is removed and the indexes above it
      move down; masters named in keep stay. A master is needed when a FormID
      points at it, when the plugin overrides a record that master also holds a
      copy of and the plugin's copy differs from it (the plugin carries that
      master's changes and has to load after it, whether or not that master's copy was the one winning before the
      plugin: a patch between two mods that only touches vanilla records keeps both; a copy identical to the master's adds nothing), or when a navmesh
      of the plugin has edge links into a
      navmesh whose winner is that master's (triangle indexes; path list (NVPP) steps hold none, so they keep a master only
      through a FormID it owns; the winner is
      read from the load order up to the plugin with --load-order, else from the
      masters; a master whose copy wins among the plugin's own masters stays too,
      the view navmesh re-routes are built from; "winners_among_masters":true
      judges by that view alone, as the navmesh ops do). A plugin's own road path list
      (NVPP) keeps a master for a reason of its own (nvpp_route, not a rule 3): the list is
      judged as check does (C-NAVM-050 to 054) against the plugin and its masters through
      their own, and a master that would be taken out stays when without it the judgement
      is worse than with all of them (a route built over that master's copy of a navmesh);
      a master still present as a master of a kept master is not needed for this, and
      an irredundant set that fixes the judgement stays. The masters' files come from the data folder: a plugin where
      that could matter and no --data is refused (needs_data); a master whose
      file cannot be read stays with a warning. "winners":false judges by
      FormIDs only (no data needed). With HEDR below
      1.71 an object ID below 0x800 reads as Skyrim.esm's under any index, so
      it keeps Skyrim.esm as well. Values that look
      like FormIDs of this plugin the catalog doesn't mark refuse it unless force.
)"
           R"(  {"op":"localize"[,"language":"english"][,"ids":"x.strings.json"][,"force":true]}
      Sets the localized flag: every text field the catalog marks gets its own
      new ID (from 1, file order; empty text is ID 0) and its text goes into
      the table the catalog names, UTF-8 (Windows-1252 text converted). EDID,
      scripts, condition strings and the header's author and description stay
      inline. The three tables are written on save. Refused: already
      localized, loose tables of this plugin already there, text starting with
      an <ID=..> tag, bytes that are neither UTF-8 nor Windows-1252, fields
      whose table no Bethesda plugin confirms (force). INTV is not changed.
      ids: the IDs come from a skqe dump-strings .strings.json instead: each
      text takes its number there, so fields with the same text share an ID
      (as Bethesda's tables do); a field whose text the file lacks refuses the
      op (not_in_ids), and so does a text listed under two numbers.
  {"op":"delocalize"[,"language":"english"][,"force":true]}
      Clears the flag: every text field's ID becomes its text inline, the
      table's bytes as they are; ID 0 becomes empty text (one 00 byte). All or
      nothing: an ID with no text in its own table refuses it and names the
      fields (force writes them empty). The tables on disk are not touched;
      INTV is not changed.
  {"op":"convert-text-utf8"[,"language":"english"][,"codepage":1252]
                           [,"codepages":{"polish":1250}]}
      Existing text that is not UTF-8 rewritten as UTF-8 (the game reads text
      as UTF-8 in every language): a plain plugin's text fields inline, a
      localized plugin's string tables (every language found, or language),
      entries keeping their IDs; the three tables of a language are saved
      together. ASCII and valid UTF-8 stay as they are. Each language is read
      in its own code page (1252 western, 1250 polish / czech / hungarian,
      1251 russian, 1253 greek, 1254 turkish, 932 japanese); one with none
      known (chinese) is refused unless codepages names it; codepage sets one
      for all, and is the inline text's (default 1252). Every
      converted text is listed with its bytes before and after. A byte the
      code page leaves undefined refuses it (bad_text): nothing changes.
  New text is always written as UTF-8, in tables and inline, in every text
  field as xEdit splits it: translatable text (the catalog's lstring fields:
  FULL, DESC, ...) and VMAD String values are UTF-8; every other text is
  Windows-1252 (file paths MODL / ICON / TX0n, VMAD script, fragment file and
  property names, MODS / DMDS 3D names, CIS1 / CIS2), and a character with no
  Windows-1252 code is refused; the header's author and description and QUST
  FLTR are translatable in xEdit's definitions and UTF-8. Text that is not UTF-8
  (an ops file saved as ANSI) or holds a NUL is refused (bad_value); text not
  touched keeps its bytes: asking for the text a field shows changes nothing,
  a copy keeps its source's bytes. A table that holds entries that are not
  UTF-8 gets a warning with their count (convert-text-utf8 converts them).
  A localized plugin with text where an ID belongs (a subrecord not 4 bytes,
  or 4 bytes of text that are no ID of its table: what a Creation Kit save of a
  localized plugin leaves) refuses every op; force lets an op that touches no
  text through. skqe-w selfcheck reports it.
  {"op":"set-flags","form":F,"set":"0x400","clear":"0x0"}
      Persistent on a placed reference moves it, and its ONAM entry follows.
      Interior: to its cell's persistent or temporary group. In a world: a
      persistent one to the world's persistent cell (this plugin's, else the
      masters' copied from their files, else a new one), a temporary one to
      the grid cell its DATA position lies in (this plugin's or the masters'
      copied; none anywhere: no_cell; a master's world without --data:
      needs_data; force: the flag only). The cell it leaves stays. Refused:
      Persistent on LAND / NAVM, and any change of it on a CELL (it marks the
      world's persistent cell; force).
  {"op":"move-ref","form":F,"cell":C}   {"op":"move-ref","form":F,"position":[x,y,z][,"world":W]}
  {"op":"move-ref","form":F,"cell":C,"position":[x,y,z]}
      A placed reference to another cell, FormID and fields kept; groups it
      leaves empty go, the cell stays. cell: an interior cell (group 8 or 9 by
      the Persistent flag), or a world's cell: a persistent reference goes to
      the world's persistent cell, a temporary one to the grid cell named (a
      position given must lie in it: bad_op unless force). position alone: the
      grid cell holding it in the reference's world (or world), copied from a
      master when the plugin lacks it (needs --data), none anywhere: no_cell;
      a persistent reference stays in its persistent cell, only DATA changes.
      A master's cell named is copied first. Refused: LAND, NAVM, other record
      types, a temporary reference into the persistent cell, a cell that is no
      CELL. Warnings: a door with XTEL, references here that have it as their
      enable parent. ONAM is not touched.
)"
           R"(  {"op":"undelete-refs"[,"data":"<folder>"]}
      Every deleted placed reference (REFR, ACHR, PGRE, PHZD, PMIS, PARW, PBAR,
      PBEA, PFLA, PCON) that overrides a master's reference comes back as the
      latest master version that is not deleted (read from the masters' files
      in data or --data; refused without them, or while a master is missing),
      initially disabled, with the player as its enable parent (opposite);
      XTEL and any other enable parent go; z is set to -30000 unless the
      reference is persistent. Its form version is the restored body's; ONAM
      follows. Skipped and listed in "skipped": injected references, a base
      form that does not exist, the plugin's own references, and what this op
      does not write (no DATA, a text field, a FormID of a plugin that is not
      a master here). Deleted NAVM, LAND and other records are counted, never
      touched. "counts" sums it up.
  {"op":"clean-itm"[,"data":"<folder>"]}
      Removes every record skqe's ITM detection lists (the plugin loaded with
      its masters from data or --data; refused while a master is missing):
      children first, a parent only once no record is left under it, empty
      groups with them; HEDR's count, INCC and ONAM follow, masters stay.
      Runs again on its result until nothing is listed (3 passes at most).
  {"op":"clean"[,"data":"<folder>"]}
      undelete-refs, then clean-itm on the result (an undeleted reference keeps
      its cell). With --dry-run: the report of what it would change.
)"
           R"(  {"op":"add-condition","form":F,"condition":{"type_flags":0,"comp_value":1,"func_idx":72,"param1":"Skyrim.esm:000007"}
                         [,"raw":"<32 bytes hex>"][,"cis1":"text"][,"cis2":"text"]
                         [,"list":{"after":"QSDT","occurrence":0}|{"before":"NEXT"}|{"condition":n}][,"index":i]}
      One condition (CTDA) and its CIS1 / CIS2 in one op. type_flags,
      func_idx and comp_value are needed (comp_value a GLOB with the Use
      Global bit 0x04); run_on 0, reference 0 and param3 -1 when not given
      (run on 5 / 6 / 7: the index in param3, never in reference).
      list names the conditions it joins: those right after the n-th SIG
      (a stage's QSDT, an objective target's QSTA, a perk entry's PRKC, a
      package branch's CITC, NEXT for a quest's story manager conditions or a
      scene phase's), right before it (before NEXT: a quest's dialogue
      conditions), or the list holding CTDA[n]; no list: the record's only
      list, or where the Creation Kit writes the first one (several lists:
      ambiguous_position). index: its place in that list (default last).
      Checked as set checks a condition: FormID parameters by the function's
      parameter types (wrong_type; a master's form without --data: a
      warning), a run-on reference a placed reference, a global a GLOB, the
      operator 0 to 5, run on 0 to 7; CIS1 / CIS2 only where the function takes
      text (force). CITC follows.
  {"op":"move-condition","form":F,"condition":n,"to":i|"up"|"down"}
      CTDA[n] with its CIS1 / CIS2 to another place in its own list.
  {"op":"move-sub","form":F,"sig":"SPLO","occurrence":n,"to":m[,"force":true]}
      The n-th SIG (from 0), with its followers or its whole item, becomes the
      m-th: both in one run of items that follow one another (else bad_op).
      Free for the lists the game reads as a set (CNTO, SPLO, XLKR, NPC_ SNAM
      / PRKR / PNAM, ARMA MODL, LTEX GNAM; LVLO within one level, as leveled
      lists are sorted by level: across levels order_semantic); any other list: order_semantic unless force (a warning). Never: QUST log
      entries, SCEN phases, PACK data inputs and their IDs (other data names
      them by place: order_semantic), conditions (move-condition: bad_op).
      Counts stay; the same place is "unchanged".
)" R"(  Navmesh geometry (NAVM NVNM; the vertices are {x, y, z} floats). Only the moved vertices' floats change. A triangle holds
  vertex indices, so a vertex moves for every triangle that uses it (a vertex another navmesh or an unshared copy holds
  at the same place stays: a warning names it). set of NVNM.vertices[i] (or .x / .y / .z), of NVNM.triangles[i].v0 / v1
  / v2 (the index must name a vertex: bad_geometry) and of the whole NVNM by raw bytes is the same op: the same guards
  and report (a raw NVNM that does not decode, or does not read to its end, is not_decodable; other parts of vertices
  and triangles: bad_op). Refusals: bad_index (vertex, triangle or edge out of range), bad_geometry
  (a triangle that uses the vertices names one the navmesh lacks), bad_value (NaN, infinity, past float32; the numbers
  set reads). Questions, each passed by "confirm" naming it or by "force" naming it ("force":"too_far", a list, or a
  comma list "too_far,portal_break"; a bare "force":true passes none): degenerate_triangle (a sound triangle would repeat a point, lie on a line, or have
  no area seen from above), folded_triangle (a triangle would turn over), cell_crossing (an exterior navmesh's vertex
  would go out of its cell, the border inside, or farther out than it was), portal_break (the end of a type 0 edge link
  moves more than 16 units across or 64 up), too_far (snap). The result's "stale" says what the move left out of date,
  and none of it is rebuilt: the triangle grid (bounds and cells), the edge links and door links on triangles that use
  a moved vertex, "incoming_links" (portals other navmeshes hold into those triangles: this plugin, its masters and,
  with --load-order, the plugins before it, from --data; without --data the masters are not searched, a warning says
  so; the files and navmeshes read are kept for the session, so a batch reads them once), the navmesh's NAVI entry (its position average, links and island bounds; "neighbours" the navmeshes named above;
  "neighbour_cells" the cells across a border a vertex lies on within 8 units, before or after).
)" R"(  {"op":"move-vertex","form":F,"index":i,"x":X,"y":Y,"z":Z}
  {"op":"move-edge","form":F,"triangle":t,"edge":e,"a":{"x":..,"y":..,"z":..},"b":{"x":..,"y":..,"z":..}}
      Sets both end points of edge e of triangle t (edge 0 runs from its vertex 0 to 1, 1 from 1 to 2, 2 from 2 to 0):
      a is where the first of the two goes, b the second. bad_geometry when the two ends are one vertex.
  {"op":"snap-edge-to-cell-border","form":F,"triangle":t,"edge":e}
      An open edge (no neighbour, no edge link; else edge_not_open) of an exterior navmesh (else not_exterior) that
      faces a border goes onto it. Of the four cell lines (4096 units) the one both ends are nearest to (the larger of
      the two distances; ties to one the edge faces) is taken; the edge must run along it (more along than across), with
      its triangle's third point strictly inside and the cell's interior on its left (east: northward, west: southward,
      north: westward, south: eastward), else not_border_edge. Both ends take the line's coordinate, the other two
      stay. Over 64 units away asks too_far. An edge already on the line is "unchanged".
)" R"(  {"op":"finalize-navmesh","cell":C[,"split-tjunctions":"ask|yes|no"][,"empty-navmeshes":"ask|delete|keep"][,"clockwise":"report|rewind"][,"grid":"ck|safe"][,"plan":true]}
      What the Creation Kit's Finalize Cell does to the navmeshes of cell C (Owner.esm:XXXXXX), from plugin data alone: the
      cell's stale portals (and the ones other navmeshes hold into it) and door links are stripped, the portals along
      the four borders of an exterior cell are made again (a neighbour vertex that lies along a border edge splits that
      edge first: the split_tjunction question, "split-tjunctions" ask by default, yes splits, no leaves the edges
      unlinked), every triangle grid of the cell is rebuilt ("grid" ck: the Creation Kit's rule; safe: no height
      filter and touches count, a superset), the doors whose teleport marker lies in the cell get a door link on the
      triangle under it and an XNDP, a changed navmesh gets the save-time rules (its cover list, its grid, door XNDP;
      clockwise triangles are listed ("clockwise":"rewind" turns over the cases the Creation Kit's output shows),
      disconnected parts (triangles joined by shared vertex pairs) are reported with what the Creation Kit would make of them; skqe-w never splits them and never refuses or warns about a multi-part navmesh: it is written as it is, clean or not (the data stays in the report); a navmesh with no triangles: the empty_navmesh question, "empty-navmeshes" ask by default, delete saves it as a deleted
      record and removes the links to it, as the Creation Kit does, keep leaves it; only an override the output plugin holds is
      deleted: one held by another plugin is left alone with a warning; one the output plugin made is not saved at all, as the Creation Kit
      does, and its info entry goes (in a neighbour cell only with delete; otherwise a warning)), and the navmesh info entries of the cell's and of the
      changed navmeshes, with the island bounds of the cell and its neighbours, are rebuilt in NAVI (NVPP is copied; the paths through a navmesh it deletes are re-routed, see drop-navmesh).
      Needs --data and, for the plugins after the masters, --load-order (plugins.txt: the starred lines, Skyrim.ccc and the
      masters first, as the game loads them): that load order cut at this plugin (all of it when it is not in it), the
      plugin's masters and this plugin are read; the island bounds of overlapping navmeshes are not computed (a warning
      names the entries), a portal to a navmesh no plugin read has is kept with a warning; only records whose bytes change are
      written, as overrides of the winners (a navmesh whose link tables only come out in another order stays as it
      was). "plan":true reports without writing. The result's "finalize" lists, for each navmesh changed, the links
      added and removed, the doors' XNDP, the splits, the pieces, the one-way portals removed, door markers on no
      navmesh, and the info entries. Refused: needs_data, not_found (no such cell), bad_op, not_decodable (a navmesh of
      the cell does not read), split_tjunction and empty_navmesh (the questions above).
)" R"(  {"op":"regenerate-locations"[,"form":L]}
      The lists the Creation Kit rebuilds on every save, for every location (LCTN) of the plugin, or for L alone. What
      the location holds now is ignored; the plugin's placed references (REFR, ACHR, deleted ones left out) and cells
      decide. A location this plugin defines: LCPR = the references whose own XLCN is the location (entry: reference,
      cell key); LCUN = those of them that are actors whose base NPC_ has the Unique flag (npc, actor, the XLCN of the
      cell the actor stands in, none when it has none); LCSR = the references with XLRT standing in a cell whose XLCN is
      the location (type, reference, cell key; the reference gets XLRL = the location); LCEC = the exterior cells whose
      XLCN is the location (per world). Empty lists are not written. The cell key is the cell for an interior cell, grid
      32767/32767; in a world it is the world and the grid of the cell the position lies in when the world has that cell
      (this plugin or a master), else 32767/32767; a persistent reference of a world stands in the cell at its position.
      An override of a master's location: the location as the masters leave it (the defining master's lists, plus the
      ACxx and minus the RCxx of the masters after it) is changed by this plugin's references (one whose master copy had
      its own XLCN on the location and is now deleted or elsewhere leaves PR, UN and SR; one that names the location or
      has XLRT in a cell on it is entered), and ACxx is what that adds to the defining master's own lists, RCxx
      what it takes away (RCUN: the base NPCs). The override's LCxx lists are dropped. LCID / ACID: every list entry
      (LCPR, LCUN, LCSR; ACxx for an override) of a reference that is Initially Disabled (record flag 0x800) and has no
      XESP gives an entry (the reference); a reference that is in two or three lists is there that many times; RCID is
      never written. LCEP / ACEP: every such list entry of a reference with an XESP gives {reference, enable parent,
      flags}; the unused bytes are written zero. A reference with several XLRT counts with the last one only, and the
      earlier XLRT are taken out of it (for one location: of the references in its lists). A parent location gets
      nothing from its child. When this plugin gives a master's exterior or interior cell a location of its own that
      the cell did not have, the cell's master references (temporary; for an exterior cell also the persistent ones of
      the world whose position lies in the cell) that the plugin does not hold are listed in LCSR (those with XLRT; own
      XLCN on the location too) and the cell in LCEC; those references are never written (no XLRL). A reference removed from a location only through its cell, and a changed XLRT's old pair, are not
      taken out (the Creation Kit does not). Entries are in the order of the cells of the file; the Creation Kit's own
      order is not reproduced. Only lists whose set of entries changes are rewritten. Needs the masters' files (--data)
      when the location is an override or a form of a master is looked at (needs_data). Not seen in the Creation Kit:
      ACEC / RCEC (cells), RCEP, a master's interior persistent references (listed like the temporary ones), and why
      one delete of a disabled unique actor wrote no RC list.
)" R"(  {"op":"drop-navmesh","navmesh":N[,"from":"Plugin.esm"][,"patch":"ask|yes|no|explain"][,"scope":"ask|pair|load-order"][,"name":"X.esp"][,"out-dir":D][,"esl":"auto|yes|no"][,"door-markers":"fix|report"][,"door-marker-ignore-box-over":N][,"door-marker-collision":"auto|mesh|obnd"] + the finalize options}
  {"op":"undelete-navmesh", ...the same}
      drop-navmesh moves every vertex of the navmesh N (Owner.esm:XXXXXX) down so the lowest sits at z -29999 (the shape stays),
      then finalizes its cell. "from" is the plugin that holds the navmesh (the Dropped NAVM Plugin; default: its owner, for
      undelete the plugin that deletes it). The question navmesh_patch ("patch" ask by default) is: make a patch for the load order
      if one is needed? patch explain lists every step and writes nothing. patch no: the document is the plugin that holds the
      navmesh (not written in the data folder): the drop and a finalize of the cell (the plugin and the load order before it).
      patch yes: the document is a new, empty plugin: the winning navmeshes of the cell and its orthogonal neighbours, the load
      doors found by position (persistent ones in the world's persistent cell too), their partner doors and the cells they lead
      to are copied from the plugins in scope, the navmesh from its own plugin; the question patch_scope (scope pair: the Dropped
      NAVM Plugin, the Override Plugin and their masters; load-order: and every plugin holding a winning record there) is asked
      only when other plugins hold them. The result's navmesh_op names the patch (patch_name: "<A>-<B> patch.esp" or "<A> LO
      NAVM patch.esp", 80 characters at most; an existing name asks patch_name_numbered), its scope, masters, the records
      copied, the finalize report, and doors_needing_marker_fix (door markers that no longer land on a live navmesh). "door-markers"
      fix (default) moves each such marker in front of its door (up to 300 units; the partner door's XTEL position and heading in the
      patch; door_markers_moved lists before and after; a door with no place is in doors_for_manual_handling with the reason, a warning,
      the op still succeeds); report only lists them. "door-marker-ignore-box-over" (default 700): a placed object whose box has a
      half extent over it in x or y is left out when looking for free ground, since the OBND box of a building is not solid.
      The marker goes on the side of the door the existing marker is on. Indoors the floor is the first placed reference with collision met
      going down from the door's z (no landscape); "door-marker-collision" auto (default) takes the shapes of interiors' objects from their
      meshes' solid collision objects (OBND where a mesh cannot be read) and keeps OBND boxes outdoors, mesh uses meshes in both, obnd neither.
      The patch is cleaned of records identical to the copy its masters give them, of ITMs and of unused masters (a plugin that
      holds a copy of a record the patch overrides stays a master), and ESL-flagged when it qualifies.
      undelete-navmesh first fills the deleted navmesh again from its last version among the plugin's masters (none:
      no_master_copy; the navmesh is new there: delete-navmesh).
      Road paths (NAVI.NVPP): every path that runs through the navmesh is re-routed in the plugin's NAVI (one is made when the plugin
      has none): a window of up to 3 steps either side of it is replaced by the shortest chain (up to 5) of usable navmeshes that
      leads from the step before to the step after along edge links (the shortest resulting path wins, then the smallest window,
      then the navmeshes the dropped one was linked to, then the most road, then the shortest); nothing found: the shortest chain of
      any length per window, then the whole path searched again between its markers (no cap). Every bad step of a path is dealt with.
      navmesh_op.nvpp lists each change (path, markers, old steps, new steps, why). A route only runs through navmeshes of the plugin and its masters (the winning
      copies among them; a patch: the masters it already has from the scope step): no master is ever added for a route, and a path
      they cannot bridge is in nvpp.unresolved. NAVI is judged on the active plugin (the winning NAVI record among the plugin and its masters); a
      later plugin's NAVI is never consulted, and a full load-order NAVI is not supported.
      A road marker on the navmesh, or a path for which no route exists, is the question nvpp_route (confirm: the marker and its
      paths are removed, the other markers' indices close up; the paths with no route are left and said in the warnings).
  {"op":"repair-nvpp"[,"navmesh":N|[N..]]}
      The road path list (NAVI.NVPP) that wins (the plugin's own, else the last one among its masters) is mended for every navmesh it names that is deleted, dropped to the
      bottom, has no edge links, is not a navmesh or is not there (the rules C-NAVM-050 to 053), and every hop no edge link joins (C-NAVM-054), or only for the navmeshes given: the paths through them are re-routed in
      the plugin's NAVI as drop-navmesh does it. Needs --data and --load-order. NAVI is judged on the active plugin (the winning record among the plugin and its masters); a later plugin's NAVI is never consulted and a full load-order NAVI is not supported; no master is added for a route. A road marker on one, or a path for which no route exists: the question nvpp_route.
  {"op":"delete-navmesh","navmesh":N[+ the finalize options]}
      A navmesh the plugin made (an override: not_owned, use drop-navmesh) is removed with every reference in the plugin: edge
      links to it in its navmeshes, the XNDP of doors that name it, its info entry and the list entries that name it. No record is
      left, no info entry, and the next object ID stays. The paths of the path list (NVPP) through it are re-routed (see drop-navmesh;
      a road marker on it, or a path no navmesh bridges, asks nvpp_route). What other plugins of the load order hold of it is listed (external_references) and not edited. Then the cell is
      finalized.
)" R"(  {"op":"add-triangles","form":N,"vertices":[{x,y,z}..],"triangles":[{"v":[a,b,c],"slots":[..],"flags":N,"cover":N}..]}
  {"op":"remove-triangles","form":N,"triangles":[i..][,"prune-vertices":true]}
      Triangles appended, or taken out (the others renumbered down, neighbour slots to a removed one open, its edge links and door links gone, the
      link table's last entry into the hole). The result's stale lists the grid, the cover list, portals other navmeshes hold into renumbered
      triangles and the doors' XNDP.
  {"op":"flip-triangle","form":N,"triangle":i[,"mode":"ck|full"]}
      ck: what the Creation Kit does to a clockwise triangle (entries 0 and 1 trade places); full: every slot stays on its edge.
  {"op":"set-navmesh-geometry","form":N,"vertices":..,"triangles":..,"edge-links":[{"type":0,"navmesh":F,"triangle":N}..],"door-links":[{"triangle":N,"door":F}..][,"cover":[i..]][,"grid":"build|empty|keep"]}
  {"op":"add-navmesh","cell":C, ...the same geometry [,"grid":"build|empty"][,"navi":true,"objectId":..]}
      The geometry replaced wholesale (the header kept; grid build, empty or keep, cover list built unless given); a new NAVM in a cell (its info entry with navi,
      the NAVI taken from the last master that has one, cut to its NVER, NVPP and the entry; the masters its NVPP names stay).
  {"op":"trim-navi","keep":[N..][,"nvpp":"drop|keep"]}   {"op":"remove-navi"}
  {"op":"move-record","form":F,"before":G | "after":G | "to":"first|last"}
      The plugin's NAVI cut to chosen info entries / removed; a record's place within its group (a cell takes its children).
)" R"(  Conditions: set CTDA[n].type_flags changing the Use Global bit needs the
      new comparison value in the same op ("comp_value": a GLOB, or a number),
      unless it is zero (comp_value 0 writes a zero; force does not pass this);
      set CTDA[n].run_on and type_flags read labels, numbers and text as every
      enum and integer does (true / false are refused); set CTDA[n].run_on clears the
      reference when the new run on has none; Reference (2) needs "reference"
      (a placed reference); Quest Alias (5), Package Data (6) and Event Data
      (7) need their index as "param3" (parameter 3; the reference stays 0, as
      in every Bethesda condition); leaving 5 / 6 / 7 puts param3 back to -1.
      set CTDA[n].reference to a non-zero value with a run on other than 2:
      bad_value (force: a warning). CITC counts the conditions after it: FACT and MUST
      have one only while they have conditions, SMBN, SMEN and SMQN always
      (0 when empty), a PACK branch's is kept.
  Scripts (VMAD), versions 4 and 5, object formats 1 and 2 (others refused;
  a VMAD that would not write back to its own bytes: vmad_opaque):
  {"op":"vmad-add-script","form":F,"script":"MyScript"[,"flags":"Inherited and edited locally"][,"at":i][,"alias":id]}
      A record without VMAD gets one (version 5, object format 2; scripts
      only, no fragment section). Names: letters, digits and _, unique in
      their list (case does not count); force accepts other text.
  {"op":"vmad-set-script","form":F,"script":name|i[,"name":"New"][,"flags":"Added locally"][,"alias":id]}
      Rename (the name rules above) or change the flags of a script.
  {"op":"vmad-remove-script"|"vmad-move-script","form":F,"script":name|i[,"to":i|"up"|"down"][,"alias":id]}
  {"op":"vmad-add-property","form":F,"script":S,"property":"P","type":"Int","value":5[,"status":"Inherited and cleared locally"][,"at":i]}
      Types: Object ("Owner.esm:XXXXXX", "" NULL, or {"form":..,"alias":n}:
      an alias names a quest that has it), String (UTF-8 text, up to
      65,535 bytes), Int, Float (a number or "raw:XXXXXXXX"), Bool (true /
      false), and an array of each: Object[] .. Bool[] (a list; not in version 4).
      Script flags: Added locally, Inherited and edited locally, Inherited
      from parent, Inherited and deleted locally (0-3); property status:
      Edited locally (1), Inherited and cleared locally (3). The earlier names
      (Int32, Array of Int32, Local, Inherited, Removed, Edited) still work.
      Skyrim has no struct properties.
  {"op":"vmad-remove-property"|"vmad-move-property","form":F,"script":S,"property":P[,"to":..]}
  {"op":"vmad-set-property","form":F,"script":S,"property":P[,"value":..][,"type":..][,"name":..][,"status":..]}
      A new type needs its value in the same op.
  {"op":"vmad-array-add","form":F,"script":S,"property":P,"value":v[,"at":i]}
  {"op":"vmad-array-remove"|"vmad-array-set"|"vmad-array-move","form":F,"script":S,"property":P,"index":i[,"value":v][,"to":..]}
  {"op":"vmad-add-fragment"|"vmad-remove-fragment","form":F,...[,"fragment":"Fragment_0"][,"file":"TIF__..."][,"script":..]}
      INFO, PACK, SCEN: "event":"OnBegin" / "OnEnd" (PACK also "OnChange"):
      flag and entry together, entries in flag order. SCEN phase: "phase":n,
      "event":"OnStart" / "OnCompletion" (or "Action"). PERK: "index" (the
      fragment index an entry's EPF3 names). QUST: "stage", "log" (default
      0). The stage and log entry, phase or EPF3 index must exist (force); one
      of each only. A new section needs "file"; an entry
      names that file unless "script" says otherwise. The section emptied by
      a remove stays unless "dropEmpty":true.
  {"op":"vmad-set-fragment-file","form":F,"file":"TIF__..."}
  {"op":"vmad-set-object-format","form":F,"format":1}
      The byte order of every Object value: 1 (FormID, alias, unused) or 2 (unused, alias, FormID). Rewrites the
      VMAD's scripts' Object values (and Object[] elements) and its alias entries' objects; with "alias":ID, that
      QUST alias entry's own format and its scripts' values. Every value keeps its FormID and alias.
      The fragment section's file name; the entries keep the script names
      they hold.
  {"op":"vmad-add-alias"|"vmad-remove-alias","form":QUST,"alias":id}
      A quest's alias script entry (the alias must exist; version and format
      the VMAD's). Script and property ops take "alias" to work on its scripts.
  {"op":"set-form-version","form":F,"version":43}
      The record header's form version only, for tests; the body is not converted.
  {"op":"restore","actions":[{"do":"replace-record","id":"0A001234","hex":".."},{"do":"remove-node","parent":["0:57454150"],"key":"r:0A001234"},
                             {"do":"insert-node","parent":["0:57454150"],"at":0,"hex":".."}]}
      What `skqe-w log --rollback-plan` writes, one op for each journaled op: records (and groups) put back as the
      journal kept their bytes, what the op added taken out, what it removed inserted again. Nothing follows (no
      count, no header), and no edit rule is checked: it restores a state that was whole once. Not for writing by hand.
  {"op":"set-header","author":"..","description":"..","version":1.71,"esm":true,"esl":true,"nextObjectId":"0x000900"}
      esm/esl: true sets the flag, false clears it. esl:true is refused while an
      object ID is past 0xFFF (compact first), or below 0x800 with HEDR 1.70
      (give version 1.71 in the same op). version: 1.71, 1.70 or 0.94 only;
      1.70 is refused while an own object ID, or a reference into a master
      other than Skyrim.esm, is below 0x800 (low_id_needs_171); to or from
      0.94 is a conversion, refused (le_format). nextObjectId at or below the
      highest own object ID is refused unless force; below 0x800 with HEDR
      1.70 (low_id_needs_171) or no masters (low_id_needs_master), always. A NUL in author or
      description is refused. Any other key is refused: INTV, INCC, the record
      count and ONAM follow the records; the localized flag is not changed here:
      localize and delocalize change it with the text.
  {"op":"persist-refs","forms":["Owner.esm:XXXXXX",..]}
      Each placed reference gets the Persistent flag and its place: the
      persistent group of its interior cell, or of its world's persistent cell
      (copied from a master, or made, when this plugin has none). One that has
      the flag but sits in the wrong group is moved (set-flags leaves it).
  {"op":"rebuild-onam"[,"deleted":true]}
      deleted: deleted temporary overrides are added too.
      ONAM made again from the records: every override of a temporary placed
      reference (REFR, ACHR and the other placed types), LAND and NAVM, unless
      deleted; deleted ones and dialogue overrides (DIAL, INFO, SCEN, DLBR)
      already listed are kept, never added; sorted. The same rule as
      refresh-header and check. Only for a plugin that keeps ONAM or is a
      master (ESM flag, .esm or .esl). An entry with no record behind it is
      dropped: the game would take that form from no file when its cell loads.
  {"op":"upgrade-le"[,"ck_drops":true][,"keep_order":true][,"data":"<folder>"]}
      A Skyrim LE plugin (HEDR 0.94, records at form 43 or 40) converted to SE's
      form 44 as the Creation Kit converts it on save; anything else is refused
      (not_le). Every converted record at form 44 (one whose layout is not
      converted keeps its version and is listed), HEDR 1.71, SE layouts (BODT to BOD2, CRDT, STAT/WRLD/AMMO/WATR sizes), the
      SE fields the Creation Kit adds, values SE reads otherwise (DIAL subtype,
      BOOK type, QUST version byte (an override's only with its master loaded),
      negative Z rotation, LAND opacity steps), unused bytes zeroed, FormIDs
      whose index is past the master list made the plugin's own everywhere
      (refused as duplicate_form if two records would get one FormID), lists the Creation Kit reverses reversed (keep_order keeps
      them). With the masters (data or --data): master names in their file's
      case, masters of masters added, override checks. Bytes where the Creation
      Kit writes leftover memory are written as zero. What it would also drop
      (deleted own records, references to missing or deleted bases, overrides
      of another type, LAND of worlds using their parent's land, a sixth LAND
      layer's alpha, REFR.XPTL) is listed and
      kept unless ck_drops; template refreshes, NAVI and navmesh grids are
      listed, never done. Changes list each rule with its count.
  {"op":"refresh-header"[,"count":false][,"next":false][,"onam":false]}
      HEDR's record count recomputed; the next object ID raised past the highest
      object ID of the plugin's own records (never lowered); in a plugin of the
      masters group, ONAM rebuilt as Bethesda's masters hold it (overrides of
      non-persistent placed references, actors included, LAND and NAVM, unless
      deleted; deleted ones and dialogue overrides already listed are kept;
      sorted). Only what differs is written.
)" R"(  {"op":"regenerate","what":["world-bounds","cell-fields","info-chain","location-lists"|"all"][,"keep_rnam_ofst":true][,"data":"<folder>"]}
      Data the Creation Kit writes again on every save, written the way it does (what may also be a comma
      string: --what world-bounds,info-chain).
      world-bounds: every world's NAM0 / NAM9 = the smallest cell (x, y) and the largest (x + 1, y + 1) of its
        exterior cells, x 4096, as floats. The cells are the masters' and the plugin's merged in load order (a
        deleted override takes its cell out); the persistent cell does not count; no cell: NAM0 (+FLT_MAX, +FLT_MAX),
        NAM9 (-FLT_MAX, -FLT_MAX). A world a master owns needs the masters' files (--data).
      cell-fields: every exterior cell and persistent cell, new or an override of a master's, gets 0x02 in DATA's
        flags (DATA added when missing: the Creation Kit stops on saving such a cell without one). A cell the plugin
        OWNS (a new record) also gets XCLW = FLT_MAX and LTMP none when absent, and a persistent one XCLC (0, 0) when
        absent; an override gets none of those three. A world the plugin owns
        gets what a new world is saved with where it lacks it (NAM2 / NAM3 Skyrim.esm:000018, NAM4, DNAM, MNAM, ONAM,
        NAMA, DATA Small World). Every world the plugin holds (own or an override) loses its RNAM and OFST: the
        Creation Kit writes neither, with or without its extension; keep_rnam_ofst: true keeps them
        (the old drop_rnam_ofst: true is accepted and does nothing). XCLC's unused bytes and XCLR's order, which the Creation Kit scrambles, are not touched.
      info-chain: for every topic the plugin holds INFOs of, one chain: each file in load order puts its INFOs of
        the topic in the chain in file order (PNAM 0: first; PNAM naming an INFO of the chain: right after it;
        a PNAM naming one that is not in the chain yet (a later INFO, another topic's, a missing form, itself): first;
        no PNAM: last; one the chain holds moves; a deleted one the chain holds stays where it is). The plugin's INFOs
        are written in chain order, each live one with PNAM = the INFO before it in the chain (0 when first), a
        deleted one with none; the DIAL's TIFC = the chain's length. The plugin's own deleted INFO is dropped. A
        topic the plugin overrides and holds no INFO of keeps its TIFC. Needs the masters' files (--data) for a
        topic a master owns: master_missing / needs_data when they can't be read. Refused, nothing changed: unnamed_form
        (an INFO of the chain, or its PNAM, belongs to a file this plugin has no master entry for: the PNAM could not be
        written), split_info_group (a topic's INFOs in more than one group, or in a group not right after its DIAL),
        opaque_record (a record read will not inflate). Changes list each field; counts
        say how many were done (worlds, cells, topics, pnam_changed, tifc_changed, infos_moved, infos_dropped).
      location-lists: every location's lists (as regenerate-locations, below, does for all of them).
  {"op":"apply-map","map":"X.esp.json"[,"target":"X.esp"][,"target_file":"<path>"]
                      [,"force-identity":true][,"force-possible":true]}
      A FormID map document (.json or .csv: old_id,new_id per record, from a
      compaction) applied to this plugin. If it is the map's plugin, its records
      take their new IDs; if the map's plugin is one of its masters, every
      reference to a renumbered record (fields, overrides, group labels) is
      rewritten. The copy the map says was renumbered or updated (by CRC32) is
      left unchanged; a copy the map wasn't made from is refused unless
      force-identity ("force" alone means force-identity). A copy that holds
      the map's records at their new IDs with its types and editor IDs is
      renumbered already: unchanged; partly so, a new ID holding another
      record, or no types in the map to confirm it: map_mismatch.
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
      force-possible. The map document is written before the plugin is moved
      into place (a map that can't be written leaves no output), to
      skqe-ESLification\<plugin>.json/.csv beside the output (--map-doc <file>
      elsewhere, --no-map-doc skips it: not recommended, as without the map
      document later runs (apply-map on dependents, --dependents updates,
      undo) can't follow the renumbering). --dependents --load-order <plugins.txt>
      --data <folder>: the map's plugin (the plugin given must be it), then
      every plugin of the load order that has it as a master, written beside
      --out; all checked first (the ops and every output path), nothing written
      if any is refused. Plugins of the load order missing from --data or
      unreadable refuse it unless --allow-missing. An existing map document is
      reused only when it renumbers the same records the same way.
  {"op":"compact-light"[,"reserve":["000800",..]][,"esl":true][,"force":true]}
      Renumbers this plugin's own records into the light range. The range
      follows the count of own records: 2,048 or fewer always take 0x800-0xFFF
      (even when the header would allow 0x001); 2,049-4,095 take 0x001-0xFFF,
      only with HEDR 1.71 and at least one master (an older header: refused,
      resave in the Creation Kit first; no master: refused, it does not fit);
      more than 4,095: refused. Records injected under a master's index are not
      own; with HEDR below 1.71, or with no master, records below 0x800 are not
      own either (Skyrim.esm forms / the engine's forms): neither counted nor
      moved. If dangling own IDs (named by references, held by no record) take
      so much of 0x800-0xFFF that the records don't fit, 0x001-0xFFF is used
      when HEDR 1.71 and a master allow it (0x800-0xFFF is filled first, only
      the overflow goes below 0x800), else refused. A plugin that has the ESL
      flag is refused (already_light); force passes that refusal and nothing
      else (force-identity and force-possible are separate). Records
      already in range keep their IDs; the rest, lowest old ID first, take the
      lowest free IDs upward. The map is applied as apply-map does and written
      as the map document (same --map-doc / --no-map-doc). reserve: IDs not to
      give out. With --dependents --load-order --data every dependent is
      updated as with apply-map (IDs that patches inject are not kept free:
      such a patch is reported as anomalous); a dependent
      with HEDR below 1.71 that would receive a new ID below 0x800 refuses the
      whole run (resave it in the Creation Kit first). esl (--esl): after a
      successful compact the ESL flag is set on the output (never on a file
      named .esl, which needs none: a note). Without it no flag is set. For a
      light plugin (HEDR 1.71, a master) the next object ID is always set (also
      when nothing moved) to the lowest free ID from 0x800 (from 0x001 when the
      plugin holds IDs below 0x800), past IDs that broken references name (0xFFF
      excepted); 0x1000 and a warning when the range is full. refresh-header and
      check use the same rule. NAVI navmesh info entries keep their order.)" R"(
  {"op":"renumber","start":"000800"[,"reserve":["000801",..]][,"force":true]}
      Renumbers this plugin's own records to IDs from start up. N = the records
      it renumbers plus the reserved IDs. HEDR 1.70 or no masters: records
      below 0x800 stay and don't count, start is 0x800 or more. Records already
      at start through start + N keep their IDs; the rest, lowest old ID first,
      take the free IDs from start upward. start + N - 1 must not pass
      0xFFFFFF (0xFFF in a light plugin). Applied and written as apply-map
      does (map source "skqe-w renumber", so new IDs may pass 0xFFF). With
      --dependents, IDs patches inject into the plugin are reserved.

F is Owner.esm:XXXXXX, or a stored FormID as eight hex digits. "nth" picks among
duplicates of one FormID in a file. HEDR's count and next object ID, ONAM and
INCC follow structural ops (ONAM: entries found wherever they are, its order kept;
a new one sorted in when the list is sorted, else appended); everything else in the header stays as it was.)";
}

const std::vector<ConfirmKind>& ConfirmKinds() {
    static const std::vector<ConfirmKind> k = {
        {"cell_crossing", "an exterior reference's new position is in another cell, or a navmesh vertex would leave its cell"},
        {"degenerate_triangle", "a navmesh geometry change leaves a triangle degenerate (a repeated point, a line, or no area seen from above)"},
        {"folded_triangle", "a navmesh geometry change turns a triangle over"},
        {"portal_break", "a navmesh geometry change moves the end of a portal edge past the portal tolerance"},
        {"too_far", "snap-edge-to-cell-border: the edge is more than 64 units from the cell line"},
        {"split_tjunction", "finalize-navmesh: a border edge of the cell would be split where a neighbour's vertex lies along it"},
        {"empty_navmesh", "finalize-navmesh: a navmesh has no triangles: it becomes a deleted record and the links to it are removed"},
        {"navmesh_patch", "drop-navmesh, undelete-navmesh: make a patch for the load order (patch yes), or change the plugin that holds the navmesh (patch no)"},
        {"patch_scope", "drop-navmesh, undelete-navmesh: other plugins hold winning navmeshes or load doors in the cells around: a patch for the two plugins only (pair), or for the load order"},
        {"patch_name_numbered", "drop-navmesh, undelete-navmesh: the suggested patch name exists: add a number to it"},
        {"nvpp_route", "drop-navmesh, undelete-navmesh, delete-navmesh, finalize-navmesh (a navmesh it deletes): a road marker of the navmesh path list (NVPP) is on a navmesh that is put out of use (the marker and its paths would go), or paths through it could not be re-routed (no usable navmesh bridges them): confirm to write the rest and leave those paths as they are"},
        {"unknown_area", "an exterior reference's new position is in no cell with land (it leaves the world's known area)"},
        {"persistence_needed", "a placed reference the Creation Kit keeps persistent (it has a reason) loses its Persistent flag (force does not pass it)"},
        {"make_persistent", "a field now points at a temporary placed reference that must be persistent: set its Persistent flag"},
    };
    return k;
}

std::string ResultJson(const OpResult& r) {
    Value v = Value::Map();
    v.Set("ok", Value::Bool(r.ok));
    if (!r.ok) {
        v.Set("code", Value::Str(r.code));
        v.Set("message", Value::Str(r.message));
        if (!r.confirm.empty()) v.Set("confirm", Value::Str(r.confirm));
    }
    if (!r.newForm.empty()) v.Set("newForm", Value::Str(r.newForm));
    if (r.reportEditorId) v.Set("newEditorId", Value::Str(r.newEditorId));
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
    strings("notes", r.notes);
    strings("possibleMisses", r.possibleMisses);
    strings("uses", r.uses);
    strings("files_to_rename", r.filesToRename);
    strings("referencedBy", r.referencedBy);
    strings("skipped", r.skipped);
    if (!r.counts.empty()) {
        Value m = Value::Map();
        for (const auto& [k, n] : r.counts) m.Set(k, Value::Int(static_cast<int64_t>(n)));
        v.Set("counts", std::move(m));
    }
    if (!r.persistence.empty()) {
        Value p;
        std::string err;
        if (ParseJson(r.persistence, &p, &err)) v.Set("persistence", std::move(p));
    }
    if (!r.stale.empty()) {
        Value s;
        std::string err;
        if (ParseJson(r.stale, &s, &err)) v.Set("stale", std::move(s));
    }
    if (!r.navops.empty()) {
        Value s;
        std::string err;
        if (ParseJson(r.navops, &s, &err)) v.Set("navmesh_op", std::move(s));
    }
    if (!r.report.empty()) {
        Value s;
        std::string err;
        if (ParseJson(r.report, &s, &err)) v.Set("finalize", std::move(s));
    }
    return JsonOf(v);
}

}  // namespace skqe::edit
