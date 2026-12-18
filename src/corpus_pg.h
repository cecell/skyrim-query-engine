// skqe corpus add / pg-schema: plugins of the NAS corpus into PostgreSQL (schema `skyrim` of database `corpus`).
// Design and tables: shared-skyrim-assets/docs/corpus-pg/DESIGN.md and schema.sql (data/corpus_pg_schema.sql is an
// identical copy, built in like the other data files).
//
// Built only with SKQE_PG (libpq); without it every entry point says that Postgres support is not built.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace skqe {

// True when this build has PostgreSQL support (SKQE_PG).
bool CorpusPgBuilt();

// The connection string to use: `given` (--db), else $SKQE_PG, else "" (libpq's defaults and PG* variables). A
// password in it is refused (*error set, false): passwords come from the pgpass file only.
bool CorpusPgConninfo(const std::string& given, std::string* conninfo, std::string* error);

struct CorpusAddOptions {
    std::wstring plugin;                        // the plugin file
    bool hasArchOut = false;                    // --arch-out given
    int64_t archOutId = 0;
    std::string shareRoot = "/volume1/Games";   // the share public.paths.path is relative to
    std::string conninfo;                       // as CorpusPgConninfo resolved it
    std::wstring patterns;                      // the catalog; empty = data files (src/data_files.h)
    std::string skqeBuild;                      // skqe's version + commit: information only (extractor description, JSON)
    int decoderVersionForTest = 0;              // TEST ONLY: > 0 replaces kCorpusDecoderVersion
    int stringsVersionForTest = 0;              // TEST ONLY: > 0 replaces kCorpusStringsVersion
    size_t spillBytesForTest = 0;               // TEST ONLY: > 0 replaces the 32 MB a table's rows spill to a file past
    // TEST ONLY: called on the connection's thread once the content's advisory lock is held, before anything is
    // checked or decoded (two parallel adds of one file).
    std::function<void()> afterLockForTest;
    // TEST ONLY: called in the decode transaction after every row is written (its version row held FOR SHARE), before COMMIT.
    std::function<void()> beforeCommitForTest;
};

struct CorpusAddResult {
    int exitCode = 0;                   // 0 stored or already there
    std::string error;                  // the message for stderr when exitCode != 0
    std::string json;                   // the one line for stdout (no newline)
    std::vector<std::string> warnings;  // for stderr
    // The same facts for callers and tests.
    int64_t contentId = 0, pluginId = 0, archOutId = 0;  // 0 = none
    bool decoded = false;
    std::string decodeStatus;  // plugin.decode_status
    std::string skipped;       // why nothing was done ("macos_resource_fork"), empty otherwise
};

CorpusAddResult CorpusAdd(const CorpusAddOptions& opt);

struct CorpusPgSchemaResult {
    int exitCode = 0;
    std::string error;
    std::string message;  // what it did
};

struct CorpusPgSchemaOptions {
    // Record this build's data versions even when one goes backwards (a lower N, a decoder of another catalog), which marks
    // the rows of the recorded version stale (--set-data-versions). Without it such a run records nothing and fails.
    bool setDataVersions = false;
    // How long a statement may wait for a lock (lock_timeout) before the step is rolled back and the sessions holding locks
    // in schema skyrim are named. 0 = wait for ever.
    int lockTimeoutMs = 5000;
    int decoderVersionForTest = 0;  // TEST ONLY: > 0 records this plugin decoder version instead of kCorpusDecoderVersion
    int assetVersionForTest = 0;    // TEST ONLY: > 0 records this asset extractor version instead of kAssetDecoderVersion
    int stringsVersionForTest = 0;  // TEST ONLY: > 0 records this string reader version instead of kCorpusStringsVersion
};

