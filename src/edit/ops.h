// Edits on a Document, as data. One JSON-shaped op goes in, one structured
// result comes out, so the CLI, a script and a future UI share one path.
//
//   {"op":"set","form":"Skyrim.esm:012EB7","field":"DATA.damage","value":9}
//
// What every op promises: bytes it was not asked to change stay as they were,
// and a failed op leaves the document exactly as it found it. See OpHelp() for
// the op list.
#pragma once

#include "edit/formid_map.h"

#include <map>
#include <set>
#include <unordered_map>
#include <memory>
#include <string>
#include <vector>

#include "edit/document.h"
#include "edit/record_body.h"
#include "pattern_engine.h"
#include "string_tables.h"

namespace skqe::edit {

// The order the Creation Kit writes a type's subrecords (data/field_order.csv).
class FieldOrder {
public:
    bool Load(const std::string& csvText);
    struct Entry {
        Sig sig;
        int position;
        bool extraList;
        bool always;  // no condition seen on it in the Creation Kit's save code
    };
    const std::vector<Entry>* Of(const std::string& recordType) const;

private:
    std::map<std::string, std::vector<Entry>> byType_;
};

// The catalog ledger's open rows (data/catalog_open.csv).
class CatalogOpen {
public:
    bool Load(const std::string& csvText);
    struct Row {
        int offset;  // -1: anywhere in the subrecord
        int size;    // -1: to the end
        std::string correction;
    };
    // Open rows of this field that overlap the byte range.
    std::vector<Row> Overlapping(const std::string& rt, const std::string& fs, size_t offset, size_t size) const;

private:
    std::map<std::string, std::vector<Row>> byKey_;
};

class PersistenceTexts;  // persistence.h

struct EditData {
    const PatternCatalog* catalog = nullptr;
    FieldOrder order;
    CatalogOpen open;
    // persistence_reasons.csv (optional): the reasons' texts. Null: the persistence questions name reason ids only.
    std::shared_ptr<const PersistenceTexts> persistence;
};

// A plugins.txt (or any list of plugin names, one per line; a leading * and # comments are allowed).
bool ReadLoadOrder(const std::wstring& path, std::vector<std::string>* names, std::string* error);

// Loads field_order.csv and catalog_open.csv from a folder. The order file is
// required, the ledger optional (an edit then has no catalog warnings).
bool LoadEditData(const std::wstring& folder, const PatternCatalog* catalog, EditData* out, std::string* error);

struct Change {
    std::string form;   // Owner.esm:XXXXXX
    std::string what;   // "set", "add-sub", ...
    std::string field;  // what it touched
    std::string before, after;  // JSON values, when they mean something
};

// A change an op made beyond the field it was asked to change, and why (run on clearing the condition's reference): the
// journal (journal.h) tags it as a ripple with this reason.
struct Ripple {
    std::string form;   // Owner.esm:XXXXXX
    std::string field;  // "CTDA[2].reference"
    std::string why;
};

// apply-map: what the op did, for writing the map document after the save.
struct MapApplied {
    std::wstring mapPath;    // the map it read
    MapDocument source;      // as read; for the target, rows completed with type and editor ID from the plugin
    bool asTarget = false;   // the plugin is the map's plugin (its own records renumbered), else a dependent
    size_t usesRecords = 0;  // dependent: the target's records it points at
    std::vector<MiniRow> used;  // dependent: the renumbered ones among them
    std::string renumbering;    // "change-formid" when that op made the map (the map's plugin only), else empty
};

struct OpResult {
    bool ok = false;
    std::string code;     // on failure: a stable name, e.g. "not_found", "layout_dependency"
    std::string message;  // on failure: why
    std::vector<std::string> warnings;
    std::vector<std::string> notes;  // what an op did beyond what was asked, nothing to worry about (a reference re-homed)
    std::vector<Change> changes;
    std::vector<Ripple> ripples;  // changes the op made beyond what it was asked, with the reason (the journal's `why`)
    std::string newForm;  // add-record, copy-as-new, duplicate, change-formid: the form it made
    // duplicate: the copy's editor ID ("" when it has none), written as newEditorId when reportEditorId is set.
    bool reportEditorId = false;
    std::string newEditorId;
    std::vector<std::string> possibleMisses;  // add-master, copy: values that look like FormIDs the catalog does not mark
    std::vector<std::string> uses;            // remove-master refused: where the master is still pointed at (the first 50)
    std::shared_ptr<MapApplied> mapApplied;   // apply-map, change-formid
    std::vector<std::string> filesToRename;   // apply-map: "old -> new" for files named by a renumbered ID (not renamed)
    std::vector<std::string> referencedBy;    // remove-override refused: the records that point at the form
    std::vector<std::string> skipped;         // undelete-refs, clean-itm, clean: records left as they are, and why
    std::map<std::string, uint64_t> counts;   // undelete-refs, clean-itm, clean: what was done, counted
    // A refusal that is a question (see ConfirmKinds): the same op with this kind in its "confirm" list is written.
    // Empty for any other refusal. The code is the kind too.
    std::string confirm;
    // persistence_needed / make_persistent: the question with its four answers and the reasons, as JSON (ResultJson
    // writes it under "persistence"; see PersistencePayload in persistence.h). Empty: none.
    std::string persistence;
    // move-vertex, move-edge, snap-edge-to-cell-border: the data derived from the geometry that is now out of date, as JSON
    // (ResultJson writes it under "stale"): the vertices moved, the triangles using them, the grid, the edge links and door
    // links on those triangles, and the navmesh info entry. Empty: none.
    std::string stale;
    // finalize-navmesh: what it found and did, as JSON (ResultJson writes it under "finalize"): the navmeshes changed with
    // their links added and removed, the doors, the splits, the disconnected parts, the info entries. Empty: none.
    std::string report;
    // drop-navmesh, undelete-navmesh, delete-navmesh: what they found and did, as JSON (ResultJson writes it under "navmesh_op").
    std::string navops;
    // drop-navmesh, undelete-navmesh with a patch: the file name the new plugin is to be saved under.
    std::string outputName;
};

// Refusals an op passes when its "confirm" list names them ({"op":"set",...,"confirm":["cell_crossing"]}; the CLI:
// --confirm cell_crossing,unknown_area). Each is a question for a person ("this moves the reference into cell X:
// go on?"): the edit menu asks it, a script confirms it up front. An unknown kind in "confirm" is bad_op.
struct ConfirmKind {
    const char* kind;
    const char* title;  // one line: what is being confirmed
};
const std::vector<ConfirmKind>& ConfirmKinds();

// A record injected into a plugin by another one (see InjectedRecordsOf).
struct InjectedRecord {
    uint32_t objectId = 0;
    std::string type, editorId;
};

struct SaveOptions {
    bool overwrite = false;  // replace an existing output file (never the input)
    // Set: every check is made against the output path and the bytes are written and read back, but they are left at
    // the temp file named here for the caller to move into place (after writing what must exist first) or delete.
    std::wstring* staged = nullptr;
    // With staged: the string tables' temp files and where each goes, for the caller to move into place before the
    // plugin (or delete). Needed when the save writes tables.
    std::vector<std::pair<std::wstring, std::wstring>>* stagedTables = nullptr;
    // With staged: the Strings folder this save made for the tables (empty: none made), for the caller to remove
    // with the temp files when it gives up. A failed save that is not staged removes it itself.
    std::wstring* stagedNewFolder = nullptr;
};

// Moves written files (temp, final) into place as one: every final that exists is checked for write access first
// (nothing is touched when one can't be replaced), then moved to a backup name, then every temp is renamed to its
// final; a failure on the way deletes what was placed, puts every backup back and deletes the temps. The backups
// go only after the last rename. Each temp is flushed to disk before it is renamed. *error says what failed, and
// names every file the rollback could not put back (with its backup's name); *intact (when given) is false then.
bool CommitFiles(const std::vector<std::pair<std::wstring, std::wstring>>& moves, std::string* error, bool* intact = nullptr);

// The edited plugin's string tables of one language, as the ops left them.
struct LanguageTables {
    std::string language;                    // lower case
    StringFile found[3];                     // as read: place, bytes, damage
    std::map<uint32_t, std::string> raw[3];  // the entries now: ID -> text bytes without the terminator
    bool changed = false;                    // written beside the output on save
    bool AnyFound() const { return found[0].found || found[1].found || found[2].found; }
};
using StringsState = std::map<std::string, std::shared_ptr<const LanguageTables>>;

// The string IDs a localized plugin's records hold.
struct LstringIndex {
    std::map<std::pair<int, uint32_t>, uint32_t> uses;  // (table 0..2, ID) -> how many fields hold it
    uint32_t maxId = 0;  // the highest held (0xFFFFFFFF not counted)
    bool any = false;    // any ID other than 0
};

// What the journal needs of one applied op (journal.h computes its entries from the two trees when the plugin is saved).
struct JournalCapture {
    Value op;  // exactly as given
    NodePtr before, after;
    std::vector<std::string> mastersBefore, mastersAfter;
    StringsState stringsBefore, stringsAfter;
    bool localizedBefore = false, localizedAfter = false;
    std::vector<Change> changes;
    std::vector<Ripple> ripples;
    std::string newForm;
    std::vector<std::string> warnings;
    std::string opId;        // the id the journal gives the op (set when it is applied)
    bool journaled = false;  // a save has written it to the journal
    const JournalCapture* undoOf = nullptr;  // an undo / redo capture: the op it undoes or redoes
};

class Editor {
public:
    Editor(Document* doc, const EditData* data);

