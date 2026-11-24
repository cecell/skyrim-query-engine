// Bash tags, computed from the records. A bash tag says that a plugin's changes to some fields should be carried
// forward when a bashed patch merges the load order ("Names", "Stats", "Delev", "C.Water" ...). The rules live in
// data/bash_tags.csv: one row per record type and field, with a comparison mode. It is derived from Wrye Bash's documentation (the v316
// Advanced Readme) and checked against its behaviour, with skqe's field names. data/bash_tags_analyzer.csv holds the rules of the user's
// earlier analyzer (--tags-compat analyzer).
//
//   tag,record,field,flag_bit,mode[,fid]
//   fid: 1 when the field is one of the importer's FormID attributes (see Rule::fid); a table with no such mark skips a record for any FormID field
//
// field (skqe field names, see `skqe fields`):
//   "SIG"  "SIG.member"  "SIG[1]"   a whole subrecord, a member, a positional member
//   "SIG@0"                         only one occurrence of a repeated subrecord (SIG@0 the first, SIG@n the n-th, SIG@last the last)
//   "SIG.m[3]"                      one element of a list member
//   "A+B"                           several subrecords compared as one ordered block (a model group "MODL+MODS": its alternate texture list is a set)
//   "SIG.a,SIG.b"                   list_relev only: the tuple members; the first one names the entry
//   "SIG.a|SIG.b"                   equivalent only: two names of one field
// mode:
//   default     the field's values differ from ANY master's own copy of the record (a missing subrecord against a present one differs)
//   winner      the field's values differ from the winning copy (spell and AI package lists, R.ChangeSpells)
//   flag_bits   only bit `flag_bit` (1 = lowest) of the flags field is compared
//   entry_add / entry_remove / entry_change
//               list entries compared whole against the last master's list: equal entries first, then entries with one key
//               (the first member) are changes, the rest are added (source) or removed (master)
//   delev       an entry (by its first member) that some master has and the plugin's list lacks
//   possible_add  like entry_add, but only ever evidence marked `possible` (the ForceAdd tags)
//   list_relev  entries present in both lists whose tuple of members differs
//   list_add / list_delev / equivalent / flag_count   rules of the analyzer table only (data/bash_tags_analyzer.csv)
//
// A field may be "<flags>" (the record header flags without the compression bit) or "<flags32>" (all 32 bits).
//
// Wrye Bash's behaviour that Evaluate follows: new records are never tagged (the caller passes overrides only), a FormID into a plugin that is not
// loaded skips the record for the tag, an interior cell's water height is not carried. A table loaded with LoadAnalyzerData compares with the winner only.
//
// New records, deleted records and ignored records are never tagged.
#pragma once

#include <functional>
#include <set>
#include <map>
#include <string>
#include <vector>

#include "record_diff.h"

