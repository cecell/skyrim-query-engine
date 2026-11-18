// FormID map documents: what a renumbering (ESL compaction) did to one plugin, published so that plugins made
// against the old IDs can be updated later.
//
// One document per renumbered plugin: its file identity before and after (size, modification time, CRC32: how
// someone else matches the document to their copy), every record it owns as old_id,new_id,type,editor_id,how
// (unchanged ones included), and for each dependent that was updated its identity before and after and the part
// of the map it uses. Written as JSON (for tools) and CSV (for people), side by side.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace skqe::edit {

struct FileIdentity {
    bool known = false;
    uint64_t size = 0;
    std::string mtime;        // UTC, 2026-11-13T16:09:58Z
    int64_t mtimeEpoch = 0;
    std::string crc32;        // 8 upper-case hex digits
};

// Size, modification time and CRC32 of a file. False when it can't be read.
bool IdentityOf(const std::wstring& path, FileIdentity* out);

struct MapRow {
    uint32_t oldId = 0;      // object ID (low 24 bits)
    uint32_t newId = 0;
    bool placed = true;      // false: "not placed" (the renumbering's new ID for it is unknown)
    std::string type, editorId, how;
};

struct MiniRow {
    uint32_t oldId = 0, newId = 0;
};

struct DependentSection {
    std::string plugin;
    FileIdentity original, updated;
    size_t usesRecords = 0;  // the target's records it points at (fields or overrides)
    std::vector<MiniRow> map;  // the renumbered ones among them
};

// A plugin that injects records into the map's plugin (records with its index that are not its records): an
// anomalous patch, almost always out of date. It is left as it was and listed, so that it gets replaced.
struct AnomalousPatch {
    std::string plugin;
    FileIdentity identity;
    std::vector<std::string> records;  // "TYPE Owner:XXXXXX EditorID" of the injected records
};

struct MapDocument {
    std::string plugin;
    FileIdentity original, compacted;
    std::string mapSource;
    std::vector<MapRow> rows;
    std::vector<DependentSection> dependents;
    std::vector<AnomalousPatch> anomalous;
};

// A map document from its JSON or CSV form (by extension; anything not .csv is read as JSON).
bool ReadMapDocument(const std::wstring& path, MapDocument* out, std::string* error);

// Writes `<stem>.json` and `<stem>.csv` for `path` (either extension, or none). Replaces both.
bool WriteMapDocument(const std::wstring& path, const MapDocument& doc, std::string* error);

// Two renumberings of one plugin in one run (apply-map, change-formid) make one map: the input's IDs to the
// output's. `later`'s rows hold every own record at its time, keyed by the ID `earlier` gave it.
void ComposeMapRows(MapDocument* earlier, const MapDocument& later);

std::string Hex6Id(uint32_t id);

// A map row for a record another plugin injected into the map's plugin, renumbered because the user accepted it.
constexpr const char* kInjectedHowPrefix = "injected by ";
inline bool IsInjectedRow(const MapRow& r) { return r.how.rfind(kInjectedHowPrefix, 0) == 0; }

}  // namespace skqe::edit