    OpResult Apply(const Value& op);

    // The ops applied and not undone, for the journal: those after the ones a save already journaled. MarkJournaled
    // says the pending ones were written (an undo past them starts the count again from what is left).
    std::vector<const JournalCapture*> JournalPending() const;
    void MarkJournaled();
    // The tree as the input had it (for a snapshot of the input).
    NodePtr OriginalRoot() const { return original_; }

    bool CanUndo() const { return !undo_.empty(); }
    bool CanRedo() const { return !redo_.empty(); }
    bool Undo();
    bool Redo();
    bool Dirty() const;

    // Writes to a temp file beside `path`, re-reads it, then renames it into
    // place. Refuses: the input itself (by file ID, so hard links count), any
    // Skyrim Special Edition\Data folder, an existing file unless overwrite.
    // String tables an op changed are written beside it, in <folder>\Strings    // as <plugin>_<language>.STRINGS / .DLSTRINGS / .ILSTRINGS (all three of
    // the language), under the same rules.
    bool Save(const std::wstring& path, const SaveOptions& opt, std::string* error);
    // Every structural count (counts.h) of every record changed since the input was read, against its list, and the
    // file's HEDR and INCC counts when the structure changed: empty when they hold, else what is wrong (a count the
    // input already had wrong is not listed). Save refuses on any.
    std::vector<std::string> CountProblems() const;
    // The record shapes the game breaks on (crash_rules.h) that the session's edits left in a record, beyond what the record
    // held when it came in and what force wrote: a group an add-sub left unfinished, for one. The save refuses them.
    std::vector<std::string> CrashProblems() const;
    // Records no op changed that hold a list longer than its count can say (R-SHARED-002), as warning texts.
    // includeWarned: also the records an op warned about (the state as it is now, for a caller that keeps the last warning).
    std::vector<std::string> WideListWarnings(bool includeWarned = false) const;
    // The refusal text for the shapes CrashProblems lists (a group left unfinished, a list over its count, a second count).
    static std::string CrashRefusalText(const std::vector<std::string>& problems);
    // The refusal Save gives for them ("" when none), for a dry run to say the same.
    std::string CountRefusal() const;
    // The record types read from masters for COED owners are kept for the run (every editor); a caller that
    // rewrites a plugin file itself drops them with this (a Save does it on its own).
    static void ForgetFileTypes();
    // Keep the five base masters' files open across editors, for a run that checks many plugins (check): each is read
    // once instead of once per plugin. Off by default; not for runs that write.
    static void ShareBaseMasters(bool on);
    // The string table files Save would write for `path` (empty: none).
    std::vector<std::wstring> TableOutputs(const std::wstring& path) const;

