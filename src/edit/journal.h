// The operation journal: what every op that changed a saved plugin did, kept so it can be read back and rolled back by hand.
//
// An op is journaled once the save that holds it has succeeded (a successful dry run writes nothing). A refused op and a refused
// save are journaled too, as groups of their own with no entries (see "Refusals" below). One op is one group, with an op_id every line of it carries. The entries are not what the op says it did: they are computed by
// comparing every record the op touched, byte for byte, before and after it (the two trees an Editor keeps for undo), and
// decoding each changed subrecord with the catalog. So a change an op made without saying so (a count kept in sync, a
// reference cleared, an ONAM entry, a header count, a FormID renumbered) is in the journal too, tagged `ripple`; what the
// op was asked to change is `asked`.
//
// Append-only JSON Lines, one file per month (journal-YYYY-MM.jsonl) in the journal folder:
//   {"line":"op", ...}     the group's header: op_id, batch, time (UTC), version, the op as given, how it was run, input and
//                          output with SHA-256, counts
//   {"line":"entry", ...}  one per change, "kind":
//       value    one decoded value: form, type, edid, field (as `set` takes it), before, after, cause, why
//       sub      one subrecord: change (changed / added / removed), sig, occurrence, before_hex, after_hex
//       record   one record: change (changed / added / removed), id, before_hex (the whole record as the file stores it, for a
//                changed or removed one), after_sha256, subs (the signatures that changed), parent chain and place
//       group    a group added or removed with everything below it, or a group whose header changed (change: header)
//       order    the children of a group in another order: before and after, as keys
//       masters  the master list, before and after
//       string   one string table entry of a localized plugin (not restorable)
//   {"line":"end", "op_id":..,"entries":N}   the commit line: a group without it, or with fewer entries than it says, was cut
//                          short (a crash) and is torn: `log` lists it as such and never plans it
// Refusals: a refused op is one group with "status":"refused", a refused save one with "status":"save_refused" (a group that was
// saved has "status":"saved"; a group written before the field existed reads as saved). Its header has the same fields as any
// group (op_id, batch, time, version, commit, how, op_name, op as given, plugin, input, input_sha256) and, besides: code and
// message (the refusal), seq and batch_size (the op's place in its call), dry_run:true (only when the call was a dry run: a
// refusal in a dry run is a rejection all the same; a successful dry run writes nothing), and not_saved: the ops of the call
// that were applied in memory before the refusal and not saved, as given (a call stops at its first refusal and saves nothing).
// A refused save has op_name "save", "op":{"op":"save","output":<the file>} and not_saved: every op of the save. There is no
// output, no output_sha256 and no entry: entries 0, and the commit line says 0. An op refused inside the edit menu stops nothing
// (the earlier ops stay in the session), so it has no not_saved.
// An op that changes more records than JournalSettings::recordLevelAbove is journaled record by record (mode "records": form,
// type, editor ID, the signatures that changed, asked or ripple; no decoded values, no bytes), with a compressed snapshot of the
// file as it was before the op in <journal>\blobs\<op_id>.zlib: the rollback plan of such an op restores the snapshot.
// `log` (JournalLogCommand) reads it back, and writes a rollback plan: an `apply` ops file of `restore` ops.
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "edit/ops.h"
#include "pattern_value.h"

