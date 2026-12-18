// Standard database snapshots: file names, one stamp for a pair of databases, the stats text file of diagnostic
// mode, and the size limit of the output folder.
//
//   <stamp>_<kind>[_<desc>].db      stamp = YYYY-MM-DD_HHMMSS (local time at build start), kind = plugin | assets,
//                                   desc = --desc (lowercase, [a-z0-9-], at most 40 characters)
//   <same name>.txt                 the stats file (diagnostic mode only)
//
// A "set" is every file of one stamp: the plugin database, the assets database and their .txt files. Sorting the folder
// by name sorts the sets by time.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace skqe {

// "2026-11-23_141500": digits in the right places and a plausible date and time.
bool IsValidStamp(const std::string& s);

// The current local time as a stamp.
std::string NowStamp();

// The stamp of this build: `flag` (--stamp) when not empty, else the SKQE_BUILD_STAMP environment variable, else now.
// False with *error when the one given is not a valid stamp.
bool ResolveStamp(const std::string& flag, std::string* stamp, std::string* error);

// --desc made safe for a file name: lowercase, spaces (and tabs) become '-', anything outside [a-z0-9-] is dropped,
// runs of '-' collapse, '-' at either end goes, at most 40 characters. "" when nothing is left.
std::string SanitizeDesc(const std::string& desc);

// "<stamp>_<kind>[_<desc>].db" (desc already sanitized).
std::wstring SnapshotFileName(const std::string& stamp, const std::string& kind, const std::string& desc);

struct ParsedName {
    std::string stamp, kind, desc, ext;  // ext: "db" or "txt"
};
// Whether a file name (no folder) is a standard snapshot name.
bool ParseSnapshotName(const std::wstring& fileName, ParsedName* out);

// Where a build writes. `out` empty: `outputDir`\<standard name> (the folder is created); `out` an existing folder:
// that folder\<standard name>; `out` anything else: as given (the old behaviour). *path stays empty when out and
// outputDir are both empty (the caller decides what that means). *standardName: the name was made here.
// False with *error when the folder cannot be created.
bool ResolveOutPath(const std::wstring& out, const std::wstring& outputDir, const std::string& kind, const std::string& stamp,
                    const std::string& desc, std::wstring* path, bool* standardName, std::string* error);

// The stats file beside a database: the database's path with .txt instead of its extension (.stats.txt when that
// would be the database itself).
std::wstring StatsPath(const std::wstring& db);

// The second place, when a file that is not the database's stats file is at StatsPath: .stats.txt instead of the
// database's extension.
std::wstring StatsFallbackPath(const std::wstring& db);

// Where the stats file of `db` goes: StatsPath, else StatsFallbackPath. Neither may be an input of the run or an existing
// file other than a stats file of this database (first line "file: <name of db>", second "kind: ..."). *note says why the
// first place was passed over ("" when it was not). False with *error when neither can be written.
bool ChooseStatsPath(const std::wstring& db, const std::vector<std::wstring>& inputs, std::wstring* path, std::string* note,
                     std::string* error);

// ---------------------------------------------------------------- the size limit of the output folder

// Sends one file to the Recycle Bin. False with *why when it cannot go (never deletes it for good). Tests pass a fake.
using RecycleFn = std::function<bool(const std::wstring& path, std::string* why)>;

// The real one: the shell's undoable delete, no UI. Refuses (without touching the file) when the volume has no Recycle
// Bin, it is set to delete at once, or the file is bigger than the bin's size limit, since Windows would delete such
// a file for good.
bool RecycleToBin(const std::wstring& path, std::string* why);

// The pieces of RecycleToBin's checks, callable with plain values (tests):
// Windows' default Recycle Bin size for a volume without a MaxCapacity value: 10% of the first 40 GB plus 5% of the rest
// (computed a little small on purpose).
uint64_t DefaultRecycleCapacity(uint64_t volumeBytes);
// The NoRecycleFiles policy in HKCU / HKLM (the values read, -1 = not present): true when either is set (nonzero).
bool RecycleBlockedByPolicy(int64_t userValue, int64_t machineValue);
// Paths the shell's delete cannot recycle (about MAX_PATH): refused, never offered.
bool PathTooLongForBin(const std::wstring& fullPath);

struct PruneResult {
    std::vector<std::wstring> moved;  // the files sent to the Recycle Bin, oldest set first
    std::string warning;              // why pruning stopped early ("" when it did not)
    int64_t folderBytesBefore = 0, folderBytesAfter = 0, limitBytes = 0;
    int setsMoved = 0;
    int64_t notPrunableBytes = 0;       // bytes in the folder skqe never removes (other names, subfolders, fresh or in-use temp files)
    std::vector<std::wstring> orphans;  // <stamp>_*.db.building / .early files older than an hour and not in use (pruned with their set)
};

struct PruneOptions {
    std::wstring keepFile;               // the file just written, whatever its name: never moved (nor its stamp's set when standard)
    int64_t orphanMinAgeSeconds = 3600;  // a .building / .early temp file is an orphan when this old (and not held open)
};

// When the folder (all files in it, subfolders too) is over `limitBytes`: moves the oldest sets to the Recycle Bin
// until it fits or only the protected sets are left: `keepStamp`'s, the one of opt.keepFile, and the newest set in the
// folder. Only files with a standard snapshot name (and orphan <standard name>.building / .early temp files of an
// interrupted build, see PruneOptions) are ever moved; opt.keepFile never is. A file that cannot go stops the pruning with a warning (nothing is deleted).
// limitBytes <= 0: no limit, nothing happens.
PruneResult PruneSnapshots(const std::wstring& dir, int64_t limitBytes, const std::string& keepStamp, const RecycleFn& recycle,
                           const PruneOptions& opt = {});

// ---------------------------------------------------------------- the stats file

struct StatsInput {
    std::wstring db;                  // the finished database
    std::string kind, stamp;
    std::string version, commit;      // skqe's
    std::string commandLine;
    std::string settingsFile;         // the file in use
    bool settingsOverridden = false;  // --settings
    std::vector<std::string> lines;   // inputs ("data: ...", "load order: ..."), written as given; counts are added from the db
    int threads = 0;                  // 0 = the default (logical cores - 1)
    double seconds = 0;               // the build, start to finish
    std::vector<std::string> phases;  // the progress lines of the build ("[  1.23s] committed")
    std::vector<std::string> comments;
    const PruneResult* pruned = nullptr;
    std::vector<std::wstring> inputs;  // files the run read or was given: never written over
};

// The stats text (reads the database with one read connection, after the commit). False with *error when the database
// cannot be read.
bool BuildStatsText(const StatsInput& in, std::string* text, std::string* error);

// BuildStatsText, written where ChooseStatsPath says; *note as there.
bool WriteStatsFile(const StatsInput& in, std::wstring* written, std::string* error, std::string* note = nullptr);

}  // namespace skqe