namespace skqe::bashtags {

enum class Mode { Default, FlagBits, ListAdd, ListDelev, ListRelev, Equivalent, FlagCount, Winner, EntryAdd, EntryRemove, EntryChange, Delev, PossibleAdd };

struct Rule {
    std::string tag, record, field;
    int bit = 0;  // flag_bits: 1 = lowest bit
    Mode mode = Mode::Default;
    // The importer holds this field among its FormID attributes: a record whose value points into a plugin that is not loaded is skipped for the
    // whole importer. Only some fields are (a keyword list, a destructible stage, the cell tags' fields and the armor addons list are not).
    bool fid = false;
};

struct Evidence {
    std::string tag;
    std::string field;  // the rule's field
    std::string what;   // "changed", "added", "removed", "bit 3 changed", "re-leveled"
    std::string oldValue, newValue;
    // Not a tag the records call for: a suggestion shown as evidence only (a ForceAdd tag is a user's choice in Wrye Bash).
    bool possible = false;
    // The rule that fired: one of the table's own (valid while that table lives; a Table::Subset's rules are its own copies).
    const struct Rule* rule = nullptr;
};

class Table {
public:
    // The CSV text (header line first). False with *error on a bad row.
    bool Parse(const std::string& csv, std::string* error);
    bool LoadFile(const std::wstring& path, std::string* error);
    // data/bash_tags.csv, found like patterns.json (SKQE_DATA, next to the exe, built in).
    bool LoadData(std::string* error);
    // More rules from a data file of the same layout (a version's differences, e.g. data/bash_tags_wb315.csv).
    bool AppendData(const std::wstring& name, std::string* error);
    const std::vector<Rule>& rules() const { return rules_; }
    const std::vector<size_t>* RulesFor(const std::string& type) const;
    // The tags in the table, sorted.
    const std::vector<std::string>& tags() const { return tags_; }
    // A changed field path (record_diff.h: "ACBS.Level", "KWDA") is covered when some rule of the record type looks at it:
    // the rule names the same subrecord and the same member, a member below it, or the whole subrecord (or the changed path
    // is the whole subrecord). Positional members ("CNTO[0]") count as the whole subrecord.
    bool Covers(const std::string& type, const std::string& changedPath) const;
    // Default-mode comparison of lists (a list value, repeated subrecords): as sets (the default: the order of keywords, factions, regions ... is no change) or in order.
    // Lists that are sets (KWDA, SNAM, SPLO, PKID, XCLR, INAM, PRKR ... a fixed list in bash_tags.cpp) compare in any order; positional
    // lists (OBND, destructible stages, DALC ...) always compare by position.
    void SetUnorderedLists(bool on) { unordered_ = on; }
    // data/bash_tags_analyzer.csv: the rules of the user's earlier analyzer (`--tags-compat analyzer`). Such a table compares each rule with
    // the winning copy only, where the default table compares with every master's own copy.
    bool LoadAnalyzerData(std::string* error);
    bool analyzerCompat() const { return compat_; }
    bool anyMaster() const { return !compat_; }
    // Default-mode rules against the winning copy only instead of every master's own copy (a variant for studying Wrye Bash's behaviour;
    // the FormID skip and the list rules stay as they are).
    void SetWinnerOnly(bool on) { winnerOnly_ = on; }
    bool winnerOnly() const { return winnerOnly_; }
    // Some rule carries the fid mark (a Subset keeps what the whole table had).
    bool fidMarked() const { return fidMarked_; }
    // A table with only the rules of these tags (the other settings are kept).
    Table Subset(const std::set<std::string>& tags) const;
    bool unorderedLists() const { return unordered_; }

private:
    std::vector<Rule> rules_;
    std::map<std::string, std::vector<size_t>> byType_;
    bool unordered_ = true;
    bool compat_ = false;
    bool winnerOnly_ = false;
    bool fidMarked_ = false;
    void Index();
    std::vector<std::string> tags_;
    std::map<std::string, std::vector<std::pair<std::string, std::string>>> cover_;  // type -> (signature, member path or empty)
};

// What Evaluate needs to know about the record being judged.
struct EvalContext {
    std::vector<const recdiff::SigMap*> bases;      // every master's own copy of the record, in master list order (never empty)
    const recdiff::SigMap* winner = nullptr;        // the copy the plugin overrides: the last one in load order
    const std::set<std::string>* active = nullptr;  // lower-case names of the plugins loaded (and the plugin itself); null or empty: not checked
};

// What a rule looks at in a record, in a canonical form for comparing: the picked values (in a fixed order for set-like lists), the one
// bit of a flags field as Int 0 or 1, or the first present alternative of an "a|b" field. The value a tag carries for that rule.
std::vector<Value> SlotValues(const Table& table, const Rule& rule, const recdiff::SigMap& m);

// The entries of a list field (each occurrence of a repeated subrecord, or the items of an array of FormIDs) and the first member of an entry
// (its key); EntryDelta is the merge engine's comparison of a source list with a master list: equal entries are matched first, leftover
// entries with one key are changes (master entry, source entry), the rest are added (source) or removed (master).
struct EntryDelta {
    std::vector<Value> added, removed;
    std::vector<std::pair<Value, Value>> changed;
};
std::vector<Value> ListEntries(const recdiff::SigMap& m, const std::string& field);
std::string EntryKey(const Value& entry);
// Sorts picked values into the canonical order of a set-like field (KWDA, SNAM, SPLO ...: order is no change); other fields are left alone.
void SortIfSetLike(const std::string& field, std::vector<Value>* values);
EntryDelta CompareEntries(const std::vector<Value>& src, const std::vector<Value>& master);

// Applies every rule of `type` to an override: with the default table a rule fires when the plugin's value differs from ANY master's
// own copy (list merges: from the last master's copy; Delev: an entry any master has that the plugin lacks); with an analyzer table
// from the winning copy only. A FormID pointing at a plugin that is not loaded skips the record for that tag (not Keywords or Destructible).
void Evaluate(const Table& table, const std::string& type, const recdiff::SigMap& over, const EvalContext& ctx,
              const std::function<void(const Evidence&)>& emit, size_t perRuleCap = 3);

// Applies every rule of `type` to an override and the copy it overrides; `emit` gets one Evidence for each rule that
// fires (a rule fires at most once per record; a list rule gives one Evidence per entry, up to `perRuleCap`).
void Evaluate(const Table& table, const std::string& type, const recdiff::SigMap& over, const recdiff::SigMap& base,
              const std::function<void(const Evidence&)>& emit, size_t perRuleCap = 3);

}  // namespace skqe::bashtags
