// Upgrading a Skyrim LE plugin (HEDR 0.94, records at form 43 or 40) to Skyrim
// SE's form 44, the way the Creation Kit converts it when it saves, without the
// Creation Kit.
//
// What it does is decided per record by the record's own form version, never by
// the header's. Three kinds of rule:
//   - deterministic: depend on the plugin alone (layouts, new SE fields, values
//     the SE format reads differently, unused bytes, list orders);
//   - masters: need the loaded masters (case of master names, masters of
//     masters, what an override overrides); skipped with a warning when the
//     masters are not given;
//   - places where the Creation Kit writes leftover memory or a hash-table
//     order: written as zero, or kept in the input's order.
// What the Creation Kit does that loses data a user may want kept (dropping
// records and list entries, refreshing templated records from masters,
// rebuilding NAVI) is not done by default: it is listed, and `ckDrops` turns
// the drops on.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "edit/document.h"

namespace skqe {
class PatternCatalog;
}

namespace skqe::edit {

class FieldOrder;

struct LeUpgradeOptions {
    // Also drop what the Creation Kit drops: deleted records the plugin owns,
    // references whose base is missing (or deleted in a master), list entries
    // pointing at own forms that don't exist, overrides of a master record of
    // another type, LAND in worlds that use their parent's land.
    bool ckDrops = false;
    // Keep the order of the lists the Creation Kit writes reversed.
    bool keepOrder = false;
    // The folder with the masters' files (read only). Empty: master rules skipped.
    std::wstring dataDir;
};

struct LeUpgradeRule {
    uint64_t count = 0;
    std::vector<std::string> examples;  // a few forms it touched
};

struct LeUpgradeResult {
    std::map<std::string, LeUpgradeRule> applied;  // rule name -> what it did
    // What the Creation Kit would also do and this did not (or did only with
    // ckDrops): rule name -> forms.
    std::map<std::string, LeUpgradeRule> notDone;
    std::vector<std::string> warnings;
    // Masters of masters to insert (the caller places them by the load order rules).
    std::vector<std::string> addMasters;
    bool mastersLoaded = false;
    // The records the index fix gave another FormID: the new FormID -> the one they had.
    std::map<uint32_t, uint32_t> idMoves;
    // Why it was refused, as a code: not_le (HEDR is not 0.94, or no record is below form 44), duplicate_form (the
    // index fix would give two records one FormID). Empty for other failures.
    std::string errorCode;
};

// Rewrites `doc` in place. False (and the document untouched) when the plugin
// can't be upgraded: also when it is not an LE plugin (HEDR 0.94 with records
// below form 44); out->errorCode says why.
bool UpgradeLe(Document& doc, const PatternCatalog& catalog, const FieldOrder& order, const LeUpgradeOptions& opt,
               LeUpgradeResult* out, std::string* error);

// The HEDR version upgrade-le accepts: 0.94 (what a Skyrim LE plugin carries). The one test the upgrade and the ops that
// must leave it a record to convert share.
inline bool IsUpgradeLeHedr(float version) { return version >= 0.935f && version < 0.945f; }

// The rule names, for help and tests.
const char* LeUpgradeRuleHelp();

}  // namespace skqe::edit
