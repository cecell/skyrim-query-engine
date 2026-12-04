#include "db_watch.h"

#include "platform/platform.h"
#include "platform/sqlite_open.h"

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
    return platform::ToUtf8(w);
}

std::wstring Widen(const std::string& s) {
    return platform::FromUtf8(s);
}

std::wstring LowerW(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(towlower(c));
    return s;
}

// No trailing separator (but a root keeps its own), and the system's separators.
std::wstring NoSlash(std::wstring d) {
    const size_t keep = platform::kSep == L'\\' ? 3 : 1;
    while (d.size() > keep && (d.back() == L'\\' || d.back() == L'/')) d.pop_back();
    for (auto& c : d)
        if (c == L'/' || c == L'\\') c = platform::kSep;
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

bool IsDir(const std::wstring& p) { return platform::IsDir(p); }

// A file's bytes as a fingerprint (load-order files are small), "" when absent.
std::string FileFingerprint(const std::wstring& path) {
    FILE* f = platform::OpenFile(path, "rb");
    if (!f) return std::string();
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
bool BeingWritten(const std::wstring& path) { return platform::OpenForWriting(path); }

bool HasExt(const std::wstring& lowerName, const wchar_t* ext) {
    const size_t n = wcslen(ext);
    return lowerName.size() > n && lowerName.compare(lowerName.size() - n, n, ext) == 0;
}

}  // namespace

bool WatchedDbFor(const std::wstring& db, WatchedDb* out, std::string* error) {
    *out = WatchedDb();
    out->path = db;
    sqlite3* d = nullptr;
    if (sqlite3_open_v2(SqlitePath(db).c_str(), &d, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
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
            if (!staging.empty() && LowerW(p).rfind(LowerW(NoSlash(Widen(staging))) + platform::kSep, 0) == 0) continue;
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
    // Stop: a flag the loops wait on, and the folder watchers to wake.
    std::mutex stopLock;
    std::condition_variable stopCv;
    bool stopped = false;
    std::set<platform::DirWatcher*> watchers;
    std::vector<std::thread> threads;

    // Wait up to ms for Stop; true when stopped.
    bool WaitStop(unsigned ms) {
        std::unique_lock<std::mutex> g(stopLock);
        return stopCv.wait_for(g, std::chrono::milliseconds(ms), [&] { return stopped; });
    }
    bool Stopped() {
        std::lock_guard<std::mutex> g(stopLock);
        return stopped;
    }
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
        const std::wstring full = f.dir + platform::kSep + rel;
        const std::wstring lower = LowerW(full);
        for (const auto& ig : ignore)
            if (lower.rfind(ig, 0) == 0) return;  // the database itself, its journal, a .building copy
        const std::wstring relLower = LowerW(rel);
        const bool top = rel.find(platform::kSep) == std::wstring::npos;
        if (!f.onlyFiles.empty()) {
            if (!top || std::find(f.onlyFiles.begin(), f.onlyFiles.end(), relLower) == f.onlyFiles.end()) return;
            s.watched.insert(full);
        } else if (f.pluginInputsOnly) {
            const bool plugin = top && (HasExt(relLower, L".esm") || HasExt(relLower, L".esp") || HasExt(relLower, L".esl") ||
                                        HasExt(relLower, L".bsa"));
            if (!plugin && relLower.rfind(std::wstring(L"strings") + platform::kSep, 0) != 0) return;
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
        platform::DirWatcher w;
        {
            std::lock_guard<std::mutex> g(stopLock);
            if (stopped) return;
            watchers.insert(&w);
        }
        struct Leave {
            Impl* m;
            platform::DirWatcher* w;
            ~Leave() {
                std::lock_guard<std::mutex> g(m->stopLock);
                m->watchers.erase(w);
            }
        } leave{this, &w};
        std::vector<std::wstring> names;
        while (!Stopped()) {
            if (!w.Open(f.dir, f.recursive, static_cast<size_t>(std::max(4096, opt.bufferBytes)))) {
                // gone (a mode switch renames Data): look again shortly
                if (WaitStop(1000)) return;
                continue;
            }
            bool reopen = false;
            while (!reopen) {
                switch (w.Wait(&names)) {
                    case platform::DirWatcher::Result::Woken: return;
                    case platform::DirWatcher::Result::Error: reopen = true; continue;
                    case platform::DirWatcher::Result::Overflow: Notice(db, f, L"", true); continue;  // anything may have changed
                    case platform::DirWatcher::Result::Changes: break;
                }
                if (opt.slowReaderMs > 0 && WaitStop(static_cast<unsigned>(opt.slowReaderMs))) return;
                for (const auto& n : names) Notice(db, f, n, false);
            }
            w.Close();
            if (WaitStop(200)) return;
        }
    }

    void SettleLoop() {
        for (;;) {
            if (Stopped()) return;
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
            for (const auto& name : f.onlyFiles) m.fingerprints[i][LowerW(NoSlash(f.dir) + platform::kSep + name)] = FileFingerprint(NoSlash(f.dir) + platform::kSep + name);
        for (const auto& x : opt.extraFolders) m.opt.dbs[i].folders.push_back(x);
    }
    {
        std::lock_guard<std::mutex> g(m.stopLock);
        m.stopped = false;
    }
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
    {
        std::lock_guard<std::mutex> g(m.stopLock);
        m.stopped = true;
        for (auto* w : m.watchers) w->Wake();
    }
    m.stopCv.notify_all();
    m.cv.notify_all();
    for (auto& t : m.threads)
        if (t.joinable()) {
            if (t.get_id() == std::this_thread::get_id()) t.detach();  // Stop called from the callback
            else t.join();
        }
    m.threads.clear();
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
