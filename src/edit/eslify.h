// ESLification, plan and verify (skqeedit eslify): what a renumbering of one plugin (the target) has to touch in
// every plugin that depends on it, and the check that a compacted set of plugins did exactly that.
//
// Read only: nothing here writes a plugin. The numbering itself is compact-light's (ops.cpp); this file takes its map.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "edit/eslmap.h"
#include "edit/formid_map.h"
#include "pattern_engine.h"
#include "pattern_value.h"
#include "plugin.h"

namespace skqe::edit {

// Size, CRC32 and SHA-256 of a file, read once.
struct FileStamp {
    uint64_t size = 0;
    std::string crc32;   // 8 upper-case hex digits
    std::string sha256;  // 64 upper-case hex digits
};
bool StampFile(const std::wstring& path, FileStamp* out);

// A path in the \?\ form (absolute, normalised), so that names past 260 characters read, write and list. Idempotent.
std::filesystem::path LongPathOf(const std::filesystem::path& p);

// One record a renumbering touches in one plugin.
struct RecordVisit {
    uint32_t formId = 0;  // as stored in that plugin (high byte = its master index)
    bool isOverride = false;  // the record is one of the target's (its FormID is renumbered)
    int refs = 0;             // FormID fields the decoder found pointing at a renumbered record
    int raw = 0;              // old FormIDs in the bytes of subrecords the decoder could not decode (a safety net)
};

// What the renumbering does to one plugin (the target itself counts, as its own first dependent).
struct DependentAnalysis {
    std::string plugin;
    int masterIndex = -1;  // of the target in this plugin's master list (the target: its own index)
    float hedr = 0;
    std::vector<RecordVisit> visit;
    int overrides = 0;       // visited records that are overrides of renumbered records
    int expected = 0;        // refs + overrides
    int rawOnly = 0;         // visited only because of the raw-byte safety net
    int lookalikes = 0;      // records whose only old-FormID-looking bytes sit in decoded non-FormID data (not visited)
    int lowWrites = 0;       // new IDs below 0x800 this plugin would receive
    std::vector<std::string> injected;  // "TYPE XXXXXX" of records it defines under the target's index that the target does not have
    int injectedCount = 0;
    int missingRefs = 0;     // references into the target that no record answers (CRITICAL)
    int missingFromCatalogNew = 0;  // of those, the ones naming a new ID of the target's catalog map (made for the compacted copy)
    std::vector<std::string> missingExamples;
};

// `oldToNew`: the map's moved object IDs. `masterOwn`: the target's own object IDs (to find references no record
// answers and records injected under its index); null for the target itself. `catalogNew`: the new IDs of the
// target's catalog map (null: none). A plugin with HEDR below 1.71 reads every object ID below 0x800 as Skyrim.esm's
// whatever master index it carries: such values are neither the target's records, nor injected, nor missing.
bool AnalyseDependent(const std::wstring& path, const std::string& name, const std::string& target,
                      const std::unordered_map<uint32_t, uint32_t>& oldToNew, const PatternCatalog& catalog, bool self,
                      const std::unordered_set<uint32_t>* masterOwn, DependentAnalysis* out, std::string* error,
                      const std::unordered_set<uint32_t>* catalogNew = nullptr);

// The target's own object IDs (records whose index is its own), for AnalyseDependent. Also: how many records name a
// master index above its master list (0 = sound).
bool OwnIdsOf(const std::wstring& path, const PatternCatalog& catalog, std::unordered_set<uint32_t>* own, size_t* badMasterIndex,
              std::string* error);

// The master names (UTF-8) from the TES4 header record alone, for a plugin whose records don't read: the plan must
// still know whether it depends on the target. False, with the reason, when the header itself does not read.
bool ReadTes4Masters(const std::wstring& path, std::vector<std::string>* masters, std::string* error);

// The plan as a JSON-shaped value is `plan` (see the tool); verify reads these members of it:
//   data, eligible, order_free_lists (field signatures whose list values may be compared as sets; none by default),
//   known_lookalikes ("Plugin|FORMID|SIG@offset": old-looking bytes in an undecoded subrecord the plan accepts as
//   not FormIDs; none by default), target{plugin,own_index,esl_flag,next_object_id,records[[form,override,refs,raw]]},
//   dependents[{plugin,active,status,master_index,records}], stamps[{plugin,path,size,crc32,sha256}] (`path`: the file read, in the
//   overlay folder or Data; a plan without it read Data), `overlay` (the folder a plan was made over); `map` is the plan's
//   map document. Every plugin the plan stamped is accounted for: the target and the `update` dependents are compared
//   record by record, the `no_change` and `anomalous` ones, when present in the folder, must be byte-identical to the
//   original; any other plugin in the folder fails; a Strings file in the folder must equal Data's.
struct VerifyReport {
    std::vector<std::string> lines;  // "ok    ...", "WARN  ...", "FAIL  ...", "note  ..."
    int fails = 0, warns = 0;
};
VerifyReport VerifyCompacted(const Value& plan, const MapDocument& map, const std::wstring& compactedDir, const PatternCatalog& catalog);

// What phase 3 (and verify) calls before anything is trusted: the plan still describes Data. Checks, each a line of
// *problems when it differs: the stamp (size, CRC32, SHA-256) of every plugin the plan read, the digest of the plugin
// listing of Data (a plugin added, removed or touched since: it may name the target as a master), the plan's own map
// files and listing, plugins.txt, patterns.json and the exe. True when there is no problem.
// A plugin of Data touched without its bytes changing (a redeploy) is not a problem: only a plugin added or removed, a
// stamped plugin whose bytes changed, or an unstamped one that now names the target as a master is. Such touches go to
// *notes (when given). plan.json is stamped too (plan.sha256 beside it): a hand-edited plan is refused.
bool PlanCheck(const Value& plan, const std::wstring& planDir, const std::wstring& exePath, const std::wstring& patternsPath,
               std::vector<std::string>* problems, std::vector<std::string>* notes = nullptr);

// The plugin files of a folder as text, one "name|size|mtime" line each (sorted by lower-case name), and the SHA-256
// of that text.
bool DataListing(const std::wstring& data, std::string* text, std::string* sha256);

// The same for a plan made with an overlay folder: the union of the plugins of both; a plugin that is in the overlay is
// listed from there, its line ending "|overlay". An empty or missing overlay folder lists Data alone.
bool DataListing(const std::wstring& data, const std::wstring& overlay, std::string* text, std::string* sha256);

// Where a plugin is read from: `<overlay>\<name>` when the overlay folder (may be empty) has it, else `<data>\<name>`.
std::wstring PluginPathIn(const std::wstring& data, const std::wstring& overlay, const std::string& name);

// ---- check-headers (eslify_headers.inc) --------------------------------------------------------------------------
// A plugin with HEDR below 1.709 reads every object ID below 0x800 as a Skyrim.esm form, whatever index it carries.
// One FormID value of such a plugin that carries an index other than Skyrim.esm's.
struct HeaderValue {
    uint32_t recordForm = 0;  // the record holding it, as stored
    std::string recordType;
    std::string fieldPath;    // "(record FormID)" for the record's own FormID
    uint32_t value = 0;       // as stored
    std::string named;        // the plugin the index names (a master, or the plugin itself), as Data spells it when present
    bool namedPresent = false;  // the named plugin is in Data
    float namedHedr = 0;
    enum Status { Broken, Nothing, AsSkyrim } status = Nothing;
    std::string skyrimType, skyrimEdid;  // AsSkyrim: the Skyrim.esm record it reads as
};
struct HeaderPlugin {
    std::string name;
    float hedr = 0;
    std::vector<HeaderValue> values;
};
struct HeaderReport {
    std::vector<HeaderPlugin> plugins;  // only those holding such values, by lower-case name
    size_t read = 0;                    // plugins read
    size_t older = 0;                   // of them with HEDR below 1.709
    std::vector<std::string> problems;  // plugins that did not read
};
// `data`: the folder. `only`: lower-case file names to check (null: every plugin file of the folder). Skyrim.esm and
// the named plugins are read from `data`. False (with *error) only when the folder cannot be listed.
bool CheckHeaders(const std::wstring& data, const std::unordered_set<std::string>* only, const PatternCatalog& catalog, HeaderReport* out,
                  std::string* error);

// ---- the catalog (eslify scan, eslify patch; eslify_catalog.inc) ---------------------------------------------------
// One compaction map of the catalog: <folder>\ESLification\<plugin>_FormIDMap.txt, in the out folder or in Data (out wins for a plugin).
struct CatalogMap {
    std::string plugin;      // as the map names it (!PLUGIN)
    std::wstring textPath;
    std::wstring jsonPath;   // <plugin>.json beside it, when there is one (checked against the text when used)
    bool fromOut = false;
    EslMap text;
    std::unordered_map<uint32_t, uint32_t> oldToNew;  // the rows that change (object IDs)
};
// Every compaction map of <data>\ESLification and <out>\ESLification (out empty: Data's only), sorted by plugin name; only
// `onlyPlugin`'s when it is not empty. A map that does not read is named in *problems and left out.
std::vector<CatalogMap> ListCatalogMaps(const std::wstring& data, const std::wstring& out, const std::string& onlyPlugin, std::vector<std::string>* problems);

struct CatalogFit {
    // Fits: the plugin the game loads is the one the map describes. NotInData: no copy in Data or the out folder. Uncompacted: the copy
    // is the original (every moved old ID is its record). Partly: some moved old IDs are its records and some are not (a plugin renumbered
    // by hand or by another tool). DoesNotFit: the map names records it does not hold. Overridden: the out folder's copy fits, but Data
    // holds another one that wins in the game and does not (the out copy is not deployed, or was overridden). Replaced: the copy is not the
    // file that was eslified (size / CRC32 of the map document differ) and its records at the new IDs differ in type or EDID.
    enum State { Fits, NotInData, Uncompacted, DoesNotFit, Unreadable, Partly, Overridden, Replaced } state = NotInData;
    std::string reason;                          // for a state other than Fits
    std::string note;                            // for Fits: a thing worth saying (the copies differ, or the file is another build of the same compaction)
    std::wstring compactedPath;                  // the plugin as the game loads it: Data's copy, else the out folder's
    std::unordered_set<uint32_t> own;            // its own object IDs
    std::unordered_set<uint32_t> targetIds;      // own + the old IDs: what AnalyseDependent reads as the target's records
    std::unordered_set<uint32_t> newIds;         // the new IDs of the map
    std::unordered_map<uint32_t, std::string> types;  // own object ID -> record type
};
// Does the map describe the plugin the out folder / Data holds? Fits: no moved old ID is an own record (an ID that is also some row's new
// ID, a chain, is one), and every moved new ID is.
CatalogFit CheckCatalogMap(const CatalogMap& m, const std::wstring& data, const std::wstring& out, const PatternCatalog& catalog);

// The map as a document apply-map reads and the outside-files pass uses: the JSON document beside the text map when it holds the same
// renumbering, else the text map with the types of the compacted plugin's records and a row for every own record that did not move (so
// a patch's override of an unchanged record is not read as an injection). *source says which.
bool CatalogDocument(const CatalogMap& m, const CatalogFit& fit, MapDocument* doc, std::string* source, std::string* error);

// An 8-digit hex hash of what identifies a record that has no editor ID, as the plugin holds it now: for a placed reference (REFR, ACHR, ...)
// its base object (NAME) and position (DATA), for a navmesh the start of its NVNM (version, parent worldspace and cell), for any other type
// the sequence of its subrecord signatures and sizes. `eslify run` stores it in the map document; the catalog check compares it.
std::string RecordIdentityHash(const Plugin& plugin, const Record& record);

// SHA-256 of a file (upper-case hex).
bool FileSha256(const std::wstring& path, std::string* out);

// A JSON text with one line for each member of the top level and each element of a list one level down; the rest
// compact. For plan.json: readable, still plain JSON.
std::string PrettyJson(const Value& v);

}  // namespace skqe::edit
