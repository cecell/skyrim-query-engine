#include "snapshot.h"

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <map>
#include <set>

#include "sqlite3.h"

namespace skqe {
namespace {

namespace fs = std::filesystem;

std::string Utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

bool Digits(const std::string& s, size_t from, size_t n) {
    if (from + n > s.size()) return false;
    for (size_t i = from; i < from + n; ++i)
        if (!isdigit(static_cast<unsigned char>(s[i]))) return false;
    return true;
}

int Num(const std::string& s, size_t from, size_t n) { return atoi(s.substr(from, n).c_str()); }

std::string Human(int64_t bytes) {
    char b[64];
    if (bytes >= (1ll << 30)) snprintf(b, sizeof(b), "%.2f GB", static_cast<double>(bytes) / (1ll << 30));
    else if (bytes >= (1ll << 20)) snprintf(b, sizeof(b), "%.1f MB", static_cast<double>(bytes) / (1ll << 20));
    else snprintf(b, sizeof(b), "%.1f KB", static_cast<double>(bytes) / 1024.0);
    return b;
}

}  // namespace

bool IsValidStamp(const std::string& s) {
    // YYYY-MM-DD_HHMMSS
    if (s.size() != 17 || s[4] != '-' || s[7] != '-' || s[10] != '_') return false;
    if (!Digits(s, 0, 4) || !Digits(s, 5, 2) || !Digits(s, 8, 2) || !Digits(s, 11, 6)) return false;
    const int month = Num(s, 5, 2), day = Num(s, 8, 2), h = Num(s, 11, 2), m = Num(s, 13, 2), sec = Num(s, 15, 2);
    return month >= 1 && month <= 12 && day >= 1 && day <= 31 && h < 24 && m < 60 && sec < 60;
}

std::string NowStamp() {
    SYSTEMTIME t;
    GetLocalTime(&t);
    char b[32];
    snprintf(b, sizeof(b), "%04d-%02d-%02d_%02d%02d%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    return b;
}

bool ResolveStamp(const std::string& flag, std::string* stamp, std::string* error) {
    std::string s = flag;
    const char* what = "--stamp";
    if (s.empty()) {
        char env[64];
        DWORD n = GetEnvironmentVariableA("SKQE_BUILD_STAMP", env, sizeof(env));
        if (n > 0 && n < sizeof(env)) {
            s = env;
            what = "SKQE_BUILD_STAMP";
        } else if (n >= sizeof(env)) {
            *error = "SKQE_BUILD_STAMP is not a stamp (YYYY-MM-DD_HHMMSS)";
            return false;
        }
    }
    if (s.empty()) {
        *stamp = NowStamp();
        return true;
    }
    if (!IsValidStamp(s)) {
        *error = std::string(what) + " '" + s + "' is not a stamp (YYYY-MM-DD_HHMMSS, e.g. 2026-11-23_141500)";
        return false;
    }
    *stamp = s;
    return true;
}

std::string SanitizeDesc(const std::string& desc) {
    std::string out;
    for (unsigned char c : desc) {
        char x = static_cast<char>(tolower(c));
        if (x == ' ' || x == '\t') x = '-';
        if (!((x >= 'a' && x <= 'z') || (x >= '0' && x <= '9') || x == '-')) continue;
        if (x == '-' && (out.empty() || out.back() == '-')) continue;
        out += x;
    }
    if (out.size() > 40) out.resize(40);
    while (!out.empty() && out.back() == '-') out.pop_back();
    return out;
}

std::wstring SnapshotFileName(const std::string& stamp, const std::string& kind, const std::string& desc) {
    return Widen(stamp + "_" + kind + (desc.empty() ? "" : "_" + desc) + ".db");
}

bool ParseSnapshotName(const std::wstring& fileName, ParsedName* out) {
    const std::string n = Utf8(fileName);
    if (n.size() < 17 + 1 + 5 + 3 || !IsValidStamp(n.substr(0, 17)) || n[17] != '_') return false;
    const size_t dot = n.rfind('.');
    if (dot == std::string::npos || dot < 19) return false;
    const std::string ext = n.substr(dot + 1);
    if (ext != "db" && ext != "txt") return false;
    const std::string mid = n.substr(18, dot - 18);  // kind[_desc]
    std::string kind = mid, desc;
    const size_t us = mid.find('_');
    if (us != std::string::npos) {
        kind = mid.substr(0, us);
        desc = mid.substr(us + 1);
    }
    if (kind != "plugin" && kind != "assets") return false;
    if (us != std::string::npos) {
        if (desc.empty() || desc.size() > 40) return false;
        for (char c : desc)
            if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
    }
    if (out) *out = ParsedName{n.substr(0, 17), kind, desc, ext};
    return true;
}

bool ResolveOutPath(const std::wstring& out, const std::wstring& outputDir, const std::string& kind, const std::string& stamp,
                    const std::string& desc, std::wstring* path, bool* standardName, std::string* error) {
    if (standardName) *standardName = false;
    path->clear();
    std::wstring folder;
    if (out.empty()) {
        if (outputDir.empty()) return true;  // the caller decides
        folder = outputDir;
    } else {
        const DWORD a = GetFileAttributesW(out.c_str());
        if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_DIRECTORY)) {
            *path = out;  // a file path: as before
            return true;
        }
        folder = out;
    }
    std::error_code ec;
    fs::create_directories(folder, ec);
    if (ec && !fs::is_directory(folder)) {
        *error = "cannot create the folder " + Utf8(folder) + ": " + ec.message();
        return false;
    }
    *path = (fs::path(folder) / SnapshotFileName(stamp, kind, desc)).wstring();
    if (standardName) *standardName = true;
    return true;
}

