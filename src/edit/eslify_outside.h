// ESLification, the files outside the plugins: scripts, configs, FaceGen, voice and SEQ files that name records of the
// renumbered plugin. `skqeedit eslify run` calls RunOutsideFiles once, after the plugins are renumbered and verified,
// and before anything is moved into the out folder.
//
// The contract:
//  - Nothing is written outside `stagingDir` (and, for a log, `projectDir`). The files a run would write go to
//    `stagingDir\<relative path>`, the relative path being the one they get under `outDir` (Data-relative:
//    Scripts\..., Meshes\actors\character\FaceGenData\..., Sound\Voice\..., SEQ\..., a config at its Data path).
//  - The run moves every staged file into `outDir` itself (backing up one it replaces, hashing it, listing it in the
//    manifest); the function only stages and describes.
//  - Reading: each input comes from `outDir` first (an earlier run's output wins), then the loose file in Data, then
//    the archive the game loads last.
//  - `dryRun`: stage nothing; return in `files` what a real run would write (sha256 empty), with the same sources.
//  - A problem that must stop the run goes to `errors` (the run writes nothing into `outDir`); a file that cannot be
//    handled but need not stop it goes to `warnings`; information goes to `notes`; work that cannot be done yet (a SEQ
//    file that is not regenerated) goes to `pending`.
//  - The text lines are shown to the user and kept in the project folder's run.txt.
#pragma once

#include <string>
#include <vector>

#include "edit/formid_map.h"

namespace skqe::edit {

struct OutsideContext {
    std::wstring dataDir;       // the game's Data folder (read only)
    std::wstring outDir;        // the out folder (read; written only by the run's commit)
    std::wstring stagingDir;    // write here (already made, holds the staged plugins)
    std::wstring projectDir;    // this run's project folder (logs: pex_out.log, configs.txt)
    std::wstring loadOrderPath; // plugins.txt, empty when none
    bool allPlugins = false;    // --all-plugins: archives of inactive plugins count too
    bool dryRun = false;
    std::string targetName;     // the renumbered plugin, as Data spells it
    int ownIndex = 0;           // its own master index (the high byte of its FormIDs in its own records)
    const MapDocument* map = nullptr;      // the numbering: rows with old and new object IDs
    std::wstring catalogMapPath;           // the catalog text map (<plugin>_FormIDMap.txt) the run will publish
    std::vector<std::string> dependentsWritten;  // the dependent plugins this run renumbered (names)
    std::wstring pexPath;       // --pex (empty: pex.exe next to skqeedit.exe, else PATH)
    bool noScripts = false;     // --no-scripts
};

struct OutsideFile {
    std::wstring relPath;   // relative to the out folder, backslashes
    std::string kind;       // script, config, facegen, voice, seq
    std::string source;     // out | loose | archive:<name> | generated
    std::string sha256;     // of the staged bytes (empty in a dry run)
};

struct OutsideResult {
    std::vector<OutsideFile> files;
    std::vector<std::string> notes, warnings, errors, pending;
};

// Provided by the outside-files pass. A build without it links the default in skqeedit_eslify_run.inc, which returns an
// empty result (the run then handles plugins only).
OutsideResult RunOutsideFiles(const OutsideContext& ctx);

}  // namespace skqe::edit
