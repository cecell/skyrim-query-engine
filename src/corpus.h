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
};

struct CorpusResult {
    std::string error;
    CorpusCellInfo cell;
    std::vector<CorpusRow> rows;
};

CorpusResult CorpusCell(const CorpusQuery& q);
CorpusResult CorpusWho(const CorpusQuery& q);

// Output: "text", "json" or "csv". `summary` gives one row per plugin copy with counts (cell only).
std::string CorpusFormatCell(const CorpusResult& r, const std::string& format, bool summary);
std::string CorpusFormatWho(const CorpusResult& r, const std::string& target, const std::string& format);

}  // namespace skqe
