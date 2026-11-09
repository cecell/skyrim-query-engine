// Rebuilds a plugin file from a database build-db wrote with --with rebuild, using
// nothing but the database: its decoded tables and the rb_ tables.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "edit/document.h"

namespace skqe {
class PatternCatalog;
}

namespace skqe::edit {

// How far a rebuilt plugin matches the original.
struct CompareResult {
    int step = 0;       // 0 none, 1 decoded data, 2 + field order, 3 + bytes
    std::string cause;  // why it stopped short, as a category
    std::string detail;
};

class Rebuilder {
public:
    Rebuilder();
    ~Rebuilder();
    // Opens a database built with --with rebuild. `patterns`: patterns.json.
    bool Open(const std::wstring& db, const std::wstring& patterns, std::string* error);

    struct PluginRow {
        int no = 0;
        std::string name;
        int64_t size = 0;
        std::wstring path;
        bool localized = false;
    };
    // The plugins of the database: smallest first, the first `limit` (0 = all), `offset` skipped.
    std::vector<PluginRow> ListPlugins(int limit, int offset, const std::string& onlyName, std::string* error);

    // Builds one plugin's bytes from the database.
    bool Build(const PluginRow& plugin, Bytes* out, std::string* error);

    const PatternCatalog& catalog() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Reads a rebuilt plugin and the original (both plain files) and says how far they match.
CompareResult ComparePlugins(const std::wstring& rebuilt, const std::wstring& original, const PatternCatalog& catalog);

}  // namespace skqe::edit