namespace {

// Whether two paths name the same file as far as text goes: full paths, compared without regard to case.
bool SamePathText(const std::wstring& a, const std::wstring& b) {
    std::error_code ec;
    const std::wstring fa = fs::absolute(fs::path(a), ec).lexically_normal().wstring();
    const std::wstring fb = fs::absolute(fs::path(b), ec).lexically_normal().wstring();
    return CompareStringOrdinal(fa.c_str(), static_cast<int>(fa.size()), fb.c_str(), static_cast<int>(fb.size()), TRUE) == CSTR_EQUAL;
}

}  // namespace

std::wstring StatsPath(const std::wstring& db) {
    fs::path p(db);
    fs::path t = p;
    t.replace_extension(L".txt");
    if (SamePathText(t.wstring(), p.wstring())) {  // x.txt or x.TXT: never the database itself
        t = p;
        t.replace_extension(L".stats.txt");
    }
    return t.wstring();
}

// ---------------------------------------------------------------- recycling

namespace {

bool ReadDword(HKEY root, const std::wstring& key, const wchar_t* name, DWORD* v) {
    HKEY h = nullptr;
    if (RegOpenKeyExW(root, key.c_str(), 0, KEY_READ, &h) != ERROR_SUCCESS) return false;
    DWORD type = 0, size = sizeof(DWORD), val = 0;
    const bool ok = RegQueryValueExW(h, name, nullptr, &type, reinterpret_cast<BYTE*>(&val), &size) == ERROR_SUCCESS && type == REG_DWORD;
    RegCloseKey(h);
    if (ok) *v = val;
    return ok;
}

}  // namespace

uint64_t DefaultRecycleCapacity(uint64_t volumeBytes) {
    // Windows' default bin size when the volume has no MaxCapacity value: 10% of the first 40 GB of the volume plus 5% of
    // the rest. Decimal GB here, which is a little smaller than 40 GiB: wrong on the small side is the safe side.
    const uint64_t first = 40ull * 1000 * 1000 * 1000;
    if (volumeBytes <= first) return volumeBytes / 10;
    return first / 10 + (volumeBytes - first) / 20;
}

bool RecycleBlockedByPolicy(int64_t userValue, int64_t machineValue) {
    // Explorer's NoRecycleFiles policy: files are deleted at once. Not present = -1; any value other than 0 counts as set.
    return (userValue != -1 && userValue != 0) || (machineValue != -1 && machineValue != 0);
}

