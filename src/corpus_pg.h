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
    size_t spillBytesForTest = 0;               // TEST ONLY: > 0 replaces the 32 MB a table's rows spill to a file past
    // TEST ONLY: called on the connection's thread once the content's advisory lock is held, before anything is
    // checked or decoded (two parallel adds of one file).
    std::function<void()> afterLockForTest;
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

// Creates schema skyrim from the built-in schema.sql, or checks / upgrades an existing one.
// Then the per-type tables of the catalog (`patterns`, else the data files): created or completed (component 'rec').
CorpusPgSchemaResult CorpusPgSchema(const std::string& conninfo, const std::wstring& patterns = std::wstring());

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
