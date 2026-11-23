// A master cache shared by the worker threads of a scan (`skqeedit profile`, `skqe bash-tags`): each master plugin is opened and
// indexed once and every thread reads the same immutable Plugin (all of Plugin's const members are read only, so concurrent reads
// are safe). Without it every thread's Profiler opened its own copy of Skyrim.esm and the other big masters: 16 threads held 16
// copies of each index and string table.
//
//   - Get() opens a file at most once at a time: threads asking for a plugin that another thread is opening wait for that open.
//   - The cache is bounded by an estimate of the bytes it holds (the mapped file size plus the record index, plus a flat amount for
//     the string tables a localized plugin loads). When over the bound the least recently used entries that no thread holds are
//     dropped; an entry in use stays until its users let go (the bound is soft by what is in use).
//   - A plugin that opens but cannot be read is remembered, so a damaged master is reported once; a file that cannot be opened for
//     reading at all (locked, scanned by another process, missing) is not: the next Get tries again.
//   - The bound counts an estimate, not measured bytes, and is checked on every Get; entries threads still hold are not dropped.
//   - The key is the path. A master that changes on disk while a cache lives is not noticed: a cache shared across runs (Options::masterCache)
//     should not outlive a change of the Data folder.
// Results do not depend on the cache: a plugin is decoded the same however it was reached.
#pragma once

#include <condition_variable>
#include <cstdint>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <string>

#include "pattern_engine.h"
#include "plugin.h"

namespace skqe::profile {

class MasterCache {
public:
    MasterCache(const PatternCatalog& catalog, uint64_t maxBytes);

    // The plugin at `path` (key: the path, case-insensitive), opened when it is not here. Null with *error when it cannot be read.
    // The plugin stays valid for as long as the pointer is held, even after the cache dropped it.
    std::shared_ptr<const Plugin> Get(const std::wstring& path, std::string* error);

    struct Stats {
        uint64_t opens = 0;       // files opened
        uint64_t hits = 0;        // Get() answered from the cache (including waits for another thread's open)
        uint64_t evictions = 0;   // entries dropped for the bound
        uint64_t peakBytes = 0;   // the largest estimate held
    };
    Stats stats() const;

private:
    struct Entry {
        std::shared_ptr<const Plugin> plugin;
        std::string error;
        bool loading = false;
        uint64_t bytes = 0;
        uint64_t used = 0;  // tick of the last Get
    };
    void Trim();  // under mu_

    const PatternCatalog& catalog_;
    uint64_t maxBytes_;
    mutable std::mutex mu_;
    std::condition_variable loaded_;
    std::map<std::wstring, Entry> entries_;
    uint64_t bytes_ = 0, tick_ = 0;
    Stats stats_;
};

}  // namespace skqe::profile
