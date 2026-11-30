// check: scan a plugin and advise. Opening never changes the file; every check
// runs and the report lists what it found. Fixes run only when asked, as ops
// on an Editor, each one listed with its before and after.
//
//   SEVERITY  CODE  FORM  TYPE  FIELD  WHAT  GAME DOES  FIX
//
// Severity: "error" (the game or the Creation Kit crashes, or data is lost),
// "warning" (the game or the Creation Kit reads something other than what was
// written), "note" (harmless, or foreign data with no effect).
//
// The validation layer (validation.h) adds a finding per value a rule rejects:
// its code is the rule id (A-CAMS-001, ...), its severity the rule's (error,
// warning or info), `value` the value, `what` the field, the value and what a
// valid one is, `game` why it matters.
#pragma once

#include <cstdint>
#include <set>
#include <string>
#include <vector>

#include "edit/document.h"
#include "edit/ops.h"
#include "edit/validation.h"

namespace skqe::edit {

class LoadOrderGraph;  // cycles.h

struct Finding {
    std::string severity;  // error, warning, note
    std::string code;      // stable, e.g. MASTER_ORDER
    std::string form;      // Owner.esm:XXXXXX, or empty for the file or its header
    std::string type;      // record type, or empty
    std::string field;     // field signature, master name, header value; or empty
    std::string what;      // one line: what was found
    std::string game;      // what the game or the Creation Kit does with it
    std::string fix;       // the fix that resolves it (see FixOps), or empty: none
    std::string value;     // validation findings: the value the rule rejects
    std::string rule;      // a structural finding that a validation rule of the same name selects (X-LVLI-CYCLE); or empty
    // COUNT_MISMATCH: the automatic fix is a `set` of fixField to fixValue (the list's length); noFix says why there is none
    // when the count cannot hold the length (a one-byte LLCT with more than 255 entries).
    std::string fixField;
    std::string fixValue;
    std::string noFix;
};

struct CheckOptions {
    // The folder that holds the masters' files. Empty: the plugin's own folder.
    std::wstring data;
    // The validation layer: off unless validation.rules is set.
    ValidationOptions validation;
    // Cycles across a load order (cycles.h): judged with every active plugin's copies, the last winning. Null: with the
    // plugin's own masters only. Built once by the caller, shared by every plugin checked.
    LoadOrderGraph* loadOrder = nullptr;
};

struct CheckReport {
    std::string plugin;  // file name
    std::wstring path;
    std::vector<Finding> findings;
    std::vector<std::string> skipped;  // checks that could not run, and why
    uint64_t records = 0;
    bool opened = false;  // false: the file is not a readable plugin; only file checks ran
    ValidationStats validation;
};

// Only the cycle findings of `plugin` (by file name) in the load order opt.loadOrder: no file is read. For check
// --cycles-only: the graph was built once for the whole order.
CheckReport CycleOnlyReport(const std::string& plugin, const CheckOptions& opt);
// The cycle findings of one plugin of the load order, appended to *out.
void LoadOrderCycleFindings(LoadOrderGraph& graph, const std::string& plugin, const CheckOptions& opt, std::vector<Finding>* out);

// Every check on a file. Never writes.
CheckReport CheckFile(const std::wstring& path, const EditData& data, const CheckOptions& opt);
// Every check on bytes (for tests). `dir` is the masters' folder ("" skips the master file checks).
CheckReport CheckBytes(const uint8_t* bytes, size_t size, const std::string& name, const EditData& data,
                       const CheckOptions& opt);

// The ops that fix the findings with a fix, in a safe order, for the codes in
// `codes` (empty: the errors only; warnings and notes only when named). One op
// per fix, never twice. notFixed: what was asked for and is not done, with the
// reason (no fix; Skyrim.esm is never removed; HEDR 0.94 never gets 1.71).
std::vector<Value> FixOps(const CheckReport& report, const std::set<std::string>& codes, const std::wstring& dataDir,
                          std::vector<std::string>* notFixed = nullptr);

// Applies the ops FixOps made to `ed`, one by one. `log` gets one line per op (the result as JSON). A `set` (a count fix)
// that is refused changed nothing: it is added to *notFixed with its reason and the other fixes still go on, so one count
// that cannot be set never throws the rest away. Any other fix that is refused stops here and the result is false (the
// caller saves nothing, as before). *countsNotFixed counts the refused count fixes.
bool ApplyFixes(Editor& ed, const std::vector<Value>& ops, std::vector<std::string>* notFixed, std::vector<std::string>* log,
                size_t* countsNotFixed = nullptr);

// The codes in `codes` that no check has (compared as given: codes are upper case), in order.
std::vector<std::string> UnknownCheckCodes(const std::set<std::string>& codes);

// The report as JSON, and as a console log.
std::string CheckJson(const CheckReport& report);
std::string CheckLog(const CheckReport& report);

// What a master-group plugin's ONAM holds, as Bethesda's masters hold it.
// `required`: every override in this file of a non-persistent placed reference
// (actors included), LAND and NAVM, unless deleted. `accepted`: also fine when
// listed: those overrides when deleted, and overrides of DIAL, INFO, SCEN and
// DLBR (the newer releases of Update.esm and the DLC list them). Both sorted.
// One rule for every op and the check (SyncOnam, rebuild-onam, refresh-header, check): an override belongs when
// OnamRequired holds; it may stay listed when OnamAccepted holds, and is never added for it.
void OnamExpected(const Document& doc, uint32_t selfIndex, std::vector<uint32_t>* required, std::vector<uint32_t>* accepted);
bool OnamRequired(const std::string& type, uint32_t recordFlags);
bool OnamAccepted(const std::string& type, uint32_t recordFlags);

// A plugin that loads in the masters group: .esm or .esl, or the ESM flag.
bool InMasterGroup(const Document& doc);

}  // namespace skqe::edit
