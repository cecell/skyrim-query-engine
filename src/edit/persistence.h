// Why a placed reference must be persistent: every reason the Creation Kit has to keep a reference (REFR, ACHR and
// the projectile and hazard references PGRE PMIS PARW PBEA PFLA PCON PBAR PHZD) persistent, found for one reference,
// with plain-English text (persistence_reasons.csv next to the exe), and the check rules built on it.
//
// Two kinds of reason:
//   - the reference itself and its base object (a MapMarker, XMarker, a decal, a teleport door, Is Full LOD, the
//     PersistAll location, stored with the persistent references): read from the plugin and its masters;
//   - something points at it (a linked reference, an enable parent, a script property, a quest alias, a package, a
//     condition, ...): the Creation Kit records every form that resolves a FormID to a reference as a user of it and
//     makes it persistent. The referrer can be in any plugin of the load order: the plugin and its masters are
//     searched, the load order's other plugins with a load order (plugins.txt), or every plugin of a build-db database
//     through its form_refs table.
// Links that do not need persistence (a location's lists, a worldspace's large references, a navmesh's ONAM, a form
// pointing at itself) are never reasons.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "edit/ops.h"
#include "pattern_value.h"

namespace skqe::edit {

// One row of persistence_reasons.csv.
struct PersistenceText {
    std::string id, kind, scope, severity;
    int confidence = 0;
    std::string whyShort, fixHint, consequenceEsm, consequenceEsp;
    std::vector<std::string> whySteps;
};

class PersistenceTexts {
public:
    // Lines starting with # are comments; then a header row naming the columns. False with *error when it is not
    // such a file.
    bool Load(const std::string& csvText, std::string* error);
    const PersistenceText* Find(const std::string& id) const;
    const std::vector<PersistenceText>& rows() const { return rows_; }

private:
    std::vector<PersistenceText> rows_;
};

// One reason a reference must be persistent, with its text filled in.
struct PersistenceReason {
    std::string id;        // P-001 ...
    std::string kind;      // base_object, extra_data, referenced_by, setting
    std::string severity;  // the check's severity when the reference is temporary
    int confidence = 0;
    // referenced_by: the form that points at the reference (its winning copy), else empty.
    std::string referrer, referrerType, referrerEdid, referrerPlugin;
    // Where: the referrer's field ("XLKR.ref", "VMAD", "CTDA.reference"), or the reference's own ("NAME" for its
    // base, "XTEL", "XLCN", "Record Header.flags", "group").
    std::string field;
    std::string whyShort, fixHint, consequence;
    std::vector<std::string> whySteps;
};

struct PersistenceScope {
    std::wstring loadOrder;  // plugins.txt: also search the load order's other plugins (in the data folder)
    std::wstring db;         // a build-db database: its form_refs find referrers in every plugin it holds
};

struct PersistenceResult {
    bool ok = false;
    std::string code, message;  // on failure
    std::string ref, type, edid, plugin;  // the reference, and the plugin whose copy was judged
    std::string base, baseType, baseEdid;
    bool persistent = false;
    bool masterGroup = false;  // the plugin loads as a master (consequences differ)
    std::vector<PersistenceReason> reasons;
    std::string scope;                     // plugin_and_masters, load_order or db
    std::vector<std::string> searched;     // plugin names searched, or the database
    std::vector<std::string> notSearched;  // plugins that could not be read, with why
};

// Every reason that applies to the reference `form` (Owner.esm:XXXXXX, as the editor's plugin names it): the
// plugin's copy, else its last master's. The editor's data folder holds the masters (and the load order's plugins).
PersistenceResult PersistenceReasons(Editor& ed, const std::string& form, const PersistenceScope& scope);
PersistenceResult PersistenceReasonsOf(Editor& ed, uint32_t stored, const PersistenceScope& scope);

// The result as JSON (skqe-w why --json; documented in SKQE_W_REFERENCE.md) and as text for a person.
Value PersistenceJson(const PersistenceResult& r);
std::string PersistenceReport(const PersistenceResult& r);

// An op result's question (OpResult::persistence): kind, question, the four answers and the references' reasons.
std::string PersistencePayload(const std::string& kind, const std::string& question, const std::vector<PersistenceResult>& refs);

// Every reason of many references at once (skqe-w esmify). `targets`: placed references the editor's plugin holds, as it
// stores them; a record of another type (an exterior cell) gets only the links that name it. Searched: the plugin, its masters, and the plugin files in `files` (its dependents). Every copy of a
// referrer counts, not only the load order's winner: which copy wins depends on a load order that can change, and a
// flag too many costs a little memory while one too few breaks the link. A file is searched for the targets whose owner it can
// name (the owner, or a plugin with it as a master).
struct PersistenceLink {
    std::string id;  // P-001 ...
    std::string field;
    std::string referrer, referrerType, referrerEdid, referrerPlugin;  // empty for the reference's own reasons
};
struct PersistenceBatch {
    std::unordered_map<uint32_t, std::vector<PersistenceLink>> reasons;  // only targets that have one
    // "<plugin>: why": a file, or records of it, whose links are unknown.
    std::vector<std::string> notRead;
    uint64_t baseUnknown = 0;          // targets whose base object is in a master that was not read
};
void PersistenceReasonsOfMany(Editor& ed, const std::vector<uint32_t>& targets, const std::vector<std::wstring>& files, PersistenceBatch* out);

// The link a FormID in a referrer's field makes: a reason id (P-030 ...), or "" when the link does not need
// persistence (a location list, a worldspace's large references, a navmesh's ONAM). rt: the referrer's type; sig
// and path: the field and the value's path in it (list indexes are ignored); body: the referrer's subrecords, for the
// package location and target types (null: not looked at).
std::string LinkReason(const std::string& rt, const std::string& sig, const std::string& path, uint32_t value, const std::vector<SubView>* body);

bool IsPlacedReferenceType(const std::string& type);

// The check rules (validation_rules.csv rows with status code): one per reason id that can be read from plugin
// data, plus P-090 (a persistent exterior reference where no cell has land) and P-091 (persistent with no reason).
std::vector<std::string> PersistenceRuleIds();

struct PersistenceFinding {
    std::string rule;  // rule id
    const Node* record = nullptr;  // the plugin's record the finding is about (null: a master's reference)
    std::string form, type, field, value, what, game;
};

// The rules on the editor's plugin (and its masters, from its data folder): a temporary reference with a reason (one
// finding per reference and reason), P-090 and P-091. `selected` says which rule ids run. *skipped: what could not
// be judged, and why.
void CheckPersistence(Editor& ed, const std::function<bool(const std::string&)>& selected, std::vector<PersistenceFinding>* out,
                      std::vector<std::string>* skipped);

}  // namespace skqe::edit