    // Every value of a record, with byte ranges. For inspection.
    OpResult Describe(const std::string& form, std::string* json);

    // The field model (field_model.h) of a record's values: every one, or those of `field` ("SPIT" for a subrecord's,
    // "SPIT.cast_type" for one). full: the option and flag lists (else their count). *out: {"ok","form","type",
    // "leaves":[LeafSpec JSON]}; *text: a header and one line a value.
    OpResult DescribeFields(const std::string& form, const std::string& field, bool full, Value* out, std::string* text);
    // The same from the catalogue and the dictionary alone: a record type's field. False with *error when the type
    // or field is unknown.
    static bool DescribeTypeField(const PatternCatalog& catalog, const std::string& type, const std::string& field, bool full, Value* out,
                                  std::string* text, std::string* error);

    // A localized plugin's text fields that hold no 4-byte string ID (a subrecord of another size, or four bytes of
    // text that are no ID of its english table): what a Creation Kit save of a localized plugin leaves. Every op
    // refuses such a plugin (localized_damage; force lets an op that touches no text through). Empty when the
    // plugin is not localized or is sound. One line each.
    const std::vector<std::string>& LocalizedDamage();

    // The folder with the masters' files, for placing a new master by the load order rules (ops may name their own).
    void SetDataFolder(const std::wstring& dir) {
        dataDir_ = dir;
        navCache_.reset();
    }
    // Folders read before the data folder for the masters' files (an out folder with earlier results, a staging folder): the
    // first that holds the plugin wins. Set before the first op.
    void SetOverlayFolders(const std::vector<std::wstring>& dirs) {
        overlayDirs_ = dirs;
        navCache_.reset();
    }
    // A load order (plugin names, first loads first; the five base masters count as first even if absent). New
    // masters that don't depend on one another are then placed in this order. Empty: in the order added.
    void SetLoadOrder(const std::vector<std::string>& names);

