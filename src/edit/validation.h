// The validation layer of `skqeedit check`: is each value one the Creation Kit and the game can use?
//
// Rules are data (validation_rules.csv next to the exe): a rule names its fields (RT.SIG keys), where the value
// sits in the field (a path through the catalog's pattern, and a member id), a condition written as a small
// expression in `v` (the value), a severity (error, warning, info) and a plain-English expectation. Rules an
// expression can't say are checked in code, each tied to its rule id ("code" rows); rows marked "off" are not
// checked and say why.
//
// Expressions: Python-like. Numbers (decimal, 0x hex, floats), 'text' (\xNN escapes), None, True, False; sets
// {..}, tuples (..), lists [..]; or, and, not, comparisons (chained), in, not in, is, is not; | ^ & << >> + - *
// / // % ** ~; x if c else y; x[i], x[:n]. Functions: f('SIG.member') / f('SIG[n]') / f('SIG') another field
// of the record (the same subrecord when SIG is the rule's own, else the nearest one before it, else the first
// after), f('Record Header.flags|form_version|vc1|vc2'), count('SIG'), has('SIG'), size('SIG') (the field's
// bytes, the occurrence f() reads; None without one), n(x) (length; a byte run's
// in bytes), target_type(formid) (the record type it points at, through the masters' files), isfinite, isnan,
// int, abs, round, sum, len, min, max. A value that can't be judged (a target in a master that can't be read,
// a type mismatch) is not judged and is counted as such.
#pragma once

// RuleSet::issues() and the not-judged causes exist.
#define SKQE_VALIDATION_ISSUES 1

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "edit/document.h"
#include "pattern_engine.h"

namespace skqe::edit {

struct ValidationExpr;  // a parsed expression

struct ValidationRule {
    std::string id;
    std::string severity;  // error, warning, info
    std::string kind;      // ck_range, game_range, enum, flags_known_bits, sentinel, cross_field, cross_record, truncation, assert, ...
    std::string status;    // expr, code, off
    std::vector<std::string> keys;  // "RT.SIG" ("RT.Record Header" for the record header)
    std::string path, member;
    std::string text;      // the expression as written
    std::string expect;    // what a valid value is ("it must be from 0 to 3")
    std::string why;       // a specific reason, or "": the kind's
    std::string skip;      // status off: why it is not checked
    std::shared_ptr<const ValidationExpr> expr;  // status expr: parsed
    std::string parseError;                      // status expr that does not parse
    bool lengthRule = false;                     // the rule reads n(v): a list is one value, not its elements
};

// The reason a finding's rule gives: its own, else the one its kind and severity give.
std::string RuleReason(const ValidationRule& r);

// A row of the rule file that was not loaded (a severity other than the three, no id), or an expression that
// does not parse: the rest of the file loads and runs.
struct RuleIssue {
    size_t line = 0;      // line in the file (1 = the first)
    std::string rule;     // the row's rule id, or ""
    std::string reason;
};

// Per rule x key: placed on the catalog or not.
struct RuleCoverage {
    std::string rule, key;
    std::string status;  // placed, code, off, not placed (with why)
    std::string detail;
};

class RuleSet {
public:
    // Parses the CSV (a UTF-8 BOM is skipped). False with *error only when the file is not a rule file (no
    // header with the columns). A bad row is skipped and listed in issues(); a row whose expression does not parse
    // is kept (status expr, parseError set: never evaluated, listed by Coverage and in issues()).
    bool Load(const std::string& csvText, std::string* error);
    const std::vector<RuleIssue>& issues() const { return issues_; }
    // Places every rule on the catalog (once; the catalog must outlive the set).
    void Bind(const PatternCatalog& catalog);
    const std::vector<ValidationRule>& rules() const { return rules_; }
    const ValidationRule* Find(const std::string& id) const;
    std::vector<RuleCoverage> Coverage() const;

    struct Impl;
    const Impl* impl() const { return impl_.get(); }
    RuleSet();
    ~RuleSet();
    RuleSet(const RuleSet&) = delete;
    RuleSet& operator=(const RuleSet&) = delete;

private:
    std::vector<ValidationRule> rules_;
    std::vector<RuleIssue> issues_;
    std::shared_ptr<Impl> impl_;
};

struct ValidationOptions {
    const RuleSet* rules = nullptr;  // null: the layer is off
    int lowest = 1;                  // the lowest severity reported: 0 error, 1 warning (the default), 2 info
    std::vector<std::string> only;   // rule ids (a trailing * matches a prefix); empty: every rule
    unsigned threads = 0;            // 0: all cores
};

// One validation finding.
struct RuleFinding {
    const ValidationRule* rule = nullptr;
    std::string form, type, field, value, what;
};

struct ValidationStats {
    uint64_t evaluated = 0;     // values judged
    uint64_t notJudged = 0;     // values that could not be judged, in all:
    uint64_t noRecord = 0;      //   a FormID that names no record (INVALID_REF says it)
    uint64_t unreadable = 0;    //   a FormID into a master whose file can't be read
    uint64_t undecodable = 0;   // fields that do not decode with the catalog
};

// Where a stored FormID points: 1 found (*type set), 0 no such record, -1 can't tell. Called from many threads.
// *type may end in "@XXXXXX": the object ID the form was found under (a light master's low 12 bits), for the message.
using TargetTypeFn = std::function<int(uint32_t stored, std::string* type)>;

// Runs the rules on the plugin's records (the TES4 header first, then `records` in file order). One findings
// list per entry of `records` (TES4's go to `fileFindings` with the whole-file rules). Threads: all cores.
void ValidateRecords(const Document& doc, const std::vector<const Node*>& records, const PatternCatalog& catalog,
                     const ValidationOptions& opt, const TargetTypeFn& targetType, const std::vector<std::string>& masters,
                     std::vector<std::vector<RuleFinding>>* perRecord, std::vector<RuleFinding>* fileFindings,
                     ValidationStats* stats);

// The rule matches `only` (exact, or a prefix ending in *), and its severity is reported.
bool RuleSelected(const ValidationRule& r, const ValidationOptions& opt);
int SeverityRank(const std::string& severity);  // error 0, warning 1, info 2, else 3

// The ids of the rules checked in code.
std::vector<std::string> CodeRuleIds();

// Expression helpers for tests: parse and evaluate with v and no record ("" on success, else why).
std::string EvaluateForTest(const std::string& expr, double v, bool* result);

}  // namespace skqe::edit
