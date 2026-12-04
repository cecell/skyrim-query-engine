// A Skyrim SE plugin as nested objects:
//
//   Plugin            the file: header facts, masters, every record
//    └ Record         one form (or the TES4 header): type, FormID, flags, where it sits
//       └ Field       one subrecord occurrence, decoded by the pattern catalog
//
// Records are indexed when the plugin is opened (cheap: headers only); their
// fields are decoded on demand. FormIDs inside decoded values are shown as
// "Plugin.esm:XXXXXX" (owner and object ID), localized strings as their text.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "pattern_engine.h"
#include "string_tables.h"

namespace skqe::platform {
class MappedFile;
}

namespace skqe {

struct Record {
    std::string type;        // "WEAP", "NPC_", ...
    uint32_t formId = 0;     // as stored in the file (high byte = master index)
    uint32_t flags = 0;      // record header flags (0x20 deleted, 0x40000 compressed, ...)
    uint16_t formVersion = 0;
    uint32_t parent = 0;     // stored FormID of the WRLD / CELL / DIAL it sits in, 0 = none
    size_t offset = 0;       // in the file
};

// Facts from the TES4 header record.
struct PluginHeader {
    float version = 0;          // HEDR: 0.94, 1.7, 1.71
    uint32_t numRecords = 0;    // HEDR: records + groups, as the CK counted them
    uint32_t nextObjectId = 0;  // HEDR
    uint32_t flags = 0;         // TES4 record flags
    bool esm = false;           // flag 0x1
    bool esl = false;           // flag 0x200
    bool localized = false;     // flag 0x80
    bool master = false;        // ESM flag or .esm/.esl extension (loads as a master)
    bool light = false;         // ESL flag or .esl extension (loads in the FE slot)
    std::string author;         // CNAM, UTF-8
    std::string description;    // SNAM, UTF-8
    std::vector<uint64_t> masterSizes;  // DATA after each MAST, same order as masters()
    uint32_t overrideCount = 0;         // ONAM: number of FormIDs listed
    std::optional<uint32_t> intv;       // INTV, when present
    std::optional<uint32_t> incc;       // INCC, when present
};

// One group or record in file order, for rebuilding a plugin.
struct FileNode {
    bool isGroup = false;
    int depth = 0;           // groups around it
    size_t offset = 0;
    int recordIndex = -1;    // into records(), -1 for a group
};

// How a field sits in its record, for rebuilding: what the values don't say.
struct FieldLayout {
    std::string sig;
    bool viaXxxx = false;
    uint16_t sizeField = 0;   // the u16 after an XXXX
    std::string xxxxData;     // XXXX's payload, when not exactly 4 bytes
    FieldCapture cap;
};

struct RecordLayout {
    std::vector<FieldLayout> fields;  // every field, in file order, one for each Field returned
    std::string tail;                 // bytes after the last whole field
    bool inflateFailed = false;
};

struct Field {
    std::string sig;   // subrecord signature, e.g. "DATA"
    Value value;       // decoded; raw hex string ("#...") when no pattern fits
    bool decoded = false;
};

class Plugin {
public:
    // `catalog` must outlive the plugin.
    static std::unique_ptr<Plugin> Open(const std::wstring& path, const PatternCatalog& catalog, std::string* error,
                                        const std::string& language = "english");
    // A plugin already in memory (copied; no strings tables are loaded).
    static std::unique_ptr<Plugin> FromMemory(const uint8_t* bytes, size_t size, const std::string& name,
                                              const PatternCatalog& catalog, std::string* error);
    ~Plugin();

    const std::string& name() const { return name_; }  // file name as given
    const std::vector<std::string>& masters() const { return masters_; }  // raw bytes (Windows-1252)
    std::vector<std::string> mastersUtf8() const;                         // the same names as UTF-8
    const std::string& nameUtf8() const { return keyOwners_.back(); }     // name() as UTF-8
    const PluginHeader& info() const { return info_; }
    bool localized() const { return localized_; }
    const Record& header() const { return records_.front(); }  // TES4
    const std::vector<Record>& records() const { return records_; }
    const std::vector<FileNode>& nodes() const { return nodes_; }  // every group and record in file order
    size_t trailingOffset() const { return trailing_; }            // bytes after the last node start here

    const Record* Find(uint32_t formId) const;
    std::vector<const Record*> OfType(const std::string& type) const;

