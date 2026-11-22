// Bash tags, computed from the records. A bash tag says that a plugin's changes to some fields should be carried
// forward when a bashed patch merges the load order ("Names", "Stats", "Delev", "C.Water" ...). The rules live in
// data/bash_tags.csv, derived from the public Wrye Bash tag definitions (the Advanced Readme): one row per record
// type and field, with a comparison mode.
//
//   tag,record,field,flag_bit,mode
//
// field (skqe field names, see `skqe fields`):
//   "SIG"  "SIG.member"  "SIG[1]"   a whole subrecord, a member, a positional member
//   "A+B"                           several subrecords compared as one ordered block
//   "SIG.a,SIG.b"                   list_relev only: the tuple members; the first one names the entry
//   "SIG.a|SIG.b"                   equivalent only: two names of one field
// mode:
//   default     the field's values differ from the overridden copy (a missing subrecord against a present one differs)
//   flag_bits   only bit `flag_bit` (1 = lowest) of the flags field is compared
//   list_add    an entry of the override's list is not in the master's list, or occurs more often (instances counted)
//   list_delev  an entry of the master's list is missing from the override's, or occurs less often
//   list_relev  entries present in both lists whose tuple of members differs
//   equivalent  two names of one field: whichever is present in each copy is compared
//
// The overridden copy is the winning copy among the plugin's own masters (profile.h). New records and deleted
// records are never tagged.
#pragma once

#include <functional>
#include <map>
#include <string>
#include <vector>

#include "record_diff.h"

namespace skqe::bashtags {

enum class Mode { Default, FlagBits, ListAdd, ListDelev, ListRelev, Equivalent };

struct Rule {
    std::string tag, record, field;
    int bit = 0;  // flag_bits: 1 = lowest bit
    Mode mode = Mode::Default;
};

struct Evidence {
    std::string tag;
    std::string field;  // the rule's field
    std::string what;   // "changed", "added", "removed", "bit 3 changed", "re-leveled"
    std::string oldValue, newValue;
};

class Table {
public:
    // The CSV text (header line first). False with *error on a bad row.
    bool Parse(const std::string& csv, std::string* error);
    bool LoadFile(const std::wstring& path, std::string* error);
    // data/bash_tags.csv, found like patterns.json (SKQE_DATA, next to the exe, built in).
    bool LoadData(std::string* error);
    const std::vector<Rule>& rules() const { return rules_; }
    const std::vector<size_t>* RulesFor(const std::string& type) const;
    // The tags in the table, sorted.
    const std::vector<std::string>& tags() const { return tags_; }
    // A changed field path (record_diff.h: "ACBS.Level", "KWDA") is covered when some rule of the record type looks at it:
    // the rule names the same subrecord and the same member, a member below it, or the whole subrecord (or the changed path
    // is the whole subrecord). Positional members ("CNTO[0]") count as the whole subrecord.
    bool Covers(const std::string& type, const std::string& changedPath) const;
    // Default-mode comparison of lists (a list value, repeated subrecords): as sets (the default: the order of keywords, factions, regions ... is no change) or in order.
    void SetUnorderedLists(bool on) { unordered_ = on; }
    bool unorderedLists() const { return unordered_; }

private:
    std::vector<Rule> rules_;
    std::map<std::string, std::vector<size_t>> byType_;
    bool unordered_ = true;
    std::vector<std::string> tags_;
    std::map<std::string, std::vector<std::pair<std::string, std::string>>> cover_;  // type -> (signature, member path or empty)
};

// Applies every rule of `type` to an override and the copy it overrides; `emit` gets one Evidence for each rule that
// fires (a rule fires at most once per record; a list rule gives one Evidence per entry, up to `perRuleCap`).
void Evaluate(const Table& table, const std::string& type, const recdiff::SigMap& over, const recdiff::SigMap& base,
              const std::function<void(const Evidence&)>& emit, size_t perRuleCap = 3);

}  // namespace skqe::bashtags
