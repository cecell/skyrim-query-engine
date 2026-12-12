// The header facts `skqe build-assets` reads from one file's bytes, for other writers of the same facts (skqe corpus
// add-files puts them into PostgreSQL). The reading itself is build-assets' own (src/asset_build.cpp), so both write
// the same values; only the row ids differ.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "db_util.h"

namespace skqe {
namespace assets {

// One row of a build-assets detail table: "dds", "tga", "nif", "nif_textures", "audio", "pex", "hkx", "tri",
// "tri_morphs", "lip", "hkx_names" (and with `full`: "nif_refs", "hkx_refs", "pex_form_refs", "pex_lookups"). cells[0] is the file id (0 here); the other cells are in the order of the
// table's columns in assets.db (nif_textures: file_id, idx, block, slot, path, path_id).
struct FactRow {
    std::string table;
    std::vector<Cell> cells;
};

// The extensions build-assets reads facts for: dds tga nif wav xwm fuz lip pex hkx tri.
bool HasFactReader(const std::string& ext);
// How many bytes build-assets first reads of a file with this extension (0 = no reader), and the most it reads when
// the reader asks for more (NIF and audio headers longer than the probe).
size_t FactProbeBytes(const std::string& ext);
size_t FactMaxBytes(const std::string& ext);

// build-assets' reading of one file: `ext` picks the reader, `d`/`n` the bytes, `whole` says they are the whole file,
// `textures` adds nif_textures rows. Returns the text build-assets stores in files.error ('' when fine); `more` set
// when the reader needs more bytes than `n` (then no rows).
// `full` false: the rows of build-assets schema 6 (its tables and columns only). `full` true: schema 7's, every table
// and column: nif_textures also from the sky shaders and NiSourceTexture (cells ..., path, path_id, raw, name), nif_refs
// (file_id, idx, block, field, kind, raw, path, name, path_id), hkx_refs as stored (file_id, idx, kind, raw, path,
// name, path_id, project_file_id; path and the ids NULL), pex with parent_path, pex_form_refs and pex_lookups (their
// columns as in assets.db). What `skqe corpus add-files` stores as extractor "assets 2" (tests pin it).
std::string ReadFileFacts(const std::string& ext, const uint8_t* d, size_t n, bool whole, bool textures,
                          std::vector<FactRow>* rows, bool* more, bool full = false);

}  // namespace assets
}  // namespace skqe