// Creates schema skyrim from the built-in schema.sql, or checks / upgrades an existing one (refusing a newer one).
// Then the per-type tables of the catalog (`patterns`, else the data files): created or completed (component 'rec').
// Then the data versions this build writes (skyrim.data_version: the plugin decoder, the asset extractor, the string
// file reader): when one changed, every row of another version is marked is_current = false (and the rows still at
// the recorded version true), extractions of asset extractors whose rows the new version keeps (`since`) are carried
// over, and the table_status lines of tables that now have stale feeders go from 'current' to 'upgrading'. Last, a
// table_status line ('unknown') for every table that has none. Every step is safe to stop and run again.
CorpusPgSchemaResult CorpusPgSchema(const std::string& conninfo, const std::wstring& patterns = std::wstring(),
                                    const CorpusPgSchemaOptions& options = CorpusPgSchemaOptions());

// skqe corpus status: read only. The versions (skyrim.db_version) and, per table of schema skyrim, its table_status
// line and how many of the units that feed it are not current (plugins with is_current false for the plugin tables,
// extraction rows with is_current false of the extractors that write an asset table).
struct CorpusStatusResult {
    int exitCode = 0;
    std::string error;
    std::string text;   // for a terminal
    std::string json;   // one JSON object
    int64_t staleTotal = 0;   // stale feeders over every table (plugins + extraction rows, each counted once)
    // Orphans: plugins / contents no file of the corpus holds any more (their public.arch_out rows are gone): no run can
    // read them again; skqe corpus prune-orphans removes them.
    int64_t orphanPlugins = 0, orphanContents = 0;
};
CorpusStatusResult CorpusPgStatus(const std::string& conninfo);

// skqe corpus status --preflight: read only, before an upgrade (SCHEMA_UPGRADE.md steps 4-7): the core version and which
// of the objects the next upgrade creates are there already (made by hand?), the owner of skyrim.docs against this role,
// the extractor versions the extraction rows name (and whether only the expected ones), long-open transactions and
// sessions holding locks in schema skyrim, the database's size. exitCode 1 when something must be dealt with first.
CorpusStatusResult CorpusPgPreflight(const std::string& conninfo);

// skqe corpus declare-current: SCHEMA_UPGRADE.md step 11. For the tables given (all of schema skyrim when none):
// refuses (exit 1, nothing changed) unless this build's data versions are the database's and every table's feeders
// have zero stale units; else, in one transaction, sets each table_status line to the component's current version,
// verified_release, verified_at = now(), row_count (exact with exactCounts, else the planner's estimate) and
// state 'current'.
struct CorpusDeclareOptions {
    std::string conninfo;
    std::string release;              // the skqe commit that verified them (required)
    std::vector<std::string> tables;  // empty = every table
    bool exactCounts = false;         // count(*) every table (slow on the big ones) instead of pg_class.reltuples
    std::wstring patterns;            // the catalog (the decoder version's hash); empty = data files
    int decoderVersionForTest = 0, assetVersionForTest = 0, stringsVersionForTest = 0;
};
struct CorpusDeclareResult {
    int exitCode = 0;
    std::string error;    // why it refused
    std::string message;  // what it did
    int64_t declared = 0;
};
CorpusDeclareResult CorpusPgDeclareCurrent(const CorpusDeclareOptions& opt);

