#include "edit/crash_rules.h"

#include "edit/counts.h"       // CountOverflows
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
         bool incomplete = false, size_t at = static_cast<size_t>(-1)) {
    CrashIssue i;
    i.at = at;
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
            if (s.size == 0) out->back().never = true;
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
                "linked_subrecord", true, k);
        }
        if ((placed || rt == "CELL") && Is(subs[k], "XWCN") && !(k + 1 < subs.size() && Is(subs[k + 1], "XWCU"))) {
            Add(out, "R-REFR-003", "XWCN", "no XWCU after it",
                "XWCN is not followed by XWCU: the game steps over the next subrecord as if it were the water velocities, and that subrecord is lost",
                "linked_subrecord", true, k);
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
        if (wantL == hasL && wantI == hasI) {
            // The game reads the lighting template (bit 15) right after the marker, then the image space (bit 14), then the
            // rooms, by position.
            size_t j = k + 1;
            bool inOrder = true;
            if (wantL) inOrder = j < subs.size() && Is(subs[j], "LNAM") ? (++j, true) : false;
            if (inOrder && wantI) inOrder = j < subs.size() && Is(subs[j], "INAM") ? (++j, true) : false;
            if (inOrder) {
                for (; j < subs.size() && IsAny(subs[j], {"LNAM", "INAM", "XLRM"}); ++j)
                    if (IsAny(subs[j], {"LNAM", "INAM"})) inOrder = false;
            }
            if (!inOrder) {
                Add(out, "R-REFR-004", "XRMR", "LNAM / INAM out of place",
                    "the room marker's LNAM and INAM are not right after XRMR in that order (LNAM first): the game reads the next subrecords by position, so a linked room is taken for the lighting template",
                    "linked_subrecord");
            }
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
                "the patrol data has no topic (PDTO) after XPPA: the game steps on past the end of the record looking for one", "linked_subrecord", true, k);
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
                     "linked_subrecord", true, k);
        }
        if (t2) {
            if (!(next < subs.size() && Is(subs[next], "CIS2")))
                Add(out, "R-SHARED-001", "CTDA", "function " + std::to_string(fn) + ", no CIS2",
                    "condition function " + std::to_string(fn) + " has a text second parameter and no CIS2 follows: the game takes the next subrecord for it and that one is lost",
                    "linked_subrecord", true, k);
        }
    }
}

// R-CELL-001: the exterior height data (MHDT) is stored through the cell's exterior part, which the game makes when it
// reads DATA: on an interior cell, before DATA, or with no DATA, the write goes through a null pointer.
void CellHeights(const std::vector<SubView>& subs, std::vector<CrashIssue>* out) {
    bool seenData = false, interior = false;
    for (const SubView& s : subs) {
        if (Is(s, "DATA")) {
            seenData = true;
            if (s.size >= 1) interior = (s.data[0] & 1) != 0;  // the game reads the flags from the first byte at any size
        }
        if (!Is(s, "MHDT")) continue;
        if (interior)
            Add(out, "R-CELL-001", "MHDT", "interior cell", "MHDT is on an interior cell: the game writes it through the exterior data the cell does not have", "bad_value");
        else if (!seenData)
            Add(out, "R-CELL-001", "MHDT", "no DATA before it", "MHDT has no DATA before it: the game makes the cell's exterior data when it reads DATA, and writes MHDT through a null pointer without it", "bad_value");
    }
}

// R-WTHR-001: four directional ambient colour sets; the game stores them in four slots and a fifth lands on the weather's model.
void WeatherAmbient(const std::vector<SubView>& subs, std::vector<CrashIssue>* out) {
    size_t n = 0;
    for (const SubView& s : subs) n += Is(s, "DALC");
    if (n > 4)
        Add(out, "R-WTHR-001", "DALC", "more than four", "a weather has " + std::to_string(n) + " DALC subrecords; the game has room for 4, and the next one is written over the weather's model data", "bad_value");
    if (n > 4) out->back().amount = n;
}

