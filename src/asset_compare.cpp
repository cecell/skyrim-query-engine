// CompareAssetDbs: are two asset databases the same, apart from row ids,
// row order, build / edit times and ANALYZE statistics? Every table is read
// as a multiset of canonical row texts in which ids are replaced by what
// they stand for (a file by its root path, path and archive path; a path_id
// by its path; a root_id by its root path), hashed to 64 bits per row.
#include "asset_build.h"

#include "platform/platform.h"
#include "platform/sqlite_open.h"

#include <algorithm>
#include <cstdio>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "sqlite3.h"

namespace skqe {
namespace {

uint64_t Hash64(const std::string& s) {
    uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : s) h = (h ^ c) * 1099511628211ULL;
    h ^= h >> 33;  // finish (splitmix-style)
    h *= 0xff51afd7ed558ccdULL;
    h ^= h >> 33;
    h *= 0xc4ceb3fe1a85ec53ULL;
    h ^= h >> 33;
    return h;
}

struct FileKey {
    int64_t root = 0, path = 0, archivePath = 0;  // 0 = none
};

struct Side {
    std::wstring file;
    sqlite3* db = nullptr;
    std::string error;
    std::unordered_map<int64_t, std::string> roots;  // root_id -> path
    std::unordered_map<int64_t, std::string> paths;  // path_id -> path
    std::unordered_map<int64_t, FileKey> files;
    std::map<std::string, std::vector<uint64_t>> tables;  // name -> sorted row hashes

    ~Side() {
        if (db) sqlite3_close(db);
    }

    std::string Path(int64_t id) const {
        auto it = paths.find(id);
        return it == paths.end() ? "<path " + std::to_string(id) + "?>" : it->second;
    }
    std::string Root(int64_t id) const {
        auto it = roots.find(id);
        return it == roots.end() ? "<root " + std::to_string(id) + "?>" : it->second;
    }
    std::string File(int64_t id) const {
        auto it = files.find(id);
        if (it == files.end()) return "<file " + std::to_string(id) + "?>";
        std::string s = Root(it->second.root) + "|" + Path(it->second.path);
        if (it->second.archivePath) s += "|in " + Path(it->second.archivePath);
        return s;
    }

    // One row as canonical text; "" = left out of the comparison.
    std::string RowText(const std::string& table, sqlite3_stmt* st) const {
        const int n = sqlite3_column_count(st);
        if (table == "skqe_meta") {
            const char* k = reinterpret_cast<const char*>(sqlite3_column_text(st, 0));
            if (k && std::string(k) == "built_at") return {};
        }
        std::string out;
        for (int c = 0; c < n; ++c) {
            const std::string col = sqlite3_column_name(st, c);
            if ((table == "roots" && col == "root_id") || (table == "paths" && col == "path_id")) continue;
            if (table == "skqe_version" && (col == "built_at" || col == "last_edited_by" || col == "last_edited_at"))
                continue;
            out += col;
            out += '=';
            const int t = sqlite3_column_type(st, c);
            if (t == SQLITE_NULL) {
                out += "NULL";
            } else if (t == SQLITE_INTEGER && (col == "file_id" || col == "archive_id" || col == "project_file_id")) {
                out += "{" + File(sqlite3_column_int64(st, c)) + "}";
            } else if (t == SQLITE_INTEGER && col == "path_id") {
                out += "{" + Path(sqlite3_column_int64(st, c)) + "}";
            } else if (t == SQLITE_INTEGER && col == "root_id") {
                out += "{" + Root(sqlite3_column_int64(st, c)) + "}";
            } else if (t == SQLITE_INTEGER) {
                out += std::to_string(sqlite3_column_int64(st, c));
            } else if (t == SQLITE_FLOAT) {
                char buf[40];
                snprintf(buf, sizeof(buf), "%.17g", sqlite3_column_double(st, c));
                out += buf;
            } else if (t == SQLITE_BLOB) {
                static const char* hex = "0123456789abcdef";
                const auto* p = static_cast<const unsigned char*>(sqlite3_column_blob(st, c));
                out += "x'";
                for (int i = 0; i < sqlite3_column_bytes(st, c); ++i) out += hex[p[i] >> 4], out += hex[p[i] & 15];
                out += "'";
            } else {
                out += '\'';
                out.append(reinterpret_cast<const char*>(sqlite3_column_text(st, c)), sqlite3_column_bytes(st, c));
                out += '\'';
            }
            out += '\t';
        }
        return out;
    }

    // The SQL that reads a table ("schema" = sqlite_master).
    static std::string Select(const std::string& table) {
        if (table == "schema")
            return "SELECT type, name, tbl_name, sql FROM sqlite_master WHERE name NOT LIKE 'sqlite_stat%'";
        return "SELECT * FROM \"" + table + "\"";
    }

