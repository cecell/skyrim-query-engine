#include "edit/crash_rules.h"

#include "edit/persistence.h"  // IsPlacedReferenceType

#include <cstring>
#include <map>
#include <set>

namespace skqe::edit {
namespace {

bool Is(const SubView& s, const char* sig) { return std::memcmp(s.sig.data(), sig, 4) == 0; }
bool IsAny(const SubView& s, std::initializer_list<const char*> sigs) {
    for (const char* t : sigs)
        if (Is(s, t)) return true;
    return false;
}
uint16_t U16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }
uint32_t U32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

struct ParamRow {
    int func;
    const char* p1;
    const char* p2;
    bool text1, text2;
};
const ParamRow kParamRows[] = {
#include "edit/ctda_param_types.inc"
};

void Add(std::vector<CrashIssue>* out, const char* rule, const std::string& field, std::string value, std::string what, const char* code,
         bool incomplete = false) {
    CrashIssue i;
    i.rule = rule;
    i.field = field;
    i.value = std::move(value);
    i.what = std::move(what);
    i.code = code;
    i.incomplete = incomplete;
    out->push_back(std::move(i));
}

// R-REFR-001: the ragdoll bones are 28 bytes each, and the game keeps their number in one byte and divides by it.
void RagdollBones(const std::vector<SubView>& subs, std::vector<CrashIssue>* out) {
    for (const SubView& s : subs) {
        if (!Is(s, "XRGD")) continue;
        if (s.size == 0 || s.size % 28 != 0 || s.size / 28 > 255) {
            Add(out, "R-REFR-001", "XRGD", std::to_string(s.size) + " bytes",
                "XRGD holds " + std::to_string(s.size) + " byte(s); it must be 1 to 255 bones of 28 bytes (the game divides by the bone count, and copies more bytes than it made room for)",
                "bad_value");
        }
    }
}

// R-REFR-002: a cell-zone reference (XCZC, XCZR) is followed by its cell (XCZA); the game steps over the next subrecord
// whatever it is. R-REFR-003: water currents (XWCN) are followed by their velocities (XWCU), the same way; a velocity
// list without its count is never read.
void PositionalFollowers(const std::string& rt, const std::vector<SubView>& subs, std::vector<CrashIssue>* out) {
    const bool placed = IsPlacedReferenceType(rt);
    bool zoneLeader = false;
    for (size_t k = 0; k < subs.size(); ++k) {
        if (IsAny(subs[k], {"XCZC", "XCZR", "XCVL", "XCVR"})) zoneLeader = true;
        if (placed && Is(subs[k], "XCZA") && !zoneLeader) {
            Add(out, "R-REFR-002", "XCZA", "no XCZC / XCZR before it", "XCZA has no XCZC or XCZR before it: nothing reads it as the cell", "linked_subrecord");
        }
        if (placed && IsAny(subs[k], {"XCZC", "XCZR"}) && !(k + 1 < subs.size() && Is(subs[k + 1], "XCZA"))) {
            Add(out, "R-REFR-002", std::string(subs[k].sig.data(), 4), "no XCZA after it",
                std::string(subs[k].sig.data(), 4) + " is not followed by XCZA: the game steps over the next subrecord as if it were the XCZA, and that subrecord is lost",
                "linked_subrecord", true);
        }
        if ((placed || rt == "CELL") && Is(subs[k], "XWCN") && !(k + 1 < subs.size() && Is(subs[k + 1], "XWCU"))) {
            Add(out, "R-REFR-003", "XWCN", "no XWCU after it",
                "XWCN is not followed by XWCU: the game steps over the next subrecord as if it were the water velocities, and that subrecord is lost",
                "linked_subrecord", true);
        }
        // (a cell holds XWCU on its own: Skyrim.esm has 49 such cells; only a reference's velocities need their count)
        if (placed && Is(subs[k], "XWCU") && !(k > 0 && Is(subs[k - 1], "XWCN"))) {
            Add(out, "R-REFR-003", "XWCU", "no XWCN before it", "XWCU is not preceded by XWCN: the water velocities are never read", "linked_subrecord");
        }
    }
}

// R-REFR-004: a room marker (XRMR) says in its bits 15 and 14 that an LNAM and an INAM follow it; the game then takes the
// next subrecords as those, whatever they are.
void RoomMarkerBits(const std::string& rt, const std::vector<SubView>& subs, std::vector<CrashIssue>* out) {
    if (!IsPlacedReferenceType(rt) && rt != "CELL") return;
    for (size_t k = 0; k < subs.size(); ++k) {
        if (!Is(subs[k], "XRMR") || subs[k].size < 2) continue;
        const uint16_t bits = U16(subs[k].data);
        bool hasL = false, hasI = false;
        for (size_t j = k + 1; j < subs.size() && IsAny(subs[j], {"LNAM", "INAM", "XLRM"}); ++j) {
            hasL = hasL || Is(subs[j], "LNAM");
            hasI = hasI || Is(subs[j], "INAM");
        }
        const bool wantL = (bits & 0x8000) != 0, wantI = (bits & 0x4000) != 0;
        if (wantL != hasL) {
            Add(out, "R-REFR-004", "XRMR", wantL ? "bit 15 set, no LNAM" : "LNAM, bit 15 clear",
                wantL ? "XRMR bit 15 says an LNAM follows, and none does: the game takes the next subrecord as the LNAM and it is lost"
                      : "an LNAM follows XRMR and its bit 15 is clear: the game never reads it",
                "linked_subrecord");
        }
        if (wantI != hasI) {
            Add(out, "R-REFR-004", "XRMR", wantI ? "bit 14 set, no INAM" : "INAM, bit 14 clear",
                wantI ? "XRMR bit 14 says an INAM follows, and none does: the game takes the next subrecord as the INAM and it is lost"
                      : "an INAM follows XRMR and its bit 14 is clear: the game never reads it",
                "linked_subrecord");
        }
    }
}

// R-REFR-005: patrol data. XPPA is read with the patrol data XPRD made (none: a write through null), then the game steps
// over subrecords until it meets a topic (PDTO) or a map marker's TNAM: with neither left in the record it runs past the end.
void PatrolData(const std::string& rt, const std::vector<SubView>& subs, std::vector<CrashIssue>* out) {
    if (!IsPlacedReferenceType(rt)) return;
    bool sawXprd = false;
    for (size_t k = 0; k < subs.size(); ++k) {
        if (Is(subs[k], "XPRD")) sawXprd = true;
        if (!Is(subs[k], "XPPA")) continue;
        if (!sawXprd) {
            Add(out, "R-REFR-005", "XPPA", "no XPRD before it", "XPPA has no XPRD before it: the game writes the patrol data through a null pointer", "linked_subrecord");
        }
        bool ends = false;
        for (size_t j = k + 1; j < subs.size() && !ends; ++j) ends = IsAny(subs[j], {"PDTO", "TNAM"});
        if (!ends) {
            Add(out, "R-REFR-005", "XPPA", "no PDTO after it",
                "the patrol data has no topic (PDTO) after XPPA: the game steps on past the end of the record looking for one", "linked_subrecord", true);
        }
    }
}

// R-SHARED-001: a condition function with a text parameter reads that text from the CIS1 (first parameter) or CIS2
// (second) right after the condition; with none there, the game takes the next subrecord (often the next condition).
void ConditionText(const std::vector<SubView>& subs, std::vector<CrashIssue>* out) {
    for (size_t k = 0; k < subs.size(); ++k) {
        if (!Is(subs[k], "CTDA") || subs[k].size < 10) continue;
        const unsigned fn = U16(subs[k].data + 8);
        bool t1 = false, t2 = false;
        ConditionTextParams(fn, &t1, &t2);
        size_t next = k + 1;
        if (t1) {
            if (next < subs.size() && Is(subs[next], "CIS1")) ++next;
            else Add(out, "R-SHARED-001", "CTDA", "function " + std::to_string(fn) + ", no CIS1",
                     "condition function " + std::to_string(fn) + " has a text first parameter and no CIS1 follows: the game takes the next subrecord for it and that one is lost",
                     "linked_subrecord", true);
        }
        if (t2) {
            if (!(next < subs.size() && Is(subs[next], "CIS2")))
                Add(out, "R-SHARED-001", "CTDA", "function " + std::to_string(fn) + ", no CIS2",
                    "condition function " + std::to_string(fn) + " has a text second parameter and no CIS2 follows: the game takes the next subrecord for it and that one is lost",
                    "linked_subrecord", true);
        }
    }
}

// R-CELL-001: the exterior height data (MHDT) is stored through the cell's exterior part, which an interior cell has not.
void CellHeights(const std::vector<SubView>& subs, std::vector<CrashIssue>* out) {
    bool interior = false, hasMhdt = false;
    for (const SubView& s : subs) {
        if (Is(s, "DATA") && s.size >= 1 && s.size <= 2) interior = (s.data[0] & 1) != 0;
        if (Is(s, "MHDT")) hasMhdt = true;
    }
    if (interior && hasMhdt)
        Add(out, "R-CELL-001", "MHDT", "interior cell", "MHDT is on an interior cell: the game writes it through the exterior data the cell does not have", "bad_value");
}

// R-WTHR-001: four directional ambient colour sets; the game stores them in four slots and a fifth lands on the weather's model.
void WeatherAmbient(const std::vector<SubView>& subs, std::vector<CrashIssue>* out) {
    size_t n = 0;
    for (const SubView& s : subs) n += Is(s, "DALC");
    if (n > 4)
        Add(out, "R-WTHR-001", "DALC", std::to_string(n) + " DALC", "a weather has " + std::to_string(n) + " DALC subrecords; the game has room for 4, and the next one is written over the weather's model data", "bad_value");
}

// R-PERK-001: an entry's DATA ends with the number of condition tabs; each PRKC names the tab the conditions after it
// belong to, and the game stores them in an array of that many.
void PerkTabs(const std::vector<SubView>& subs, std::vector<CrashIssue>* out) {
    int tabs = -1;
    bool inEntry = false;
    for (const SubView& s : subs) {
        if (Is(s, "PRKE")) {
            inEntry = true;
            tabs = -1;
        } else if (Is(s, "PRKF")) {
            inEntry = false;
        } else if (inEntry && Is(s, "DATA") && s.size == 3) {
            tabs = s.data[2];
        } else if (inEntry && Is(s, "PRKC") && s.size >= 1) {
            if (tabs < 0 || s.data[0] >= tabs) {
                Add(out, "R-PERK-001", "PRKC", "tab " + std::to_string(s.data[0]) + (tabs < 0 ? ", no entry DATA" : ", " + std::to_string(tabs) + " tabs"),
                    tabs < 0 ? "PRKC comes before the perk entry's DATA: the game has no condition tabs to put its conditions in"
                             : "PRKC names tab " + std::to_string(s.data[0]) + " and the entry's DATA gives " + std::to_string(tabs) +
                                   " tabs: the game writes the condition past the end of its array",
                    "bad_value");
            }
        }
    }
}

// R-PACK-001: a procedure names the data input it uses by the input's ID (PKC2; 255 is none), and the package's inputs
// are the UNAM IDs in order; PKCU holds how many inputs the game loads. An input past that number is not loaded, and the
// procedure that names it reads a null one.
void PackageInputs(const std::vector<SubView>& subs, std::vector<CrashIssue>* out) {
    int64_t count = -1;
    std::vector<uint8_t> ids;
    for (const SubView& s : subs) {
        if (Is(s, "PKCU") && s.size >= 12 && count < 0) count = U32(s.data);
        if (Is(s, "UNAM") && s.size >= 1) ids.push_back(s.data[0]);
    }
    if (count < 0) return;
    for (const SubView& s : subs) {
        if (!Is(s, "PKC2") || s.size < 1 || s.data[0] == 0xFF) continue;
        for (size_t p = 0; p < ids.size(); ++p) {
            if (ids[p] != s.data[0]) continue;
            if (static_cast<int64_t>(p) >= count) {
                Add(out, "R-PACK-001", "PKC2", "input " + std::to_string(s.data[0]) + " is number " + std::to_string(p) + ", " + std::to_string(count) + " loaded",
                    "a procedure names data input " + std::to_string(s.data[0]) + ", the package's input number " + std::to_string(p) + ", and PKCU says " +
                        std::to_string(count) + " are loaded: the game reads an input that is not there",
                    "bad_value");
            }
            break;
        }
    }
}

// R-QUST-001: an alias's fill type (ALFA, ALFE, ALEQ, ALCO, ALNA) sets which kind of alias it is; the subrecords that
// belong to one kind (ALRT, ALFD, ALEA, ALCA / ALCL, ALNT) are stored through what the fill type made, and without it
// the game writes to an invalid address.
void AliasFill(const std::vector<SubView>& subs, std::vector<CrashIssue>* out) {
    static const struct {
        const char* dep;
        const char* leader;
    } kPairs[] = {{"ALRT", "ALFA"}, {"ALFD", "ALFE"}, {"ALEA", "ALEQ"}, {"ALCA", "ALCO"}, {"ALCL", "ALCO"}, {"ALNT", "ALNA"}};
    std::set<std::string> seen;
    for (const SubView& s : subs) {
        if (IsAny(s, {"ALST", "ALLS"})) {
            seen.clear();
            continue;
        }
        const std::string sig(s.sig.data(), 4);
        seen.insert(sig);
        for (const auto& p : kPairs) {
            if (sig != p.dep || seen.count(p.leader)) continue;
            Add(out, "R-QUST-001", sig, "no " + std::string(p.leader) + " before it",
                sig + " has no " + p.leader + " before it in its alias: the game writes it through an alias type that was never set, to an invalid address", "linked_subrecord");
        }
    }
}

}  // namespace