// R-SHARED-002: a list whose length sits in a count of 1 or 2 bytes holds more entries than the count can say (LVLO under
// the 1-byte LLCT, ESCE under the signed 16-bit counter_effect_count, ...): the count wraps, and the game reads the list
// short. No op makes such a list longer, forced or not (`hard`); `amount` is the length, so a list that was this long
// already is judged by what it grows to.
void CountWidth(const std::string& rt, const std::vector<SubView>& subs, std::vector<CrashIssue>* out) {
    for (const CountOverflow& o : CountOverflows(rt, subs)) {
        Add(out, "R-SHARED-002", o.second ? o.count : o.list, o.key, o.what, "count_overflow");
        out->back().amount = o.length;
        out->back().hard = true;
    }
}

// R-PERK-001: an entry point entry's DATA ends with the number of condition tabs; each PRKC names the tab the conditions after it
// belong to, and the game stores each condition in the list of the last PRKC (tab 0 before any) of an array of that many.
void PerkTabs(const std::vector<SubView>& subs, std::vector<CrashIssue>* out) {
    int tabs = -1;
    int current = 0;
    bool inEntry = false, haveEntryData = false;
    for (const SubView& s : subs) {
        if (Is(s, "PRKE")) {
            // Only an entry point entry (type 2) has condition tabs: the loader of a quest or ability entry reads its DATA and
            // PRKF and skips whatever else stands between.
            inEntry = s.size >= 1 && s.data[0] == 2;
            haveEntryData = false;
            tabs = -1;
            current = 0;
        } else if (Is(s, "PRKF")) {
            inEntry = false;
        } else if (inEntry && Is(s, "DATA") && s.size == 3) {
            tabs = s.data[2];
            haveEntryData = true;
        } else if (inEntry && Is(s, "PRKC") && s.size >= 1) {
            current = s.data[0];
            if (!haveEntryData) {
                Add(out, "R-PERK-001", "PRKC", "tab " + std::to_string(s.data[0]) + ", no entry DATA",
                    "PRKC comes before the perk entry's DATA: the entry does not load (it has no condition tabs yet)", "bad_value");
            } else if (s.data[0] >= tabs) {
                Add(out, "R-PERK-001", "PRKC", "tab " + std::to_string(s.data[0]) + ", " + std::to_string(tabs) + " tabs",
                    "PRKC names tab " + std::to_string(s.data[0]) + " and the entry's DATA gives " + std::to_string(tabs) +
                        " tabs: the game writes the condition past the end of its array",
                    "bad_value");
            }
        } else if (inEntry && Is(s, "CTDA") && haveEntryData && current >= tabs) {
            Add(out, "R-PERK-001", "CTDA", "tab " + std::to_string(current) + ", " + std::to_string(tabs) + " tabs",
                "a condition goes to tab " + std::to_string(current) + " (the last PRKC, or 0) and the entry's DATA gives " + std::to_string(tabs) +
                    " tabs: the game writes it past the end of its array",
                "bad_value");
        }
    }
}