    // Every field of a record, in file order (repeated subrecords appear
    // repeatedly). Values have FormIDs and localized strings resolved.
    // `formIds`, when given, replaces each FormID (stored, non-zero) instead
    // of the "Owner.esm:XXXXXX" text. It is called with the stored FormID and
    // its path in the subrecord ("SNAM.Faction", "KWDA"; list positions left
    // out).
    // `wanted`, when given, picks the subrecords to return (by signature).
    using FormIdMap = std::function<Value(uint32_t, const std::string&)>;
    using SigFilter = std::function<bool(const std::string&)>;
    // `layout`, when given, also receives what rebuilding the record needs;
    // `canon` says whether a stored FormID comes back from its key.
    std::vector<Field> Fields(const Record& r, const FormIdMap* formIds = nullptr, const SigFilter* wanted = nullptr,
                              RecordLayout* layout = nullptr, const FormIdCanon* canon = nullptr) const;

    // "Skyrim.esm:012EB7" for a FormID stored in this plugin.
    std::string FormKey(uint32_t formId) const;

    // A record's subrecord bytes, inflated when compressed (into `scratch`).
    bool Body(const Record& r, std::vector<uint8_t>* scratch, const uint8_t** body, size_t* size) const;

    // A record's subrecords in file order: signature and bytes (inflated when the record is compressed; an XXXX
    // size marker is folded into the subrecord it sizes). False when the record cannot be read.
    struct RawSub {
        std::string sig;
        std::vector<uint8_t> bytes;
    };
    bool RawSubrecords(const Record& r, std::vector<RawSub>* out) const;

    // Fields() shows each value through its display transform (the catalog's "disp":
    // "x255", "1/x", ...) instead of as stored. Off by default; never applied when a
    // layout for rebuilding is asked for.
    void SetDisplay(bool on) { display_ = on; }

    const StringTables& strings() const { return strings_; }
    const uint8_t* bytes() const { return data_; }  // the whole file
    size_t size() const { return size_; }

private:
    Plugin() = default;
    bool Parse(std::string* error);
    void Resolve(const std::string& rt, const std::string& fs, const FormIdMap* formIds, Value* v,
                 std::string* path) const;

    std::string name_;
    std::wstring dir_;
    const PatternCatalog* catalog_ = nullptr;
    std::vector<std::string> masters_;
    std::vector<std::string> keyOwners_;  // FormKey owners, UTF-8: the masters, then this plugin
    bool localized_ = false;
    bool display_ = false;
    PluginHeader info_;
    std::vector<Record> records_;
    std::vector<FileNode> nodes_;
    size_t trailing_ = 0;
    std::vector<std::pair<uint32_t, size_t>> byFormId_;  // sorted, into records_
    StringTables strings_;
    // The mapped file.
    std::unique_ptr<platform::MappedFile> map_;  // Open: the file's view (data_ points into it)
    const uint8_t* data_ = nullptr;
    size_t size_ = 0;
    std::vector<uint8_t> owned_;   // FromMemory: the bytes
};

// Walks a decoded value by a dotted path: "damage", "scripts.name",
// "entries[2].level". A name applied to a list applies to every element. A
// name matches a member exactly, else the member of that name in any case.
// Returns every value found.
std::vector<Value> Select(const Value& v, const std::string& path);

// A field path's value in one record (skqe export --fields): every occurrence
// of subrecord `sig` (any case), narrowed by `path` ("", ".damage", "[0].func_idx").
// One value, a list for several, null for none. A leading [n] indexes inside the
// value when an occurrence's value is a list (KWDA[0], CNTO[0]); otherwise it
// picks the n-th occurrence (CTDA[0], LVLO[2], SNAM[1]).
Value GatherField(const std::vector<Field>& fields, const std::string& sig, const std::string& path);

// COED (an item's extra data in a container, leveled list, recipe, NPC or
// quest): the owner's FormID at +0, then at +4 a Global's FormID when the owner
// is an NPC_ and a faction rank otherwise (both programs decide it by the
// owner's form type when they load it). A pattern can't say so, so the
// catalog calls +4 a number; db-build and skqeedit's FormID remap ask this.
constexpr size_t kCoedOwnerOffset = 0;
constexpr size_t kCoedGlobalOrRankOffset = 4;
constexpr const char* kCoedGlobalOrRankPath = "COED.global_variable_or_rank";
enum class CoedSecond { None, Rank, Global, Unknown };
// +4 of 0 or -1 (0xFFFFFFFF) is "none" (no Global, no rank) whatever the
// owner: never a FormID.
constexpr bool CoedSecondIsNone(uint32_t second) { return second == 0 || second == 0xFFFFFFFFu; }
// What +4 (`second`) holds, given the owner's FormID and record type (empty:
// the type could not be found). None for 0 and -1; no owner (0): a number.
CoedSecond CoedSecondKind(uint32_t owner, const std::string& ownerType, uint32_t second);

}  // namespace skqe
