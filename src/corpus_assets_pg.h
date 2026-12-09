// skqe corpus add-files: the non-plugin files of the NAS mod corpus into PostgreSQL (schema `skyrim` of database
// `corpus`), in batches. Design and tables: shared-skyrim-assets/docs/corpus-pg/DESIGN.md and schema.sql.
//
// Input: one line per file, "<arch_out_id>\t<path on the share>". For each file: SHA-256 and CRC-32 in one read;
// skyrim.content (kind from the bytes, else the extension) and skyrim.file_content (the Data-relative game path and
// the installer folder); when the content is new or its extraction is not at the current version, its header facts
// (build-assets' readers: src/asset_facts.h) into the asset_* tables; a BSA: skyrim.bsa and every file in it
// (skyrim.bsa_file, each with its own content and facts), once per BSA content. Plugins (corpus add's job) and macOS
// "._" files are skipped.
//
// Built only with SKQE_PG (libpq); without it CorpusAddFiles says that PostgreSQL support is not built.
#pragma once

#include <cstdint>
#include <functional>
#include <set>
#include <string>

namespace skqe {

// The asset readers' version: bump it whenever the rows written for the same bytes change (a reader pin, the kind
// rules, the column mapping, the Data path rules). skyrim.extractor.version of every asset extractor is
// "assets <N>; readers <beth-asset-metadata commit>, <bsa-reader commit>" (12 hex digits each).
constexpr int kAssetDecoderVersion = 1;

struct CorpusAddFilesOptions {
    std::string conninfo;                      // as CorpusPgConninfo resolved it
    std::string shareRoot = "/volume1/Games";  // a relative path of the input is read under it
    int threads = 0;                           // reader threads; 0 = the logical cores less two (1 to 16)
    std::set<std::string> kinds;               // only files of these kinds (by extension); empty = all
    std::string skqeBuild;                     // skqe's version + commit: information only (extractor description)
    int assetVersionForTest = 0;               // TEST ONLY: > 0 replaces kAssetDecoderVersion
    size_t batchFiles = 2000;                  // files per write transaction (the writer also flushes by size)
    // The input lines: true and the next line in *line, false at the end.
    std::function<bool(std::string* line)> nextLine;
    // Where the JSON lines (progress, summary) and the error lines ("<arch_out_id>\t<reason>") go.
    std::function<void(const std::string&)> out, err;
    // TEST ONLY: called before a file is opened; false = the read fails (a transient error).
    std::function<bool(int64_t archOutId)> readOkForTest;
};

struct CorpusAddFilesResult {
    int exitCode = 0;   // 0: every line processed or deliberately skipped; 1: some failed (see the error lines)
    std::string error;  // a failure that stopped the run (the connection, the schema), for stderr
    // Counts, as in the summary line.
    int64_t lines = 0, done = 0, alreadyThere = 0, skipped = 0, errors = 0;
    int64_t newContents = 0, factsWritten = 0, bsasListed = 0, bsaFiles = 0, bytesRead = 0;
    std::string summary;  // the last JSON line
};

CorpusAddFilesResult CorpusAddFiles(const CorpusAddFilesOptions& opt);

// The extractor version string of the asset readers ("assets N; readers <12 hex>, <12 hex>").
std::string CorpusAssetExtractorVersion(int version = 0);

// Where a file of a mod archive goes in the game's Data folder: `relPath` (arch_out.rel_path, '/' or '\' separated,
// may be empty) and `fileName`. False when it is not game data (fomod and docs files): then *dataPath and *option are
// empty. Otherwise *dataPath is the Data-relative path, '\' separated, as spelled in the archive ('Data/' and the
// installer folders before it removed), and *option the installer folder ('' when none).
bool CorpusDataPath(const std::string& relPath, const std::string& fileName, std::string* dataPath, std::string* option);

// The content kind of a file from its first bytes, else its extension: dds nif hkx bsa ba2 fuz wav xwm lip pex psc tri
// tga strings plugin other.
std::string CorpusContentKind(const uint8_t* d, size_t n, const std::string& fileName);

}  // namespace skqe