// R-PACK-001: a procedure names the data input it uses by the input's ID (PKC2; 255 is none), the byte of a UNAM before
// XNAM (without one, by the input's number). PKCU holds how many inputs the game loads. An ID no input has, or an input
// past that number, is not there for the procedure that names it.
void PackageInputs(const std::vector<SubView>& subs, std::vector<CrashIssue>* out) {
    int64_t count = -1;
    std::vector<uint8_t> ids;
    bool pastXnam = false;
    for (size_t k = 0; k < subs.size(); ++k) {
        const SubView& s = subs[k];
        if (Is(s, "PKCU") && count < 0) count = s.size >= 4 ? static_cast<int64_t>(U32(s.data)) : 0;
        if (Is(s, "XNAM")) pastXnam = true;
        // the name entries (UNAM with its BNAM / PNAM) come after the inputs' IDs and are not inputs
        const bool named = k + 1 < subs.size() && Is(subs[k + 1], "BNAM");
        if (Is(s, "UNAM") && s.size >= 1 && !pastXnam && !named) ids.push_back(s.data[0]);
    }
    if (count < 0) count = 0;  // no PKCU: no input is loaded
    for (const SubView& s : subs) {
        if (!Is(s, "PKC2") || s.size < 1 || s.data[0] == 0xFF) continue;
        const unsigned v = s.data[0];
        int64_t place = -1;
        if (ids.empty()) {
            place = v;
        } else {
            for (size_t p = 0; p < ids.size() && place < 0; ++p)
                if (ids[p] == v) place = static_cast<int64_t>(p);
            if (place < 0) {
                Add(out, "R-PACK-001", "PKC2", "input " + std::to_string(v) + ", no such input",
                    "a procedure names data input " + std::to_string(v) + " and the package has no input with that ID: the game reads a null input", "bad_value");
                continue;
            }
        }
        if (place >= count) {
            Add(out, "R-PACK-001", "PKC2", "input " + std::to_string(v) + " is number " + std::to_string(place) + ", " + std::to_string(count) + " loaded",
                "a procedure names data input " + std::to_string(v) + ", the package's input number " + std::to_string(place) + ", and PKCU says " +
                    std::to_string(count) + " are loaded: the game reads an input that is not there",
                "bad_value");
        }
    }
}

// R-QUST-001: an alias's fill type (the last of ALFR, ALFA, ALFE, ALCO, ALEQ, ALUA, ALNA) sets which kind of alias it is;
// the subrecords that belong to one kind (ALRT, ALFD, ALEA, ALCA / ALCL, ALNT) are stored through what that kind made, and
// of another kind (or none) the game writes to an invalid address.
void AliasFill(const std::vector<SubView>& subs, std::vector<CrashIssue>* out) {
    static const struct {
        const char* dep;
        const char* leader;
    } kPairs[] = {{"ALRT", "ALFA"}, {"ALFD", "ALFE"}, {"ALEA", "ALEQ"}, {"ALCA", "ALCO"}, {"ALCL", "ALCO"}, {"ALNT", "ALNA"}};
    std::string current;  // the alias type in force
    bool location = false;
    for (size_t k = 0; k < subs.size(); ++k) {
        const SubView& s = subs[k];
        if (IsAny(s, {"ALST", "ALLS"})) {
            current.clear();
            location = Is(s, "ALLS");
            continue;
        }
        if (location) continue;  // a location alias stores these without a type test
        if (IsAny(s, {"ALFR", "ALFA", "ALFE", "ALCO", "ALEQ", "ALUA", "ALNA"})) {
            current.assign(s.sig.data(), 4);
            continue;
        }
        const std::string sig(s.sig.data(), 4);
        for (const auto& p : kPairs) {
            if (sig != p.dep || current == p.leader) continue;
            Add(out, "R-QUST-001", sig, current.empty() ? "no fill type before it" : "after " + current,
                sig + " belongs to an alias made by " + p.leader + " and its alias is " + (current.empty() ? std::string("of no type yet") : "of the type " + current + " made") +
                    ": the game writes it through the wrong alias type, to an invalid address",
                "linked_subrecord", false, k);
        }
    }
}

