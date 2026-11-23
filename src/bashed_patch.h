// A bashed patch, predicted from the load order and the bash tags each plugin carries, and compared with a real one. Read only: nothing is
// written to a plugin or a Data folder (the comparison writes CSV files into a folder the caller names).
//
// The predictor follows what the importers of a bashed patch do (data/bash_tags.csv holds the tags' fields; the reference describes the
// behaviour): for every source plugin of an importer and every record it overrides, the fields its tags carry that differ from ANY master's own
// copy of the record are the plugin's contribution; a later source in load order replaces an earlier one's value of the same field; the
// patch record is the winning copy of the load order with those values set. Lists (inventory, perks, factions, relations, outfits, race
// spells) are merged as add / remove / change deltas applied in load order; the spell and AI package lists of actors are merged by position;
// leveled lists (Delev, Relev) are not predicted. A FormID into a plugin that is not loaded skips the record for the importer.
//
//   Config cfg; cfg.data = L"...\\Data"; cfg.loadOrder = {...}; cfg.tags["some.esp"] = {"Names", "Stats"};   // or LoadConfigJson
//   Predictor p(catalog, table, cfg);
//   p.Run({}, &err);                       // reads the source plugins, then finds each touched record's winner
//   for (auto& [key, rec] : p.records()) for (auto& f : rec.fields) ...   // the fields the patch should change, with their source plugin
//
// ComparePatch reads a real bashed patch and writes the record-by-record, field-by-field comparison (slots.csv, records.csv).
#pragma once

#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "bash_tags.h"
#include "pattern_engine.h"
#include "record_diff.h"

namespace skqe::bashpatch {

// The importers (patchers) of a bashed patch, by the name used here: "Actors", "Actors.AIPackages", "Actors.Factions", "Actors.Perks",
// "Actors.Spells", "Cells", "EffectStats", "EnchantmentStats", "Enchantments", "Graphics", "Inventory", "Keywords", "Names", "ObjectBounds",
// "Outfits", "Races", "Races.Spells", "Relations", "Sounds", "SpellStats", "Text", "Stats", "Destructible", "LeveledLists".
const std::vector<std::string>& ImporterNames();
// The importer a tag belongs to ("" for a tag that imports nothing).
std::string ImporterOfTag(const std::string& tag);

struct Config {
    std::wstring data;                                          // the Data folder the plugins are read from
    std::vector<std::string> loadOrder;                         // the active plugins' file names, earlier first, the patch itself not included
    std::vector<std::string> allOrder;                          // every plugin the load order file lists, active or not (the order sources are read in; empty: loadOrder)
    std::map<std::string, std::set<std::string>> tags;          // plugin file name (any case) -> the bash tags applied to it
    std::set<std::string> importers;                            // the importers that ran (empty: every one that has a source)
    std::map<std::string, std::vector<std::string>> sources;    // per importer: its source plugins (absent: every plugin carrying one of its tags)
    std::set<std::string> excluded;                             // plugins never read (load errors, missing masters), any case
    bool winnerOnly = false;        // variant: default rules compare with the winning copy of the source's masters only
    bool mergers315 = true;         // the list mergers (inventory, perks, relations, outfits) as Wrye Bash 315 does them (by entry key); false: the later version (by entry count)
    bool carryCompression = true;   // the record flags tags carry the compression bit with the other bits (false: the winner's bit is kept)
    unsigned threads = 0;           // 0: one per core, at most 16 (the search for each record's winning copy)
};

// {"loadOrder": [...], "allOrder": [...], "tags": {"plugin": ["Tag", ...]}, "importers": {"Actors": {"sources": [...]}, "Graphics": {}}, "excluded": [...],
// "winnerOnly": false, "carryCompression": true, "mergers315": true}. "data" is not read from the file.
bool LoadConfigJson(const std::string& text, Config* cfg, std::string* error);

// One field of a record the patch should change.
struct FieldPrediction {
    std::string importer, tag, field;   // for a list: tag is the tags whose deltas apply, joined by '+'
    int bit = 0;
    bashtags::Mode mode = bashtags::Mode::Default;
    bool list = false;
    std::string source;                 // the plugin whose value ends up there; for a list every contributing source, in order, joined by ';'
    std::vector<Value> winner, value;   // the winning copy's values of the field and the predicted ones (a list: its entries in order)
    bool incompleteSource = false;      // a source of the value has a master that could not be read: the copies it was compared with may be incomplete
};

struct RecordPrediction {
    std::string key, type;     // "owner.esm:xxxxxx" (lower case)
    std::string winnerPlugin;  // the last plugin of the load order holding the record
    std::vector<FieldPrediction> fields;  // only fields whose predicted value differs from the winning copy's
};

// Wrye Bash does not write some fields of a record it writes: the water height (XCLW) of an interior cell. True when a patch record
// built from `record` (a copy of the type's decoded record) has no such field, whatever the source says.
bool PatchOmitsField(const std::string& type, const std::string& field, const recdiff::SigMap& record);

// Fills cfg->loadOrder and cfg->allOrder the way the game orders plugins (the five base masters, Skyrim.ccc beside the Data folder, then the
// plugins.txt lines, masters first: skqe::LoadOrder); allOrder also lists the inactive lines of plugins.txt, each after the plugin that precedes
// it in the file. cfg->data must be set. False with *error when plugins.txt cannot be read.
bool LoadOrderFromFiles(const std::wstring& pluginsTxt, Config* cfg, std::string* error);

// Whether cfg.loadOrder is a game order: allOrder (when given) lists it as a subsequence and no base master comes after another plugin; with a
// Data folder holding Skyrim.esm the order must start with it. Run refuses an order that fails this.
bool ValidateOrder(const Config& cfg, std::string* error);

struct Stats {
    size_t sourcePlugins = 0, recordsScanned = 0, recordsWithContribution = 0, skippedUnreadable = 0;
    size_t pluginsOpened = 0;
    double seconds = 0;
};

class Predictor {
public:
    Predictor(const PatternCatalog& catalog, const bashtags::Table& table, Config cfg);
    ~Predictor();
    // Reads the sources and finds the winner of every touched record and of `extraKeys` (record keys the caller also wants a winner for).
    bool Run(const std::set<std::string>& extraKeys, std::string* error);
    const std::map<std::string, RecordPrediction>& records() const;
    // The winning copy of a record Run knew about (touched or in extraKeys). False when no loaded plugin has it.
    bool Winner(const std::string& key, std::string* plugin, recdiff::SigMap* copy) const;
    const Stats& stats() const;
    const std::vector<std::string>& messages() const;  // plugins that could not be read, masters not found ...
    const Config& config() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

struct CompareResult {
    std::string error;
    size_t patchRecords = 0, predictedRecords = 0, both = 0, onlyPatch = 0, onlyPredicted = 0, patchNewRecords = 0;
    std::vector<std::string> messages;
};

// Reads the patch, runs the predictor (also for the patch's records) and writes `outDir`\slots.csv (one row per record and field where the
// prediction or the patch differs from the winning copy) and records.csv (one row per record).
bool ComparePatch(const PatternCatalog& catalog, const bashtags::Table& table, const Config& cfg, const std::wstring& patchPath, const std::wstring& outDir,
                  CompareResult* result);

}  // namespace skqe::bashpatch
