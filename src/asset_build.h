// `skqe build-assets`: catalogues every asset file of a Skyrim SE install (the
// Data folder, mod staging folders, MO2 instances, and the files packed in
// their BSAs) into its own SQLite database, assets.db. Design: ASSETS_DDL.md.
//
// One `files` row per copy of a file; header facts per type in detail tables
// keyed by file_id; `in_data` / `is_winner` say which copy the game sees.
// Folders are walked and files read in parallel; one thread writes.
#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace skqe {

// True for Vortex's own bookkeeping files, which the asset walk skips (case-
// insensitive, bare file name): vortex.deployment.json, vortex.deployment.<x>.json,
// vortex.deployment*.json.<random>.tmp and __folder_managed_by_vortex.
bool IsVortexBookkeeping(const std::wstring& name);

struct AssetOptions {
    std::wstring out;            // the .db to write (replaced when the build succeeds)
    std::wstring data;           // the game's Data folder (always scanned)
    std::wstring staging;        // staging root: each immediate subfolder is one mod
    std::wstring mo2;            // MO2 instance folder (ModOrganizer.ini, mods, profiles, overwrite)
    std::wstring profile;        // MO2 profile name
    std::wstring loadOrderFile;  // plugins.txt; empty = MO2 profile's, else every plugin in Data
    std::vector<std::string> skip;  // default extras not to build (nif_textures, indexes)
    bool hash = false;           // SHA-256 of every file (packed: of its unpacked bytes)
    int threads = 0;             // 0 = one per logical core, minus the writer
    bool quiet = false;
    std::string stamp;           // the snapshot stamp of the file name (skqe_meta.build_stamp); empty when the file has no standard name
    // When set, every progress line ("[  1.23s] committed") is also appended here, quiet or not (the stats file's phases).
    std::vector<std::string>* phaseLog = nullptr;
};

// Returns 0 on success; prints progress to stderr unless quiet.
int BuildAssets(const AssetOptions& opt, std::string* error);

// What a sync did (or, with dryRun, would do).
struct AssetSyncResult {
    bool rebuilt = false;   // fell back to a fresh build (or would, with dryRun)
    std::string reason;     // why
    int64_t added = 0, changed = 0, removed = 0;  // loose files read new, read again, deleted
    int64_t inDataChanged = 0, archivesReranked = 0, rootsAdded = 0, rootsRemoved = 0;
    int64_t packedReread = 0;  // files packed in the archives read (again)
};

struct AssetSyncOptions {
    std::wstring db;  // an existing build-assets database, updated in place
    // Empty = as the database recorded them at build time. staging may be
    // "auto"; staging or mo2 given replaces both recorded ones.
    std::wstring data, staging, mo2, profile, loadOrderFile;
    int threads = 0;
    bool dryRun = false;     // report the plan, change nothing
    bool noRebuild = false;  // refuse where sync would fall back to a fresh build
    bool quiet = false;
    double maxChange = 0.5;  // re-reads above this share of a build's reads: rebuild instead
    AssetSyncResult* result = nullptr;
};

// Updates an asset database in place so it equals a fresh build-assets of
// the same inputs (apart from row ids, timestamps and ANALYZE statistics):
// walks every root, reads only new and changed files (a changed archive:
// all its packed files), deletes gone ones, and recomputes in_data, the
// archive load plan, winners, nif_textures.path_id and the counts. One
// transaction. Falls back to a fresh build into the same file when the
// change is too big, the schema differs or the database has no file stamps.
// Returns 0 on success.
int SyncAssets(const AssetSyncOptions& opt, std::string* error);

// Compares every table of two asset databases with ids mapped to what they
// stand for (file -> root path + path + archive path, path_id -> path,
// root_id -> root path), ignoring row order, rowids, build / edit times and
// sqlite_stat*. True when equal; `report` lists the differences.
bool CompareAssetDbs(const std::wstring& a, const std::wstring& b, std::string* report);

// Which archives in a Data folder the game loads, and their order: lowercase
// names to load rank, higher wins, the same plan build-assets uses. An empty
// loadOrderFile means every plugin in Data.
bool LoadedArchiveRanks(const std::wstring& data, const std::wstring& loadOrderFile,
                        std::unordered_map<std::string, int>* ranks, std::string* error);

// MO2's virtual Data, for build-db: the plugins the game would see when MO2
// starts it with `profile` (file name, the file it is). Each name's copy comes
// from the highest of: overwrite, the enabled mods by modlist.txt priority (the
// first line wins), the real Data folder. `pluginsTxt` gets the profile's
// plugins.txt (empty when it has none).
bool Mo2VirtualPlugins(const std::wstring& data, const std::wstring& instance, const std::wstring& profile,
                       std::vector<std::pair<std::string, std::wstring>>* plugins, std::wstring* pluginsTxt,
                       std::string* error);

// The extras (on by default, --skip to leave out) and what each is.
std::vector<std::pair<std::string, std::string>> AssetExtras();

namespace assets {

// Which archives the game loads, why, and in which order: those in the ini
// lists first (in list order), then those named after active plugins
// (<Plugin>.bsa, <Plugin> - Textures.bsa) in load order. An archive loads
// once, at its first claim. Names compare case-insensitively.
struct ArchiveLoad {
    std::string name;      // as in `archivesInData`
    std::string loadedBy;  // ini | plugin
    std::string plugin;    // the plugin that loads it ('' for ini)
    int rank = 0;          // 0 = loaded first; higher wins
};
std::vector<ArchiveLoad> PlanArchives(const std::vector<std::string>& archivesInData,
                                      const std::vector<std::string>& iniList,
                                      const std::vector<std::string>& loadOrder);

}  // namespace assets
}  // namespace skqe
