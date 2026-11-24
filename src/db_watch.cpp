#include "db_watch.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <map>
#include <mutex>
#include <set>
#include <thread>

#include "asset_build.h"
#include "db_build.h"
#include "sqlite3.h"

namespace skqe {
namespace {

using Clock = std::chrono::steady_clock;

std::string Utf8(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring Widen(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::wstring LowerW(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(towlower(c));
    return s;
}

std::wstring NoSlash(std::wstring d) {
    while (d.size() > 3 && (d.back() == L'\\' || d.back() == L'/')) d.pop_back();
    for (auto& c : d)
        if (c == L'/') c = L'\\';
    return d;
}

std::wstring Parent(const std::wstring& p) {
    const size_t k = p.find_last_of(L"\\/");
    return k == std::wstring::npos ? std::wstring() : p.substr(0, k);
}

std::wstring FileName(const std::wstring& p) {
    const size_t k = p.find_last_of(L"\\/");
    return k == std::wstring::npos ? p : p.substr(k + 1);
}

bool IsDir(const std::wstring& p) {
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

// A file's bytes as a fingerprint (load-order files are small), "" when absent.
std::string FileFingerprint(const std::wstring& path) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) return std::string();
    uint64_t h = 1469598103934665603ULL, n = 0;
    char buf[8192];
    for (size_t got; (got = fread(buf, 1, sizeof(buf), f)) > 0;) {
        for (size_t i = 0; i < got; ++i) {
            h ^= static_cast<unsigned char>(buf[i]);
            h *= 1099511628211ULL;
        }
        n += got;
    }
    fclose(f);
    return std::to_string(h) + ":" + std::to_string(n);
}

// Still open for writing by someone (a deploy in progress): opening it while
// denying writers fails with a sharing violation.
bool BeingWritten(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        CloseHandle(h);
        return false;
    }
    return GetLastError() == ERROR_SHARING_VIOLATION;
}

bool HasExt(const std::wstring& lowerName, const wchar_t* ext) {
    const size_t n = wcslen(ext);
    return lowerName.size() > n && lowerName.compare(lowerName.size() - n, n, ext) == 0;
}

}  // namespace

bool WatchedDbFor(const std::wstring& db, WatchedDb* out, std::string* error) {
    *out = WatchedDb();
    out->path = db;
    sqlite3* d = nullptr;
    if (sqlite3_open_v2(Utf8(db).c_str(), &d, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        sqlite3_close(d);
        *error = "cannot open " + Utf8(db);
        return false;
    }
    auto query = [&](const char* sql, std::vector<std::string>* rows) {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(d, sql, -1, &st, nullptr) != SQLITE_OK) return false;
        while (sqlite3_step(st) == SQLITE_ROW) {
            const unsigned char* t = sqlite3_column_text(st, 0);
            rows->push_back(t ? reinterpret_cast<const char*>(t) : "");
        }
        sqlite3_finalize(st);
        return true;
    };
    auto meta = [&](const char* key) {
        std::vector<std::string> rows;
        const std::string sql = std::string("SELECT value FROM skqe_meta WHERE key = '") + key + "'";
        query(sql.c_str(), &rows);
        return rows.empty() ? std::string() : rows[0];
    };
    std::vector<std::string> t;
    query("SELECT name FROM sqlite_master WHERE type = 'table' AND name IN ('plugins', 'roots')", &t);
    const bool plugins = std::find(t.begin(), t.end(), "plugins") != t.end();
    const bool roots = std::find(t.begin(), t.end(), "roots") != t.end();
    if (!plugins && !roots) {
        sqlite3_close(d);
        *error = Utf8(db) + " is neither a build-db nor a build-assets database";
        return false;
    }
    out->kind = plugins ? DbKind::Plugins : DbKind::Assets;
    const std::wstring data = NoSlash(Widen(meta("data_dir")));
    const std::string source = meta("load_order_source");
    std::vector<std::string> rootPaths;
    if (!plugins) query("SELECT path FROM roots", &rootPaths);
    const std::string staging = plugins ? std::string() : meta("staging_root");
    const std::wstring mo2Instance = NoSlash(Widen(meta("mo2_instance")));
    const bool mo2 = !mo2Instance.empty();
    sqlite3_close(d);
    if (data.empty()) {
        *error = Utf8(db) + " records no Data folder";
        return false;
    }

    auto add = [&](WatchFolder f) {
        f.dir = NoSlash(f.dir);
        if (f.dir.empty() || !IsDir(f.dir)) return;
        for (auto& w : out->folders) {
            if (LowerW(w.dir) != LowerW(f.dir)) continue;
            // The same folder twice: one watch that counts what either would.
            if (w.onlyFiles.empty() || f.onlyFiles.empty()) w.onlyFiles.clear();
            else w.onlyFiles.insert(w.onlyFiles.end(), f.onlyFiles.begin(), f.onlyFiles.end());
            w.recursive = w.recursive || f.recursive;
            w.pluginInputsOnly = w.pluginInputsOnly && f.pluginInputsOnly;
            return;
        }
        out->folders.push_back(std::move(f));
    };
    WatchFolder df;
    df.dir = data;
    df.recursive = true;
    df.pluginInputsOnly = plugins;
    add(df);
    // The load-order file (plugins.txt): only that file, unless it is an MO2 profile (modlist.txt, inis count too).
    if (!source.empty() && source != "--plugins" && source.rfind("every plugin", 0) != 0) {
        const std::wstring lo = Widen(source);
        WatchFolder lf;
        lf.dir = Parent(lo);
        lf.recursive = false;
        if (!mo2) {
            lf.onlyFiles.push_back(LowerW(FileName(lo)));
        } else if (plugins) {  // an MO2 plugin database: the profile's load order and mod list
            lf.onlyFiles.push_back(LowerW(FileName(lo)));
            lf.onlyFiles.push_back(L"modlist.txt");
        }
        add(lf);
    }
    if (plugins && mo2) {  // the plugins of the virtual Data live in the mod folders and Overwrite
        for (const wchar_t* sub : {L"\\mods", L"\\overwrite"}) {
            WatchFolder m;
            m.dir = mo2Instance + sub;
            m.recursive = true;
            m.pluginInputsOnly = true;
            add(m);
        }
    }
    WatchFolder game;  // Skyrim.ccc beside the game: Creation Club load order
    game.dir = Parent(data);
    game.recursive = false;
    game.onlyFiles.push_back(L"skyrim.ccc");
    add(game);
    if (!plugins) {
        if (!staging.empty()) {  // the staging root: a new mod folder appears there
            WatchFolder s;
            s.dir = Widen(staging);
            add(s);
        }
        const std::wstring dataLower = LowerW(data);
        for (const auto& r : rootPaths) {
            std::wstring p = NoSlash(Widen(r));
            if (LowerW(p) == dataLower) continue;
            if (!staging.empty() && LowerW(p).rfind(LowerW(NoSlash(Widen(staging))) + L"\\", 0) == 0) continue;
            WatchFolder s;
            s.dir = mo2 ? Parent(p) : p;  // MO2: the mods folder, so new mods count
            add(s);
        }
    }
    return true;
}

// ---- The watcher ----

struct DbWatcher::Impl {
    WatchOptions opt;
    std::function<void(const WatchChange&)> onPending;
    HANDLE stop = nullptr;
    std::vector<std::thread> threads;
    std::atomic<bool> running{false};