    const std::vector<std::string>& masters() const { return masters_; }
    // The plugins.txt the load order comes from (finalize-navmesh reads it through skqe::LoadOrder: the starred lines only, the
    // base masters and Skyrim.ccc first, masters before the rest). Set it after the data folder. Empty: none.
    void SetLoadOrderPath(const std::wstring& plugins) {
        loadOrderPath_ = plugins;
        navCache_.reset();
    }
    // Share the file scans and the portal index of another editor that has the same data folder (set it first): a run over
    // many plugins or cells reads each master once.
    void AdoptNavCache(const Editor& other) { navCache_ = other.navCache_; }

    // Every FormID the catalog marks in a record's fields, as (field signature, value), in field order. False when
    // the body will not inflate or cannot be split. Safe to call from several threads at once.
    bool FormIdsOf(const Node& record, std::vector<std::pair<Sig, uint32_t>>* out) const;
    // The same FormIDs with the value's path inside its field ("" for a whole-field FormID, "[2]" for a list's
    // item, "reference" for a named value). Safe to call from several threads at once.
    struct FormRef {
        Sig sig{};
        std::string path;
        uint32_t value = 0;
        // The record types this value may name, read from the field's own bytes (a condition's parameters by its
        // function): set when `typed`, else FieldFormTypes(record type, sig, path) applies. Empty: any type.
        bool typed = false;
        std::vector<std::string> types;
    };
    // undecoded (when given): the indexes of the subrecords that do not decode, whose FormIDs are therefore not in *out.
    bool FormRefsOf(const Node& record, std::vector<FormRef>* out, std::vector<size_t>* undecoded = nullptr) const;
    // COED +4 values that are a Global's FormID by the ops' rule (the owner is an NPC_, found here, in a master or in
    // the data folder; 0 and -1 are none), per record of this plugin: sig COED, path "global_variable_or_rank",
    // typed GLOB. What FormRefsOf can't know (the catalog marks +4 as a number). Not thread-safe; call it once.
    std::unordered_map<const Node*, std::vector<FormRef>> CoedGlobalRefs();
    // The record types a FormID field may hold where that is known (the table set, add-sub and add-item check
    // against); null when any type is taken.
    static const std::vector<std::string>* FieldFormTypes(const std::string& recordType, const Sig& sig, const std::string& path);
    // The same for a value of one subrecord given its bytes: a condition's (CTDA) parameters take the types its
    // function names, its run-on reference a placed reference, a global comparison value a GLOB (the table set and
    // add-condition check against). `typed` is false when the bytes don't decide it (FieldFormTypes applies).
    static const std::vector<std::string>* FieldFormTypesIn(const std::string& recordType, const Sig& sig, const std::string& path,
                                                            const uint8_t* data, size_t size, std::vector<std::string>* storage,
                                                            bool* typed);
    // The record type of the form a stored FormID names: this plugin's own, or a master's read from the data folder
    // (SetDataFolder). 1 found, 0 no such record, -1 can't tell (no data folder, or a master's file can't be read).
    // Not thread safe (masters' files are opened on first use).
    int FormTypeOf(uint32_t stored, std::string* type);
    // A form as this plugin sees it (cycles.h): its own record, else the last master's that holds it. Its type, editor ID,
    // record flags, and for the record types of CycleKinds the FormIDs of its cycle field (LVLO.reference of a leveled
    // list, TPLT, WNAM, a location's PNAM, NNAM), as this plugin stores them (entries whose owner this plugin can't name
    // are left out). 1 found, 0 none, -1 can't tell. Not thread safe. mastersOnly: skip this plugin's own record (the
    // form as it stands without it: 0 when only this plugin has it).
    struct SeenList {
        std::string type, editorId;
        uint32_t flags = 0;
        bool own = false;  // this plugin's record (its own or its override)
        std::vector<uint32_t> entries;
        std::vector<uint16_t> counts;  // leveled lists: each entry's count, parallel to entries
        uint8_t chanceNone = 0, listFlags = 0;  // leveled lists: LVLD, LVLF
        uint16_t useParent = 0;                 // worlds: PNAM
        uint32_t chanceGlobal = 0;              // leveled lists: LVLG, as this plugin stores it (0: none)
        std::string plugin;                     // a load order graph: the plugin whose copy this is
    };
    int SeenListOf(uint32_t stored, SeenList* out, bool mastersOnly = false);
    // A record's editor ID (empty: none).
    static std::string EditorIdOfRecord(const Node& record);
    // A master's facts, read from its file in `dir`: in the masters group (.esm, .esl or the ESM flag), and its own
    // masters. False, with a reason, when the file can't be read.
    bool MasterFactsOf(const std::string& name, const std::wstring& dir, bool* masterGroup, std::vector<std::string>* masters,
                       std::string* why);
    float version() const { return version_; }
    bool localized() const { return localized_; }

