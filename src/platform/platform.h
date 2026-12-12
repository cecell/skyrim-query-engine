// The operating system, behind one interface: every Win32 / POSIX call skqe makes goes through here
// (platform_win.cpp, platform_posix.cpp; what both share is in platform_common.cpp).
//
// Paths: the rest of skqe keeps its paths as std::wstring (UTF-16 on Windows, UTF-32 on Linux and macOS) and
// std::filesystem::path. Every function here takes a path; on Linux and macOS it is converted to UTF-8 at this
// boundary, '\' becomes '/', and a name that does not exist as spelled is looked up case-insensitively
// (see ResolveCase), because Skyrim's paths are case-insensitive and use '\'. Whether a volume itself ignores case
// (Windows, macOS by default) or not (Linux) is NamesIgnoreCase.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <ctime>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace skqe::platform {

// ---------------------------------------------------------------- text

// UTF-16 / UTF-32 <-> UTF-8. Invalid input becomes U+FFFD (as Windows' converters do).
std::string ToUtf8(std::wstring_view w);
std::wstring FromUtf8(std::string_view s);
// True when the bytes are valid UTF-8 (MB_ERR_INVALID_CHARS).
bool IsUtf8(std::string_view s);
// UTF-8 when the bytes are valid UTF-8, else the system's ANSI code page (Windows) / Windows-1252 (elsewhere).
std::wstring FromUtf8OrAnsi(std::string_view s);
// Bytes in the system's ANSI code page (Windows: CP_ACP) to wide text; Linux: Windows-1252. Empty on failure.
std::wstring FromAnsi(std::string_view s);
// Windows-1252 <-> wide. To1252: a character 1252 lacks becomes Windows' best-fit choice where it has one, else '?'.
std::wstring From1252(std::string_view s);
std::string To1252(std::wstring_view w);
// Bytes in a code page (1252, 1250, 932, ...) to UTF-8, strictly: false when a byte is no character of that code page (or the code
// page is unknown here). Windows: MultiByteToWideChar(MB_ERR_INVALID_CHARS); Linux: iconv.
bool CodePageToUtf8(uint32_t codePage, const uint8_t* bytes, size_t n, std::string* out);
// Lower case by the invariant locale (LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE)).
std::wstring LowerInvariant(std::wstring_view w);
// Ordinal comparison, ignoring case (CompareStringOrdinal(.., TRUE)).
bool EqualsIgnoreCase(std::wstring_view a, std::wstring_view b);
int CompareIgnoreCase(std::wstring_view a, std::wstring_view b);  // _wcsicmp: < 0, 0, > 0
int CompareIgnoreCase(const char* a, const char* b);              // _stricmp

// _wtoi / _wtoi64 / _wtof: leading white space, an optional sign, digits; 0 when there are none.
inline int WToI(const wchar_t* s) {
    const long long v = std::wcstoll(s, nullptr, 10);
    return v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : static_cast<int>(v);
}
inline long long WToI64(const wchar_t* s) { return std::wcstoll(s, nullptr, 10); }
inline double WToF(const wchar_t* s) { return std::wcstod(s, nullptr); }

// ---------------------------------------------------------------- paths

