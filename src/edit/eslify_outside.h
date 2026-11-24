// ESLification, the files outside the plugins: what `RunOutsideFiles` takes and gives back.
//
// A compacted plugin leaves behind files that name its records by FormID: compiled scripts that call
// GetFormFromFile, runtime config files (SKSE plugin settings, SPID-style ini files, ...), FaceGen meshes and tints of
// its NPCs, voice files of its dialogue, the seq file of its start-game quests. This is the contract of the pass that
// finds each one, takes the copy the game would load, renumbers it and stages the result.
//
// Every path in these types is a Data-relative path with backslashes ("Scripts\x.pex"); where the case of a path
// matters to a reader, it is the case of the source file (an archive entry is mostly lower case).
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "edit/formid_map.h"

namespace skqe::edit {

enum class OutsideKind { Script = 0, Config = 1, FaceGen = 2, Voice = 3, Seq = 4, Ledger = 5 };
constexpr size_t kOutsideKinds = 6;
// "script", "config", "facegen", "voice", "seq", "ledger" (the record of the configs written, which is not a config itself).
const char* OutsideKindName(OutsideKind k);

// One file the run writes (or, in a dry run, would write) below the staging folder.
struct OutsideFile {
    std::string path;       // Data-relative path of the file as written (for a rename: the new path)
    OutsideKind kind = OutsideKind::Script;
    std::string source;     // where its bytes came from: "out" (the out folder), "loose" (Data), "archive:<file name>"
    std::string sha256;     // of the bytes written, 64 upper-case hex digits; empty when the bytes were not produced
                            // (a dry run of scripts and voice files)
    std::string oldPath;    // for a rename (FaceGen, voice): the Data-relative path it was renamed from; else empty
    bool namedOldTint = false;  // FaceGen mesh: the source mesh named the old tint of its NPC (so the written one must name the new)
    uint64_t size = 0;      // bytes written, 0 when not produced
};

// What the pass is given. Paths are absolute Windows paths. Nothing under dataDir is ever written.
struct OutsideContext {
    std::wstring dataDir;       // the game's Data folder (read only)
    std::wstring outDir;        // the out folder (the overlay): its files win over Data's; read only here
    std::wstring stagingDir;    // where the files are written, at their Data-relative paths; created as needed.
                                // Ignored in a dry run
    std::wstring projectDir;    // the run's project folder: pex_out.log and configs.txt are written here when set
    std::wstring loadOrder;     // plugins.txt (the order of the archives and of pex's scan); may be empty
    bool allPlugins = false;    // archives and plugins that plugins.txt lists without a star count too
    bool dryRun = false;        // find and report everything, write no file
    std::string targetPlugin;   // the plugin that was compacted, "X.esp"
    uint32_t ownIndex = 0;      // the target's own master index in the map (the byte before its object IDs); informative
    const MapDocument* map = nullptr;   // required: the rows say what moved
    std::wstring catalogMapPath;        // the catalog text map (<plugin>_FormIDMap.txt) that pex reads; required
                                        // unless noScripts
    std::wstring pexExe;                // explicit pex.exe; else next to exeDir's exe, else on PATH (FindPexExe)
    std::wstring exeDir;                // the folder of skqeedit.exe: pex.exe and eslify_config_formats.txt are looked for here
    bool noScripts = false;             // do not run pex
    // eslify scan (implies dryRun): a pex.exe or catalog map that is missing is a note, not an error; FaceGen and voice files are listed
    // only when no file with the new name exists in any source; no ledger is made. Nothing is read to be rewritten.
    bool scanMode = false;
    // eslify scan: one DataFiles for every plugin scanned (opened with AddArchivePrefixes of each); the pass uses it instead of its own.
    const class DataFiles* sharedFiles = nullptr;
    // The SEQ file: the plugin to read the start-game quests from. In a real run the RENUMBERED target (the staged copy); in a dry run
    // the source copy (the list is the same size; no bytes are made). Empty: the target's seq file is not looked at (eslify patch and
    // scan: the target is not rewritten there).
    std::wstring seqPluginPath;
    // Plugins the run rewrites whose own seq file might name the target's quests: (plugin name, the target's index in its master list).
    // A seq file of one that holds an entry with that index gets a note: it is not renumbered here.
    std::vector<std::pair<std::string, uint32_t>> seqDependents;
};

// The scripts part of the result, as pex's log tells it.
struct ScriptFindings {
    bool ran = false;
    int pexExitCode = 0;
    std::vector<std::string> patched;     // "<script>: <n> edits"
    std::vector<std::string> notInMap;    // "<script>: <n> literals naming the plugin are not in the map"
    std::vector<std::string> computed;    // "<script>: <n> FormIDs computed at run time (cannot be patched)"
    std::vector<std::string> unreadable;  // "<script> (<source>): <reason>": skipped, never fatal
};

struct OutsideResult {
    std::vector<OutsideFile> files;        // in the order kinds are done: scripts, configs, FaceGen, voice, seq
    std::array<size_t, kOutsideKinds> counts{};  // files of each kind
    std::vector<std::string> notes;        // facts worth printing
    std::vector<std::string> warnings;     // things that will not work once the plugin is light, unreadable scripts, ...
    std::vector<std::string> errors;       // a file that could not be produced: the run must not commit
    std::vector<std::string> configLines;  // the config report, tagged lines (MAP, KEEP, WARN, GAP, FILE, ...)
    std::vector<std::string> pending;      // files this pass cannot regenerate (none today: the seq file is generated)
    std::wstring pexState;                 // the pex state file a real run kept (stateOut); the commit moves it to <out>.pexpatch.state
    ScriptFindings scripts;
    size_t Count(OutsideKind k) const { return counts[static_cast<size_t>(k)]; }
    bool Ok() const { return errors.empty(); }
};

}  // namespace skqe::edit
