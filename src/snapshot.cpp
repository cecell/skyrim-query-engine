#include "snapshot.h"
#include "side_files.h"

#include "platform/platform.h"
#include "platform/sqlite_open.h"
#include "platform/fs.h"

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
    return platform::ToUtf8(w);
}

std::wstring Widen(const std::string& s) {
    return platform::FromUtf8(s);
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
    std::tm t{};
    platform::LocalTime(std::time(nullptr), &t);
    char b[64];  // (room for the widest ints: -Werror=format-truncation)
    snprintf(b, sizeof(b), "%04d-%02d-%02d_%02d%02d%02d", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min,
             t.tm_sec);
    return b;
}

bool ResolveStamp(const std::string& flag, std::string* stamp, std::string* error) {
    std::string s = flag;
    const char* what = "--stamp";
    if (s.empty()) {
        std::string env;
        const bool set = platform::GetEnvUtf8("SKQE_BUILD_STAMP", &env) && !env.empty();
        if (set && env.size() < 64) {
            s = env;
            what = "SKQE_BUILD_STAMP";
        } else if (set) {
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
        if (!platform::IsDir(out)) {
            *path = out;  // a file path: as before
            return true;
        }
        folder = out;
    }
    std::error_code ec;
    skqe::pfs::create_directories(folder, ec);
    if (ec && !skqe::pfs::is_directory(folder)) {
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
    const std::wstring fa = skqe::pfs::absolute(fs::path(a), ec).lexically_normal().wstring();
    const std::wstring fb = skqe::pfs::absolute(fs::path(b), ec).lexically_normal().wstring();
    return platform::EqualsIgnoreCase(fa, fb);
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

std::wstring StatsFallbackPath(const std::wstring& db) {
    fs::path t(db);
    t.replace_extension(L".stats.txt");
    return t.wstring();
}

bool ChooseStatsPath(const std::wstring& db, const std::vector<std::wstring>& inputs, std::wstring* path, std::string* note,
                     std::string* error) {
    const std::wstring name = platform::FileNameOf(db);
    const bool anyCase = platform::NamesIgnoreCase(fs::path(db));
    const auto isOwn = [&](const std::string& head) {
        const size_t end = head.find('\n');
        if (end == std::string::npos || head.compare(0, 6, "file: ") != 0) return false;
        std::string first = head.substr(6, end - 6);
        if (!first.empty() && first.back() == '\r') first.pop_back();
        const std::wstring theirs = platform::FromUtf8(first.c_str());
        return (anyCase ? platform::EqualsIgnoreCase(theirs, name) : theirs == name) && head.compare(end + 1, 6, "kind: ") == 0;
    };
    const std::wstring first = StatsPath(db), second = StatsFallbackPath(db);
    std::string firstWhy, secondWhy;
    if (note) note->clear();
    if (!SameFilePath(first, db) && MayWriteSideFile(first, inputs, isOwn, &firstWhy)) {
        *path = first;
        return true;
    }
    if (firstWhy.empty()) firstWhy = Utf8(first) + " is the database itself";
    if (second != first && !SameFilePath(second, db) && MayWriteSideFile(second, inputs, isOwn, &secondWhy)) {
        *path = second;
        if (note) *note = firstWhy;
        return true;
    }
    *error = "not written: " + firstWhy + (secondWhy.empty() ? std::string() : "; " + secondWhy);
    return false;
}

// ---------------------------------------------------------------- recycling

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
    const size_t max = platform::RecycleMaxPath();
    return max != 0 && fullPath.size() >= max;
}

bool RecycleToBin(const std::wstring& path, std::string* why) {
    std::error_code ec;
    const fs::path full = skqe::pfs::absolute(path, ec);
    if (PathTooLongForBin(full.wstring())) {
        *why = "its path is longer than the " + std::to_string(platform::RecycleMaxPath()) +
               " characters the shell's Recycle Bin delete handles (Windows would delete it for good); move it by hand";
        return false;
    }
    const int64_t size = static_cast<int64_t>(skqe::pfs::file_size(platform::ResolveCase(full), ec));
    if (ec) {
        *why = "cannot read the size of " + Utf8(path);
        return false;
    }
    uint64_t limit = 0;
    if (!platform::RecycleFile(full, static_cast<uint64_t>(size), why, &limit)) {
        if (limit)
            *why = "it is bigger than the Recycle Bin allows (" + Human(size) + " > " + Human(static_cast<int64_t>(limit)) + ")";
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
    const auto mt = skqe::pfs::last_write_time(p, ec);
    if (ec) return false;
    const auto age = std::chrono::duration_cast<std::chrono::seconds>(fs::file_time_type::clock::now() - mt).count();
    if (age < minAgeSeconds) return false;
    return platform::NotInUse(p);  // in use (or not ours to touch): leave it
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
    for (fs::recursive_directory_iterator it(skqe::platform::ResolveCase(dir), fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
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
    if (!opt.keepFile.empty() && ParseSnapshotName(platform::FileNameOf(opt.keepFile), &kp)) keep.insert(kp.stamp);
    for (auto& [stamp, files] : sets) {
        if (r.folderBytesAfter <= limitBytes) break;
        if (keep.count(stamp)) continue;
        std::sort(files.begin(), files.end(), [](const Item& a, const Item& b) { return a.path < b.path; });
        bool any = false;
        for (const Item& f : files) {
            if (SamePath(f.path, opt.keepFile)) continue;
            std::string why;
            if (!recycle(f.path, &why)) {
                r.warning = "cannot move " + Utf8(platform::FileNameOf(f.path)) + " to the Recycle Bin: " + why +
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
    if (sqlite3_open_v2(SqlitePath(in.db).c_str(), &c.db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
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
    const int64_t fileSize = static_cast<int64_t>(skqe::pfs::file_size(in.db, ec));

    line("file: " + Utf8(platform::FileNameOf(in.db)));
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
        for (const auto& o : in.pruned->orphans) line("orphan temp file of an interrupted build: " + Utf8(platform::FileNameOf(o)));
        if (in.pruned->moved.empty()) line("moved to the Recycle Bin: none");
        for (const auto& m : in.pruned->moved) line("moved to the Recycle Bin: " + Utf8(platform::FileNameOf(m)));
        if (!in.pruned->warning.empty()) line("warning: " + in.pruned->warning);
    }

    line("# comments");
    if (in.comments.empty()) line("none");
    for (const auto& cm : in.comments) line(cm);
    *text = t;
    return true;
}

bool WriteStatsFile(const StatsInput& in, std::wstring* written, std::string* error, std::string* note) {
    std::string text;
    if (!BuildStatsText(in, &text, error)) return false;
    std::wstring path;
    if (!ChooseStatsPath(in.db, in.inputs, &path, note, error)) return false;
    FILE* f = platform::OpenFile(path, "wb");
    if (!f) {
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