// The path as the system names it: on Linux '\' becomes '/', and each part that does not exist as spelled is
// replaced by the one existing entry with the same name ignoring case (a per-folder index, cached). Parts that
// match nothing stay as given (so a path to a file about to be written resolves its folder only). On Windows the
// path is returned as is.
std::filesystem::path ResolveCase(const std::filesystem::path& p);
// ResolveCase of a path held as a wide string: for opening it with the standard streams (std::ifstream(FsPath(w))).
inline std::filesystem::path FsPath(const std::wstring& w) { return ResolveCase(std::filesystem::path(w)); }
// The path's last component as it is on disk (FindFirstFileW's cFileName; macOS: the name the volume stores, getattrlist, which
// differs from the spelling given on a case-insensitive volume); empty when it does not exist.
std::wstring NameOnDisk(const std::filesystem::path& p);
// Whether the volume holding the path (or the nearest folder above it that exists) treats names that differ only in case as one
// name. Windows: true. macOS: asked per volume (pathconf _PC_CASE_SENSITIVE: APFS and HFS+ ignore case by default, a
// case-sensitive APFS volume does not). Linux: false (ResolveCase still finds a name spelled differently).
bool NamesIgnoreCase(const std::filesystem::path& p);
// The last part of a path, after its last '\' or '/' (both are separators in Skyrim's paths, on every system).
inline std::wstring FileNameOf(const std::wstring& p) {
    const size_t k = p.find_last_of(L"\\/");
    return k == std::wstring::npos ? p : p.substr(k + 1);
}
// Absolute (GetFullPathNameW / the current folder joined and normalised). Separators: '\' on Windows, '/' elsewhere.
std::wstring FullPath(const std::wstring& p);
// A folder's absolute path with exactly one trailing separator (Windows: '/' becomes '\' first). Empty stays empty.
std::wstring FullDir(const std::wstring& d);
// Windows: an absolute drive path of `limit` characters or more in its \\?\ form (backslashes), so it opens at all;
// any other path (and every path elsewhere) as given.
std::wstring LongPath(const std::wstring& p, size_t limit);
// Windows: any absolute path in its \\?\ form (\\server\share becomes \\?\UNC\server\share), so long paths open; one
// already in that form as is. Elsewhere the path as given.
std::wstring ExtendedPath(const std::wstring& p);
// Where a path really is, past junctions and symbolic links (GetFinalPathNameByHandleW / realpath); the path as given when that
// cannot be found.
std::wstring FinalPath(const std::wstring& p);
// The smallest index of a separator in an absolute path that still leaves a folder name before it (3 on Windows, so a drive's root
// is not walked past; 1 elsewhere).
constexpr size_t kMinFolderUp =
#ifdef _WIN32
    3;
#else
    1;
#endif
// The path without a \\?\ (or \\?\UNC\) prefix, for messages.
std::wstring ShownPath(const std::wstring& p);
// MAX_PATH on Windows; a large value elsewhere (no such limit).
constexpr size_t kMaxPath =
#ifdef _WIN32
    260;
#else
    4096;
#endif
// The executables' file name suffix: ".exe" on Windows, none elsewhere.
constexpr const wchar_t* kExeSuffix =
#ifdef _WIN32
    L".exe";
#else
    L"";
#endif
// The separator this system writes in paths it makes ('\\' or '/').
constexpr wchar_t kSep =
#ifdef _WIN32
    L'\\';
#else
    L'/';
#endif
// The first executable called `name` (with the system's executable suffix added when it has none) on PATH; empty when there is none.
std::wstring FindOnPath(const std::wstring& name);
// A path for std::filesystem calls that works for any length: Windows, the absolute path in its \\?\form; Linux, the path resolved as ResolveCase does,
// made absolute. The path as given when it cannot be made absolute.
std::filesystem::path LongFsPath(const std::filesystem::path& p);
// The absolute path a write to `p` reaches, for deciding whether it lands inside a folder (the guards of "never writes into the game
// folder / --data"). Windows: GetFullPathName (what the kernel opens: `..` is collapsed before it sees the path). Linux: the path the
// way open() resolves it: '\' is a separator and a part is looked up ignoring case (ResolveCase), then walked from the root, a
// link replaced by its target (an absolute or a relative one, a dangling one too) at the moment it is met, so `link/..` is the parent
// of what the link points to, never the link's own parent. Parts that do not exist stay as given.
std::wstring KernelPath(const std::wstring& p);
// A Skyrim-relative path (backslashes or slashes) joined under a folder with this system's separator: on Linux '\' is a file name
// character, so a path built as `base / L"SKSE\\Plugins\\a.ini"` would be one name that no guard sees through.
inline std::filesystem::path JoinRel(const std::filesystem::path& base, std::wstring_view rel) {
    std::wstring w(rel);
    for (wchar_t& c : w)
        if (c == L'/' || c == L'\\') c = static_cast<wchar_t>(
#ifdef _WIN32
            L'\\'
#else
            L'/'
#endif
        );
    return base / w;
}
// The executable's own path.
std::wstring ExePath();
// The folder for temporary files, with a trailing separator.
std::wstring TempDir();
// Per-user folders. LocalAppData: %LOCALAPPDATA% (Linux: $XDG_DATA_HOME or ~/.local/share; macOS: $XDG_DATA_HOME or
// ~/Library/Application Support). Config: %LOCALAPPDATA% (Linux: $XDG_CONFIG_HOME or ~/.config; macOS: $XDG_CONFIG_HOME or
// ~/Library/Application Support). Documents: the Documents folder (elsewhere: $XDG_DOCUMENTS_DIR or ~/Documents).
// Empty when unknown.
std::wstring LocalAppDataDir();
// The per-user data folder for the tools' own files. Windows: %LOCALAPPDATA% when it is set (a run can point it elsewhere), else the
// known folder. Linux: LocalAppDataDir(); %LOCALAPPDATA% is never read there (a Windows-style value inherited through WSLENV, Wine or
// Proton is no folder of this system).
std::wstring UserDataDir();
std::wstring ConfigDir();
std::wstring DocumentsDir();
std::wstring HomeDir();

