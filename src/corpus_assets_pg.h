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
    // TEST ONLY: called once a BSA is open (mapped), before its files are read (the path read): truncating it here makes
    // its pages unreadable.
    std::function<void(const std::string& path)> afterBsaOpenForTest;
};

struct CorpusAddFilesResult {
    int exitCode = 0;   // 0: every line processed or deliberately skipped; 1: some failed (see the error lines)
    std::string error;  // a failure that stopped the run (the connection, the schema), for stderr
    // Counts, as in the summary line.
    int64_t lines = 0, done = 0, alreadyThere = 0, skipped = 0, errors = 0;
    int64_t newContents = 0, factsWritten = 0, bsasListed = 0, bsaFiles = 0, bytesRead = 0, relinked = 0;
    std::string summary;  // the last JSON line
};

CorpusAddFilesResult CorpusAddFiles(const CorpusAddFilesOptions& opt);

// The extractor version string of the asset readers ("assets N; readers <12 hex>, <12 hex>").
std::string CorpusAssetExtractorVersion(int version = 0);

// Where a file of a mod archive goes in the game's Data folder: `relPath` (arch_out.rel_path, '/' or '\' separated,
// may be empty) and `fileName`. The data root is the topmost folder of the path that directly holds a game folder
// (meshes, textures, sound, scripts, ...: kGameFolders) or, for a plugin, BSA, BA2 or distributor INI (_DISTR, _KID,
// _SWAP, ...), the file itself; a game folder directly under one of the same name, or under another core folder it
// cannot sit in (Sound/sound, DynDOLOD/meshes), is the root's content instead. The folders above the root are the
// installer option, without a last "Data". False when the file is under no data root (docs, fomod, ENB / ReShade
// files at the archive root): then *dataPath and *option are empty. *dataPath is '\' separated, spelled as in the
// archive.
bool CorpusDataPath(const std::string& relPath, const std::string& fileName, std::string* dataPath, std::string* option);

// The content kind of some bytes: from the bytes first, else the file's extension (CorpusKindOfName): dds nif hkx
// bsa ba2 fuz wav xwm lip pex psc tri tga strings plugin other, and 'empty' for no bytes at all (whatever the name).
std::string CorpusContentKind(const uint8_t* d, size_t n, const std::string& fileName);
// The kind a file name's extension suggests (no bytes read: the input filter, the head to keep).
std::string CorpusKindOfName(const std::string& fileName);

}  // namespace skqe