namespace skqe::edit {

struct JournalSettings {
    std::wstring folder;  // empty: SKQEEDIT_JOURNAL, else %LOCALAPPDATA%\skqeedit\journal
    bool enabled = true;  // --no-journal
    std::string version, commit;  // of skqeedit, written into every group
    size_t recordLevelAbove = 2000;  // an op that changes more records than this is journaled record by record (see above)
};
JournalSettings& JournalConfig();

// The folder in use (the setting, else SKQEEDIT_JOURNAL, else the default). Empty: none can be found.
std::wstring JournalFolder();

// Two field paths name the same value or one holds the other: "SPIT" and "SPIT.cast_type", "KWDA[2]" and "KWDA". An occurrence of
// 0 is the subrecord alone: "CTDA[0].run_on" and "CTDA.run_on" are one field.
bool JournalFieldsOverlap(const std::string& a, const std::string& b);

// One id for everything this process journals (every group of one call carries it).
std::string JournalBatchId();
// A new id for an op: UTC time, process, counter, random.
std::string JournalNewId();

// The entry lines of one group: in memory while they are few, in a temp file past that (a whole-plugin op makes millions), and
// the snapshot file a record-level group has. Both files go with the object unless the group was written.
struct JournalSpool {
    std::string mem;
    std::wstring file;
    void* handle = nullptr;
    uint64_t bytes = 0;
    size_t count = 0;
    std::wstring blob;  // the snapshot made for the group
    bool keep = false;  // the group was written: the snapshot stays
    JournalSpool() = default;
    JournalSpool(const JournalSpool&) = delete;
    JournalSpool& operator=(const JournalSpool&) = delete;
    ~JournalSpool();
    void Append(const std::string& line);
    void Close();
};

// One op's group: the header and its entry lines (written as one append by WriteJournalGroups, a commit line after them).
struct JournalGroup {
    std::string opId;
    Value header;
    std::shared_ptr<JournalSpool> body = std::make_shared<JournalSpool>();
};
// Adds an entry (a map; the line, op_id and n members are added to it).
void JournalGroupAdd(JournalGroup* g, const Value& entry);

struct JournalSaveInfo {
    std::string how;      // "apply", "flag", "edit menu", ...
    std::wstring input;   // the plugin the ops were applied to
    std::wstring output;  // the file written
    std::string inputSha, outputSha;  // 64 upper-case hex digits; empty: computed here (the input from the editor, the output read back)
};

// SHA-256 of bytes (upper-case hex); empty when the system's hash is not available.
std::string JournalSha256(const uint8_t* p, size_t n);

// The groups of the ops the editor holds that no save has journaled yet, in the order applied. Nothing is written (the entries
// are spooled, and snapshots of the input made, in the journal folder). *warning: why a snapshot could not be made.
std::vector<JournalGroup> BuildJournalGroups(const Editor& ed, const JournalSaveInfo& info, std::string* warning = nullptr);

// Appends the groups (each under a lock file, ending with its commit line, flushed) to the month's file, a newline first when
// the file does not end with one (a torn line then stays one bad line). "" when all were written, else why not and which op ids
// were not (the plugin is saved all the same: the caller says it as a warning).
std::string WriteJournalGroups(const std::vector<JournalGroup>& groups);

// Build and write for a save that succeeded; the editor's pending ops are then marked journaled. Returns "" or a warning.
// With `defer`, the groups are handed back instead of written (a save into a staging folder: the caller writes them once the
// files are in place, with SetJournalOutput).
std::string JournalSaved(Editor& ed, const JournalSaveInfo& info, std::vector<JournalGroup>* defer = nullptr, std::vector<std::string>* opIds = nullptr);

// A refused op or a refused save (see "Refusals" above).
struct JournalRefusal {
    std::string status = "refused";  // "refused" or "save_refused"
    std::string code, message;
    Value op;                        // the refused op as given; unset for a refused save
    std::vector<Value> notSaved;     // the ops of the call applied before it and not saved, as given
    size_t seq = 0;                  // the refused op's place in its call (1 is the first); 0 unknown
    size_t batchSize = 0;            // the ops in the call; 0 unknown
    bool dryRun = false;
    std::string how;
    std::wstring input;              // the plugin the ops were applied to
    std::wstring intendedOutput;     // a refused save: the file it was to write
    const Editor* editor = nullptr;  // when given: the input's SHA-256 and name come from it (the input file may be gone or changed)
};
// Writes the refusal as a group of its own (nothing when the journal is off). Returns "" or why the journal could not be written (a
// warning: the refusal stands all the same).
std::string JournalRefused(const JournalRefusal& r);

// A group's header names another output (the file the staged one was moved to).
void SetJournalOutput(JournalGroup* g, const std::wstring& output);

// skqeedit log: the query. args are the words after "log". Text, JSON, CSV or a rollback plan into *out; messages for
// the user into *err. Returns the exit code (0 found, 1 nothing found, 2 usage).
int JournalLogCommand(const std::vector<std::wstring>& args, std::string* out, std::string* err);
const char* JournalLogHelp();

}  // namespace skqe::edit