// ---------------------------------------------------------------- environment

// The variable's value; false when it is not set.
bool GetEnv(const char* name, std::wstring* value = nullptr);
bool GetEnvUtf8(const char* name, std::string* value = nullptr);
void SetEnv(const char* name, const std::wstring& value);  // an empty value removes it

// ---------------------------------------------------------------- files

// fopen with a UTF-8 mode ("rb", "wb", ...). nullptr on failure.
FILE* OpenFile(const std::filesystem::path& p, const char* mode);
// fseek / ftell with 64-bit offsets (a file of 2 GB or more: `long` is 32 bits on Windows).
inline int Seek64(FILE* f, int64_t offset, int whence) {
#ifdef _WIN32
    return _fseeki64(f, offset, whence);
#else
    return fseeko(f, static_cast<off_t>(offset), whence);
#endif
}
inline int64_t Tell64(FILE* f) {
#ifdef _WIN32
    return _ftelli64(f);
#else
    return static_cast<int64_t>(ftello(f));
#endif
}
// The 100 ns ticks since 1601-01-01 UTC (FILETIME) of a Unix time and back.
int64_t FileTimeFromUnix(int64_t seconds, int64_t nanoseconds = 0);
int64_t UnixFromFileTime(int64_t fileTime);

struct FileInfo {
    bool isDir = false;
    bool readOnly = false;
    uint64_t size = 0;
    int64_t writeTime = 0;  // FILETIME units, UTC
};
// False when the path does not exist (or cannot be read).
bool Stat(const std::filesystem::path& p, FileInfo* out = nullptr);
// Like Stat, but asks the file itself, not the directory entry that names it: the size and write time come from an open handle
// (Windows: CreateFileW + GetFileInformationByHandle; a hard link's other names can keep a stale size and time in their directory
// entries after the file was rewritten through one name) and the path is followed through links, junctions and symlinks, the way the
// game opens a plugin. POSIX: stat(), which already reads the inode and follows symlinks. False when the path cannot be opened.
bool StatFile(const std::filesystem::path& p, FileInfo* out = nullptr);
bool Exists(const std::filesystem::path& p);
bool IsFile(const std::filesystem::path& p);
bool IsDir(const std::filesystem::path& p);
// The whole file (at most maxBytes: a bigger file fails). writeTime is optional.
bool ReadWholeFile(const std::filesystem::path& p, std::vector<uint8_t>* out, uint64_t maxBytes = UINT64_MAX,
                   int64_t* writeTime = nullptr);