// skqe corpus prune-orphans: removes the plugins and contents no file of the corpus holds any more (no file_content row,
// not in a BSA that has one, not a string file a held plugin reads), with every row that depends on them: the plugin
// tables (form, form_ref, asset_ref, text_use, stat_mnam, vmad_scripts, t_..., plugin_master, plugin_problem,
// plugin_strings), extraction rows, asset facts, BSA listings (and the files of a removed BSA that nothing else holds, in
// the same transaction), string files, and the texts that nothing refers to any more (their text_embedding rows go with
// them by its foreign key; no other text is touched). One transaction per content, under the writers' locks, checked
// again; each removal is logged in skyrim.removed in that transaction.
// Only what has evidence of being gone is removed: a link that went (skyrim.file_content_gone) longer ago than `grace`,
// and no public.arch_out row without a link of the same size (and CRC when both are known): nas-corpus deletes and
// re-inserts arch_out rows for the same bytes (a re-listed archive, a rename), and the new row is linked only when the
// watcher hashes it. The whole run refuses while arch_out rows newer than `grace` have no link (the watcher's backlog),
// unless includeUnlinked. Orphans with no logged link at all (made before the log, or added from outside the share) are
// counted apart and removed only with includeUnlogged. At most maxContents per run (BSA files removed with their BSA
// count too). Without `apply`, or with dryRun, it only counts.
struct CorpusPruneOptions {
    std::string conninfo;
    bool apply = false;              // --apply: remove (default: count only)
    bool dryRun = false;             // --dry-run: count only, whatever else is given
    std::string reason;              // skyrim.removed.reason ('' = "orphan: its files are gone from public.arch_out")
    int64_t graceSeconds = 7 * 86400;  // --grace <days>
    int64_t maxContents = 1000;      // --max N (0 = no limit)
    bool includeUnlinked = false;    // --include-unlinked: run although recent arch_out rows have no link
    bool includeUnlogged = false;    // --include-unlogged: also remove orphans with no logged link (no evidence at all: the grace
                                     // period and the match do not apply to them; every orphan from before core 9 is one)
    // --feed-paths: LIKE pattern on public.paths.path of an archive's output folder: the archives the watcher feeds skqe (the
    // backlog check counts only their unlinked plugin / asset files).
    std::string feedPaths = "%/se/%,%/both/%";
};
struct CorpusPruneResult {
    int exitCode = 0;
    std::string error;
    std::string message;
    // removed (or, dry run, removable); members = files of removed BSAs removed with them
    int64_t plugins = 0, contents = 0, members = 0, texts = 0, rows = 0;
    int64_t skipped = 0;          // held again meanwhile, or a held plugin still reads it
    int64_t tooRecent = 0;        // its link went less than `grace` ago
    int64_t matched = 0;          // an unlinked arch_out row has its size (and CRC): probably the same file re-listed
    int64_t unlogged = 0;         // no logged link (kept unless includeUnlogged)
    int64_t unlinkedRecent = 0;   // arch_out rows of the fed files newer than `grace` without a link (the watcher's backlog; with no
                                  // public.arch_out.added_at, every unlinked fed row: unknown, --apply refuses)
    int64_t leftOver = 0;         // removable but past maxContents
    int64_t unextracted = 0;      // fed files older than `grace` never extracted (out IS NULL): reported, not the backlog
    int64_t fedArchives = 0;      // archives whose output folder matches feedPaths (0: --apply refuses)
};
CorpusPruneResult CorpusPgPruneOrphans(const CorpusPruneOptions& opt);

// Runs SQL on a connection of its own (for tests and tools): every row of the last statement's result as text
// (NULL as "\N") in *rows when given. Several statements are allowed when no rows are wanted.
bool CorpusPgQuery(const std::string& conninfo, const std::string& sql, std::vector<std::vector<std::string>>* rows,
                   std::string* error);

// skyrim.extractor.version of corpus add: "decoder <kCorpusDecoderVersion>; catalog <12 hex>", the hex the start of
// the SHA-256 of the data files that decide the decoded rows (patterns.json, localized_fields.csv,
// bethesda_plugins.txt; patterns.json from `patterns` when given). A commit that changes none of them keeps the
// version, so nothing is decoded again. `decoder` > 0 replaces kCorpusDecoderVersion (tests). *patternsText gets the
// catalog's text. Empty with *error when a file is missing.
std::string CorpusExtractorVersion(const std::wstring& patterns, int decoder, std::string* patternsText, std::string* error);

// CRC-32 (zlib's, as nas-corpus's arch_out.crc), continued from `crc` (0 to start).
uint32_t CorpusCrc32(uint32_t crc, const uint8_t* p, size_t n);

// The schema text pg-schema runs (data/corpus_pg_schema.sql) and the core version it declares; empty when not found.
std::string CorpusPgSchemaText(int* coreVersion);

}  // namespace skqe