void ConditionTextParams(unsigned function, bool* text1, bool* text2) {
    *text1 = *text2 = false;
    static const std::map<int, std::pair<bool, bool>> kText = [] {
        std::map<int, std::pair<bool, bool>> m;
        for (const ParamRow& r : kParamRows) {
            // 53 and 79 (the Oblivion-era variable functions): the table lists a name for their second parameter, but
            // Bethesda's plugins hold 79 in 31 conditions, none with a CIS2, and the game loads them: not text here.
            if (r.func == 53 || r.func == 79) continue;
            if (r.text1 || r.text2) m[r.func] = {r.text1, r.text2};
        }
        return m;
    }();
    auto it = kText.find(static_cast<int>(function));
    if (it == kText.end()) return;
    *text1 = it->second.first;
    *text2 = it->second.second;
}

const std::vector<const char*>& CrashRuleIds() {
    static const std::vector<const char*> k = {"R-REFR-001", "R-REFR-002", "R-REFR-003", "R-REFR-004", "R-REFR-005", "R-SHARED-001",
                                               "R-CELL-001", "R-WTHR-001", "R-PERK-001", "R-PACK-001", "R-QUST-001"};
    return k;
}

std::vector<CrashIssue> CrashIssues(const std::string& rt, const std::vector<SubView>& subs) {
    std::vector<CrashIssue> out;
    if (IsPlacedReferenceType(rt)) RagdollBones(subs, &out);
    PositionalFollowers(rt, subs, &out);
    RoomMarkerBits(rt, subs, &out);
    PatrolData(rt, subs, &out);
    ConditionText(subs, &out);
    if (rt == "CELL") CellHeights(subs, &out);
    if (rt == "WTHR") WeatherAmbient(subs, &out);
    if (rt == "PERK") PerkTabs(subs, &out);
    if (rt == "PACK") PackageInputs(subs, &out);
    if (rt == "QUST") AliasFill(subs, &out);
    return out;
}

}  // namespace skqe::edit