// Up to maxBytes from the start.
bool ReadPrefix(const std::filesystem::path& p, uint64_t maxBytes, std::vector<uint8_t>* out, uint64_t* fileSize = nullptr);
// The peak memory this process has used so far, in bytes: the peak working set on Windows, VmHWM (the peak resident set) on Linux,
// getrusage's ru_maxrss on macOS. 0 when it cannot be read (and on the BSDs): callers print "0" or leave the number out.
uint64_t PeakMemoryBytes();
// Replace `to` with `from` in one step (MoveFileExW(MOVEFILE_REPLACE_EXISTING) / rename).
bool MoveReplacing(const std::filesystem::path& from, const std::filesystem::path& to);
// Move or rename a file or folder; false when `to` exists (MoveFileW / rename after a check).
bool MovePath(const std::filesystem::path& from, const std::filesystem::path& to);
// Rename a file to a place where nothing is, in one step on one volume: false when `to` exists (nothing is replaced, the check and the
// move are one call on Linux: renameat2 RENAME_NOREPLACE; macOS: renamex_np RENAME_EXCL; a change of case only of the last part, on a
// volume that ignores case, is a rename of that entry to itself and is done, as on Windows; a case change of a folder part, a hard
// link of the same file under another name, and any case change on a volume without RENAME_EXCL are refused), and false with ErrorIsCrossDevice(LastError()) when the two are on different
// volumes: it never copies, so a file never shows up half written under its final name (MoveFileW would copy across volumes by itself;
// this is MoveFileExW with no flags).
bool MoveNoCopy(const std::filesystem::path& from, const std::filesystem::path& to);
// A hard link `link` to the existing file `target` (CreateHardLinkW / link).
bool HardLink(const std::filesystem::path& link, const std::filesystem::path& target);
// Delete a file. sharingViolation: set when another program holds it open (Windows only).
bool RemoveFile(const std::filesystem::path& p, bool* sharingViolation = nullptr);
// Whether another program has the file open for writing (Windows: opening it while denying writers fails with a
// sharing violation). Linux has no such check: always false there.
bool OpenForWriting(const std::filesystem::path& p);
// Whether nobody else has the file open (Windows: an exclusive write open succeeds). Linux cannot tell: true when
// the file can be opened for writing.
bool NotInUse(const std::filesystem::path& p);
// A file's identity (BY_HANDLE_FILE_INFORMATION / st_dev and st_ino): two paths name one file (or hard links of it) when volume and
// index are equal. False when the path does not exist.
struct FileIdentity {
    uint64_t volume = 0;
    uint64_t index = 0;
    bool isDir = false;
};
bool IdentityOf(const std::filesystem::path& p, FileIdentity* out);
// The system's error number of the last failed call of this thread (GetLastError / errno), for messages ("error N").
uint32_t LastError();
// Whether an error number from LastError / the functions below says the file or folder is not there.
bool ErrorIsNotFound(uint32_t err);
// Move a file; with replace, an existing `to` is replaced. A file another program holds for a moment (a sharing or lock violation,
// access denied: Windows) is retried for up to maxWaitMs (ten seconds by default). False with *err set (LastError's numbering).
bool MoveFileRetrying(const std::filesystem::path& from, const std::filesystem::path& to, bool replace, uint32_t* err, unsigned maxWaitMs = 10000);
// 0 when the existing file can be opened for writing (a sharing violation is retried for up to ten seconds), else the error number.
uint32_t ProbeWritable(const std::filesystem::path& p);
// Write what the file holds out to the disk (FlushFileBuffers / fsync; macOS: fcntl F_FULLFSYNC, else fsync); false when it cannot be opened.
bool FlushFile(const std::filesystem::path& p);
// The system's text for an error number (FormatMessage / strerror), without a trailing full stop or line end.
std::string ErrorText(uint32_t err);
// Whether a failed move said the two paths are on different volumes (ERROR_NOT_SAME_DEVICE / EXDEV).
bool ErrorIsCrossDevice(uint32_t err);
// Whether the file can be renamed or deleted right now: nobody holds it open without delete sharing (Windows), the folder lets it
// (Linux). The link itself, not what it points to, when it is a link.
bool CanReplaceFile(const std::filesystem::path& p);
// Create one folder; false when it was not created (it exists, or the parent is missing).
bool MakeDir(const std::filesystem::path& p);
bool RemoveDir(const std::filesystem::path& p);
// Set or clear a file's read-only attribute (Linux: the owner's write bit).
bool SetReadOnly(const std::filesystem::path& p, bool readOnly);
// The null device's name for a shell command line: "nul" on Windows, "/dev/null" elsewhere (a string literal: it joins others).
#ifdef _WIN32
#define SKQE_NULL_DEVICE_W L"nul"
#else
#define SKQE_NULL_DEVICE_W L"/dev/null"
#endif
// Set a file's last-write time (FILETIME units).
bool SetWriteTime(const std::filesystem::path& p, int64_t writeTime);

