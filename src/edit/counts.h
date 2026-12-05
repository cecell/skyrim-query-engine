// Counts that say how many entries a list holds: every one must equal the list's actual length.
//
//   class A  a count inside a subrecord that a repeat of the same subrecord reads ("n":"$var", or a count prefix):
//            found from the catalog (CountsOfPattern); the subrecord reads to its end exactly when they agree.
//   class B  a count in another subrecord (KSIZ for KWDA, COCT for CNTO, ...): kCounted, kCountedInField.
//   class C  fields the catalog names like a count and does not link, that do count a list (DEST.count for DSTD, ...):
//            DerivedCounts in counts.cpp, kDerivedLeaves here.
//   file     HEDR's record count and INCC's interior cell count.
//
// Ops keep the counts true (SyncCounts in ops.cpp) or refuse; this module only judges them.
#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "edit/document.h"
#include "edit/record_body.h"
#include "pattern_engine.h"

namespace skqe::edit {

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
inline const CountedList kCounted[] = {{nullptr, "KWDA", "KSIZ", 4, true, true, false},
                                       {nullptr, "CNTO", "COCT", 4, false, true, false},
                                       {nullptr, "SPLO", "SPCT", 4, false, true, false},
                                       {nullptr, "LVLO", "LLCT", 1, false, true, false},
                                       {nullptr, "CTDA", "CITC", 4, false, false, false},
                                       {"NPC_", "PRKR", "PRKZ", 4, false, true, false},
                                       {nullptr, "IDLA", "IDLC", 1, true, true, false},
                                       {"SMQN", "NNAM", "QNAM", 4, false, true, true}};

// A list whose length sits in a value of another subrecord, not in a subrecord of its own. Every MGEF of the 80
// Bethesda plugins and of the corpus holds as many ESCE as DATA.counter_effect_count says.
struct CountInField {
    const char* rt;
    const char* list;    // counted by occurrences
    const char* holder;  // the subrecord holding the count
    size_t offset;
    int width;
    const char* field;   // the count's name in the catalog
};
inline const CountInField kCountedInField[] = {{"MGEF", "ESCE", "DATA", 0x14, 2, "counter_effect_count"}};

// rt null: every type; else one type or several separated by '|'.
inline bool CountAppliesTo(const char* rt, const std::string& type) {
    if (!rt) return true;
    for (const char* p = rt;;) {
        const char* bar = std::strchr(p, '|');
        size_t n = bar ? static_cast<size_t>(bar - p) : std::strlen(p);
        if (type.size() == n && std::memcmp(p, type.data(), n) == 0) return true;
        if (!bar) return false;
        p = bar + 1;
    }
}

// Class C: a leaf that holds the length of a list the catalog does not link to it. `path` is the leaf's path in the
// subrecord's decoded value. rt null: every type.
struct DerivedLeaf {
    const char* rt;
    const char* sig;
    const char* path;
    const char* list;  // what it counts, as set tells it
};
// The list a leaf counts when it is a class C count (IMAD's counts are found by DerivedLeafOf, they are many).
const char* DerivedLeafOf(const std::string& rt, const std::string& sig, const std::string& path);

// IMAD: DNAM with the count of the key array `changedSig` set to that array's length (`out` empty when nothing changes).
// False when DNAM or the array does not decode.
bool ImadSyncedDnam(const std::string& rt, uint16_t formVersion, bool localized, const std::vector<SubView>& subs, const PatternCatalog& cat,
                    const std::string& changedSig, Bytes* out);

// The largest number a counted list's count field can say (the field's width, less the sign bit of a signed count).
uint64_t CountInFieldMax(const CountInField& c);

// How a leveled list (LVLI, LVLN, LVSP) reads into the loader's array: the Creation Kit's TESLeveledList::AddEntry (1416b3960; the game's is the same,
// 1401e33a0), entry by entry. LLCT empty slots are made first. An entry is put in the first slot, from the front, whose level is not above its
// own: an empty slot (FormID 0) is taken as it is, and one that is reached after a slot of a higher level is not reached: the array then grows by one
// for the entry, put in front of that slot. An array with no empty slot ahead of the entry grows too. Equal levels do not grow it, and levels are
// unsigned 16-bit numbers. The entry count is one byte: when the array passes 255 slots the byte wraps, the next entry starts a new one-slot array and
// the earlier entries are freed, and from then on no slot is free, so every entry grows the array. An array within 255 slots has its empty slots taken
// out again at the link and is saved sorted with nothing lost.
struct LvloGrowth {
    uint64_t entries = 0;      // the LVLO subrecords
    uint64_t llct = 0;         // the first LLCT (0 when the record has none)
    uint64_t outOfOrder = 0;   // entries that grow the array because an entry placed before them has a higher level
    uint64_t pastFree = 0;     // entries that grow it because no slot ahead of them is free
    uint64_t slots = 0;        // the array's size after the last one, the byte not wrapped: LLCT + the growth
    uint64_t savedKept = 0;    // when slots > 255: the entries the Creation Kit saves (the last ones, after the wrap and the link), which is its LLCT
};
// llctOverride >= 0: the count as it would be written (what a fix would set).
LvloGrowth LvloGrowthOf(const std::vector<SubView>& subs, int64_t llctOverride = -1);

// A counted list that holds more entries than its count can say (the count would wrap, or be negative): a record the
// game reads short, and one no op may make longer. Only counts of 1 and 2 bytes (and XRMR's 14 bits) can be outgrown:
// a 4-byte count would need over four billion entries.
struct CountOverflow {
    std::string list;    // "LVLO"
    std::string count;   // "LLCT", "DATA.counter_effect_count"
    std::string key;     // what the finding is about, without the length: "LLCT (1 byte)"
    int width = 0;       // the count's bytes
    uint64_t length = 0;  // the entries the list holds
    uint64_t max = 0;     // the most the count says
    std::string what;     // one sentence
    bool second = false;  // not a long list: a second count of a list that has one count (LLCT, IDLC)
};
// The record types R-SHARED-002 names (LVLI, LVLN, LVSP, IDLM, PACK, MGEF, the holders of DEST and of XRMR): the others are not scanned.
bool CountRuleTypeNamed(const std::string& rt);
std::vector<CountOverflow> CountOverflows(const std::string& rt, const std::vector<SubView>& subs);

// One count that disagrees with its list. `key` names the disagreement (field, stored, actual), so a later check can
// tell a count that was already wrong from one an edit made wrong.
struct CountMismatch {
    std::string field;  // "KSIZ", "DEST.count", "MODT (texture_count / addon_count)"
    std::string key;
    std::string what;   // for a message: "KSIZ is 2, the record holds 3 KWDA entries"
    // What check says of it (a count that was already wrong in an untouched record):
    std::string severity = "warning";  // check's severity: error where the game reads the list through the count or crashes on it
    std::string rule;         // the validation rule that judges the same count (its severity wins in check when the rules are loaded); empty: none
    std::string game;         // what is known of the game's use of the count (for the finding)
    std::string setPath;      // the `set` field path that writes the list's length ("COCT", "COCT[1]", "DEST.count"); empty: no automatic fix
    uint64_t actual = 0;      // the list's real length (the value setPath writes)
    uint64_t limit = 0;       // the largest value the count's field holds; 0: not known
    std::string noFix;                // what check says where no automatic fix exists (empty: the usual wording)
    bool decode = false;      // the subrecord does not read to its end under its own counts (too short, bytes left): a decode finding, not a count against a list
};

// A count of a list longer than the count can say (the key says "over": it does not change as the list does).
inline bool IsOverKey(const CountMismatch& m) { return m.key.size() > 5 && m.key.compare(m.key.size() - 5, 5, "|over") == 0; }

// What the count `field` of a mismatch (CountMismatch::field of a list's count: "LLCT", "DEST.count", "XRMR.linked_rooms_count",
// "DATA.counter_effect_count") holds in a record, as text; "none" when the record has no such count.
std::string StoredCountText(const std::string& rt, const std::vector<SubView>& subs, const std::string& field);

// Every structural count of a record (classes A, B and C) that disagrees with its list.
std::vector<CountMismatch> CountMismatches(const std::string& rt, uint16_t formVersion, bool localized, const std::vector<SubView>& subs,
                                           const PatternCatalog& cat);

// The same names as CountMismatches finds in `now` and not in `before` (the record as it was; null: a record with none).
std::vector<CountMismatch> NewCountMismatches(const std::vector<CountMismatch>& now, const std::vector<CountMismatch>* before);

// HEDR's record count and INCC's interior cell count of a tree, against what it holds; `stored*` false: none.
struct FileCounts {
    uint32_t records = 0;        // records and groups below the root, TES4 not counted
    uint32_t interiorCells = 0;  // CELL records in interior blocks
    bool hasHedr = false, hasIncc = false;
    uint32_t hedr = 0, incc = 0;
};
FileCounts FileCountsOf(const Node& root);
// The file counts that are wrong in `now` and were right in `before`: a change of structure that left HEDR or INCC
// behind. Empty when `before` was already wrong (such a plugin is not judged).
std::vector<CountMismatch> FileCountMismatches(const FileCounts& now, const FileCounts& before);

}  // namespace skqe::edit
