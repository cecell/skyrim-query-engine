// Patch decisions: for every override record of a patch-like plugin, per field, what the patch's author decided (took one master's
// value, kept the winner, merged lists, went back to the vanilla value, wrote a new value ...). Read only; nothing is written to a
// plugin or a Data folder (`skqeedit patch-decisions`, tools/skqeedit_decisions.inc).
//
// For an override record the copies are the records of the same form in every master of the plugin's master list that has it
// (a FormID is translated through each master's own master list), ordered by the load order (Options::loadOrder; without it the
// plugin's master list order). Names used below:
//   winner    the last copy in load order: what the game shows without the patch
//   defining  the owner master's own copy (the oldest)
//   vanilla   the last copy held by one of the 80 Bethesda plugins (src/plugin_skip.h); absent for a record a mod owns
//   base      vanilla, else defining, else the first copy: what the rules below measure changes against
// The fields of a record are the paths recdiff::ChangedFields produces ("ACBS.Level", "KWDA", "<flags>"), taken over the patch and
// each copy; a field where the patch and every copy agree is no row (it is counted in the record row, n_same).
//
// Field classes (the first that applies; P is the patch's value):
//   kept_winner        P equals the winner's (conflict says whether the copies disagreed)
//   kept_defining      P equals the defining copy's, the record is a mod's, and the winner differs (checked before took_master)
//   took_master        P equals the copy of a non-Bethesda master that is not the winner: the last such in load order is the source
//   reverted_vanilla   P equals the vanilla value and the winner does not
//   took_bethesda      P equals a Bethesda copy that is not the vanilla one
//   lists (a whole subrecord or a list value; entries compared whole as sets):
//     merged_union     every entry of P is in some copy, no single copy holds them all, and P keeps every base entry and every entry
//                      a copy added to the base
//     merged_partial   the same, but an added entry is missing or a base entry is gone
//     merged_plus_new  entries from several copies plus entries no copy has
//     removed_entries  P is a smaller set of one copy's entries
//     new_entries      P is one copy's entries plus entries no copy has
//   elementwise_merge  equal-length arrays (numbers, repeated values, a byte block): every element is the one of some copy at that
//                      position, and at least two copies contribute (copies the base's element equals do not)
//   flag_merge         a flags value: every bit is the one of some copy, and at least two copies contribute
//   removed            P lacks the value and some copy has it
//   added              P has the value and no copy has it
//   new_value          anything else
// Record classes: deleted, disabled / moved (placed references), else identical_winner, forward_master (P equals one non-winner
// copy in every field), mixed (fields from two or more sources), own_edit (only own values), partial (own values and one source).
//
// Candidate automation rules, one flag on each field row: r_winner (P is the winner's), r_last_change (the value of the last copy after
// the base copy whose value differs from the base's; the base's when none), r_merge (lists: base entries plus every entry a copy added
// minus every entry a copy removed, as sets, with the last copy's entry for a key that every list holds once; flags: the bits every copy
// changed from the base; other fields: r_last_change), r_base (P is the base value).
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "master_cache.h"
#include "pattern_engine.h"