// A read-only view of a whole file, shared with writers (FILE_SHARE_*; on Linux, mmap MAP_PRIVATE).
class MappedFile {
public:
    MappedFile() = default;
    ~MappedFile();
    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;
    // False when the file cannot be opened (*cannotOpen) or mapped. An empty file opens with size 0 and no data.
    bool Open(const std::filesystem::path& p, bool* cannotOpen = nullptr);
    void Close();
    const uint8_t* data() const { return data_; }
    size_t size() const { return size_; }

private:
    const uint8_t* data_ = nullptr;
    size_t size_ = 0;
    void* handle_ = nullptr;  // Windows: the mapping
};

// A file read from start to end (sequential, shared with writers).
class InputFile {
public:
    InputFile() = default;
    ~InputFile();
    InputFile(const InputFile&) = delete;
    InputFile& operator=(const InputFile&) = delete;
    // False with why = "error N" (the system's error number) when it cannot be opened.
    bool Open(const std::filesystem::path& p, std::string* why);
    // Up to n bytes; *got 0 at the end. False on a read error.
    bool Read(uint8_t* dst, size_t n, size_t* got);
    void Close();

private:
    intptr_t h_ = -1;
};

// One entry of a folder listing.
struct DirEntry {
    std::wstring name;
    bool isDir = false;
    bool isLink = false;  // a reparse point / symbolic link (a linked folder is not walked into)
    uint64_t size = 0;
    int64_t writeTime = 0;  // FILETIME units
    uint64_t fileId = 0;    // NTFS file ID / inode
};
// Every entry of a folder but . and .., in the system's order. False when the folder cannot be read.
// volume (optional): the volume serial number / device id.
bool ListDir(const std::filesystem::path& dir, std::vector<DirEntry>* out, uint32_t* volume = nullptr);
// The entries matching a pattern with * and ? (FindFirstFileExW): only the last component may hold wildcards.
// Matching ignores case.
bool ListMatching(const std::filesystem::path& pattern, std::vector<DirEntry>* out);

// Total bytes of the volume holding the path.
bool VolumeSize(const std::filesystem::path& p, uint64_t* total, uint64_t* freeBytes = nullptr);

// Move a file to the Recycle Bin (Linux: the freedesktop.org trash, ~/.local/share/Trash; macOS: the Finder's Trash, through
// NSFileManager). False with a reason
// when it cannot be done undoably; the file is then untouched. When the file is bigger than the bin allows,
// *overLimit is set to that limit (else 0).
bool RecycleFile(const std::filesystem::path& full, uint64_t size, std::string* why, uint64_t* overLimit);
// The longest path RecycleFile accepts (characters), or 0 for no limit.
size_t RecycleMaxPath();

// An exclusive lock on a file that is held until Unlock or destruction (LockFileEx / flock). The file is
// created when missing.
class FileLock {
public:
    FileLock() = default;
    ~FileLock();
    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;
    // wait: block until the lock is free; otherwise false at once when someone else holds it.
    bool Lock(const std::filesystem::path& p, bool wait);
    // A lock file that exists only while it is held (a run lock): taken without waiting, `text` is written into it through the locked
    // handle, and it is deleted when the lock is released or the process dies, with no moment in which another process could hold the
    // name that is being deleted. Windows: opened with no sharing and delete-on-close (a second opener fails with a sharing violation).
    // Linux: flock, the file removed while still locked, and a lock is taken only on a file the path still names (checked after the
    // lock, retried otherwise).
    bool LockTemporary(const std::filesystem::path& p, const std::string& text);
    void Unlock();
    // After a failed Lock / LockTemporary: the system's error number captured at the failing call (LastError's numbering), and whether it
    // said another process holds the lock (a sharing violation / lock violation / EWOULDBLOCK), as opposed to a file that cannot be opened.
    uint32_t Error() const { return error_; }
    bool Held() const { return held_; }

private:
    intptr_t h_ = -1;
    uint32_t error_ = 0;
    bool held_ = false;
    bool temporary_ = false;
    std::filesystem::path path_;  // Linux: the lock file's path, for the removal of a temporary lock
};

