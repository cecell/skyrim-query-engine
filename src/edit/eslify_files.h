// ESLification, the files outside the plugins (implementation: eslify_files.inc, included at the end of eslify.cpp).
//
//   DataFiles      where each Data-relative file comes from: the out folder, the loose file in Data, or the archive the
//                  game loads last
//   configs        runtime config files that name the plugin's records (plugin name + FormID pairs), found and
//                  renumbered with a formats file written in a small template language
//   FaceGen/voice  files named by the FormID of an NPC_ or INFO record: renamed, the FaceGeom mesh's tint path rewritten
//   scripts        compiled scripts, through pex.exe
//   RunOutsideFiles  all of it into a staging folder
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "edit/eslify_outside.h"
#include "edit/formid_map.h"

namespace skqe::edit {

// ---- Sources ------------------------------------------------------------------------------------------------------

// Where a file's bytes live.
struct DataSource {
    enum Kind { None, Out, Loose, Archive } kind = None;
    std::wstring path;     // Out, Loose: the file; Archive: the archive's full path
    std::wstring archive;  // Archive: the archive's file name
    uint32_t entry = 0;    // Archive: the entry
    // "out", "loose", "archive:<file name>"; "" for None.
    std::string Label() const;
};

struct DataFilesOptions {
    std::wstring dataDir;
    std::wstring outDir;     // may be empty
    std::wstring loadOrder;  // plugins.txt; may be empty (then only the game's own archives and none named after a plugin load)
    bool allPlugins = false; // plugins.txt lines without a star count too, so their archives load
    // What to find in archives (an archive's entries are indexed once, only these): paths below these folders, e.g.
    // "sound\voice\x.esp\" (a trailing backslash; case does not matter), and with archiveRootFiles the files of the
    // Data root. Loose files are always found, whatever the prefixes.
    std::vector<std::string> archivePrefixes;
    bool archiveRootFiles = false;
    // Glob patterns (as a config format's `files`, e.g. "**.json") of files to find in archives anywhere in the Data tree: only
    // the entries that match one are indexed.
    std::vector<std::string> archiveGlobs;
    // The folder holding Skyrim.ini / SkyrimCustom.ini for the archive lists (sResourceArchiveList, ...2). Empty: the
    // game's own folder under DocumentsMy Games. Without an ini that sets them, the game's default lists.
    std::wstring iniDir;
    // Keep the bytes of the files read (up to 4 MB each) so that a second Read of the same path does not touch the disk: for a scan
    // that looks at the same config files for every plugin.
    bool cacheReads = false;
};

struct ListedFile {
    std::string path;  // Data-relative, as the winning source spells it
    DataSource source;
};

// The files of a Data-relative path space. The same path in several places: the out folder first (an earlier run's
// output wins), then the loose file in Data, then the archive that loads last. Archives that nothing loads (no active
// plugin names them, unless allPlugins) never count.
class DataFiles {
public:
    DataFiles();
    ~DataFiles();
    DataFiles(const DataFiles&) = delete;
    DataFiles& operator=(const DataFiles&) = delete;

    // Indexes the archives (a BSA that cannot be opened is listed in Warnings() and left out). False with *error when
    // dataDir is not a folder.
    bool Open(const DataFilesOptions& opt, std::string* error);

    // The winning source of `rel` (case-insensitive; slashes of both kinds; a leading "data\" is not special).
    // skipOut: look only at Data (loose, then archives), as if the out folder were empty.
    bool Find(const std::string& rel, DataSource* source, bool skipOut = false) const;
    // Its bytes. False with *error (not found, or unreadable: the reason).
    bool Read(const std::string& rel, std::vector<uint8_t>* bytes, DataSource* source, std::string* error, bool skipOut = false) const;
    // Every file below `prefix` ("" = the Data root; "sound\voice\x.esp\"), each path once with its winning source, sorted
    // by lower-case path. recursive = false: the files directly in it only. Archive entries only below the options'
    // archivePrefixes (or in the root with archiveRootFiles).
    std::vector<ListedFile> List(const std::string& prefix, bool recursive = true) const;

