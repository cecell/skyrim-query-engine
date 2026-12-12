// `skqe build-db`: reads a load order and writes one SQLite database that any
// app opens with plain SQLite. Design: BACKLOG.md ("skqe build-db").
//
// Every form is keyed by its natural key, computed from the bytes while
// reading: form_key = owner plugin_no * 2^24 + object ID (12-bit when the
// owner is light). Keys never depend on insert order, so plugins decode in
// parallel and one writer thread inserts whatever arrives.
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "db_schema.h"
#include "pattern_engine.h"

namespace skqe {

// The schema build-db uses, for the code that reads it back.
void BuildSchemaForRebuild(const PatternCatalog& catalog, Schema* schema);

struct BuildOptions {
    std::wstring out;                  // the .db to write (replaced when the build succeeds)
    std::wstring data;                 // the Data folder
    std::wstring loadOrderFile;        // plugins.txt; empty = see `plugins`
    std::vector<std::string> plugins;  // explicit load order; both empty = every plugin in `data`
    // A virtual Data's plugins (file name, the file it is): MO2's, see Mo2VirtualPlugins
    // (asset_build.h). Replaces the listing of `data`; plugins are read from these files.
    std::vector<std::pair<std::string, std::wstring>> present;
    std::string stamp;                 // the snapshot stamp of the file name (skqe_meta.build_stamp); empty without a standard name
    std::string dataSource;            // for skqe_meta.data_source, e.g. "MO2 <instance>, profile <p>"
    // The MO2 instance and profile `present` came from. Recorded in skqe_meta (mo2_instance, mo2_profile) so that
    // db sync can rebuild the virtual Data; empty for a database not built from an MO2 setup.
    std::wstring mo2Instance, mo2Profile;
    std::wstring patterns;             // the pattern catalog (patterns.json); empty = src/data_files.h's places
    std::vector<std::string> modules;  // optional modules (and off-by-default extras) to build too (--with)
    std::vector<std::string> skip;     // default extras not to build (--skip), e.g. fts_names
    std::string language = "english";
    int threads = 0;                   // 0 = one per logical core, minus the writer
    bool quiet = false;
    // Write `out` first as an early database (plugins, forms with winners, form_names and the
    // substring index; skqe_meta.build_state = 'early') in seconds, then the full build replaces it.
    bool early = false;
    bool earlyOnly = false;  // stop after the early database
    // When set, every progress line ("[  1.23s] committed") is also appended here, quiet or not (the stats file's phases).
    std::vector<std::string>* phaseLog = nullptr;
    // TEST ONLY. Called once with the early database's path, after the early pass has finished and closed it and before
    // the full build starts, so a test can change or hold the early file at a fixed point instead of racing the build.
    // Never set outside the tests.
    std::function<void(const std::wstring& earlyDb)> afterEarlyForTest;
};

// Returns 0 on success; prints progress to stderr unless quiet.
int BuildDb(const BuildOptions& opt, std::string* error);

// The schema and dml versions this build writes (skqe_meta.schema_version, skqe_version.dml_version).
int DbSchemaVersion();
int DbDmlVersion();
// Whether build-db fills asset_refs from a column of this record type: its path in the record (the st_columns.path) and kind
// (text, json or any). The data-dictionary test walks every column with it.
bool DbReadsAssetColumn(const std::string& recordType, const std::string& path, const std::string& kind);

struct AddOptions {
    std::wstring db;                   // a database build-db wrote
    std::vector<std::string> modules;  // to add
    std::wstring patterns;
    int threads = 0;
    bool quiet = false;
};

// skqe db add: decodes only the modules' subrecords from the plugins the
// database was built from and fills their tables, in one transaction.
// Refuses when a plugin changed since the build (rebuild, or sync later).
int AddModules(const AddOptions& opt, std::string* error);

// skqe db drop: removes built extras (indexes, fact rows); db add rebuilds
// them. Modules cannot be dropped. `modules` holds the extras' names.
int DropExtras(const AddOptions& opt, std::string* error);

// The load order build-db uses (base masters, Skyrim.ccc, plugins.txt's
// active plugins or every plugin; masters first), for other builders.
// `present`, when given, lists the plugins the Data folder holds (file name,
// full path) instead of listing opt.data: an MO2 virtual Data.
// *missing (when given): the names the order lists that have no file there (a base master, a Skyrim.ccc or starred
// plugins.txt line), in the order listed.
std::vector<std::string> LoadOrder(const BuildOptions& opt, const std::vector<std::pair<std::string, std::wstring>>* present,
                                   std::string* error, std::vector<std::string>* missing = nullptr);

// The plugins a plugins.txt makes active, in file order: the starred lines only (the SSE format; a line without a star
// is inactive, and a list with no star has no active plugin). The one reader of plugins.txt: LoadOrder, skqe-w's
// check --load-order, why --load-order and the dependents commands all go through it.
bool ReadPluginsTxt(const std::wstring& path, std::vector<std::string>* active, std::string* error);

struct SyncOptions {
    std::wstring db;                   // a database build-db wrote; updated in place
    std::wstring data;                 // empty = the Data folder the database was built from
    std::wstring loadOrderFile;        // empty = the load order source the database recorded
    std::vector<std::string> plugins;  // an explicit load order instead
    std::wstring patterns;
    int threads = 0;
    bool dryRun = false;     // say what would change; change nothing
    bool noRebuild = false;  // refuse instead of building fresh when sync can't (or shouldn't) do it
    bool analyze = false;    // ANALYZE afterwards
    bool quiet = false;
    double maxShare = -1;    // build fresh above this share of the load order's bytes changed (-1 = default 0.35)
};

struct SyncResult {
    std::string action;  // "up to date", "synced", "rebuilt", "would rebuild", "plan", "refused"
    std::string reason;  // why it built fresh
    int added = 0, changed = 0, removed = 0, moved = 0, touched = 0, failed = 0;
    double share = 0;    // the load order's bytes the change touches
    double seconds = 0;
};

// skqe db sync: brings a build-db database up to date with its Data folder and
// load order, in place and in one transaction, so it holds what a fresh build
// would (plugin numbers and row ids apart: a plugin keeps its plugin_no, a new
// one gets the next). Builds fresh instead when the change is too big for
// sync to win or the database can't be compared (schema, catalog, Data folder).
int SyncDb(const SyncOptions& opt, std::string* error, SyncResult* result = nullptr);

// skqe db compare: whether two build-db databases hold the same rows, with
// plugin numbers, form keys, path and layout ids compared by what they name,
// and row ids, build times and ANALYZE statistics left out. `report` lists
// the tables that differ with sample rows, and a summary line.
bool CompareDbs(const std::wstring& a, const std::wstring& b, std::string* report, int threads = 0);

// The optional modules and what each holds.
std::vector<std::pair<std::string, std::string>> AvailableModules();

}  // namespace skqe
