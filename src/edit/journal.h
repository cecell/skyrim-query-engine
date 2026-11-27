// The operation journal: what every op that changed a saved plugin did, kept so it can be read back and rolled back by hand.
//
// An op is journaled once the save that holds it has succeeded (a dry run, a refused op and a refused save write nothing). One
// op is one group, with an op_id every line of it carries. The entries are not what the op says it did: they are computed by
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
//                changed or removed one), parent chain and place
//       group    a group added or removed with everything below it (same members as record, and the forms in it)
//       masters  the master list, before and after
//       string   one string table entry of a localized plugin
// `log` (JournalLogCommand) reads it back, and writes a rollback plan: an `apply` ops file of `restore` ops.
#pragma once

#include <string>
#include <vector>

#include "edit/ops.h"
#include "pattern_value.h"

namespace skqe::edit {

struct JournalSettings {
    std::wstring folder;  // empty: SKQEEDIT_JOURNAL, else %LOCALAPPDATA%\skqeedit\journal
    bool enabled = true;  // --no-journal
    std::string version, commit;  // of skqeedit, written into every group
};
JournalSettings& JournalConfig();

// The folder in use (the setting, else SKQEEDIT_JOURNAL, else the default). Empty: none can be found.
std::wstring JournalFolder();

// Two field paths name the same value or one holds the other: "SPIT" and "SPIT.cast_type", "KWDA[2]" and "KWDA". An occurrence of
// 0 is the subrecord alone: "CTDA[0].run_on" and "CTDA.run_on" are one field.
bool JournalFieldsOverlap(const std::string& a, const std::string& b);

// One id for everything this process journals (every group of one call carries it).
std::string JournalBatchId();

// One op's group: the header and its entries, as Values (written as one append by WriteJournalGroups).
struct JournalGroup {
    std::string opId;
    Value header;
    std::vector<Value> entries;
};

struct JournalSaveInfo {
    std::string how;      // "apply", "flag", "edit menu", ...
    std::wstring input;   // the plugin the ops were applied to
    std::wstring output;  // the file written
    std::string inputSha, outputSha;  // 64 upper-case hex digits; empty: computed here (the input from the editor, the output read back)
};

// SHA-256 of bytes (upper-case hex); empty when the system's hash is not available.
std::string JournalSha256(const uint8_t* p, size_t n);

// The groups of the ops the editor holds that no save has journaled yet, in the order applied. Nothing is written.
std::vector<JournalGroup> BuildJournalGroups(const Editor& ed, const JournalSaveInfo& info);

// Appends the groups (each in one write, under a lock file, flushed) to the month's file. "" when all were written, else
// why not (the plugin is saved all the same: the caller says it as a warning).
std::string WriteJournalGroups(const std::vector<JournalGroup>& groups);

// Build and write for a save that succeeded; the editor's pending ops are then marked journaled. Returns "" or a warning.
// With `defer`, the groups are handed back instead of written (a save into a staging folder: the caller writes them once the
// files are in place, with SetJournalOutput).
std::string JournalSaved(Editor& ed, const JournalSaveInfo& info, std::vector<JournalGroup>* defer = nullptr, std::vector<std::string>* opIds = nullptr);

// A group's header names another output (the file the staged one was moved to).
void SetJournalOutput(JournalGroup* g, const std::wstring& output);

// skqeedit log: the query. args are the words after "log". Text, JSON, CSV or a rollback plan into *out; messages for
// the user into *err. Returns the exit code (0 found, 1 nothing found, 2 usage).
int JournalLogCommand(const std::vector<std::wstring>& args, std::string* out, std::string* err);
const char* JournalLogHelp();

}  // namespace skqe::edit
