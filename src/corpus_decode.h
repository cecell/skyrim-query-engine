// One plugin through build-db's decoder in corpus mode (the engine `skqe corpus build --full` runs, src/db_build.cpp
// DecodePlugin with db_build_corpus.inc's owner numbering), handed to a sink instead of SQLite. skqe corpus add
// (src/corpus_pg.h) writes what it gets into PostgreSQL; anything else that wants a plugin's forms, references and
// asset paths keyed without a load order can use it too.
//
// Keys are as in the SQLite corpus: form_key = owner number * 2^24 + object ID (24 bits), where the owner number is
// the caller's number for the plugin a FormID points at (its masters, or itself). The caller chooses the numbers
// (CorpusDecodeInput::ownerNo / masterOwnerNos), so the keys come out in its own numbering.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "db_schema.h"
#include "db_util.h"
#include "pattern_engine.h"

namespace skqe {

// The version of what DecodeCorpusPlugin and corpus add make of a plugin (part of skyrim.extractor.version, with a
// hash of the data files, see CorpusExtractorVersion). BUMP IT whenever the decoded rows change for the same input
// files and data files: a decoder fix, a new or changed table or column, a changed problem code or text rule. Every
// plugin is then decoded again by the next corpus add of its file. Changes that leave the rows as they were (speed,
// messages, refactoring) must not bump it.
constexpr int kCorpusDecoderVersion = 3;  // 2: the per-type tables (skyrim.t_<type>...), subrecord overflow / raw
                                          // 3: stat_mnam and vmad_scripts (one plain name per row, CorpusDecodeSink::AssetName)

// The same for corpus add's reading of string files (skyrim.string_entry: extractor 'skqe-strings', version
// "strings <N>"). Bump it when the rows of the same string file would change.
constexpr int kCorpusStringsVersion = 1;

struct CorpusDecodeInput {
    std::wstring path;                // the plugin file (string tables are looked for beside it, as skqe does)
    int ownerNo = 0;                  // this plugin's own owner number (> 0)
    std::vector<int> masterOwnerNos;  // its masters' owner numbers, in header order (CorpusReadHeader's masters)
    std::string language = "english"; // the string tables read with it (its strings rows)
};

// A plugin's TES4 header as build-db reads it (src/db_build.cpp ReadHeader): what the caller needs before decoding.
struct CorpusHeader {
    bool exists = false;  // the file opened
    bool read = false;    // its TES4 header read
    bool master = false, light = false, localized = false;  // flags, and the .esm / .esl extension
    uint32_t flags = 0;
    bool hasFormVersion = false;
    uint16_t formVersion = 0;
    float hedrVersion = 0;
    uint32_t numRecords = 0, nextObjectId = 0;
    std::string author, description;
    std::vector<std::string> masters;  // UTF-8, header order
    int64_t size = 0;
};
CorpusHeader CorpusReadHeader(const std::wstring& path);

struct CorpusDecodedForm {
    uint32_t index = 0;  // the record's position in the file (1-based: 0 is the TES4 header)
    int64_t key = 0;
    uint32_t storedId = 0, flags = 0;
    uint16_t formVersion = 0;
    char type[4] = {0, 0, 0, 0};
    int64_t parent = -1;  // key of the WRLD / CELL / DIAL it sits in, -1 = none
    std::string edid;
};

// What the decoder hands over, in file order per kind. Every call is from the thread that called DecodeCorpusPlugin.
class CorpusDecodeSink {
public:
    virtual ~CorpusDecodeSink() = default;
    virtual void Form(const CorpusDecodedForm& f) = 0;
    // A FormID inside record `index` (t_form_refs): what it references and the field (skqe's ref_paths type, path).
    virtual void Ref(uint32_t index, int64_t refKey, const std::string& type, const std::string& path) = 0;
    // A file a record names (build-db's asset_refs): normalized path (lower case, '\', from Data), and the field
    // (record type, subrecord; "VMAD" for script names).
    virtual void Asset(uint32_t index, const std::string& type, const std::string& field, const std::string& path) = 0;
    // A subrecord build-db keeps raw (subrecord_raw): `reason` "no pattern" or "did not decode".
    virtual void Raw(int64_t formKey, const std::string& type, const std::string& sig, const std::string& reason) = 0;
    // A compressed record whose data does not inflate (its fields are lost).
    virtual void InflateFailed(uint32_t index) = 0;
    // A string of the plugin's string tables in CorpusDecodeInput::language (kind 0 strings, 1 dl, 2 il).
    virtual void String(int kind, uint32_t id, const std::string& text) = 0;
    // A file name one of the two asset fields the per-type tables hold only as JSON names (build-db schema 20's
    // FillAssetNameTables, from the same CellAssetNames): `mnam` true = STAT.MNAM (idx = the LOD level), false = a VMAD
    // script name (source = the per-type column it is in, 't_acti.vmad_scripts' / 't_qust.vmad_fragments'; idx = its
    // position there). raw = as the plugin stores it, path = its normalized Data path (scripts\<name>.pex for a script;
    // what the plugin says, lower case, when it does not normalize). The default ignores them.
    virtual void AssetName(uint32_t index, bool mnam, const std::string& source, int64_t idx, const std::string& raw,
                           const std::string& path) {
        (void)index;
        (void)mnam;
        (void)source;
        (void)idx;
        (void)raw;
        (void)path;
    }
    // Phase 2 hook (the per-type tables): one row of schema.tables()[table] (cells as build-db binds them: the record's
    // forms.id, FormRowId(0, index), first; child tables then the row's n), table -1 = a subrecord_overflow row
    // (form_key, plugin_no, type, sig, JSON) or -2 = a subrecord_raw row (form_key, plugin_no, type, sig, idx, bytes, reason).
    // The default ignores them.
    virtual void FieldRow(int table, const std::vector<Cell>& cells) {
        (void)table;
        (void)cells;
    }
};

struct CorpusDecodeResult {
    std::string error;    // the plugin could not be read (build-db's load_error); nothing else is valid then
    // The error is about reading, not about the bytes (the file could not be opened or mapped, memory ran out, it
    // changed while read): try again later, store nothing. False = the bytes are not a readable plugin.
    bool transient = false;
    int64_t records = 0;  // records after the TES4 header
    uint32_t crc32 = 0;
};

// The schema build-db (and the corpus) decode with.
void CorpusSchema(const PatternCatalog& catalog, Schema* schema);

// Decodes one plugin, every field of every record with every optional module as `corpus build --full` does, into
// `sink`. COED's global-or-rank FormIDs become references when the owner is an NPC_ of this same plugin (the SQLite
// corpus also knows the other plugins of the corpus).
CorpusDecodeResult DecodeCorpusPlugin(const CorpusDecodeInput& in, const PatternCatalog& catalog, const Schema& schema,
                                      CorpusDecodeSink* sink);

}  // namespace skqe