bool PathTooLongForBin(const std::wstring& fullPath) {
    // The shell's delete (and the bin) work with paths shorter than MAX_PATH; a longer one is deleted for good or
    // refused, depending on the Windows version, so it is never offered. A little margin for the bin's own names.
    return fullPath.size() >= MAX_PATH - 12;
}

bool RecycleToBin(const std::wstring& path, std::string* why) {
    std::error_code ec;
    const fs::path full = fs::absolute(path, ec);
    if (PathTooLongForBin(full.wstring())) {
        *why = "its path is longer than the " + std::to_string(MAX_PATH - 12) +
               " characters the shell's Recycle Bin delete handles (Windows would delete it for good); move it by hand";
        return false;
    }
    const int64_t size = static_cast<int64_t>(fs::file_size(full, ec));
    if (ec) {
        *why = "cannot read the size of " + Utf8(path);
        return false;
    }
    {
        const wchar_t* pol = L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\Explorer";
        DWORD u = 0, m = 0;
        const int64_t uv = ReadDword(HKEY_CURRENT_USER, pol, L"NoRecycleFiles", &u) ? static_cast<int64_t>(u) : -1;
        const int64_t mv = ReadDword(HKEY_LOCAL_MACHINE, pol, L"NoRecycleFiles", &m) ? static_cast<int64_t>(m) : -1;
        if (RecycleBlockedByPolicy(uv, mv)) {
            *why = "the NoRecycleFiles policy is set: Windows deletes files at once instead of using the Recycle Bin";
            return false;
        }
    }
    wchar_t root[MAX_PATH] = {};
    if (!GetVolumePathNameW(full.c_str(), root, MAX_PATH)) {
        *why = "cannot find the volume of " + Utf8(path);
        return false;
    }
    if (GetDriveTypeW(root) != DRIVE_FIXED) {
        *why = "its drive has no Recycle Bin";
        return false;
    }
    // The bin's limit on this volume (Explorer's Recycle Bin properties; Windows' default when the volume has none).
    wchar_t guid[MAX_PATH] = {};
    std::wstring key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\BitBucket";
    DWORD nuke = 0, maxMb = 0;
    bool haveMax = false;
    if (GetVolumeNameForVolumeMountPointW(root, guid, MAX_PATH)) {
        const std::wstring g = guid;
        const size_t a = g.find(L'{'), b = g.find(L'}');
        if (a != std::wstring::npos && b != std::wstring::npos) {
            const std::wstring vkey = key + L"\\Volume\\" + g.substr(a, b - a + 1);
            ReadDword(HKEY_CURRENT_USER, vkey, L"NukeOnDelete", &nuke);
            haveMax = ReadDword(HKEY_CURRENT_USER, vkey, L"MaxCapacity", &maxMb);
        }
    }
    DWORD globalNuke = 0;
    if (ReadDword(HKEY_CURRENT_USER, key, L"NukeOnDelete", &globalNuke) && globalNuke) nuke = 1;
    if (nuke) {
        *why = "the Recycle Bin of its drive is set to delete files at once";
        return false;
    }
    ULARGE_INTEGER total = {};
    if (!GetDiskFreeSpaceExW(root, nullptr, &total, nullptr)) {
        *why = "cannot read the size of its drive";
        return false;
    }
    const uint64_t limit = haveMax ? static_cast<uint64_t>(maxMb) * 1024 * 1024 : DefaultRecycleCapacity(total.QuadPart);
    if (static_cast<uint64_t>(size) > limit) {
        *why = "it is bigger than the Recycle Bin allows (" + Human(size) + " > " + Human(static_cast<int64_t>(limit)) + ")";
        return false;
    }
    // The shell's undoable delete; the path ends in two NULs.
    std::wstring from = full.wstring();
    from.push_back(L'\0');
    from.push_back(L'\0');
    SHFILEOPSTRUCTW op = {};
    op.wFunc = FO_DELETE;
    op.pFrom = from.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT | FOF_NOCONFIRMMKDIR;
    const int rc = SHFileOperationW(&op);
    if (rc != 0 || op.fAnyOperationsAborted) {
        char b[64];
        snprintf(b, sizeof(b), "the shell refused (code 0x%X)", rc);
        *why = b;
        return false;
    }
    if (GetFileAttributesW(full.c_str()) != INVALID_FILE_ATTRIBUTES) {
        *why = "the file is still there after the shell's delete";
        return false;
    }
    return true;
}