    struct State {
        int64_t files = 0, others = 0;
        bool rescan = false;
        std::vector<std::wstring> sample;
        std::set<std::wstring> paths;    // changed paths to check for writers (capped)
        std::set<std::wstring> watched;  // changed onlyFiles paths: compared by content
    };
    std::mutex m;
    std::vector<State> state;  // per database
    std::vector<std::map<std::wstring, std::string>> fingerprints;  // per database: onlyFiles path -> content
    bool pending = false;
    Clock::time_point last;
    std::condition_variable cv;
    std::vector<std::wstring> ignore;  // lower-case database paths (their own writes)

    void Notice(size_t db, const WatchFolder& f, const std::wstring& rel, bool overflow) {
        std::lock_guard<std::mutex> g(m);
        State& s = state[db];
        last = Clock::now();
        if (overflow) {
            s.rescan = true;
            pending = true;
            cv.notify_all();
            return;
        }
        const std::wstring full = f.dir + L"\\" + rel;
        const std::wstring lower = LowerW(full);
        for (const auto& ig : ignore)
            if (lower.rfind(ig, 0) == 0) return;  // the database itself, its journal, a .building copy
        const std::wstring relLower = LowerW(rel);
        const bool top = rel.find(L'\\') == std::wstring::npos;
        if (!f.onlyFiles.empty()) {
            if (!top || std::find(f.onlyFiles.begin(), f.onlyFiles.end(), relLower) == f.onlyFiles.end()) return;
            s.watched.insert(full);
        } else if (f.pluginInputsOnly) {
            const bool plugin = top && (HasExt(relLower, L".esm") || HasExt(relLower, L".esp") || HasExt(relLower, L".esl") ||
                                        HasExt(relLower, L".bsa"));
            if (!plugin && relLower.rfind(L"strings\\", 0) != 0) return;
            ++s.others;
        } else {
            ++s.others;
        }
        ++s.files;
        if (s.sample.size() < 10 && std::find(s.sample.begin(), s.sample.end(), full) == s.sample.end()) s.sample.push_back(full);
        if (s.paths.size() < 4000) s.paths.insert(full);
        pending = true;
        cv.notify_all();
    }

