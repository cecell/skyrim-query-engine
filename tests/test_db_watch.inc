// The database watcher (src/db_watch.h) on a scratch load order in %TEMP%:
// a change is reported once the folder is quiet, syncing it gives what a
// fresh build gives; an identical plugins.txt rewrite and files a plugin
// database doesn't read are no change; a burst too big for the notice buffer
// is one "look again" report; a file still open for writing holds the report
// back; an asset database sees what the plugin database ignores. Uses the
// fixture of test_db_sync.inc. Settings go to a temp folder.
#include <chrono>
#include <condition_variable>
#include <mutex>

#include "asset_build.h"
#include "db_watch.h"
#include "settings.h"

namespace watchtest {

namespace fs = std::filesystem;
using synctest::passed;

struct Inbox {
    std::mutex m;
    std::condition_variable cv;
    std::vector<skqe::WatchChange> got;
    std::vector<std::chrono::steady_clock::time_point> when;
    void Push(const skqe::WatchChange& c) {
        std::lock_guard<std::mutex> g(m);
        got.push_back(c);
        when.push_back(std::chrono::steady_clock::now());
        cv.notify_all();
    }
    // Waits until there are `n` reports or `ms` passed; the count.
    size_t Wait(size_t n, int ms) {
        std::unique_lock<std::mutex> g(m);
        cv.wait_for(g, std::chrono::milliseconds(ms), [&] { return got.size() >= n; });
        return got.size();
    }
    size_t Count() {
        std::lock_guard<std::mutex> g(m);
        return got.size();
    }
};

inline void Trace(const char* what) {
    if (getenv("SKQE_TEST_TRACE")) fprintf(stderr, "watch step: %s\n", what);
}

inline bool Mentions(const skqe::WatchChange& c, const wchar_t* name) {
    for (const auto& d : c.dbs)
        for (const auto& s : d.sample)
            if (s.find(name) != std::wstring::npos) return true;
    return false;
}

inline void SameAsFresh(synctest::Fixture& fx, const fs::path& db, const char* what) {
    const fs::path fresh = fx.dir / "fresh.db";
    SYNC_CHECK(fx.Build(fresh) == 0, what);
    std::string report;
    const bool same = skqe::CompareDbs(db.wstring(), fresh.wstring(), &report, 2);
    if (!same) fprintf(stderr, "watch test %s:\n%s", what, report.c_str());
    SYNC_CHECK(same, what);
}

inline void Run(const std::wstring& patterns) {
    synctest::Fixture fx;
    const std::wstring tmp = skqe::platform::TempDir();
    fx.dir = fs::path(tmp) / (L"skqe_tests_watch_" + std::to_wstring(skqe::platform::ProcessId()));
    std::error_code ec;
    tfs::remove_all(fx.dir, ec);
    fx.data = fx.dir / "Data";
    fx.lo = fx.dir / "plugins.txt";
    fx.patterns = patterns;
    tfs::create_directories(fx.data);
    synctest::Seed(fx);
    const fs::path db = fx.dir / "watch.db";
    SYNC_CHECK(fx.Build(db) == 0, "watch: build");

    // Settings: in a folder of the test's own.
    skqe::platform::SetEnv("SKQE_SETTINGS_DIR", (fx.dir / "settings").wstring().c_str());
    std::string err;
    SYNC_CHECK(skqe::GetSetting("watch.mode").empty(), "watch: no setting yet");
    SYNC_CHECK(skqe::SetSetting("watch.mode", "auto", &err), "watch: set");
    SYNC_CHECK(skqe::GetSetting("watch.mode") == "auto", "watch: read back");
    SYNC_CHECK(skqe::SetSetting("watch.mode", "ask", &err) && skqe::GetSetting("watch.mode") == "ask", "watch: changed");

    skqe::WatchedDb wd;
    SYNC_CHECK(skqe::WatchedDbFor(db.wstring(), &wd, &err), "watch: folders");
    SYNC_CHECK(wd.kind == skqe::DbKind::Plugins && wd.folders.size() == 2, "watch: Data + the load order's folder");

    skqe::WatchOptions wo;
    wo.dbs = {wd};
    wo.quietMs = 400;
    Inbox inbox;
    skqe::DbWatcher w;
    SYNC_CHECK(w.Start(wo, [&](const skqe::WatchChange& c) { inbox.Push(c); }, &err), "watch: start");
    skqe::platform::SleepMs(300);

    Trace("edit");
    // An edited plugin: one report after the quiet period; syncing it gives a fresh build's rows.
    {
        synctest::Spec a = fx.specs["A.esp"];
        a.weapons[0].damage = 21;
        const auto t0 = std::chrono::steady_clock::now();
        fx.Put("A.esp", a);
        SYNC_CHECK(inbox.Wait(1, 10000) == 1, "watch: edit reported");
        if (inbox.Count() >= 1) {
            const double latency = std::chrono::duration<double>(inbox.when[0] - t0).count();
            printf("watch: edit reported %.2f s after the write (quiet period 0.4 s)\n", latency);
            SYNC_CHECK(Mentions(inbox.got[0], L"A.esp"), "watch: names A.esp");
            std::string report;
            const auto s0 = std::chrono::steady_clock::now();
            SYNC_CHECK(w.Sync(inbox.got[0], &report), "watch: sync");
            printf("watch: %s", report.c_str());
            printf("watch: sync %.2f s\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - s0).count());
            SYNC_CHECK(report.find("synced") != std::string::npos, "watch: synced");
        }
        SameAsFresh(fx, db, "watch: after the edit");
    }

    Trace("same plugins.txt");
    // plugins.txt written again with the same lines (the game does it at launch): nothing to report.
    fx.WriteLoadOrder();
    SYNC_CHECK(inbox.Wait(2, 2000) == 1, "watch: identical plugins.txt is no change");

    // A file the plugin database doesn't read.
    synctest::WriteBytes(fx.data / "meshes" / "x.nif", {1, 2, 3});
    SYNC_CHECK(inbox.Wait(2, 2000) == 1, "watch: a mesh is no plugin change");

    Trace("reorder");
    // A reorder: reported and synced.
    std::swap(fx.active[3], fx.active[4]);
    fx.WriteLoadOrder();
    SYNC_CHECK(inbox.Wait(2, 10000) == 2, "watch: reorder reported");
    if (inbox.Count() >= 2) {
        SYNC_CHECK(Mentions(inbox.got[1], L"plugins.txt"), "watch: names plugins.txt");
        std::string report;
        SYNC_CHECK(w.Sync(inbox.got[1], &report), "watch: sync reorder");
        SameAsFresh(fx, db, "watch: after the reorder");
    }

    Trace("open file");
    // A file still open for writing (a deploy in progress) holds the report back until it is closed.
#ifdef _WIN32
    {
        const fs::path z = fx.data / "Z.esp";
        HANDLE h = CreateFileW(z.wstring().c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        DWORD n = 0;
        WriteFile(h, "TES4", 4, &n, nullptr);
        SYNC_CHECK(inbox.Wait(3, 1500) == 2, "watch: nothing while a file is being written");
        CloseHandle(h);
        SYNC_CHECK(inbox.Wait(3, 10000) == 3, "watch: reported once it is closed");
        tfs::remove(z, ec);
        inbox.Wait(4, 3000);  // its removal: another report
    }
#else
    fprintf(stderr, "skipped: watch: a file held open for writing (Linux has no sharing modes to see it by)\n");
#endif
    w.Stop();

    Trace("burst");
    // A burst too big for the notice buffer (a mod manager deploying thousands of files): one report, "look again".
    {
        skqe::WatchOptions small = wo;
        small.bufferBytes = 4096;
        small.slowReaderMs = 300;  // the reader falls behind, as on a busy disk
        // The real quiet time, not the suite's 400 ms: writing 3000 files can stall for more than 400 ms (antivirus on a CI
        // runner), which is a real pause in the burst and would rightly give two reports.
        small.quietMs = 3000;
        Inbox burst;
        skqe::DbWatcher w2;
        SYNC_CHECK(w2.Start(small, [&](const skqe::WatchChange& c) { burst.Push(c); }, &err), "watch: start small");
        skqe::platform::SleepMs(300);
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < 3000; ++i) {
            std::ofstream(tfs::P(fx.data / ("Strings\\burst" + std::to_string(i) + ".txt")), std::ios::binary) << i;
        }
        const double wrote = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        SYNC_CHECK(burst.Wait(1, 15000) == 1, "watch: burst reported");
        SYNC_CHECK(burst.Wait(2, 1500) == 1, "watch: burst reported once");
        if (burst.Count() >= 1) {
#ifdef _WIN32
            SYNC_CHECK(burst.got[0].dbs.size() == 1 && burst.got[0].dbs[0].rescan, "watch: overflow means look again");
#else
            // inotify queues 16384 events by default: this burst fits, so it comes as a list of changes, not "look again".
            SYNC_CHECK(burst.got[0].dbs.size() == 1, "watch: one report for the burst");
            if (!burst.got[0].dbs.empty() && !burst.got[0].dbs[0].rescan)
                fprintf(stderr, "skipped: watch: overflow means look again (the burst fit in inotify's queue)\n");
#endif
            printf("watch: 3000 files written in %.2f s, one report %.2f s after the last\n", wrote,
                   std::chrono::duration<double>(burst.when[0] - t0).count() - wrote);
            std::string report;
            SYNC_CHECK(w2.Sync(burst.got[0], &report), "watch: sync after the burst");
            SYNC_CHECK(report.find("up to date") != std::string::npos, "watch: nothing a plugin database reads changed");
        }
        w2.Stop();
    }

    Trace("assets");
    // With an asset database too: a texture is its change, not the plugin database's.
    {
        skqe::AssetOptions ao;
        ao.out = (fx.dir / "assets.db").wstring();
        ao.data = fx.data.wstring();
        ao.loadOrderFile = fx.lo.wstring();
        ao.quiet = true;
        ao.threads = 2;
        SYNC_CHECK(skqe::BuildAssets(ao, &err) == 0, "watch: build assets");
        skqe::WatchedDb wa;
        SYNC_CHECK(skqe::WatchedDbFor(ao.out, &wa, &err) && wa.kind == skqe::DbKind::Assets, "watch: asset folders");
        skqe::WatchOptions both = wo;
        both.dbs.push_back(wa);
        Inbox in3;
        skqe::DbWatcher w3;
        SYNC_CHECK(w3.Start(both, [&](const skqe::WatchChange& c) { in3.Push(c); }, &err), "watch: start both");
        skqe::platform::SleepMs(300);
        synctest::WriteBytes(fx.data / "textures" / "new.dds", std::vector<uint8_t>(128, 0));
        SYNC_CHECK(in3.Wait(1, 10000) == 1, "watch: texture reported");
        if (in3.Count() >= 1) {
            SYNC_CHECK(in3.got[0].dbs.size() == 1 && in3.got[0].dbs[0].kind == skqe::DbKind::Assets, "watch: only the asset database");
            std::string report;
            SYNC_CHECK(w3.Sync(in3.got[0], &report), "watch: asset sync");
            printf("watch: %s", report.c_str());
        }
        w3.Stop();
    }
    skqe::platform::SetEnv("SKQE_SETTINGS_DIR", L"");
    tfs::remove_all(fx.dir, ec);
}

}  // namespace watchtest