namespace {

// "<standard db name>.building" / ".early" (and SQLite's -journal / -wal / -shm beside them): what an interrupted build leaves.
bool ParseOrphanName(const std::wstring& fileName, ParsedName* out) {
    std::string n = Utf8(fileName);
    for (const char* tail : {"-journal", "-wal", "-shm"}) {
        const size_t t = std::strlen(tail);
        if (n.size() > t && n.compare(n.size() - t, t, tail) == 0) {
            n.resize(n.size() - t);
            break;
        }
    }
    for (const char* ext : {".building", ".early"}) {
        const size_t e = std::strlen(ext);
        if (n.size() > e && n.compare(n.size() - e, e, ext) == 0) {
            ParsedName pn;
            if (!ParseSnapshotName(Widen(n.substr(0, n.size() - e)), &pn) || pn.ext != "db") return false;
            if (out) *out = pn;
            return true;
        }
    }
    return false;
}

// Old enough (mtime) and not held open by a running build (an exclusive write open succeeds).
bool OrphanIsStale(const fs::path& p, int64_t minAgeSeconds) {
    std::error_code ec;
    const auto mt = fs::last_write_time(p, ec);
    if (ec) return false;
    const auto age = std::chrono::duration_cast<std::chrono::seconds>(fs::file_time_type::clock::now() - mt).count();
    if (age < minAgeSeconds) return false;
    HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;  // in use (or not ours to touch): leave it
    CloseHandle(h);
    return true;
}

bool SamePath(const std::wstring& a, const std::wstring& b) { return !a.empty() && !b.empty() && SamePathText(a, b); }

}  // namespace

PruneResult PruneSnapshots(const std::wstring& dir, int64_t limitBytes, const std::string& keepStamp, const RecycleFn& recycle,
                           const PruneOptions& opt) {
    PruneResult r;
    r.limitBytes = limitBytes;
    if (limitBytes <= 0) return r;
    std::error_code ec;
    int64_t total = 0, inSets = 0;
    struct Item {
        std::wstring path;
        int64_t size = 0;
    };
    std::map<std::string, std::vector<Item>> sets;  // stamp -> files (a std::map sorts the stamps: oldest first)
    std::string newest;                              // the newest stamp with a real snapshot file (an orphan alone does not count)
    for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (!it->is_regular_file(e2)) continue;
        const int64_t size = static_cast<int64_t>(it->file_size(e2));
        if (e2) continue;
        total += size;
        if (it.depth() != 0) continue;
        ParsedName pn;
        if (ParseSnapshotName(it->path().filename().wstring(), &pn)) {
            sets[pn.stamp].push_back({it->path().wstring(), size});
            inSets += size;
            if (pn.stamp > newest) newest = pn.stamp;
        } else if (ParseOrphanName(it->path().filename().wstring(), &pn) && !SamePath(it->path().wstring(), opt.keepFile) &&
                   OrphanIsStale(it->path(), opt.orphanMinAgeSeconds)) {
            sets[pn.stamp].push_back({it->path().wstring(), size});
            inSets += size;
            r.orphans.push_back(it->path().wstring());
        }
    }
    r.folderBytesBefore = total;
    r.folderBytesAfter = total;
    r.notPrunableBytes = total - inSets;
    if (total <= limitBytes) return r;
    // Never touched: this run's set, the set of the file just written, and the newest set in the folder.
    std::set<std::string> keep = {keepStamp, newest};
    ParsedName kp;
    if (!opt.keepFile.empty() && ParseSnapshotName(fs::path(opt.keepFile).filename().wstring(), &kp)) keep.insert(kp.stamp);
    for (auto& [stamp, files] : sets) {
        if (r.folderBytesAfter <= limitBytes) break;
        if (keep.count(stamp)) continue;
        std::sort(files.begin(), files.end(), [](const Item& a, const Item& b) { return a.path < b.path; });
        bool any = false;
        for (const Item& f : files) {
            if (SamePath(f.path, opt.keepFile)) continue;
            std::string why;
            if (!recycle(f.path, &why)) {
                r.warning = "cannot move " + Utf8(fs::path(f.path).filename().wstring()) + " to the Recycle Bin: " + why +
                            "; pruning stopped, nothing was deleted for good";
                return r;
            }
            r.moved.push_back(f.path);
            r.folderBytesAfter -= f.size;
            any = true;
        }
        if (any) ++r.setsMoved;
    }
    if (r.folderBytesAfter > limitBytes) {
        r.warning = "the folder is still over its limit: only the newest set and the set just written are left to remove, and they are never removed";
        if (r.notPrunableBytes > 0) r.warning += " (" + Human(r.notPrunableBytes) + " of the folder is files and folders skqe never removes)";
    }
    return r;
}