    void WatchFolderLoop(size_t db, WatchFolder f) {
        std::vector<uint8_t> buf(static_cast<size_t>(std::max(4096, opt.bufferBytes)));
        while (WaitForSingleObject(stop, 0) == WAIT_TIMEOUT) {
            HANDLE dir = CreateFileW(f.dir.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                     nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
            if (dir == INVALID_HANDLE_VALUE) {  // gone (a mode switch renames Data): look again shortly
                if (WaitForSingleObject(stop, 1000) == WAIT_OBJECT_0) return;
                continue;
            }
            OVERLAPPED ov{};
            ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            bool reopen = false;
            while (!reopen) {
                ResetEvent(ov.hEvent);
                DWORD got = 0;
                const DWORD what = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_SIZE |
                                   FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_CREATION;
                if (!ReadDirectoryChangesW(dir, buf.data(), static_cast<DWORD>(buf.size()), f.recursive, what, nullptr, &ov, nullptr)) {
                    if (GetLastError() == ERROR_NOTIFY_ENUM_DIR) Notice(db, f, L"", true);
                    reopen = true;
                    break;
                }
                HANDLE wait[2] = {ov.hEvent, stop};
                if (WaitForMultipleObjects(2, wait, FALSE, INFINITE) != WAIT_OBJECT_0) {
                    CancelIoEx(dir, &ov);
                    GetOverlappedResult(dir, &ov, &got, TRUE);
                    CloseHandle(ov.hEvent);
                    CloseHandle(dir);
                    return;
                }
                if (!GetOverlappedResult(dir, &ov, &got, FALSE)) {
                    if (GetLastError() == ERROR_NOTIFY_ENUM_DIR) Notice(db, f, L"", true);
                    else reopen = true;
                    continue;
                }
                if (opt.slowReaderMs > 0 && WaitForSingleObject(stop, static_cast<DWORD>(opt.slowReaderMs)) == WAIT_OBJECT_0) {
                    CloseHandle(ov.hEvent);
                    CloseHandle(dir);
                    return;
                }
                if (got == 0) {  // the notices didn't fit: anything may have changed
                    Notice(db, f, L"", true);
                    continue;
                }
                for (size_t off = 0;;) {
                    const auto* fi = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(buf.data() + off);
                    Notice(db, f, std::wstring(fi->FileName, fi->FileNameLength / sizeof(wchar_t)), false);
                    if (!fi->NextEntryOffset) break;
                    off += fi->NextEntryOffset;
                }
            }
            CloseHandle(ov.hEvent);
            CloseHandle(dir);
            if (WaitForSingleObject(stop, 200) == WAIT_OBJECT_0) return;
        }
    }

    void SettleLoop() {
        for (;;) {
            if (WaitForSingleObject(stop, 0) == WAIT_OBJECT_0) return;
            std::vector<std::wstring> check;
            {
                std::unique_lock<std::mutex> g(m);
                cv.wait_for(g, std::chrono::milliseconds(200));
                if (!pending) continue;
                if (Clock::now() - last < std::chrono::milliseconds(opt.quietMs)) continue;
                for (const auto& s : state) check.insert(check.end(), s.paths.begin(), s.paths.end());
            }
            // A file still open for writing: the deploy isn't done; wait another quiet period.
            bool busy = false;
            for (const auto& p : check)
                if (BeingWritten(p)) {
                    busy = true;
                    break;
                }
            WatchChange change;
            {
                std::lock_guard<std::mutex> g(m);
                if (busy) {
                    last = Clock::now();
                    continue;
                }
                change.quietSeconds = std::chrono::duration<double>(Clock::now() - last).count();
                for (size_t i = 0; i < state.size(); ++i) {
                    State& s = state[i];
                    // Load-order files rewritten with the same bytes (the game does it at every launch) don't count.
                    bool loChanged = false;
                    for (const auto& w : s.watched) {
                        std::string fp = FileFingerprint(w);
                        std::string& known = fingerprints[i][LowerW(w)];
                        if (fp != known) {
                            known = fp;
                            loChanged = true;
                        }
                    }
                    if (s.rescan || s.others > 0 || loChanged) {
                        DbChange c;
                        c.db = opt.dbs[i].path;
                        c.kind = opt.dbs[i].kind;
                        c.files = s.files;
                        c.rescan = s.rescan;
                        c.sample = s.sample;
                        change.dbs.push_back(std::move(c));
                    }
                    s = State();
                }
                pending = false;
            }
            if (change.dbs.empty()) continue;
            for (const auto& c : change.dbs) {
                std::string line = Utf8(FileName(c.db)) + (c.kind == DbKind::Plugins ? " (plugins): " : " (assets): ");
                line += c.rescan ? "too many changes to list, look again" : std::to_string(c.files) + " change(s)";
                if (!c.sample.empty()) {
                    line += ", e.g. ";
                    for (size_t k = 0; k < c.sample.size() && k < 3; ++k) line += (k ? ", " : "") + Utf8(FileName(c.sample[k]));
                }
                change.summary += line + "\n";
            }
            if (onPending) onPending(change);
        }
    }
};

DbWatcher::DbWatcher() : impl_(std::make_unique<Impl>()) {}
DbWatcher::~DbWatcher() { Stop(); }

bool DbWatcher::Start(const WatchOptions& opt, std::function<void(const WatchChange&)> onPending, std::string* error) {
    Stop();
    if (opt.dbs.empty()) {
        *error = "no database to watch";
        return false;
    }
    Impl& m = *impl_;
    m.opt = opt;
    m.onPending = std::move(onPending);
    m.state.assign(opt.dbs.size(), Impl::State());
    m.fingerprints.assign(opt.dbs.size(), {});
    m.ignore.clear();
    m.pending = false;
    for (size_t i = 0; i < opt.dbs.size(); ++i) {
        m.ignore.push_back(LowerW(opt.dbs[i].path));
        for (auto& f : m.opt.dbs[i].folders)
            for (const auto& name : f.onlyFiles) m.fingerprints[i][LowerW(NoSlash(f.dir) + L"\\" + name)] = FileFingerprint(NoSlash(f.dir) + L"\\" + name);
        for (const auto& x : opt.extraFolders) m.opt.dbs[i].folders.push_back(x);
    }
    m.stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    m.running = true;
    for (size_t i = 0; i < m.opt.dbs.size(); ++i)
        for (auto& f : m.opt.dbs[i].folders) {
            f.dir = NoSlash(f.dir);
            m.threads.emplace_back([&m, i, f] { m.WatchFolderLoop(i, f); });
        }
    m.threads.emplace_back([&m] { m.SettleLoop(); });
    return true;
}

void DbWatcher::Stop() {
    Impl& m = *impl_;
    if (!m.running) return;
    SetEvent(m.stop);
    m.cv.notify_all();
    for (auto& t : m.threads)
        if (t.joinable()) {
            if (t.get_id() == std::this_thread::get_id()) t.detach();  // Stop called from the callback
            else t.join();
        }
    m.threads.clear();
    CloseHandle(m.stop);
    m.stop = nullptr;
    m.running = false;
}

bool DbWatcher::running() const { return impl_->running; }

std::vector<std::wstring> DbWatcher::Folders() const {
    std::vector<std::wstring> out;
    for (const auto& d : impl_->opt.dbs)
        for (const auto& f : d.folders) {
            std::wstring s = f.dir + (f.recursive ? L"\\*" : L"");
            if (!f.onlyFiles.empty()) {
                s += L" (";
                for (size_t k = 0; k < f.onlyFiles.size(); ++k) s += (k ? L", " : L"") + f.onlyFiles[k];
                s += L")";
            } else if (f.pluginInputsOnly) {
                s += L" (plugins, BSAs, Strings)";
            }
            if (std::find(out.begin(), out.end(), s) == out.end()) out.push_back(s);
        }
    return out;
}

bool DbWatcher::Sync(const WatchChange& change, std::string* report, int threads) {
    report->clear();
    bool ok = true;
    for (const auto& c : change.dbs) {
        const auto t0 = Clock::now();
        std::string err, line;
        int rc = 0;
        if (c.kind == DbKind::Plugins) {
            SyncOptions so;
            so.db = c.db;
            so.threads = threads;
            so.quiet = true;
            SyncResult r;
            rc = SyncDb(so, &err, &r);
            line = r.action + (r.reason.empty() ? "" : " (" + r.reason + ")");
            if (r.action == "synced") {
                line += ": " + std::to_string(r.added) + " added, " + std::to_string(r.changed) + " changed, " +
                        std::to_string(r.removed) + " removed, " + std::to_string(r.moved) + " moved";
            }
        } else {
            AssetSyncOptions ao;
            AssetSyncResult r;
            ao.db = c.db;
            ao.threads = threads;
            ao.quiet = true;
            ao.result = &r;
            rc = SyncAssets(ao, &err);
            line = r.rebuilt ? "rebuilt (" + r.reason + ")"
                             : "synced: " + std::to_string(r.added) + " new, " + std::to_string(r.changed) + " changed, " +
                                   std::to_string(r.removed) + " gone files";
        }
        char secs[32];
        snprintf(secs, sizeof(secs), " (%.1f s)", std::chrono::duration<double>(Clock::now() - t0).count());
        if (rc) {
            ok = false;
            line = "failed: " + err;
        }
        *report += Utf8(FileName(c.db)) + ": " + line + secs + "\n";
    }
    return ok;
}

}  // namespace skqe
