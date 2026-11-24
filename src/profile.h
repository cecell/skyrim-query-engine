// A mod profile: what a plugin does, read from its records (read only; nothing is written to a plugin or a Data folder).
//
//   1. New records and references: how many records are new (not an override of a master's), of which types, how many of
//      them are placed references (REFR, ACHR, PGRE, ...) and in which cells and worlds.
//   2. New against override, per record type.
//   3. The record type histogram, and whether one type holds more than 50, 75 or 90 percent of the records.
//   4. For each overridden type, which fields the overrides change against the copy they override (the winning copy
//      among the plugin's own masters, found through the plugin's master list), the commonest sets of changed fields
//      ("signatures"), and whether one signature, or a few fields, covers 75 / 90 percent of them ("focused").
//
// Also: the masters and their kind (Bethesda, Creation Club, mod), identical-to-master (ITM) and deleted records, which
// mods' records the plugin overrides ("patch-like": records of two or more non-Bethesda masters), the bash tags
// (bash_tags.h) with their evidence, and a rule-based category (profile_category in profile.cpp).
//
// The bash tag engine as a library call (linked by skqe and skqeedit): load the tag table once
// (bashtags::Table::LoadData reads data/bash_tags.csv by the lookup rules of patterns.json), then
//   Options o; o.dataDirs = {Data}; o.tags = &table; o.loadOrder = LoadOrder(...);   // skqe::LoadOrder (db_build.h) for the game's order;
//   // without it the masters' own list order picks the copy a plugin overrides. o.evidencePerTag = N for evidence; o.itm stays false.
//   Profiler prof(catalog, o); Profile p; prof.Run(pluginPath, &p, &err);
//   p.tags: the tags in the order they first fired, each with its record count and evidence (record, field, old -> new).
// Masters are found by path (own folder, then dataDirs); two different files of one name are reported by
// TakeAmbiguous() and Profile::masters[].note, never swapped. BashTagsCsvRow writes the BashTags.csv layout.
//
// Masters are looked for in the plugin's own folder first, then in the data folders given (the game's Data). A master
// found in two places as two different files is ambiguous: the first is used, and the ambiguity is reported.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <functional>
#include <string>
#include <vector>

#include "bash_tags.h"
#include "master_cache.h"
#include "pattern_engine.h"