namespace skqe::decisions {

struct Options {
    std::vector<std::wstring> dataDirs;   // masters are looked for here after the plugin's own folder
    std::vector<std::string> loadOrder;   // the game's order (file names); empty: the plugin's master list order
    std::shared_ptr<profile::MasterCache> masterCache;  // shared by the workers; null: the scanner keeps its own
    uint64_t masterCacheBytes = 3ull << 30;
    bool all = false;                     // scan every plugin, not only those with two or more mod masters
    size_t maxValueBytes = 1024;          // a value text over this is stored cut (its hash and length are of the whole text)
    size_t maxDetailEntries = 200;        // entries listed in a detail JSON
};

struct FieldRow {
    std::string field, cls, source;
    bool conflict = false;                // the copies do not all agree
    int nDistinct = 0;                    // distinct values among the copies
    bool rWinner = false, rLastChange = false, rMerge = false, rBase = false;
    std::optional<std::string> vanilla, defining;  // empty when there is no such copy; "(absent)" when the copy lacks the value
    std::string winner, patch;
    std::string mastersJson;              // {"master.esm": value text, or "=winner" / "=vanilla" / "=defining" / "=patch" when it equals that column}
    uint64_t valueLen = 0, valueHash = 0; // the patch value's full text: length and 64-bit FNV-1a
    std::string detailJson;
    std::vector<std::string> sources;     // the masters the value came from (source split into names); empty for an own value
};

struct RecordRow {
    std::string formKey, type, edid;
    std::string status;                   // ok, base_unknown_missing, base_unknown_ambiguous, unresolved_owner, injected, unreadable
    std::string recordClass;
    int nCopies = 0;
    std::string copiesJson;               // the copies' masters, in load order
    std::string winner, defining;
    int nFields = 0;                      // fields changed against the winner
    int nConflict = 0;                    // field rows where the copies disagree
    int nSame = 0;                        // subrecords all copies and the patch agree on
    std::string sourcesJson;              // master (or "(own)") -> field rows taken from it
    std::optional<double> posDelta, posDeltaBase, rotDelta;  // placed references: patch against the winner / against the base
    std::vector<FieldRow> fields;
};

struct MasterInfo {
    std::string name;
    bool bethesda = false;                // one of the 80 Bethesda plugins
    bool found = false;
    std::string note;                     // ambiguity or why it could not be read
};

struct PluginResult {
    std::wstring path;
    std::string name;
    std::string status;                   // ok, skipped, not_subject, error
    std::string reason;                   // skipped: why; error: the message
    std::vector<MasterInfo> masters;
    uint32_t modMasters = 0;
    bool patchLike = false;               // records of two or more mod masters are overridden
    uint32_t ownerMods = 0;
    bool descTags = false;                // the description holds a {{BASH:...}} block (the plugin is scanned anyway)
    uint32_t records = 0, overrides = 0;
    std::vector<RecordRow> rows;          // every override record (scanned or not, by status)
    uint32_t scanned = 0;                 // rows with status ok
    double seconds = 0;
};

// One Scanner per thread (not thread safe); the catalog and Options::masterCache may be shared.
class Scanner {
public:
    Scanner(const PatternCatalog& catalog, Options opt);
    ~Scanner();
    // False with *error (and result->status "error") when the plugin cannot be read.
    bool Run(const std::wstring& path, PluginResult* out, std::string* error);
    // Masters found as two different files since the last call, one line each.
    std::vector<std::string> TakeAmbiguous();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

struct RunOptions {
    Options scan;
    std::wstring db;                      // the SQLite file to write
    bool append = false;                  // add to an existing file (else an existing file is refused)
    std::string slice;                    // a label stored on each plugin row
    unsigned threads = 0;                 // 0: one per core, at most 16
    std::string commandLine;              // stored in meta
    uint64_t maxPendingBytes = 1ull << 30;  // estimated bytes of finished plugins waiting for the writer
};

struct RunResult {
    size_t scanned = 0, skipped = 0, notSubject = 0, failed = 0;
    uint64_t records = 0, fields = 0;
    std::vector<std::string> ambiguous;   // masters found as two different files
    std::vector<std::string> errors;      // "path: message"
    std::string error;                    // the run could not start or the database failed
};

// Scans `files` with `opt.threads` worker threads (one Scanner each, one shared master cache) and one writer thread that owns the SQLite
// file (one transaction per plugin). False when the run could not be made (the database cannot be opened or exists without append).
bool RunScan(const PatternCatalog& catalog, const RunOptions& opt, const std::vector<std::wstring>& files, RunResult* result);

// Writes class_by_type.csv, field_rules.csv, rules_by_class.csv and plugin_summary.csv from a finished database into `dir` (created).
bool WriteSummaries(const std::wstring& db, const std::wstring& dir, std::string* error);

// The schema, for the code that reads a database back (a text of CREATE statements).
const char* SchemaSql();

}  // namespace skqe::decisions