    // --- read-only lookups for the persistence reasons (persistence.h) ---
    const Document& document() const { return *doc_; }
    const EditData& editData() const { return *data_; }
    const std::wstring& dataFolder() const { return dataDir_; }
    std::string FormKeyOf(uint32_t stored);   // Owner.esm:XXXXXX
    // A master's file in the data folder (index in this plugin's master list), opened once; null when there is no
    // data folder or it can't be read. Not thread safe.
    Document* MasterFile(uint32_t index);
    // A form's copy as this plugin sees it: its own record, else the last master's that holds it. 1 found, 0 none,
    // -1 not found and a master's file could not be read. Not thread safe.
    struct Located {
        const Document* doc = nullptr;
        std::vector<std::string> masters;  // that file's master list
        Path path;
        bool own = false;
    };
    int Locate(uint32_t stored, Located* out);
    // A FormID as document d stores it (its master list dm) -> as this plugin stores it, and back; UINT32_MAX when
    // the owner can't be named.
    uint32_t StoredFrom(const Document& d, const std::vector<std::string>& dm, uint32_t v);
    uint32_t StoredIn(const Document& d, const std::vector<std::string>& dm, uint32_t stored);
    // Whether a world's grid has land: the world's own, or its parent's when the world's PNAM has Use Land Data (the
    // edit rule unknown_area's lookup). 1 yes, 0 no, -1 can't tell (a master's file not read). *landWorld: the world
    // whose land counts. Not thread safe.
    int GridLand(uint32_t world, int32_t gx, int32_t gy, uint32_t* landWorld);