// ---------------------------------------------------------------- time, threads

// Milliseconds since an arbitrary start (GetTickCount64).
uint64_t TickMs();
void SleepMs(unsigned ms);
// The current time as FILETIME units (UTC).
int64_t NowFileTime();
// Broken-down time, without the CRT's static buffer.
bool LocalTime(time_t t, std::tm* out);
bool UtcTime(time_t t, std::tm* out);
// Seconds since 1970 of a UTC broken-down time (_mkgmtime / timegm).
time_t TimeFromUtc(std::tm* t);
// Lower the calling thread's priority (background work: walks, scans).
void LowerThreadPriority();
// The current process id.
unsigned ProcessId();

// ---------------------------------------------------------------- processes

// A started child process (or one found by id).
class Process {
public:
    Process() = default;
    ~Process();  // forgets the process; it keeps running
    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;
    // Start a program without a window. args[0] is the program. Output (stdout and stderr) goes to outputFile,
    // created or emptied; with background, it runs at below-normal priority. False when it cannot be started.
    bool Start(const std::vector<std::wstring>& args, const std::wstring& outputFile, bool background, std::string* error);
    // Take hold of a running process by id, when its executable's file name is exeName (ignoring case; on Linux
    // without the .exe). False when no such process runs.
    bool Attach(unsigned pid, const std::wstring& exeName);
    bool Valid() const { return h_ != 0; }
    unsigned Pid() const { return pid_; }
    // True while it runs. When it has ended: false, and *exitCode (when known; -1 for a process not ours).
    bool Running(int* exitCode = nullptr);
    // Wait for it to end; its exit code (-1 unknown).
    int Wait();
    void Forget();

private:
    intptr_t h_ = 0;  // Windows: the process handle; Linux: 1 for a child, 2 for an attached process
    unsigned pid_ = 0;
};

// Run a command line (Windows: CreateProcessW's rules; elsewhere through /bin/sh -c) and wait up to timeoutMs for it.
// stdout and stderr go to outputFile (created or emptied); stdin is inherited. Its exit code, or -1.
int RunCommandLine(const std::wstring& commandLine, const std::filesystem::path& outputFile, unsigned timeoutMs);
// RunCommandLine with the standard streams all redirected: stdin from stdinFile (empty: the null device), stdout to stdoutFile, stderr to
// stderrFile (empty: into stdout's file); the output files are created or emptied. Waits up to timeoutMs; the exit code, or -1.
int RunCommandLineIO(const std::wstring& commandLine, const std::filesystem::path& stdinFile, const std::filesystem::path& stdoutFile,
                     const std::filesystem::path& stderrFile, unsigned timeoutMs);
// Run a program with stdout and stderr in outputFile (created or emptied) and wait up to timeoutMs. The program and what it starts
// run in a group of their own that is killed when it times out (*timedOut set) and when this returns: nothing it left running outlives
// the call. False with *error when it cannot be started; else *exitCode.
bool RunWithTimeout(const std::vector<std::wstring>& args, const std::wstring& outputFile, uint32_t timeoutMs, int* exitCode, bool* timedOut,
                    std::string* error);
// Run a program and wait for it; its exit code (or -1 when it cannot be started). stdout / stderr are inherited.
int RunProcess(const std::vector<std::wstring>& args);
// Run a program (args[0] found on PATH) with its standard output read into *output; stdin and stderr are inherited. Its exit code, or -1.
int RunCaptureArgs(const std::vector<std::wstring>& args, std::string* output);
// Whether input comes from a person: a terminal (Windows: also a mintty / msys pty pipe). Anything else is a script.
bool StdinIsPerson();
// Run a command line through the shell and read its standard output (_wpopen / popen); the exit code.
int RunCapture(const std::wstring& commandLine, std::string* output);

// ---------------------------------------------------------------- console

