// The ESLification catalog's map files: <Data>\ESLification\<plugin>_FormIDMap.txt (a compaction), and the merge,
// version and rename maps beside it. Text, UTF-8 with or without a BOM; '#' lines are comments; "!KEY=value" lines
// are the header; every other line is a row "OLD|NEW[|flags|signature|editor ID]". Version 1 rows hold 8 hex digits
// (the master byte, then the object ID), version 2 rows 6 (or 8): the low 6 digits are the object ID either way.
//
// A compaction map (no !KIND, or KIND=COMPACT) is what apply-map reads as a map document (ReadMapDocument takes a
// .txt). The other kinds change plugins' masters, not only IDs: they are read here, not applied.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "edit/formid_map.h"

namespace skqe::edit {

struct EslMapRow {
    uint32_t oldObj = 0, newObj = 0;
    std::string flags;      // upper case; R renumbered, K kept, J a record a patch injected (merge maps)
    std::string signature;  // version 2
    std::string editorId;   // version 2
};

struct EslMap {
    std::wstring path;
    std::map<std::string, std::string> header;                   // KEY (upper case) -> value; a repeated key keeps the last
    std::vector<std::pair<std::string, std::string>> lines;      // every header line in order: KEY (upper case), value
    std::vector<std::pair<std::string, std::string>> repeated;   // the lines of the keys that repeat (PATCH, STAGING), in order
    std::vector<EslMapRow> rows;

    std::string Plugin() const;     // !PLUGIN
    std::string NewPlugin() const;  // !NEWPLUGIN, else !PLUGIN
    std::string Kind() const;       // !KIND upper case; "" = a version 1 compaction
    bool IsCompaction() const { return Kind().empty() || Kind() == "COMPACT" || Kind() == "COMPACTION"; }
};

// A line that is neither blank, a comment, a header line nor a row (bad hex, ';' for '|', a 0x prefix, one field or
// more than five) is an error naming the line: a row dropped silently would leave a record on its old ID.
bool ReadEslMap(const std::wstring& path, EslMap* out, std::string* error);

// The map file of `plugin` in <data>\ESLification: the merge map, else the compaction map, else the merge-injection
// map. Current names are '<plugin.ext><suffix>'; a legacy '<base><suffix>' counts when its !PLUGIN is the plugin.
// Empty when there is none.
std::wstring FindCatalogMap(const std::wstring& data, const std::string& plugin);

// A compaction map as a map document (rows with type and editor ID when the file gives them). False, with the
// reason, for any other kind (merge, version, rename).
bool EslMapToDocument(const EslMap& m, MapDocument* out, std::string* error);

// The compaction map text, as the catalog holds it: a BOM, "# ESLification FormID Map v1" and the header lines
// PLUGIN, MASTERBYTE (the plugin's own index, `ownIndex`, 2 hex digits), UPDATEDMASTERINDEX=-1, UPDATEBYTE=0 and
// CELLMASTER=, then one row "OOOOOOOO|NNNNNNNN" (own index + object ID) for each record that changes, CRLF ends.
// `extraHeader`: more header lines (key, value), written after CELLMASTER (e.g. the catalog's STAGING lines).
std::string EslMapText(const MapDocument& doc, uint32_t ownIndex, const std::vector<std::pair<std::string, std::string>>* extraHeader = nullptr);
bool WriteEslMap(const std::wstring& path, const MapDocument& doc, uint32_t ownIndex, std::string* error,
                 const std::vector<std::pair<std::string, std::string>>* extraHeader = nullptr);

}  // namespace skqe::edit
