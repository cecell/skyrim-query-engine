// Keeps skqe's databases current while a host runs: watches the folders a
// database was built from, waits until the changes stop, tells the host what
// changed, and syncs on request (db sync / assets sync).
//
// Pure library code (no console, no UI): the CLI (skqe db watch), the dbq
// console and a Qt panel host it the same way:
//
//   DbWatcher w;
//   w.Start(opt, [&](const WatchChange& c) { /* show c.summary; ask, or */ w.Sync(c, &report); }, &error);
//   ...
//   w.Stop();
//
// What is watched, per database (read-only: nothing in these folders is ever
// written):
//   plugin database  the Data folder (plugins, BSAs, Strings\), the folder of
//                    its load-order file (that file only), the game folder
//                    (Skyrim.ccc only)
//   asset database   the Data folder and every staging / MO2 root (all files),
//                    the load-order file's folder (that file only), the MO2
//                    profile folder, the game folder (Skyrim.ccc only)
// Each is a WatchFolder; the ini folder (Documents\My Games) can be added the
// same way (WatchOptions::extraFolders).
//
// Changes come from ReadDirectoryChangesW. A burst (a mod manager deploying
// thousands of files, the game rewriting plugins.txt at launch) is coalesced:
// the callback fires once the folders have been quiet for `quietMs` and no
// changed file is still open for writing. A buffer overflow means "rescan":
// the database is reported as possibly changed (sync then finds what did).
// A load-order file rewritten with the same content is not a change.
#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace skqe {

enum class DbKind { Plugins, Assets };

struct WatchFolder {
    std::wstring dir;            // absolute, no trailing backslash
    bool recursive = true;
    std::vector<std::wstring> onlyFiles;  // non-empty: only these names (lower case) in `dir` itself count
    bool pluginInputsOnly = false;        // only plugins, BSAs and Strings\ count (a plugin database's Data)
};

struct WatchedDb {
    std::wstring path;
    DbKind kind = DbKind::Plugins;
    std::vector<WatchFolder> folders;  // filled from the database (WatchedDbFor) or by the host
};

struct WatchOptions {
    std::vector<WatchedDb> dbs;
    std::vector<WatchFolder> extraFolders;  // added to every database (e.g. Documents\My Games\Skyrim Special Edition)
    int quietMs = 3000;                     // no change for this long before the callback
    int bufferBytes = 256 * 1024;           // per folder; a smaller one overflows sooner (tests)
    int slowReaderMs = 0;                   // tests: a pause after each read of notices, so the buffer overflows
};

// What changed for one database since the last callback.
struct DbChange {
    std::wstring db;
    DbKind kind = DbKind::Plugins;
    int64_t files = 0;              // change notices that counted (a file can count more than once)
    bool rescan = false;            // a folder's notices overflowed: anything may have changed
    std::vector<std::wstring> sample;  // up to 10 changed paths
};

struct WatchChange {
    std::vector<DbChange> dbs;  // only databases with changes
    std::string summary;        // one line per database, for people
    double quietSeconds = 0;    // from the last change notice to the callback
};

// The folders to watch for a database, from what it recorded at build time.
bool WatchedDbFor(const std::wstring& db, WatchedDb* out, std::string* error);

class DbWatcher {
public:
    DbWatcher();
    ~DbWatcher();
    DbWatcher(const DbWatcher&) = delete;
    DbWatcher& operator=(const DbWatcher&) = delete;

    // Starts a thread per folder plus one that decides when changes have
    // settled. `onPending` runs on that thread; it may call Sync.
    bool Start(const WatchOptions& opt, std::function<void(const WatchChange&)> onPending, std::string* error);
    void Stop();
    bool running() const;

    // Every folder being watched.
    std::vector<std::wstring> Folders() const;

    // Threads: Sync opens its own connections, so a host may call it from any
    // thread (the callback's, or a worker) while its UI keeps querying on its
    // own connection (SQLite is built multi-thread: one connection per
    // thread). Don't run two Syncs of one database at once.
    // Syncs the databases of a change (db sync / assets sync, quietly).
    // `report`: one line per database. Changes noticed meanwhile come in the
    // next callback. Returns false when a sync failed (report says why).
    bool Sync(const WatchChange& change, std::string* report, int threads = 0);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace skqe
