// skqe corpus: an index of record headers over a folder of many plugins (a mod
// collection: one subfolder per mod, same-name copies allowed, no load order),
// and the "who touches X" queries over it.
//
// The index holds one row per record of every plugin copy (type, FormID as
// owner + object ID, flags, the WRLD / CELL / DIAL it sits in), plus the few
// decoded facts the cell queries need: each CELL's EditorID, world and grid
// (XCLC), each WRLD's EditorID, and the position of placed references in a
// world's persistent cell, mapped to the grid cell they stand in.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "pattern_engine.h"

namespace skqe {

struct CorpusBuildOptions {
    std::wstring in;         // the corpus folder (read only)
    std::wstring out;        // the database to write
    std::wstring reference;  // a game Data folder: its Bethesda masters and Skyrim.ccc plugins are indexed as reference
    int threads = 0;         // 0 = all cores, at most 16
    bool quiet = false;
};

struct CorpusBuildResult {
    std::string error;  // empty on success
    int64_t plugins = 0, referencePlugins = 0, damaged = 0;
    int64_t records = 0, cells = 0, worlds = 0, refPos = 0, refPosMapped = 0;
    double seconds = 0;
    int64_t dbBytes = 0;
};

CorpusBuildResult CorpusBuild(const CorpusBuildOptions& opt, const PatternCatalog& catalog);

// The plugin files of a corpus: the reference plugins first (the five Bethesda masters, then Skyrim.ccc's, from a game
// Data folder; `reference` empty = none), then every .esp/.esm/.esl under `in` by relative path. mod_id = the first
// folder under `in`.
struct CorpusFile {
    std::wstring path;
    std::string relPath, modId;  // UTF-8, forward slashes; a reference plugin: its name, no mod_id
    bool reference = false;
};
bool CorpusListFiles(const std::wstring& in, const std::wstring& reference, bool quiet, std::vector<CorpusFile>* out,
                     std::string* error);

// The full dump (skqe corpus build --full): every field of every record of every copy, decoded by build-db's engine
// (src/db_build.cpp, db_build_corpus.inc) into its tables: forms, the per-type and child tables, form_refs, strings,
// subrecord_raw / _overflow, form_names and its full-text indexes, asset_refs, the data dictionary. Differences from a
// load-order database: every copy is its own plugins row (mod_id, rel_path, is_reference; names repeat), form owners
// are by name (owner_names; form_key = name_no * 2^24 + object ID, always 24 bits), no winners, and none of the
// load-order extras (eslable, missing_masters, invalid_refs, itm, deleted). Persistent refs of a world's persistent
// cell are mapped to the grid cell they stand in (ref_cells, grid_cells).
//
// asset_refs: this SQLite corpus (BuildCorpusDb) and the PostgreSQL corpus (`skqe corpus add`, DecodeCorpusPlugin) do not hold
// the same asset_refs rows for one plugin. This builder fills the table with build-db's own BuildAssetRefs (schema 20): one row
// per occurrence of a name (no merging), the .xwm alternative of a .wav, and the DEBR / LENS / WRLD / RGDL fields. The
// PostgreSQL decoder keeps the older reading (AssetColumn without `extended`): one row per distinct name per cell, no alternative
// rows, none of those four field groups, and its own table layout (data/corpus_pg_schema.sql, unchanged). Counts and rows of the
// two corpora therefore differ for the same plugin; one cannot be used to verify the other.
struct CorpusDbOptions {
    std::wstring in, out, reference;
    std::wstring patterns;  // empty = src/data_files.h's places
    int threads = 0;        // decode threads; 0 = all cores less one, at most 16
    int sample = 0;         // > 0: only this many corpus copies, spread evenly over it (to estimate a full run)
    bool quiet = false;
    std::string language = "english";
};

struct CorpusDbResult {
    std::string error;
    int64_t plugins = 0, referencePlugins = 0, inputBytes = 0;
    int64_t forms = 0, fieldRows = 0, refs = 0, strings = 0, refCells = 0, refCellsMapped = 0;
    std::vector<std::pair<std::string, std::string>> failed;  // rel_path, why
    double seconds = 0;
    int64_t dbBytes = 0;
};

CorpusDbResult BuildCorpusDb(const CorpusDbOptions& opt);

// Placed reference types ("--type placed").
extern const char* const kCorpusPlacedTypes[10];

struct CorpusRow {
    int64_t pluginId = 0;
    std::string modId, plugin, relPath;
    bool reference = false;
    std::string form;  // Owner:XXXXXX
    std::string type;
    bool isNew = false;
    uint32_t flags = 0;
    bool byPosition = false;  // reached the cell through its position (a persistent ref in the world's persistent cell)
    std::string parent;       // who: the WRLD / CELL / DIAL it sits in
    std::string parentEdid;   // who: that CELL's or WRLD's EditorID, when known
};

struct CorpusCellInfo {
    std::string key;       // Owner:XXXXXX
    std::string edid;
    std::string world;     // Owner:XXXXXX of its WRLD, empty for an interior
    std::string worldEdid;
    bool hasGrid = false;
    int gridX = 0, gridY = 0;
    bool interior = false;
};

struct CorpusQuery {
    std::wstring db;
    std::string target;              // cell: Owner:ID, 8-digit FormID or EditorID; who: Owner:ID or 8-digit FormID
    std::vector<std::string> types;  // empty = REFR (cell) / every type (who)
    bool withReference = false;      // include the reference plugins' rows
    bool explain = false;            // a full dump: also give the main query's EXPLAIN QUERY PLAN (CorpusResult::plan)
};

struct CorpusResult {
    std::string error;
    CorpusCellInfo cell;
    std::vector<CorpusRow> rows;
    std::string plan;  // explain
};

CorpusResult CorpusCell(const CorpusQuery& q);
CorpusResult CorpusWho(const CorpusQuery& q);

// Output: "text", "json" or "csv". `summary` gives one row per plugin copy with counts (cell only).
std::string CorpusFormatCell(const CorpusResult& r, const std::string& format, bool summary);
std::string CorpusFormatWho(const CorpusResult& r, const std::string& target, const std::string& format);

}  // namespace skqe