// R-HDPT-001 and the like: a value the game indexes or switches on, written as bytes (so also by raw): HDPT NAM0 (part
// type 0 to 2, a slot of the head part), SCEN ANAM (action type 0 to 2, the action is made by it), LAND ATXT / BTXT
// (quadrant 0 to 3, a place in the land), MGEF DATA (archetype 0 to 46), BPTD BPND (part type 0 to 5, higher is dropped),
// WEAP DNAM (animation type 0 to 9, else reset to 0), WEAP / PROJ VNAM (0 to 4, else reset to 1).
void ValueEnums(const std::string& rt, const std::vector<SubView>& subs, std::vector<CrashIssue>* out) {
    auto bad = [&](const char* rule, const char* sig, const std::string& what, const std::string& value, const char* allowed) {
        Add(out, rule, sig, value, std::string(sig) + " " + what + " is " + value + "; the game takes " + allowed, "bad_value");
    };
    for (const SubView& s : subs) {
        if (rt == "HDPT" && Is(s, "NAM0") && s.size >= 4 && U32(s.data) > 2)
            bad("R-HDPT-001", "NAM0", "part type", std::to_string(U32(s.data)), "0 to 2 (it picks the model slot the next subrecord is read through, unchecked)");
        if (rt == "HDPT" && Is(s, "NAM0") && s.size >= 1 && s.size < 4)
            bad("R-HDPT-001", "NAM0", "part type", "a " + std::to_string(s.size) + "-byte number", "4 bytes (the game reads the number into a variable it does not clear, so the rest is garbage)");
        // (the game reads two bytes: a subrecord of another size gives its first byte, a size of 0 is the closing marker)
        if (rt == "SCEN" && Is(s, "ANAM") && s.size >= 1) {
            const unsigned type = s.size == 2 ? U16(s.data) : s.data[0];
            if (type > 2) bad("R-SCEN-001", "ANAM", "action type", std::to_string(type), "0 to 2 (an action of another type is a null pointer the loader calls)");
        }
        if (rt == "LAND" && IsAny(s, {"ATXT", "BTXT"}) && s.size >= 5 && s.data[4] > 3)
            bad("R-LAND-001", std::string(s.sig.data(), 4).c_str(), "quadrant", std::to_string(s.data[4]), "0 to 3 (it indexes the land's texture layers, unchecked)");
        if (rt == "MGEF" && Is(s, "DATA") && s.size >= 68 && U32(s.data + 64) > 46)
            bad("R-MGEF-001", "DATA", "archetype", std::to_string(U32(s.data + 64)), "0 to 46 (a larger one indexes past the archetype table)");
        if (rt == "BPTD" && Is(s, "BPND") && s.size >= 6 && s.data[5] > 5)
            bad("R-BPTD-001", "BPND", "part type", std::to_string(s.data[5]), "0 to 5 (a higher part is dropped)");
        if (rt == "WEAP" && Is(s, "DNAM") && s.size >= 1 && s.data[0] > 9 && s.data[0] < 0x80)
            bad("R-WEAP-001", "DNAM", "animation type", std::to_string(s.data[0]), "0 to 9 (another is reset to 0)");
        if (rt == "WEAP" && Is(s, "DNAM") && s.size >= 1 && s.data[0] >= 0x80)
            bad("R-WEAP-001", "DNAM", "animation type", std::to_string(static_cast<int>(s.data[0]) - 256), "0 to 9 (another is reset to 0)");
        if ((rt == "WEAP" || rt == "PROJ") && Is(s, "VNAM") && s.size >= 4 && U32(s.data) > 4)
            bad(rt == "WEAP" ? "R-WEAP-001" : "R-PROJ-001", "VNAM", "sound level", std::to_string(U32(s.data)), "0 to 4 (another is reset to 1)");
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
                                               "R-CELL-001", "R-WTHR-001", "R-PERK-001", "R-PACK-001", "R-QUST-001", "R-HDPT-001", "R-SCEN-001",
                                               "R-LAND-001", "R-MGEF-001", "R-BPTD-001", "R-WEAP-001", "R-PROJ-001", "R-SHARED-002"};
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
    ValueEnums(rt, subs, &out);
    CountWidth(rt, subs, &out);
    for (CrashIssue& i : out) i.key = std::string(i.rule) + "|" + i.field + "|" + i.value;
    return out;
}

}  // namespace skqe::edit