namespace skqe::profile {

enum class MasterKind { Bethesda, CreationClub, Mod };
const char* KindName(MasterKind k);

struct Options {
    std::vector<std::wstring> dataDirs;  // masters are looked for here after the plugin's own folder
    std::wstring cccPath;                // Skyrim.ccc: the Creation Club plugin names (empty: guess from the name)
    const bashtags::Table* tags = nullptr;  // null: no bash tags
    bool itm = false;                    // count identical-to-master overrides: loads every master a second time, and uses the ITM check's
                                         // process-wide masters folder (SetItmMastersFolder), so not for several threads at once
    std::wstring itmMastersFolder;       // ITM looks for masters here instead of next to the plugin (empty: next to it)
    // The game's load order (file names, earlier first). The copy a plugin overrides is the last one in this order among its
    // masters (master lists are not always in load order); a master not named here counts as loading first. Empty: the master list's order.
    std::vector<std::string> loadOrder;
    bool baseDefining = false;           // compare with the owner master's own copy instead of the winning copy among the masters
    size_t evidencePerTag = 5;
    // The masters' plugins (opened once, immutable, shared by every Profiler given the same cache; see master_cache.h). Null: the Profiler
    // keeps a cache of its own, bounded by masterCacheBytes. RunProfiles makes one shared cache for all its threads when this is null.
    std::shared_ptr<MasterCache> masterCache;
    uint64_t masterCacheBytes = 3ull << 30;
    uint64_t maxPendingBytes = 1536ull << 20;  // RunProfiles: estimated bytes (EstimateBytes) of finished profiles held while an earlier file is still running
    // Tests only (empty in real runs): RunProfiles calls testBeforeFile(i) in the worker that took input i, before it profiles it, and testOnWait()
    // (under its lock: keep it short) each time a worker waits because the bound on finished profiles is reached.
    std::function<void(size_t)> testBeforeFile;
    std::function<void()> testOnWait;
    bool includeBethesda = false;        // scan the Bethesda plugins too (src/plugin_skip.h): off, they are skipped as subjects; a Bashed Patch is never scanned
    size_t maxSignaturesPerType = 30;    // listed per type; the rest become one "(others)" row
    size_t maxCells = 1000;              // cells listed per plugin
    uint32_t focusMinOverrides = 3;      // a type with fewer changed overrides is never "focused"
    uint32_t focusMaxFields = 3;         // "a small set of fields": at most this many different fields
};

struct MasterRow {
    std::string name;
    MasterKind kind = MasterKind::Mod;
    bool found = false;
    std::wstring path;
    uint64_t overridden = 0;  // records of this master (as owner) the plugin overrides
    std::string note;         // ambiguity
};

struct SigRow {
    std::string signature;  // changed fields joined by "|", or "(identical)" / "(others)"
    uint32_t count = 0;
    uint32_t fields = 0;
    double share = 0;       // of the type's resolved overrides
    std::string tags;       // bash tags the records of this signature fire (joined by ;)
    std::string uncovered;  // the changed fields no bash tag covers (joined by |)
    bool allUncovered = false;  // every changed field is uncovered
};

struct TypeRow {
    std::string type;
    uint32_t total = 0, added = 0, overrides = 0;
    uint32_t deleted = 0;        // deleted records (new or override)
    uint32_t resolved = 0;       // overrides compared with a master copy (not deleted, copy found)
    uint32_t unchanged = 0;      // overrides with no changed field (the plugin's own comparison)
    uint32_t changed = 0;        // overrides with at least one changed field: the signatures
    uint32_t withUncovered = 0, allUncovered = 0;  // changed overrides with a change no bash tag covers / only such changes
    uint32_t itm = 0;            // overrides identical to master by the ITM rules
    uint32_t injected = 0;       // overrides of a record that its owner master does not have (the plugin adds it under that master's index)
    uint32_t baseUnknown = 0;    // overrides whose copy to compare with may be in a missing or ambiguous master: not compared, not tagged
    uint32_t unresolved = 0;     // overrides whose owner master is missing, or a record that cannot be read
    std::vector<SigRow> sigs;    // changed overrides by signature, most common first
    std::string topSignature;
    double topShare = 0;
    uint32_t cover75Sigs = 0, cover75Fields = 0, cover90Sigs = 0, cover90Fields = 0;
    bool focused75 = false, focused90 = false;
};

struct TagEvidence {
    std::string record;  // "owner.esm:xxxxxx EDID [TYPE]"
    bashtags::Evidence ev;
};
struct TagRow {
    std::string tag;
    uint32_t records = 0;  // records that fire the tag
    uint32_t order = 0;    // when the tag first fired in the plugin (record order)
    // Where the tag comes from, set only on a plugin whose description has a {{BASH:...}} block (tagSource "description"): "description" (the author's
    // tag, or an old name renamed to it) or "detected (split from X)" (found by scanning the plugin for a successor of an old name Wrye Bash split).
    // Empty on a plugin whose tags are all computed.
    std::string source;
    std::vector<TagEvidence> evidence;
};

// An old tag name of a description that Wrye Bash split into several tags (Invent -> Invent.Add, Invent.Remove): the plugin is scanned for the
// successors that are SSE tags, and only what the scan finds is carried.
struct SplitRow {
    std::string from;
    std::vector<std::string> successors;  // the SSE successors that were looked for (not those the author wrote himself)
    std::vector<std::string> found;       // the ones the scan found, in `successors` order
    bool scanned = true;                  // false: no scan was possible (no bash tag table, or the plugin could not be read: see Profile::note)
};

struct UncoveredRow {
    std::string type, field;
    uint32_t records = 0;
    std::string example, oldValue, newValue;
};

struct CellRow {
    std::string cell, world, edid;
    bool newCell = false;
    uint32_t stored = 0;                   // the cell's FormID as the plugin stores it
    std::map<std::string, uint32_t> refs;  // new reference records by type
};

struct Profile {
    std::wstring path;
    std::string name;
    std::string error;  // the plugin could not be read
    uint64_t size = 0;
    bool esm = false, esl = false, localized = false;
    std::vector<MasterRow> masters;
    uint32_t mastersMissing = 0, mastersAmbiguous = 0;
    uint32_t records = 0, added = 0, overrides = 0, deleted = 0, unchanged = 0, itm = 0, unresolved = 0, injected = 0, baseUnknown = 0;
    uint32_t badOwnerIndex = 0;  // records whose FormID names a master the plugin does not list
    bool itmKnown = false;       // ITM counts could be computed (every master was found)
    std::vector<TypeRow> types;  // by record count, largest first
    // references
    uint32_t newRefs = 0, newRefCells = 0, newRefInteriorCells = 0, newRefWorlds = 0;
    std::map<std::string, uint32_t> newRefTypes;
    std::vector<CellRow> cells;  // cells holding new references, most first (capped)
    // histogram
    std::string topType;
    double topTypeShare = 0;
    bool dominant50 = false, dominant75 = false, dominant90 = false;
    // owners
    uint32_t ownerMods = 0;  // non-Bethesda masters whose records it overrides
    bool patchLike = false;
    std::vector<TagRow> tags;
    // Suggestions that are not tags: a ForceAdd tag is the user's choice.
    // Evidence only; never in BashTagsCsvRow and not counted in the tag percentages.
    std::vector<TagRow> possible;
    // Changes no bash tag covers (only computed with a tag table).
    uint32_t withUncovered = 0, allUncovered = 0;  // overrides with at least one uncovered change / only uncovered changes
    uint32_t changedOverrides = 0;                  // overrides with at least one change
    std::vector<UncoveredRow> uncovered;            // by type and field, most records first
    std::vector<std::string> unresolvedSamples;  // the first few overrides with no master copy: "owner.esm:xxxxxx [TYPE] why"
    uint32_t unknownText = 0;  // localized strings that could not be read (left out of the comparison)
    std::vector<std::string> focused75Types, focused90Types;
    std::string category, categoryRule;  // see Categorize
    bool analyzerCompat = false;         // the tags were computed by a table in analyzer compatibility mode (BashTagsCsvRow drops substring tags)
    double seconds = 0;
    // Not scanned (src/plugin_skip.h): "bethesda plugin", "bashed patch" or "tags in description". Only name, path and the fields
    // below are set; for "tags in description" `tags` holds the author's tags (tagSource "description").
    std::string skipReason;
    std::string tagSource;  // "description": the tags are the author's {{BASH:...}} block, not computed from the records
    std::string note;       // a remark: named like a Bashed Patch but scanned; unknown tag names of a description block
    // "tags in description" (src/plugin_skip.h): the old names of the block that Wrye Bash removed (Merge, ScriptContents: not carried forward), the
    // names it split into several tags (not carried forward; the plugin is scanned for their successors, `splits`), and the names renamed one to one.
    std::vector<std::string> deprecatedTags;
    std::vector<SplitRow> splits;
    std::vector<std::pair<std::string, std::string>> renamedTags;  // old, new
};

// What the description blocks of the plugins of a run held: counts of the deprecated, split and renamed names, and what the scans found for each
// split. Add one Profile at a time (skipped ones with tagSource "description" count; the others are ignored); Lines() is the text for the run summary.
struct DescriptionTagStats {
    struct Split {
        size_t plugins = 0, noneFound = 0, notScanned = 0;
        std::map<std::string, size_t> found;  // successor -> plugins where the scan found it
    };
    size_t described = 0, deprecatedPlugins = 0, splitPlugins = 0, renamedPlugins = 0;
    std::map<std::string, size_t> deprecated;  // name -> plugins
    std::map<std::string, Split> splits;       // old name -> what happened
    void Add(const Profile& p);
    std::vector<std::string> Lines() const;
};

// An estimate of the memory a Profile holds (its strings, tables and evidence): what RunProfiles counts against Options::maxPendingBytes.
size_t EstimateBytes(const Profile& p);

// The category scheme: first matching rule wins. Returns the category and the id of the rule.
void Categorize(const Profile& p, std::string* category, std::string* rule);
// The rules in order: id, category, text.
struct CategoryRule {
    const char* id;
    const char* category;
    const char* text;
};
const std::vector<CategoryRule>& CategoryRules();

// One Profiler per thread (a Profiler is not thread safe); the pattern catalog, a bashtags::Table and Options::masterCache may be shared.
class Profiler {
public:
    Profiler(const PatternCatalog& catalog, Options opt);
    ~Profiler();
    // False with *error when the plugin cannot be read (the profile then holds the error too).
    bool Run(const std::wstring& path, Profile* out, std::string* error);
    // Masters found as two different files since the last call, one line each.
    std::vector<std::string> TakeAmbiguous();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// BashTags.csv layout: header "Plugin","Bash Tags" and one row per plugin that has tags, CRLF line ends, tags in the order
// they first fired joined by ", ". The row is empty for a plugin with no tags.
std::string BashTagsCsvHeader();
std::string BashTagsCsvRow(const Profile& p);  // with Profile::analyzerCompat a tag that is a substring of an earlier tag is left out (the analyzer's writer rule)

// One JSON object for a profile.
Value ToJson(const Profile& p);

// The tables, written as plugins are added: plugins, types, signatures, masters, owners, tags, evidence, cells (CSV).
class TableWriter {
public:
    // The folder is created; `suffix` (a shard number) is put before ".csv".
    TableWriter(const std::wstring& dir, const std::string& suffix = "");
    ~TableWriter();
    bool ok() const;
    const std::string& error() const;
    void Add(const Profile& p, const Options& opt);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace skqe::profile
