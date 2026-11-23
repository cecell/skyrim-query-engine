// What differs between two copies of a record: the subrecords decoded and grouped by signature, and the set of fields
// whose values differ ("ACBS.Level", "KWDA", "DATA.flags"). Read only; used by the mod profile (profile.h) and the
// bash tag rules (bash_tags.h).
//
// FormIDs are compared by what they point at ("owner.esm:xxxxxx", lower case), so two plugins that list their masters
// differently still agree. A localized string that could not be read (its table is missing) is an unknown value: it
// equals anything, and is counted in DiffStats::unknownText instead of showing up as a change.
#pragma once

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "plugin.h"

namespace skqe::recdiff {

// A record's decoded subrecords: signature -> every occurrence in file order.
using SigMap = std::map<std::string, std::vector<Value>>;

// The record header flags (without the compression bit) are in a decoded record as this pseudo subrecord.
const std::string kHeaderFlags = "<flags>";
const std::string kHeaderFlags32 = "<flags32>";  // all 32 bits, for tag rules; ChangedFields leaves it out

// Decodes a record. FormIDs become lower-case "owner.esm:xxxxxx". False when the record cannot be read.
bool Decode(const Plugin& plugin, const Record& rec, SigMap* out);

// Compact JSON text of a value (for comparing and for showing).
std::string Dump(const Value& v);

// Two values are the same: equal as decoded, except that an unread localized string equals anything.
bool SameValue(const Value& a, const Value& b);
bool SameValues(const std::vector<Value>& a, const std::vector<Value>& b);

struct DiffStats {
    uint32_t unknownText = 0;  // localized strings that could not be read and were left out of the comparison
};

// The fields that differ, as paths ("ACBS.Level", "KWDA", "SNAM.Faction"; list positions are not part of a path),
// sorted. A subrecord present in only one copy, or listed a different number of times, is one path: its signature.
// Inside one subrecord a structure is compared member by member; a list of scalars (or of different length) is one path.
std::vector<std::string> ChangedFields(const SigMap& over, const SigMap& base, DiffStats* stats = nullptr);

// The values a field spec names, in record order:
//   "SIG"            every occurrence of the subrecord
//   "SIG.a.b", "SIG[1]"  a member of each occurrence (Select's syntax)
//   "SIG@n"          only the n-th occurrence of the subrecord (0 = the first, `SIG@last` the last); may be followed by a member path
//   "A+B+C"          several subrecords as one ordered block: each value is [signature, value]
std::vector<Value> Pick(const SigMap& m, const std::string& spec);

// Splits "a,b,c" (a tuple spec) and "a|b" (alternatives) lists.
std::vector<std::string> Split(const std::string& s, char sep);

}  // namespace skqe::recdiff
