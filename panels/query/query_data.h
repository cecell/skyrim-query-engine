// The query panel's data layer: plain C++ over a skqe plugin database (and an
// optional asset database), no Qt. Everything here runs on the panel's worker
// thread; one QueryData object owns one read-only SQLite connection and the dbq
// engine, and is only ever touched by that thread.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

struct sqlite3;

namespace skqe::panel {

struct OpenResult {
    bool ok = false;
    int schema = 0;         // plugin database schema_version
    int assetSchema = 0;    // 0 = no asset database
    std::string error;      // when !ok
    std::string assetError; // asset db given but unusable
    int64_t plugins = 0, forms = 0;
    // skqe_meta.build_state: "" = complete; "early" = build-db --early wrote what search needs and the
    // full build is still running (fields come from the plugin files, no references or plugin checks yet);
    // "superseded" = the full database is about to replace it (close and reopen); "failed".
    std::string buildState;
};

struct ScopePlugin {
    int64_t no = 0;
    std::string name;
    int64_t loadOrder = -1;  // -1: not in the load order (a missing master, an inactive plugin)
    bool light = false, master = false;
    int64_t forms = 0;
    int64_t issues = 0;      // missing masters + invalid refs + deleted refs + deleted navmeshes
    std::string issueText;   // "2 invalid refs, 1 deleted ref"
};

// One answer for the result pane.
struct Result {
    enum class Kind { Rows, Choices, Message, Error };
    Kind kind = Kind::Message;
    std::string source;       // "filter" (chips only), "dbq", "record"
    std::string interpreted;  // what was understood
    std::string resolved;     // what the names resolved to
    std::string note;
    std::string message;
    std::vector<std::string> columns;
    std::vector<std::vector<std::string>> rows;
    std::vector<int64_t> keys;   // per row: form_key, or -1 when the row isn't a record
    std::vector<std::string> choices;
    int64_t total = 0;           // rows in the whole answer (before the page)
    int64_t hiddenByScope = 0;   // rows dropped because their plugin is out of scope
    std::map<std::string, int64_t> facets;  // record type -> count in this page
    std::string sql;
    double ms = 0;
    int64_t openKey = -1;        // a lookup that found exactly one record: show it at once
    bool info = false;           // kind Message that is an answer ("3 records"), not a failure
};

// One field of the record view ("how it got there").
struct FieldRow {
    std::string label;           // "DATA.value"
    std::string description;     // "Data"
    std::string finalValue;
    std::string chain;           // "Skyrim.esm 1 -> Update.esm 12"
    enum class State { Same, Changed, Lost, Absent };
    State state = State::Same;
    std::string lostNote;        // "Update.esm set 2.0; Some Mod.esp put back Skyrim.esm's 1.0"
    std::vector<std::string> perCopy;  // value in each copy (load order), "" when absent
    int64_t refKey = -1;         // the winning value is a form: its key (click to open)
    std::string listChain;       // lists: the chain as +added / -removed per step
    bool isList = false;         // a child table (keywords, items, ...)
    std::string fullValue;       // lists: every item of the winning copy (finalValue is the count)
};

struct RecordView {
    bool ok = false;
    std::string error;
    int64_t key = -1;
    std::string type, edid, name, form;  // form = "Skyrim.esm:013105"
    std::vector<std::string> copies;     // plugin names in load order
    std::vector<int64_t> copyPlugins;
    std::string winner;
    bool deleted = false, injected = false;
    std::vector<FieldRow> fields;
};

struct InspectGroup {
    std::string title;   // "11 OTFT" / "Uses" ...
    std::vector<std::pair<std::string, int64_t>> items;  // text, form_key (-1: none)
};
struct Inspect {
    std::vector<InspectGroup> refsUses, refsUsedBy;
    int64_t usesTotal = 0, usedByTotal = 0;
    std::vector<std::vector<std::string>> files;   // path, where, status
    bool haveAssets = false;
    std::vector<std::vector<std::string>> issues;  // what, detail
    std::vector<std::vector<std::string>> text;    // field, plugin, text
};

class QueryData {
public:
    QueryData();
    ~QueryData();
    QueryData(const QueryData&) = delete;
    QueryData& operator=(const QueryData&) = delete;

    OpenResult Open(const std::string& pluginsDb, const std::string& assetsDb);
    void Close();
    bool IsOpen() const;
    // Any thread: stops the statement running on the worker (sqlite3_interrupt).
    void Interrupt();

    // skqe_meta.build_state read again ("" = complete, "?" = unreadable).
    std::string BuildState();
    std::vector<ScopePlugin> Scope();
    // The question bar: chips (key:value) and free text. `excluded` = plugin_no
    // unticked on the scope rail. pageSize rows from offset.
    Result Ask(const std::string& text, const std::set<int64_t>& excluded, int64_t offset, int64_t pageSize);
    // One of the last dbq answer's numbered choices.
    Result Choose(int index, const std::set<int64_t>& excluded, int64_t pageSize);
    RecordView Record(int64_t formKey);
    Inspect InspectRecord(int64_t formKey);
    // "Skyrim.esm" + "0x00012EB7" (record.selected) -> form_key, -1 if unknown.
    int64_t KeyOf(const std::string& plugin, const std::string& formid);
    // A question that is nothing but one FormID ("Skyrim.esm:012EB7", or 8 hex digits with the load-order byte)
    // -> form_key, -1 when the text is not a bare FormID or the record's plugin is unknown.
    int64_t BareFormKey(const std::string& text);

    // Splits the bar into chips (key:value, quoted values allowed, bare flag
    // words) and the rest. Pure; used by the UI too.
    struct Chip { std::string key, value; };
    static void SplitChips(const std::string& text, std::vector<Chip>* chips, std::string* rest);
    static std::string JoinChips(const std::vector<Chip>& chips, const std::string& rest);

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

}  // namespace skqe::panel
