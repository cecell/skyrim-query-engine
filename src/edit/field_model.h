// One field model: what any leaf of any record is, what it holds, what it takes and whether it can be edited.
// set reads every input through ParseLeafInput, so a value kind's input syntax is defined once, here, and is the
// same for every field of that kind (a catalogue enum and an integer the dictionary links to an enumeration alike).
// describe prints LeafSpecs; a validation layer adds LeafRules.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "pattern_engine.h"
#include "pattern_value.h"

namespace skqe::edit {

// The lookup tables (data/ut_reference.sql): fields bound to a flag list or an enumeration, with their labels.
// Bound as build-db binds them: ut_field_links first ("RT|FS|leaf", "*|FS|leaf"), then the naming rule
// {rt}_{fs}_{leaf} (flags or enumeration), and {rt}_{fs} (flags) for a subrecord that is one value. A value known by
// its position has only the flag link written "FS[n]" ("XLOC[3]").
struct Dictionary {
    std::set<std::string> links, flagKinds, enumKinds;
    std::map<std::string, std::pair<std::string, std::string>> linkKinds;      // "RT|FS|leaf" -> {enum kind, flag kind}
    std::map<std::string, std::vector<std::pair<int, std::string>>> flagBits;  // flag kind -> (bit, label), by bit
    std::map<std::string, std::vector<std::pair<int64_t, std::string>>> enumValues;  // enum kind -> (value, label)
    // ut_value_links: "RT|FS|field" -> {enum kind, flag kind}. Names to show only: nothing a write accepts or refuses
    // depends on them. field: the path inside the subrecord, a named list's index as [n].
    std::map<std::string, std::pair<std::string, std::string>> valueLinks;

    // The flag list (or enumeration) bound to a value. *isEnum: an enumeration. Empty: neither. `path` is a trace
    // leaf's path ("first_person_flags", "[2].flags", "" for a whole-subrecord value).
    std::string FlagKindOf(const std::string& rt, const std::string& fs, const std::string& path, bool* isEnum) const;
    // Bound to either (the possible-FormID audit passes such values by).
    bool Coded(const std::string& rt, const std::string& fs, const std::string& path) const;
};
const Dictionary& Dict();  // read once, by the first thread that asks

struct LeafOption {
    int64_t value = 0;  // an enum's value, a flag's bit
    std::string label;
};

// A check that applies to a leaf (a validation rule, a dependent check such as cell_crossing). `check` (optional)
// judges a new value as the field reads it (set's canonical input): false with *why when it fails. An "error" rule
// refuses the set with `id` as the code (force writes it, with a warning); a "warning" rule warns.
struct LeafRule {
    std::string id;
    std::string severity;  // "error", "warning" or "info"
    std::string summary;   // one line: what it requires
    std::string remedy;    // what to do instead, added to a refusal ("use move-ref to move it to another cell")
    std::function<bool(const Value& input, std::string* why)> check;
    // An "error" rule that is a question (ConfirmKinds in ops.h): the op's "confirm" list naming `id` passes it.
    bool confirm = false;
};

struct LeafSpec {
    std::string field;  // "SPIT.cast_type", "KWDA[2]", "EDID"
    std::string kind;   // int, float, bool, enum, flags, formid, string, lstring, bytes, color, unnamed_bits, marker,
                        // computed, count
    std::string type;   // the catalogue's leaf type: uint32, enum_uint8, flags, packed_uint, ...
    int width = 0;      // bytes it is stored in (a packed member: its integer's)
    int bitLo = 0, bitWidth = 0;  // a packed member's bits
    bool isSigned = false;
    bool hasValue = false;
    Value value;        // as stored (no display transform)
    std::string label;  // an enum's current option
    bool hasRange = false, integral = false;
    double lo = 0, hi = 0;
    std::string aboveRange;  // why nothing above hi can be written, added to the refusal of a number past it
    std::string from;   // where options / flag names come from: "catalogue" or the dictionary's kind
    std::vector<LeafOption> options;  // enum: its values; flags: its named bits
    std::vector<std::pair<std::string, int64_t>> aliases;  // enum: earlier names still taken
    // Names of the value's numbers (or bits) where `options` has none, from the dictionary: describe shows them,
    // set does not read them.
    std::vector<LeafOption> valueNames;
    std::string namesFrom;
    uint32_t freeBits = 0;            // unnamed_bits: the bits it may hold
    std::vector<std::string> targets;  // formid: the record types it may name (empty: any)
    bool editable = true;
    std::string why;   // read-only: the reason
    std::string note;  // anything else set should be told (a value later values depend on)
    std::vector<LeafRule> rules;

    int Bits() const { return bitWidth ? bitWidth : width * 8; }
};

// "SPIT" + "cast_type" -> "SPIT.cast_type"; "KWDA" + "[2]" -> "KWDA[2]"; "EDID" + "" -> "EDID".
std::string FieldText(const std::string& sig, const std::string& path);

// The spec of a leaf from its pattern, the catalogue and the dictionary: kind, type, range, options. No value, no
// editability beyond what the pattern says (a count, a computed value, a marker).
LeafSpec SpecOfPattern(const std::string& rt, const std::string& sig, const std::string& path, const Pattern* leaf);

// An edit's input for a leaf, read by its kind's one syntax, as the value EncodeLeaf writes (`cur`: the leaf's bytes
// now, for the flag forms that keep other bits). False with *err (no field name in it) when it does not fit:
//   enum:   a label (any case), an alias, or its number (JSON or text); an unknown label lists the options
//   flags:  {"add":[..],"remove":[..]} or a list (replaces the named bits; unnamed bits stay unless listed) of names
//           (any case), bit numbers and "0x.." masks; or the whole number
//   int:    a number (JSON, or text: decimal or 0x..), in the type's range; {"add","remove"} with bit numbers / masks
//   float:  a number, or text parsed exactly, in the type's range
//   bool:   true / false, "true" / "false" (any case), 1 / 0
//   others: as given ("raw:<hex>" always)
bool ParseLeafInput(const LeafSpec& spec, const Value& in, const uint8_t* cur, size_t curSize, Value* out, std::string* err);

// Numeric text as every value reads it: decimal, or hex after 0x ("010" is ten, never octal); a sign and leading
// blanks allowed. *overflow: past 64 bits.
bool NumberTextOf(const std::string& text, int64_t* out, bool* overflow = nullptr);

// Option (or flag) labels that stand for several values / bits: set refuses them by name.
std::vector<std::string> SharedLabels(const LeafSpec& spec);
bool SharedLabel(const LeafSpec& spec, const std::string& label);

// A number as describe and messages print it: integers without a fraction, others shortest-exact.
std::string NumberText(double v, bool integral);

// Compact JSON / one text line of a spec. full: the option and flag lists (else their count and the current ones).
Value SpecJson(const LeafSpec& spec, bool full);
std::string SpecText(const LeafSpec& spec, bool full);

}  // namespace skqe::edit
