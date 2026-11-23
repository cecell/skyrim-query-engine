#include "master_cache.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <cwctype>

namespace skqe::profile {

namespace {

std::wstring KeyOf(const std::wstring& path) {
    std::wstring k = path;
    for (auto& c : k) c = static_cast<wchar_t>(towlower(c));
    return k;
}

// What an open plugin costs: its file (mapped), the record index, and the string tables of a localized one (about the file size again).
uint64_t EstimateBytes(const Plugin& p) {
    return static_cast<uint64_t>(p.size()) + static_cast<uint64_t>(p.records().size()) * 96 + (p.localized() ? static_cast<uint64_t>(p.size()) / 2 : 0) + 4096;
}

}  // namespace

MasterCache::MasterCache(const PatternCatalog& catalog, uint64_t maxBytes) : catalog_(catalog), maxBytes_(maxBytes) {}

std::shared_ptr<const Plugin> MasterCache::Get(const std::wstring& path, std::string* error) {
    const std::wstring key = KeyOf(path);
    std::unique_lock<std::mutex> lock(mu_);
    if (bytes_ > maxBytes_) Trim();  // entries released since the last open can go now
    for (;;) {
        auto it = entries_.find(key);
        if (it == entries_.end()) break;
        Entry& e = it->second;
        if (e.loading) {
            loaded_.wait(lock);  // another thread opens it
            continue;
        }
        ++stats_.hits;
        e.used = ++tick_;
        if (!e.plugin) {
            if (error) *error = e.error;
            return nullptr;
        }
        return e.plugin;
    }
    entries_[key].loading = true;
    lock.unlock();
    std::string err;
    std::shared_ptr<Plugin> opened;
    try {
        opened = Plugin::Open(path, catalog_, &err);
    } catch (const std::exception& ex) {
        err = ex.what();
    } catch (...) {
        err = "unknown error";
    }
    // A file that cannot be opened for reading right now (locked, being scanned) is a transient failure: not remembered, the next asker tries again.
    // A file that opens but is not a readable plugin fails the same way every time: remembered.
    bool transient = false;
    if (!opened) {
        std::ifstream probe(std::filesystem::path(path), std::ios::binary);
        transient = !probe.good();
    }
    lock.lock();
    if (transient) {
        entries_.erase(key);
        loaded_.notify_all();
        if (error) *error = err.empty() ? "cannot be read" : err;
        return nullptr;
    }
    Entry& e = entries_[key];
    e.loading = false;
    e.used = ++tick_;
    ++stats_.opens;
    if (opened) {
        e.plugin = opened;
        e.bytes = EstimateBytes(*opened);
        bytes_ += e.bytes;
        stats_.peakBytes = std::max(stats_.peakBytes, bytes_);
        Trim();
    } else {
        e.error = err.empty() ? "cannot be read" : err;
        if (error) *error = e.error;
    }
    loaded_.notify_all();
    return opened;
}

void MasterCache::Trim() {
    while (bytes_ > maxBytes_) {
        auto victim = entries_.end();
        for (auto it = entries_.begin(); it != entries_.end(); ++it) {
            const Entry& e = it->second;
            if (e.loading || !e.plugin || e.plugin.use_count() > 1) continue;  // in use by a thread
            if (victim == entries_.end() || e.used < victim->second.used) victim = it;
        }
        if (victim == entries_.end()) return;
        bytes_ -= victim->second.bytes;
        entries_.erase(victim);
        ++stats_.evictions;
    }
}

MasterCache::Stats MasterCache::stats() const {
    std::lock_guard<std::mutex> lock(mu_);
    return stats_;
}

}  // namespace skqe::profile