    bool Read() {
        if (skqe::SqliteOpen16(file, &db) != SQLITE_OK) {
            error = "cannot open";
            return false;
        }
        auto each = [&](const char* sql, auto&& fn) {
            sqlite3_stmt* st = nullptr;
            if (sqlite3_prepare_v2(db, sql, -1, &st, nullptr) != SQLITE_OK) {
                error = sqlite3_errmsg(db);
                return false;
            }
            while (sqlite3_step(st) == SQLITE_ROW) fn(st);
            sqlite3_finalize(st);
            return true;
        };
        if (!each("SELECT root_id, path FROM roots",
                  [&](sqlite3_stmt* st) {
                      roots[sqlite3_column_int64(st, 0)] = reinterpret_cast<const char*>(sqlite3_column_text(st, 1));
                  }) ||
            !each("SELECT path_id, path FROM paths",
                  [&](sqlite3_stmt* st) {
                      paths[sqlite3_column_int64(st, 0)] = reinterpret_cast<const char*>(sqlite3_column_text(st, 1));
                  }) ||
            !each("SELECT f.file_id, f.root_id, f.path_id, a.path_id FROM files f LEFT JOIN files a ON a.file_id = f.archive_id",
                  [&](sqlite3_stmt* st) {
                      files[sqlite3_column_int64(st, 0)] = {sqlite3_column_int64(st, 1), sqlite3_column_int64(st, 2),
                                                            sqlite3_column_int64(st, 3)};
                  }))
            return false;
        std::vector<std::string> names{"schema"};
        if (!each("SELECT name FROM sqlite_master WHERE type = 'table' AND name NOT LIKE 'sqlite_%'",
                  [&](sqlite3_stmt* st) { names.push_back(reinterpret_cast<const char*>(sqlite3_column_text(st, 0))); }))
            return false;
        for (const auto& t : names) {
            auto& v = tables[t];
            if (!each(Select(t).c_str(), [&](sqlite3_stmt* st) {
                    const std::string row = RowText(t, st);
                    if (!row.empty()) v.push_back(Hash64(row));
                }))
                return false;
            std::sort(v.begin(), v.end());
        }
        return true;
    }

    // Up to `max` rows of a table whose hash is in `want`.
    std::vector<std::string> Rows(const std::string& table, const std::unordered_set<uint64_t>& want, size_t max) {
        std::vector<std::string> out;
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db, Select(table).c_str(), -1, &st, nullptr) != SQLITE_OK) return out;
        while (out.size() < max && sqlite3_step(st) == SQLITE_ROW) {
            std::string row = RowText(table, st);
            if (!row.empty() && want.count(Hash64(row))) out.push_back(row);
        }
        sqlite3_finalize(st);
        return out;
    }
};

}  // namespace

bool CompareAssetDbs(const std::wstring& a, const std::wstring& b, std::string* report) {
    Side sa, sb;
    sa.file = a;
    sb.file = b;
    bool okA = false, okB = false;
    std::thread ta([&] { okA = sa.Read(); });
    okB = sb.Read();
    ta.join();
    report->clear();
    if (!okA || !okB) {
        *report = "cannot read: " + (okA ? sb.error : sa.error) + "\n";
        return false;
    }
    std::set<std::string> names;
    for (const auto& kv : sa.tables) names.insert(kv.first);
    for (const auto& kv : sb.tables) names.insert(kv.first);
    bool equal = true;
    for (const auto& t : names) {
        auto ia = sa.tables.find(t), ib = sb.tables.find(t);
        if (ia == sa.tables.end() || ib == sb.tables.end()) {
            *report += "table " + t + ": only in " + (ia == sa.tables.end() ? "the second" : "the first") + "\n";
            equal = false;
            continue;
        }
        const auto &va = ia->second, &vb = ib->second;
        if (va == vb) continue;
        equal = false;
        std::vector<uint64_t> onlyA, onlyB;
        std::set_difference(va.begin(), va.end(), vb.begin(), vb.end(), std::back_inserter(onlyA));
        std::set_difference(vb.begin(), vb.end(), va.begin(), va.end(), std::back_inserter(onlyB));
        *report += "table " + t + ": " + std::to_string(va.size()) + " vs " + std::to_string(vb.size()) + " rows, " +
                   std::to_string(onlyA.size()) + " only in the first, " + std::to_string(onlyB.size()) +
                   " only in the second\n";
        for (const auto& r : sa.Rows(t, std::unordered_set<uint64_t>(onlyA.begin(), onlyA.end()), 5))
            *report += "  < " + r + "\n";
        for (const auto& r : sb.Rows(t, std::unordered_set<uint64_t>(onlyB.begin(), onlyB.end()), 5))
            *report += "  > " + r + "\n";
    }
    if (equal) *report = "equal: " + std::to_string(names.size()) + " tables\n";
    return equal;
}

}  // namespace skqe