// stdout / stdin as binary streams (no \n -> \r\n translation): Windows only, a no-op elsewhere.
void SetBinaryStdout();
void SetBinaryStdin();
// Whether stdout / stderr / stdin is a terminal.
bool IsTerminal(FILE* f);
// Call fn (from another thread or a signal handler: it should only set a flag) on Ctrl+C / Ctrl+Break / a console close
// (Windows) or SIGINT / SIGTERM / SIGHUP (POSIX), instead of ending the process.
void OnInterrupt(void (*fn)());
// Text naming the terminal this process runs in (the console window on Windows; the tty, else the session, on Linux):
// state kept per terminal is keyed by it.
std::string TerminalId();
// Make `%ls` print non-ASCII text: Linux sets LC_CTYPE to a UTF-8 locale (C.UTF-8, else en_US.UTF-8), because in the C locale glibc's
// printf drops a whole call that has a wide string above U+007F in it. Windows: nothing. Call it first thing in main.
void InitTextLocale();
// The command line as UTF-8 arguments (Windows: from the wide command line; Linux: argv as given).
std::vector<std::wstring> Arguments(int argc, char** argv);

// ---------------------------------------------------------------- folder watching

// Changes under one folder: ReadDirectoryChangesW / inotify / FSEvents (macOS). Names are relative to the folder, with kSep between
// parts. macOS: one FSEvents stream watches the whole tree (a non-recursive watch drops the names below the first level); Overflow
// comes from the kernel or the stream dropping events, or from more names pending than bufferBytes / 64 (at least 64).
class DirWatcher {
public:
    DirWatcher();
    ~DirWatcher();
    DirWatcher(const DirWatcher&) = delete;
    DirWatcher& operator=(const DirWatcher&) = delete;
    // False when the folder cannot be watched (it is gone).
    bool Open(const std::filesystem::path& dir, bool recursive, size_t bufferBytes);
    enum class Result { Changes, Overflow, Woken, Error };
    // Wait for changes: Changes with the names, Overflow (too many to list: look again), Woken (Wake was called),
    // Error (the folder is gone or the watch broke: open it again).
    Result Wait(std::vector<std::wstring>* names);
    // Make a Wait in another thread return Woken (now, or at once when it starts later).
    void Wake();
    void Close();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// ---------------------------------------------------------------- registry, Steam, the game

// A string value from the registry (an HKEY_CURRENT_USER or HKEY_LOCAL_MACHINE key path). Always empty on Linux.
std::wstring RegistryString(bool currentUser, const wchar_t* key, const wchar_t* value);
// A Windows per-user folder the game and the mod managers use: "LOCALAPPDATA", "APPDATA", "PROGRAMDATA" or "DOCUMENTS"
// (the Documents known folder, where My Games is). On Windows
// the environment variable. On Linux the same folder inside the game's Proton prefix
// (steamapps/compatdata/489830/pfx/drive_c/...) of the first Steam library that has one, else empty. macOS: always
// empty (no Proton there). No trailing separator.
std::wstring GameWindowsFolder(const char* var);
// The Steam library folders (each holds steamapps/), from Steam's libraryfolders.vdf: on Linux ~/.steam/steam,
// ~/.local/share/Steam and the Flatpak install; on macOS ~/Library/Application Support/Steam (the native client, which
// cannot install the game: normally nothing is found there). Empty on Windows (the registry names the game there).
std::vector<std::wstring> SteamLibraries();
// The game's install folder: the registry on Windows; on Linux steamapps/common/Skyrim Special Edition in a Steam
// library. Empty when not found.
std::wstring GameFolder();

// ---------------------------------------------------------------- mapped-file faults

// Run fn(ctx); false when it touched a mapped file whose bytes went away (Windows: EXCEPTION_IN_PAGE_ERROR, caught
// with SEH under MSVC). Elsewhere it just runs fn and returns true.
bool RunGuardingMappedReads(void (*fn)(void*), void* ctx);

// ---------------------------------------------------------------- hashing

// SHA-256 (Windows CNG / a portable implementation).
class Sha256 {
public:
    Sha256();
    ~Sha256();
    Sha256(const Sha256&) = delete;
    Sha256& operator=(const Sha256&) = delete;
    void Add(const uint8_t* p, size_t n);
    std::string Finish();  // 32 raw bytes, or empty on failure

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace skqe::platform
