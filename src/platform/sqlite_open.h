// SQLite's sqlite3_open16 takes UTF-16, which a wide string is only on Windows (wchar_t is 32-bit elsewhere).
#pragma once

#include <filesystem>

#include "platform/platform.h"
#include "sqlite3.h"

namespace skqe {

// sqlite3_open16 for a wide path: as is on Windows; elsewhere as UTF-8, with the path's separators and case resolved
// (platform::ResolveCase).
inline int SqliteOpen16(const std::filesystem::path& path, sqlite3** db) {
#ifdef _WIN32
    return sqlite3_open16(path.c_str(), db);
#else
    return sqlite3_open(platform::ResolveCase(path).string().c_str(), db);
#endif
}

// A path as sqlite3_open / sqlite3_open_v2 take it: UTF-8, its separators and case resolved on Linux.
inline std::string SqlitePath(const std::filesystem::path& path) { return platform::ToUtf8(platform::ResolveCase(path).wstring()); }

}  // namespace skqe