    // Where add-sub with no "after" / "before" would put a new `sig` in a record of type `rt` whose subrecords have
    // the signatures `sigs` (in order): its index, or SIZE_MAX with *why (the refusal's code: message). For the
    // placement proof; the document is not touched.
    size_t PlacementOf(const std::string& rt, const std::vector<Sig>& sigs, const Sig& sig, std::string* why);
    // Subrecords of a record of type `rt` that are written only inside an item running to an end marker (a quest
    // alias's fields, a perk entry point's) and stand outside every such item here: their indexes. For check.
    // Thread safe.
    std::vector<size_t> MembersOutsideItems(const std::string& rt, const std::vector<SubView>& subs) const;
    // First subrecords of items that run to an end marker (a quest alias, a perk entry) whose end marker never comes:
    // another such item opens first, or the record ends. Their indexes. For check. Thread safe.
    std::vector<size_t> UnclosedItems(const std::string& rt, const std::vector<SubView>& subs) const;

private:
    struct Impl;
    friend struct Impl;
    friend std::vector<std::string> MastersOfDocument(const Document& d);
    friend std::vector<InjectedRecord> InjectedRecordsOf(const Document& d, const std::string& target, const MapDocument& m);
public:
    // A record's identity that does not depend on the plugin's master list: its owner file (lower case) and object ID.
    using Identity = std::pair<std::string, uint32_t>;

private:
    // What the session's ops did that the tree alone does not say, kept with each undo step. By identity, so ops that
    // rewrite stored FormIDs by the master list (add-master, remove-master, sort-masters, clean-masters, ...) need
    // nothing of their own.
    struct SessionFacts {
        // Records renumbered in this session (change-formid, renumber, compact-light, apply-map): identity now ->
        // identity in the input. The position rules find a reference's input copy through it.
        std::map<Identity, Identity> inputIds;
        // CELL overrides a re-home copied (not the user): the only ones a later re-home may remove again.
        std::set<Identity> rehomeCopies;
    };
    std::vector<std::string> inputMasters_;  // the input's master list (stored FormIDs of the input tree)
    struct Snapshot {
        NodePtr root;
        StringsState strings;
        SessionFacts facts;
        std::shared_ptr<JournalCapture> cap;  // the op this step undoes (the journal record of it)
        std::map<uint32_t, std::map<std::string, size_t>> crashAllowed;  // what the save accepted of crash-rule findings (crashAllowed_)
        std::map<uint32_t, std::set<std::string>> countsInherited, countsForced;  // what an op noted of the counts (countsInherited_, countsForced_)
        std::set<uint32_t> wideWarned;                                           // the records an op warned about (wideWarned_)
    };
    SessionFacts facts_;
    void RecordRenumbering(const MapApplied& m);
    Document* doc_;
    const EditData* data_;
    NodePtr original_;
    // The tree the session opened with, never moved: what the counts of a record are compared with. The FormIDs a record had at open
    // (facts_.inputIds, inputMasters_) are relative to it, and so are the snapshots of undo and redo; original_ moves with a save.
    NodePtr countBase_;
    std::vector<Snapshot> undo_, redo_;
    // What the journal has not written yet, in the order it happened: the ops applied, and the undos and redos of ops that
    // were journaled already (an op undone before any save never reaches the journal).
    std::vector<std::shared_ptr<JournalCapture>> pending_;
    bool restoreVouched_ = false;  // a restore whose result matched its plan's SHA-256 (never by force alone): the crash check stands aside
    bool restoreWhole_ = false;  // a restore op put back a state it vouched for (its result SHA-256): the count guard stands aside
    bool otherOps_ = false;      // an op other than restore was applied
    StringsState strings_, savedStrings_;  // the edited plugin's tables, by language (loaded when an op needs them)
    // Read once: lstring subrecords of the input that are not a 4-byte ID under the flag (text written inline).
    bool damageScanned_ = false;
    std::vector<std::string> inlineDamage_;
    // Count disagreements a record already had when it came into this session (a copy of a record that held them, a
    // record whose FormID an op changed), by FormID: not judged as the session's own (counts.h, CheckCounts).
    std::map<uint32_t, std::set<std::string>> countsInherited_;
    // What `force` wrote (by FormID): never handed on as inherited.
    std::map<uint32_t, std::set<std::string>> countsForced_;
    // Crash-rule findings (crash_rules.h) the save accepts, by the FormID a record holds and the finding's key: what the record
    // came in with and the values force wrote for it; moved with the record by the ops that change FormIDs.
    std::map<uint32_t, std::map<std::string, size_t>> crashAllowed_;
    std::set<uint32_t> wideWarned_;  // records (by FormID) an op warned about holding a list over its count's limit
    NodePtr indexedRoot_;  // the tree index_ was made from
    LstringIndex index_;
    bool languagesScanned_ = false;
    std::vector<std::string> languagesFound_;  // languages with any table of this plugin
    std::vector<std::string> masters_;
    float version_ = 0;
    bool localized_ = false;
    std::wstring dataDir_;
    std::vector<std::wstring> overlayDirs_;
    // The portal index of the navmesh geometry ops (ops_navgeom.inc): masters opened once, navmeshes read once.
    struct NavCache;
    std::shared_ptr<NavCache> navCache_;
    std::wstring loadOrderPath_;
    std::map<std::string, int> loadRank_;  // lower-case name -> position in the load order
    std::map<std::wstring, std::unique_ptr<Document>> sources_;  // plugins copied from
    // duplicate's naming: the editor IDs of a file of the data folder (ASCII-folded -> as stored), by its path (read once).
    std::map<std::wstring, std::unordered_map<std::string, std::string>> fileEdids_;
    std::map<std::string, std::unique_ptr<StringTables>> sourceStrings_;  // their text, by plugin name + language
    // The plugin's own IDs that broken references name, for the tree they were found in (add-record skips them).
    NodePtr danglingRoot_;
    std::set<uint32_t> dangling_;
    void LoadHeaderFacts();
};

// The master names in a plugin's header (UTF-8), in order.
std::vector<std::string> MastersOfDocument(const Document& d);

// Records of `d` injected into `target` (one of its masters): they carry target's index at an ID that is none of
// the target's records in the map (no old ID). An ID that is only a new ID counts as injected too, unless the record
// has the type and editor ID of the map's record at that ID (then `d` was made for a compacted copy: not an
// injection) or `d` is a copy the map lists as already updated (by CRC32). Object ID, type, editor ID. Empty when
// target is not a master of d.
std::vector<InjectedRecord> InjectedRecordsOf(const Document& d, const std::string& target, const MapDocument& m);

// Whether Save could write `path`: not into a Skyrim Special Edition\Data folder, not over an existing file unless
// overwrite, not over any of `inputs` (by file ID, so hard links count), and its folder exists or can be made (the
// nearest existing ancestor is a folder). Writes nothing.
bool CanWriteOutput(const std::wstring& path, bool overwrite, const std::vector<std::wstring>& inputs, std::string* why);

// The save guard every file written goes through (plugins, string tables, map documents, reports): true when a file
// at `path` would lie in the game's folder itself (beside SkyrimSE.exe), in a game Data folder (the Data beside
// SkyrimSE.exe and below it, or any Skyrim Special Edition\Data), past junctions and \\?\ forms.
bool InGameFolder(const std::wstring& path);
extern const char* const kGameFolderRefusal;  // "never writes into the game's folder ... or a game Data folder"

// Corpus self-check of one plugin, read-only.
struct SelfCheck {
    std::string refused;
    uint64_t records = 0, subs = 0, leaves = 0, undecoded = 0;
    // The tracer against the decoder.
    uint64_t traceDiffers = 0, leafOutOfRange = 0, leafPathWrong = 0;
    std::string firstProblem;
    // Encoding what decode shows, per leaf type.
    struct Enc {
        uint64_t total = 0, identical = 0, sameDisplay = 0, differs = 0, refused = 0;
        std::string example;
    };
    std::map<std::string, Enc> encode;
    // Group placement, against the rules the writer uses for new records.
    uint64_t topOutOfOrder = 0, cellsChecked = 0, cellGroupWrong = 0, childGroupWrong = 0, orphanGroups = 0;
    std::string firstPlacement;
    // A localized plugin's text, against its english tables: lstring subrecords
    // that are not a 4-byte ID (text written inline, a wrong size), IDs missing
    // from their own table, and of those the ones whose bytes read as text.
    bool localized = false;
    uint64_t lstrings = 0, lstringWrongSize = 0, lstringDangling = 0, lstringLooksText = 0;
    std::string firstLstring;
    std::string tableProblem;  // missing tables, damaged tables, IDs listed twice with different text
};
SelfCheck RunSelfCheck(const std::wstring& path, const PatternCatalog& catalog);

// What is damaged in a plugin's header (TES4), one line each; empty when it is sound. Sound: one HEDR of 12 bytes,
// first; each MAST a non-empty NUL-terminated name followed by an 8-byte DATA, no name twice (case does not count)
// and not the plugin's own; DATA only after a MAST; at most one CNAM and one SNAM, each NUL-terminated. Every op
// refuses a damaged header (bad_header): what the game makes of it is not known, and the ops that rewrite the
// header can't keep it straight. leRepairs: leave out what upgrade-le repairs as the Creation Kit's conversion does
// (a MAST without DATA, a DATA not of 8 bytes, a second DATA after a master's, CNAM / SNAM without NUL).
std::vector<std::string> HeaderDamageOf(const Document& doc, bool leRepairs = false);

// The names of all ops the editor accepts (the one list: apply, the flag form and the help all follow it).
const std::vector<std::string>& EditOpNames();

const char* OpHelp();

// One result as JSON.
std::string ResultJson(const OpResult& r);

}  // namespace skqe::edit
