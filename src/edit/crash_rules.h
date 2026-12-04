// Record shapes the game reads by position, and breaks on. A subrecord that the loader expects next to another (a
// leader and its follower), a count that bounds an index, a size the loader divides by: each is a rule here, judged
// on a record's subrecords alone (no catalog, no masters).
//
// One list of rules serves both sides: `skqeedit check` reports the records that already break them (the R- rules of
// validation_rules.csv), and the editing ops (set, add-sub, remove-sub) refuse a change that makes a record break one
// it did not break before (force writes it, with a warning).
#pragma once

#include <string>
#include <vector>

#include "edit/record_body.h"

namespace skqe::edit {

// The prefix of the entry the editor keeps beside a finding key: the most a counted finding (CrashIssue::amount) was accepted at.
inline const char* const kCrashAmountKey = "~amount~";

struct CrashIssue {
    const char* rule;   // the rule id in validation_rules.csv (R-REFR-001, ...)
    std::string field;  // the subrecord the finding is about
    std::string value;  // what was found there
    std::string what;   // one sentence: what is wrong and what the game does with it
    const char* code;   // the refusal code an op gives: "linked_subrecord" (a leader and follower) or "bad_value"
    // A leader that is still waiting for its follower, or a group that is not finished: an add-sub of one subrecord of
    // an item made of several is allowed to leave it so (with a warning), since the others cannot all be added at once.
    bool incomplete = false;
    size_t amount = 0;   // a count the finding is about (DALC kept): a finding is also new when it is more than before
    bool never = false;  // not saved even when force wrote it (an empty XRGD: the game divides by zero)
    bool hard = false;   // refused even with force: the op is undone (a list longer than its count can say: the stored count would be false)
    std::string key;  // what makes this finding this one: rule, subrecord and what was found there
    size_t at = static_cast<size_t>(-1);  // the index of the subrecord the finding is about (the leader, for an incomplete group)
};

// Every rule the record breaks (empty: none). `rt` is the record type. Pure: the same subrecords give the same issues.
std::vector<CrashIssue> CrashIssues(const std::string& rt, const std::vector<SubView>& subs);

// The ids of the rules CrashIssues can give.
const std::vector<const char*>& CrashRuleIds();

// Condition functions whose first / second parameter is text, held in the CIS1 / CIS2 subrecord after the condition.
// *text1 / *text2 are set (false for a function that is not in the table).
void ConditionTextParams(unsigned function, bool* text1, bool* text2);

}  // namespace skqe::edit