// ---------------------------------------------------------------- stats

namespace {

struct Conn {
    sqlite3* db = nullptr;
    ~Conn() {
        if (db) sqlite3_close(db);
    }
};

bool Scalar(sqlite3* db, const std::string& sql, int64_t* v) {
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    const bool ok = sqlite3_step(st) == SQLITE_ROW;
    if (ok) *v = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    return ok;
}

std::string Quoted(const std::string& name) {
    std::string q = "\"";
    for (char c : name) q += c == '"' ? std::string("\"\"") : std::string(1, c);
    return q + "\"";
}

}  // namespace

bool BuildStatsText(const StatsInput& in, std::string* text, std::string* error) {
    Conn c;
    const std::string dbUtf8 = Utf8(in.db);
    if (sqlite3_open_v2(dbUtf8.c_str(), &c.db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        *error = "cannot open " + dbUtf8 + " to count its rows: " + (c.db ? sqlite3_errmsg(c.db) : "out of memory");
        return false;
    }
    std::vector<std::string> tables;
    std::vector<std::pair<std::string, std::string>> indexes;  // table, index
    {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(c.db, "SELECT type, name, tbl_name FROM sqlite_master WHERE name NOT LIKE 'sqlite\\_%' ESCAPE '\\' AND "
                                     "(type = 'table' OR (type = 'index' AND sql IS NOT NULL)) ORDER BY name",
                               -1, &st, nullptr) != SQLITE_OK) {
            *error = std::string("cannot read the schema of ") + dbUtf8 + ": " + sqlite3_errmsg(c.db);
            return false;
        }
        while (sqlite3_step(st) == SQLITE_ROW) {
            const std::string type = reinterpret_cast<const char*>(sqlite3_column_text(st, 0));
            const std::string name = reinterpret_cast<const char*>(sqlite3_column_text(st, 1));
            const std::string tbl = reinterpret_cast<const char*>(sqlite3_column_text(st, 2));
            if (type == "table") tables.push_back(name);
            else indexes.emplace_back(tbl, name);
        }
        sqlite3_finalize(st);
    }
    std::sort(indexes.begin(), indexes.end());

    std::string t;
    auto line = [&](const std::string& s) { t += s + "\n"; };
    std::error_code ec;
    const int64_t fileSize = static_cast<int64_t>(fs::file_size(in.db, ec));

    line("file: " + Utf8(fs::path(in.db).filename().wstring()));
    line("kind: " + in.kind);
    line("stamp: " + in.stamp);
    line("skqe: " + in.version + (in.commit.empty() ? "" : " (commit " + in.commit + ")"));
    line("command line: " + in.commandLine);
    line("settings file: " + in.settingsFile + (in.settingsOverridden ? " (--settings)" : " (default)"));
    for (const auto& l : in.lines) line(l);
    int64_t n = 0;
    if (in.kind == "plugin") {
        // build-db's "load order: N plugins": SkyrimSE.exe (load_order -1) and missing masters (NULL) are not counted.
        if (Scalar(c.db, "SELECT count(*) FROM plugins WHERE load_order >= 0", &n)) line("plugins in the load order: " + std::to_string(n));
    } else {
        std::string counts;
        int64_t roots = 0, archives = 0, files = 0;
        const bool ok = Scalar(c.db, "SELECT count(*) FROM roots", &roots) && Scalar(c.db, "SELECT count(*) FROM archives", &archives) &&
                        Scalar(c.db, "SELECT count(*) FROM files", &files);
        if (ok) line("roots: " + std::to_string(roots) + ", archives: " + std::to_string(archives) + ", files: " + std::to_string(files));
    }
    line("threads: " + (in.threads > 0 ? std::to_string(in.threads) : std::string("default (logical cores - 1)")));
    char b[64];
    snprintf(b, sizeof(b), "%.2f", in.seconds);
    line(std::string("build time: ") + b + " s");
    int warnings = 0;
    for (const auto& p : in.phases) {
        // Progress detail ("  123 file rows ...") and warnings are not phases.
        const size_t close = p.find("] ");
        const std::string body = close == std::string::npos ? p : p.substr(close + 2);
        if (body.rfind("warning:", 0) == 0) {
            ++warnings;
            continue;
        }
        if (body.rfind("  ", 0) == 0) continue;
        line("  " + p);
    }
    if (warnings) line("  warnings: " + std::to_string(warnings) + " (see the build's progress output)");
    line("file size: " + std::to_string(fileSize) + " bytes (" + Human(fileSize) + ")");

    line("# tables");
    int64_t totalRows = 0;
    for (const auto& name : tables) {
        int64_t rows = 0;
        if (Scalar(c.db, "SELECT count(*) FROM " + Quoted(name), &rows)) {
            totalRows += rows;
            line(name + " " + std::to_string(rows));
        } else {
            line(name + " ?");
        }
    }
    line("total rows: " + std::to_string(totalRows));

    // One line per table. (Schema 19 has no <table>_key indexes on the type and child tables.)
    line("# indexes");
    const auto& others = indexes;
    line("total: " + std::to_string(indexes.size()));
    for (size_t i = 0; i < others.size();) {
        std::string l = others[i].first + ":";
        const std::string tbl = others[i].first;
        for (; i < others.size() && others[i].first == tbl; ++i) l += " " + others[i].second;
        line(l);
    }

    if (in.pruned && (in.pruned->limitBytes > 0)) {
        line("# output folder");
        line("limit: " + Human(in.pruned->limitBytes) + ", before: " + Human(in.pruned->folderBytesBefore) + ", after: " +
             Human(in.pruned->folderBytesAfter));
        line("not prunable: " + Human(in.pruned->notPrunableBytes) +
             " (files and folders skqe never removes: other names, subfolders, temp files of a build in progress or under an hour old)");
        for (const auto& o : in.pruned->orphans) line("orphan temp file of an interrupted build: " + Utf8(fs::path(o).filename().wstring()));
        if (in.pruned->moved.empty()) line("moved to the Recycle Bin: none");
        for (const auto& m : in.pruned->moved) line("moved to the Recycle Bin: " + Utf8(fs::path(m).filename().wstring()));
        if (!in.pruned->warning.empty()) line("warning: " + in.pruned->warning);
    }

    line("# comments");
    if (in.comments.empty()) line("none");
    for (const auto& cm : in.comments) line(cm);
    *text = t;
    return true;
}

bool WriteStatsFile(const StatsInput& in, std::wstring* written, std::string* error) {
    std::string text;
    if (!BuildStatsText(in, &text, error)) return false;
    const std::wstring path = StatsPath(in.db);
    if (SamePathText(path, in.db)) {
        *error = "the stats file would be the database itself: " + Utf8(path);
        return false;
    }
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"wb") != 0 || !f) {
        *error = "cannot write " + Utf8(path);
        return false;
    }
    const bool ok = fwrite(text.data(), 1, text.size(), f) == text.size();
    fclose(f);
    if (!ok) {
        *error = "cannot write " + Utf8(path);
        return false;
    }
    if (written) *written = path;
    return true;
}

}  // namespace skqe