    const std::vector<std::string>& Warnings() const { return warnings_; }
    const std::vector<std::string>& Notes() const { return notes_; }  // e.g. Skyrim.ccc not found
    size_t ArchivesLoaded() const { return archivesLoaded_; }    // archives that count
    size_t ArchivesOpened() const { return archivesOpened_; }
    size_t EntriesIndexed() const { return entries_.size(); }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    DataFilesOptions opt_;
    struct Entry {
        std::string path;  // as stored
        uint32_t archive = 0, entry = 0;
    };
    mutable std::map<std::string, std::vector<uint8_t>> cache_;  // cacheReads: lower-case path (+ "|d" for skipOut) -> bytes
    std::map<std::string, Entry> entries_;  // lower-case path -> the winner (a later archive replaces an earlier one)
    std::vector<std::string> warnings_, notes_;
    size_t archivesLoaded_ = 0, archivesOpened_ = 0;
};

// "Data\Meshes/x\Y.nif" -> "meshes\x\y.nif": lower case, backslashes, no leading backslash.
std::string NormalizeDataPath(const std::string& p);

// ---- Config files -------------------------------------------------------------------------------------------------

// One format of the formats file: which files it reads and how a (plugin, FormID) pair looks in them.
struct ConfigFormat {
    std::string name;
    std::vector<std::string> files;    // path patterns relative to Data, ';' already split: '*' any characters but '\', '**' anything
    std::vector<std::string> entries;  // templates: {fid} {hex} {plugin} {q} {sep} {_} and a space (see DefaultConfigFormatsText)
    std::vector<std::string> regexes;  // raw (ECMAScript) regexes with (?P<plugin>..) and (?P<fid>..) or (?P<hfid>..) groups
    bool caseInsensitive = false;      // the templates' literal text
    // Words that may stand before the plugin name in the text a {plugin} matched, and are not part of the name ("NONE Target.esp").
    // Only these are trimmed (lower case), and each trim is a WARN; any other text before a name makes it another plugin.
    std::vector<std::string> prefixTokens = {"none"};
    std::string commentChars;          // characters that start a comment line
};

struct ConfigFormats {
    std::vector<ConfigFormat> formats;
    std::string origin;  // "built-in" or the file read
};

// The formats file text built in.
const char* DefaultConfigFormatsText();
// Parses a formats file; false with *error (the line) when a template cannot be compiled or a section is incomplete.
bool ParseConfigFormats(const std::string& text, ConfigFormats* out, std::string* error);
// The formats: `eslify_config_formats.txt` in exeDir when it exists, else the built-in text. False with *error when the
// file is there but does not parse (the built-in text is never used then).
bool LoadConfigFormats(const std::wstring& exeDir, ConfigFormats* out, std::string* error);
// The first format whose file patterns match the Data-relative path, or null.
const ConfigFormat* FormatFor(const ConfigFormats& f, const std::string& rel);

// Every file in the folders the formats name, once, by lower-case path (FormatFor says which format, if any, reads it).
std::map<std::string, ListedFile> ConfigCandidates(const DataFiles& files, const ConfigFormats& formats);

// Adds to `dfo` what the pass needs from the archives for `plugin`: seq, FaceGeom, FaceTint, the voice folder, and the folders of every
// config format. A pattern that searches the whole Data tree adds a glob and a line to *warnings (when given).
void AddArchivePrefixes(const std::string& plugin, const ConfigFormats& formats, DataFilesOptions* dfo, std::vector<std::string>* warnings);

struct ConfigFinding {
    std::string tag;   // MAP (an id renumbered), KEEP (a pair of the plugin left as it is), WARN, GAP (the plugin is named where no entry matched)
    size_t line = 0;   // 1-based
    std::string text;  // MAP "0x800 -> 0x801" ; WARN/GAP the reason and the line
};

struct ConfigRemap {
    std::vector<ConfigFinding> findings;
    std::string bytes;     // the renumbered file (equal to the input when nothing changed)
    size_t pairs = 0;      // pairs of the plugin found
    size_t mapped = 0, kept = 0, warned = 0, gaps = 0;
    std::vector<std::pair<size_t, uint32_t>> ids;  // every pair of the plugin: its line (1-based) and the ID it names
    bool changed = false;
};

// Renumbers the pairs of `plugin` (compared case-insensitively) in one file's bytes. Rules per pair: an id above 0xFFFFFF
// warns and stays; an id the map lists gets its new id, written in the old one's style (0x prefix and its case, digit
// case, zero padding, decimal stays decimal); an unlisted id above 0xFFF warns (it will not resolve once the plugin is
// light); anything else stays. A mention of the plugin outside every matched entry (and not in a comment line) is a GAP.
// Every other byte is kept (BOM, line ends). A file in UTF-16 is not read (a WARN).
ConfigRemap RemapConfig(const ConfigFormat& format, const std::string& bytes, const std::string& plugin, const MapDocument& map);

// ---- FaceGen, voice ------------------------------------------------------------------------------------------------

// The strings of a mesh (header table and the strings inside blocks) in the library's order. False with *error.
bool NifAllStrings(const std::vector<uint8_t>& mesh, std::vector<std::string>* out, std::string* error);

// A FaceGeom mesh renumbered: the string that names `...facetint\<plugin>\<old8>.dds` (with or without the leading
// "textures\", either slash) is rewritten with <new8>, the rest of the mesh unchanged; the result is read back and must
// name the new tint and no old one. *tints = how many strings were rewritten (0: the mesh names no tint of that
// NPC; it is returned unchanged). False with *error.
bool RewriteFaceGeom(const std::vector<uint8_t>& mesh, const std::string& plugin, uint32_t oldId, uint32_t newId,
                     std::vector<uint8_t>* out, size_t* tints, std::string* error);

// The new name of a voice file named `<anything>_<old8>_<n>.<fuz|xwm|wav|lip>` when old8 is "00" + a moved INFO's old
// object ID; "" otherwise. `moved`: old object ID -> new object ID.
std::string RenamedVoiceFile(const std::string& fileName, const std::map<uint32_t, uint32_t>& moved);

// A name from an archive or a config listing that is safe to join to a folder: no "." or ".." component, no drive
// letter or other colon, not rooted, not empty, no trailing separator. Either slash.
bool IsSafeDataPath(const std::string& rel);

// RewriteFaceGeom for every moved NPC at once: a string naming the tint of any NPC in `moved` (old object ID -> new)
// is rewritten to that NPC's new ID. The result is read back (every new tint named, no old one left that is not
// itself a new name). *tints = strings rewritten.
bool RewriteFaceGeomAll(const std::vector<uint8_t>& mesh, const std::string& plugin, const std::map<uint32_t, uint32_t>& moved,
                        std::vector<uint8_t>* out, size_t* tints, std::string* error);

// ---- Scripts (pex) ------------------------------------------------------------------------------------------------

// The program names as this system writes them: "pex.exe" / "pex", "skqe-w.exe" / "skqe-w" (used in messages).
std::string PexName();
std::string ProgramName();

// pex.exe: `explicitPath` when it exists, else pex.exe in exeDir, else on PATH. Empty when not found.
std::wstring FindPexExe(const std::wstring& explicitPath, const std::wstring& exeDir);

struct PexOptions {
    std::wstring pexExe;
    std::wstring dataDir;
    std::wstring loadOrder;
    bool allPlugins = false;
    bool dryRun = false;
    std::wstring mapPath;      // the catalog text map
    std::wstring overlayDir;   // the out folder; its Scripts folder is the starting point (may be empty or missing)
    std::wstring logPath;      // pex's log is written here (kept); empty: a temporary file
    std::wstring tempParent;   // where the scratch folder is made; empty: the system temp folder
    std::wstring stateIn;      // pex's state file of the out folder (<out>.pexpatch.state); copied beside the scratch folder when it exists
    std::wstring stateOut;     // where the state file is kept after a real run; empty: not kept
    uint32_t timeoutMs = 30u * 60u * 1000u;  // pex is stopped (killed) after this long
};

struct PexFile {
    std::string path;    // "Scripts\x.pex"
    std::string source;  // "out", "loose", "archive:<name>" (the copy it was made from)
    bool isNew = true;   // false: replaces a copy already in the out folder
    std::vector<uint8_t> bytes;  // empty in a dry run
};

struct PexResult {
    bool ran = false;
    int exitCode = 0;
    std::vector<PexFile> files;        // new or changed
    ScriptFindings findings;
    std::vector<std::string> warnings; // unreadable scripts, ...
    std::vector<std::string> notes;
    std::vector<std::string> errors;   // pex failed for a reason other than unreadable scripts
    std::wstring statePath;            // pex's state file, kept at PexOptions::stateOut after a real run that had no error
};

// Runs `pex patch --out <scratch> --map ..`. The scratch folder starts as a copy of <overlayDir>\Scripts, so a copy the
// out folder already holds is the one pex patches; every file new or changed in it afterwards is returned. A
// non-zero exit that pex's log explains only by unreadable scripts is a warning; any other is an error.
bool RunPexPatch(const PexOptions& opt, PexResult* out);

// Runs a program with both output streams in `outFile`. timedOut: it was still running after timeoutMs and was killed (its
// own process, by handle). False with *error when it cannot start.
bool RunProgram(const std::wstring& exe, const std::vector<std::wstring>& args, const std::wstring& outFile, uint32_t timeoutMs, int* code,
                bool* timedOut, std::string* error);

// What pex's log says (the text of the file): patched / would-patch scripts, skipped ones with their reason codes,
// totals. Exposed for tests.
struct PexLog {
    struct Patched {
        std::string script, origin, source;  // origin: output | loose | archive
        int edits = 0, notInMap = 0, dynamic = 0;
        std::string written;  // the file pex wrote
    };
    struct Skipped {
        std::string script, reason, source, text;
    };
    std::vector<Patched> patched;
    std::vector<Skipped> skipped;
    std::map<std::string, std::string> totals;
};
bool ParsePexLog(const std::string& text, PexLog* out);

// Which of the files found in the scratch folder (lower-case names, relative to its scripts folder) to keep: the *.pex files
// the log lists as patched. Every patched script with no file is an error.
// unchangedLower: patched scripts whose bytes equal the out folder's copy (no error: there is nothing to write). A changed file the
// log does not list goes to *warnings (when given) and is not kept.
void CheckPexOutputs(const PexLog& log, const std::vector<std::string>& producedLower, std::vector<std::string>* keepLower,
                     std::vector<std::string>* errors, const std::vector<std::string>& unchangedLower = {}, std::vector<std::string>* warnings = nullptr);

// ---- SEQ ------------------------------------------------------------------------------------------------------------

// The Data-relative path of a plugin's seq file: "seq\<name without the plugin extension>.seq".
std::string SeqRelPath(const std::string& plugin);

// The old seq file against the list the renumbered plugin gives: every old entry must map through `map` (its object ID to the new
// one; a row with no new ID keeps its ID) to an entry of `newEntries`, and the new list must hold nothing else. `ownIndex` is the
// plugin's own index (the byte the entries start with). One text per difference; empty when the two agree (order is not compared).
std::vector<std::string> SeqDifferences(const std::vector<uint8_t>& oldFile, const std::vector<uint32_t>& newEntries, const MapDocument& map, uint32_t ownIndex);

// ---- The pass -----------------------------------------------------------------------------------------------------------

// Scripts, configs, FaceGen, voice and the SEQ file for ctx.targetPlugin, written below ctx.stagingDir (nothing in a dry
// run). Files already in staging are overwritten. False only when the pass could not start (no map, pex needed and not
// found, an unreadable formats file, Data missing); otherwise problems are in out->errors / warnings.
bool RunOutsideFiles(const OutsideContext& ctx, OutsideResult* out);

}  // namespace skqe::edit
