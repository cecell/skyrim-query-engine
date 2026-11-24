// build-db's per-record-type tables, generated from the pattern catalog.
//
//   <rt>            one row per occurrence of a form of that type (form_key,
//                   plugin_no), one column per leaf of each subrecord that
//                   occurs once: weap.data_damage, weap.full, npc.acbs_level
//   <rt>_<fs>       child table, one row per item (form_key, plugin_no, idx):
//                   for subrecords that repeat within a record (npc_snam,
//                   lvli_lvlo) and for lists of FormIDs inside one (weap_kwda)
//
// Schema 19: those names are views. The data lives in the physical tables
// t_<name> (PhysicalName): a type table is keyed by forms.id (id), a child
// table by (form_id, idx); the TES4 header, which has no forms row, is keyed by
// plugin_no. The view joins forms by id and shows form_key and plugin_no as
// before.
//
// FormIDs are form_key integers; localized strings are their text; lists
// that hold no FormID, and anything nested deeper, are JSON text.
#pragma once

#include <string>
#include <unordered_map>
#include <vector>

#include "pattern_engine.h"

namespace skqe {

// forms.id of a record: kFormIdBase + plugin_no * kFormIdSpan + ordinal, the ordinal
// being the record's index in the plugin's records (the TES4 header is 0 and has no
// forms row; the engine's forms are numbered from 1 in their own table). Deterministic,
// so the decoder, the early database and db sync agree without a lookup; a plugin's rows
// are one id range. The base keeps ids apart from form keys (which are below 2^36).
constexpr int64_t kFormIdBase = int64_t{1} << 40;
constexpr int64_t kFormIdSpan = int64_t{1} << 24;
inline int64_t FormRowId(int pluginNo, int64_t ordinal) { return kFormIdBase + pluginNo * kFormIdSpan + ordinal; }

struct PathStep {
    bool index = false;
    std::string key;  // map member
    size_t pos = 0;   // list position
};

struct ColumnDef {
    std::string name;     // SQL column name
    std::string sqlType;  // INTEGER / REAL / TEXT / BLOB, empty = any
    std::string kind;     // int real text bool formid lstring marker flags bytes json any
    std::string path;     // skqe export path: "DATA.damage", "SNAM.Faction"
    std::vector<PathStep> steps;  // from the subrecord's value (or the list element)
    std::string disp;     // the catalog's display transform for the leaf ("x255", "1/x", ...), or ""
};

struct TableDef {
    std::string name;
    std::string rt, fs;  // fs empty = the record type's own table
    std::string module;  // non-empty: filled only when that module is built
    std::string description;
    std::vector<ColumnDef> columns;  // after form_key, plugin_no (and idx)

    // The physical table that holds the rows (the natural name is a view).
    std::string PhysicalName() const { return "t_" + name; }
    // The TES4 header tables: one header per plugin, no forms row; keyed by plugin_no.
    bool IsHeader() const { return rt == "TES4"; }
    // The key column of the physical table: id (type), form_id (child), plugin_no (header).
    const char* KeyColumn() const { return IsHeader() ? "plugin_no" : fs.empty() ? "id" : "form_id"; }
};

struct SubrecordDef {
    int table = -1;
    bool child = false;
    bool elementRows = false;  // child rows = the elements of the decoded list
    size_t firstColumn = 0, columnCount = 0;
    std::string module;  // non-empty: an optional module ("navmesh"); its own table
};

class Schema {
public:
    // The optional modules, with what they hold.
    static const std::vector<std::pair<std::string, std::string>>& Modules();

    // `isUsableName` says whether a column name works unquoted in SQL.
    void Build(const PatternCatalog& catalog, bool (*isUsableName)(const std::string&));

    const std::vector<TableDef>& tables() const { return tables_; }
    const SubrecordDef* Find(const std::string& rt, const std::string& fs) const;
    int TypeTable(const std::string& rt) const;  // -1 = no patterns for that type

    // A record type or subrecord signature as an SQL name part, lower case, all 4
    // characters ("NPC_" -> "npc_", so its child tables are "npc__snam").
    static std::string SigName(const std::string& sig);

private:
    std::vector<TableDef> tables_;
    std::unordered_map<std::string, SubrecordDef> subs_;  // "RT.FS"
    std::unordered_map<std::string, int> typeTables_;
};

}  // namespace skqe
