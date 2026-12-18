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
    std::string hash;        // optional: an 8-digit hex identity hash of the record at its new ID (for a record with no editor ID; see RecordIdentityHash)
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
    std::string status;                // why it was left as it was; "" = injects records (the default text)
    std::vector<std::string> records;  // "TYPE Owner:XXXXXX EditorID" of the injected records (or what was found)
};

struct MapDocument {
    std::string plugin;
    FileIdentity original, compacted;
    std::string mapSource;
    std::vector<MapRow> rows;
    std::vector<DependentSection> dependents;
    std::vector<AnomalousPatch> anomalous;
    // The renumbered plugin's HEDR next object ID after the map (0 = not known). With accepted injections (rows
    // counting down from 0xFFF) the document states how many IDs are left between the two.
    uint32_t nextObjectId = 0;
};

// A file named by a record's FormID (FaceGen of an NPC_, voice files of an INFO) or holding FormIDs (the seq file
// of start-game-enabled quests): renumbering the record leaves it behind. skqe-w never renames or rewrites them;
// the result and the map document list them.
struct FileNamedById {
    std::string type;     // NPC_, INFO, QUST
    std::string oldPath;  // Data-relative; * stands for any folder or text
    std::string newPath;  // the same file for the new ID ("" for a file to regenerate, not rename)
};
std::vector<FileNamedById> FilesNamedByIds(const std::string& plugin, const std::vector<MapRow>& rows);

// The lowest new ID among accepted injection rows (0 when there are none).
uint32_t LowestInjectedId(const std::vector<MapRow>& rows);

// True when both maps renumber the same records to the same IDs and leave the same ones unplaced (rows that keep
// their ID, type, editor ID and how don't count).
bool SameRenumbering(const MapDocument& a, const MapDocument& b);

// An object ID as map documents write it: 1 to 6 hex digits, or 7-8 with the top byte 00. No sign, no spaces.
bool ParseHexId(const std::string& s, uint32_t* out);

// A map document from its JSON or CSV form (by extension; anything not .csv is read as JSON).
bool ReadMapDocument(const std::wstring& path, MapDocument* out, std::string* error);

// Writes `<stem>.json` and `<stem>.csv` for `path` (either extension, or none). Replaces both.
// May a map document's .json or .csv be written at `path`? Only over nothing or an earlier map document.
bool MayWriteMapFile(const std::wstring& path, std::string* why);
bool WriteMapDocument(const std::wstring& path, const MapDocument& doc, std::string* error);

// Two renumberings of one plugin in one run (apply-map, change-formid) make one map: the input's IDs to the
// output's. `later`'s rows hold every own record at its time, keyed by the ID `earlier` gave it.
void ComposeMapRows(MapDocument* earlier, const MapDocument& later);

std::string Hex6Id(uint32_t id);

// A map row for a record another plugin injected into the map's plugin, renumbered because the user accepted it.
constexpr const char* kInjectedHowPrefix = "injected by ";
inline bool IsInjectedRow(const MapRow& r) { return r.how.rfind(kInjectedHowPrefix, 0) == 0; }

}  // namespace skqe::edit
