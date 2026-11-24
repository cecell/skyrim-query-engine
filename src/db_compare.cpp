// skqe db compare: whether two build-db databases hold the same thing, ids
// apart. db sync's test: a synced database against a fresh build of the same
// inputs.
//
// Every table is read whole and each row turned into canonical text: plugin
// numbers become plugin names, form keys "Owner.esm:objectid", path and
// layout ids their text; FormIDs inside JSON values (lists the decoder keeps
// as JSON) become keys too, recognised as the occurrence's own references
// (form_refs). Row ids, build times and ANALYZE statistics are left out. A
// table matches when the multisets of its rows match (a hash per row, summed);
// on a mismatch the differing rows are listed. The full-text indexes are
// checked with FTS5's integrity-check against form_names, which is compared.
#include "db_build.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "db_util.h"
#include "sqlite3.h"

namespace skqe {
namespace {

std::string Utf8Path(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

uint64_t Mix(uint64_t x) {  // splitmix64 finalizer
    x += 0x9E3779B97F4A7C15ULL;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    return x ^ (x >> 31);
}

uint64_t Fnv(const std::string& s) {
    uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return Mix(h);
}

// One database's id maps.
struct Side {
    std::wstring path;
    std::unordered_map<int64_t, std::string> plugin;  // plugin_no -> name
    std::unordered_map<int64_t, std::string> path_;   // path_id -> "TYPE PATH"
    std::unordered_map<int64_t, std::string> layout;  // layout_id -> "TYPE|sigs"
    std::map<std::string, std::set<std::string>> formidCols, jsonCols;  // table -> columns
    std::set<std::string> fieldTables;  // type and child tables: a union column can hold a key in an integer
    std::set<std::string> physical;     // the physical t_<name> tables behind views (compared through the views)
    std::set<std::string> views;        // the views that stand for tables (type and child tables, form_refs)

    std::string Plugin(int64_t no) const {
        auto it = plugin.find(no);
        return it == plugin.end() ? "#" + std::to_string(no) : it->second;
    }
    std::string Key(int64_t key) const {
        char buf[16];
        snprintf(buf, sizeof(buf), ":%06llX", static_cast<unsigned long long>(key & 0xFFFFFF));
        return Plugin(key >> 24) + buf;
    }
};

bool OpenRead(const std::wstring& path, sqlite3** db, std::string* error) {
    if (sqlite3_open_v2(Utf8Path(path).c_str(), db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        *error = "cannot open " + Utf8Path(path);
        return false;
    }
    sqlite3_exec(*db, "PRAGMA cache_size=-262144; PRAGMA mmap_size=0;", nullptr, nullptr, nullptr);
    return true;
}

bool LoadSide(Side* s, std::string* error) {
    sqlite3* db = nullptr;
    if (!OpenRead(s->path, &db, error)) return false;
    auto each = [&](const char* sql, auto&& fn) {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db, sql, -1, &st, nullptr) != SQLITE_OK) return;
        while (sqlite3_step(st) == SQLITE_ROW) fn(st);
        sqlite3_finalize(st);
    };
    auto text = [](sqlite3_stmt* st, int c) {
        const unsigned char* t = sqlite3_column_text(st, c);
        return std::string(t ? reinterpret_cast<const char*>(t) : "");
    };
    each("SELECT plugin_no, name FROM plugins", [&](sqlite3_stmt* st) { s->plugin[sqlite3_column_int64(st, 0)] = text(st, 1); });
    each("SELECT path_id, type || ' ' || path FROM ref_paths", [&](sqlite3_stmt* st) { s->path_[sqlite3_column_int64(st, 0)] = text(st, 1); });
    each("SELECT layout_id, type || '|' || sigs FROM rb_layouts", [&](sqlite3_stmt* st) { s->layout[sqlite3_column_int64(st, 0)] = text(st, 1); });
    each("SELECT table_name, column_name, kind FROM st_columns", [&](sqlite3_stmt* st) {
        const std::string k = text(st, 2);
        if (k == "formid") s->formidCols[text(st, 0)].insert(text(st, 1));
        if (k == "json" || k == "any") s->jsonCols[text(st, 0)].insert(text(st, 1));
    });
    s->jsonCols["subrecord_overflow"].insert("value");
    each("SELECT table_name FROM st_tables WHERE kind IN ('type', 'child')", [&](sqlite3_stmt* st) { s->fieldTables.insert(text(st, 0)); });
    // Schema 19: the rows of a type or child table and of form_refs sit in t_<name> tables that refer to forms by id,
    // and ids differ between a synced and a fresh database. They are compared through the views of the natural names
    // (form_key, plugin_no, ...), and forms.id is skipped.
    each("SELECT table_name, data_table FROM st_tables WHERE data_table IS NOT NULL AND data_table <> table_name",
         [&](sqlite3_stmt* st) {
             s->views.insert(text(st, 0));
             s->physical.insert(text(st, 1));
         });
    sqlite3_close(db);
    return true;
}

enum class ColKind { Raw, Skip, Plugin, Key, Path, Layout, Json };

struct TableResult {
    std::string name;
    int64_t rows[2] = {0, 0};
    uint64_t sum[2] = {0, 0}, x[2] = {0, 0};
    std::vector<uint64_t> hashes[2];  // kept when asked (the second pass of a mismatch)
    std::vector<std::string> samples[2];
    std::string error;
};

// Integers of a JSON text that are the occurrence's references, as keys.
std::string MapJson(const std::string& j, const Side& s, const std::unordered_set<int64_t>& refs) {
    std::string out;
    out.reserve(j.size());
    bool inStr = false;
    for (size_t i = 0; i < j.size();) {
        char c = j[i];
        if (inStr) {
            out += c;
            if (c == '\\' && i + 1 < j.size()) {
                out += j[i + 1];
                i += 2;
                continue;
            }
            if (c == '"') inStr = false;
            ++i;
            continue;
        }
        if (c == '"') {
            inStr = true;
            out += c;
            ++i;
            continue;
        }
        if (c >= '0' && c <= '9' && (i == 0 || !(isalnum(static_cast<unsigned char>(j[i - 1])) || j[i - 1] == '.' || j[i - 1] == '-'))) {
            size_t e = i;
            while (e < j.size() && j[e] >= '0' && j[e] <= '9') ++e;
            const bool plain = e >= j.size() || (j[e] != '.' && j[e] != 'e' && j[e] != 'E');
            if (plain && e - i <= 18) {
                const int64_t v = _strtoi64(j.substr(i, e - i).c_str(), nullptr, 10);
                if (v >= (int64_t{1} << 24) && refs.count(v)) {
                    out += "\"key " + s.Key(v) + "\"";
                    i = e;
                    continue;
                }
            }
            out.append(j, i, e - i);
            i = e;
            continue;
        }
        out += c;
        ++i;
    }
    return out;
}

void CompareTable(const Side* sides, TableResult* r, bool keep, const std::unordered_set<uint64_t>* sampleHashes) {
    for (int k = 0; k < 2; ++k) {
        const Side& s = sides[k];
        sqlite3* db = nullptr;
        if (!OpenRead(s.path, &db, &r->error)) return;
        sqlite3_stmt* st = nullptr;
        const std::string sql = "SELECT * FROM \"" + r->name + "\"";
        if (sqlite3_prepare_v2(db, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) {
            r->error = sqlite3_errmsg(db);
            sqlite3_close(db);
            return;
        }
        sqlite3_stmt* refQ = nullptr;
        sqlite3_prepare_v2(db, "SELECT ref_key FROM form_refs WHERE form_key = ? AND plugin_no = ?", -1, &refQ, nullptr);
        const int n = sqlite3_column_count(st);
        std::vector<ColKind> kinds(n, ColKind::Raw);
        int fkCol = -1, pnCol = -1;
        auto fcols = s.formidCols.find(r->name);
        auto jcols = s.jsonCols.find(r->name);
        for (int c = 0; c < n; ++c) {
            const std::string col = sqlite3_column_name(st, c);
            if (col == "form_key") fkCol = c;
            if (col == "plugin_no") pnCol = c;
            if (col == "plugin_no" || col == "master_no") kinds[c] = ColKind::Plugin;
            else if (col == "form_key" || col == "ref_key" || col == "parent_key") kinds[c] = ColKind::Key;
            else if (col == "path_id") kinds[c] = r->name == "ref_paths" ? ColKind::Skip : ColKind::Path;
            else if (col == "layout_id") kinds[c] = r->name == "rb_layouts" ? ColKind::Skip : ColKind::Layout;
            else if (fcols != s.formidCols.end() && fcols->second.count(col)) kinds[c] = ColKind::Key;
            else if (jcols != s.jsonCols.end() && jcols->second.count(col)) kinds[c] = ColKind::Json;
            if ((r->name == "form_names" || r->name == "forms") && col == "id") kinds[c] = ColKind::Skip;
            if ((r->name == "skqe_modules" && col == "built_at") ||
                (r->name == "skqe_version" && col != "ddl_version" && col != "dml_version"))
                kinds[c] = ColKind::Skip;
        }
        std::string row, cell;
        std::unordered_set<int64_t> refs;
        const bool fieldTable = s.fieldTables.count(r->name) != 0;
        while (sqlite3_step(st) == SQLITE_ROW) {
            if (r->name == "skqe_meta") {
                const unsigned char* key = sqlite3_column_text(st, 0);
                const std::string ks = key ? reinterpret_cast<const char*>(key) : "";
                if (ks == "built_at" || ks == "sqlite_version") continue;
            }
            row.clear();
            bool refsLoaded = false;
            // The occurrence's references (form_refs), once per row when a value could be one.
            auto loadRefs = [&] {
                if (refsLoaded) return;
                refs.clear();
                sqlite3_bind_int64(refQ, 1, sqlite3_column_int64(st, fkCol));
                sqlite3_bind_int64(refQ, 2, sqlite3_column_int64(st, pnCol));
                while (sqlite3_step(refQ) == SQLITE_ROW) refs.insert(sqlite3_column_int64(refQ, 0));
                sqlite3_reset(refQ);
                refsLoaded = true;
            };
            for (int c = 0; c < n; ++c) {
                if (kinds[c] == ColKind::Skip) continue;
                const int t = sqlite3_column_type(st, c);
                cell.clear();
                if (t == SQLITE_NULL) {
                    cell = "N";
                } else if (t == SQLITE_INTEGER && kinds[c] != ColKind::Raw && kinds[c] != ColKind::Json) {
                    const int64_t v = sqlite3_column_int64(st, c);
                    switch (kinds[c]) {
                        case ColKind::Plugin: cell = "P" + s.Plugin(v); break;
                        case ColKind::Key: cell = "K" + s.Key(v); break;
                        case ColKind::Path: {
                            auto it = s.path_.find(v);
                            cell = "R" + (it == s.path_.end() ? "#" + std::to_string(v) : it->second);
                            break;
                        }
                        case ColKind::Layout: {
                            auto it = s.layout.find(v);
                            cell = "L" + (it == s.layout.end() ? "#" + std::to_string(v) : it->second);
                            break;
                        }
                        default: break;
                    }
                } else if (t == SQLITE_INTEGER) {
                    const int64_t v = sqlite3_column_int64(st, c);
                    bool key = false;
                    if (fieldTable && v >= (int64_t{1} << 24) && fkCol >= 0 && pnCol >= 0 && refQ) {
                        loadRefs();
                        key = refs.count(v) != 0;
                    }
                    cell = key ? "K" + s.Key(v) : "I" + std::to_string(v);
                } else if (t == SQLITE_FLOAT) {
                    char buf[40];
                    snprintf(buf, sizeof(buf), "F%.17g", sqlite3_column_double(st, c));
                    cell = buf;
                } else if (t == SQLITE_BLOB) {
                    const auto* b = static_cast<const unsigned char*>(sqlite3_column_blob(st, c));
                    const int len = sqlite3_column_bytes(st, c);
                    cell = "B";
                    static const char* hx = "0123456789abcdef";
                    for (int i = 0; i < len; ++i) {
                        cell += hx[b[i] >> 4];
                        cell += hx[b[i] & 15];
                    }
                } else {
                    std::string text(reinterpret_cast<const char*>(sqlite3_column_text(st, c)), sqlite3_column_bytes(st, c));
                    if (kinds[c] == ColKind::Json && fkCol >= 0 && pnCol >= 0 && refQ) {
                        // Any integer that could be a key: look the occurrence's references up once.
                        bool candidate = false;
                        for (size_t i = 0, d = 0; i < text.size() && !candidate; ++i) {
                            d = text[i] >= '0' && text[i] <= '9' ? d + 1 : 0;
                            candidate = d >= 8;
                        }
                        if (candidate) {
                            loadRefs();
                            text = MapJson(text, s, refs);
                        }
                    }
                    cell = "T" + text;
                }
                row += cell;
                row += '\x1f';
            }
            const uint64_t h = Fnv(row);
            ++r->rows[k];
            r->sum[k] += h;
            r->x[k] ^= Mix(h ^ 0x5555);
            if (keep) r->hashes[k].push_back(h);
            if (sampleHashes && sampleHashes->count(h) && r->samples[k].size() < 6) r->samples[k].push_back(row);
        }
        sqlite3_finalize(st);
        if (refQ) sqlite3_finalize(refQ);
        sqlite3_close(db);
    }
}

std::vector<std::string> SchemaObjects(const std::wstring& path, std::string* error) {
    std::vector<std::string> out;
    sqlite3* db = nullptr;
    if (!OpenRead(path, &db, error)) return out;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT type, name, coalesce(sql, '') FROM sqlite_master WHERE name NOT LIKE 'sqlite_stat%' ORDER BY type, name",
                           -1, &st, nullptr) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW)
            out.push_back(std::string(reinterpret_cast<const char*>(sqlite3_column_text(st, 0))) + " " +
                          reinterpret_cast<const char*>(sqlite3_column_text(st, 1)) + "\x1f" +
                          reinterpret_cast<const char*>(sqlite3_column_text(st, 2)));
        sqlite3_finalize(st);
    }
    sqlite3_close(db);
    return out;
}

std::string FtsCheck(const std::wstring& path) {
    sqlite3* db = nullptr;
    if (sqlite3_open_v2(Utf8Path(path).c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK) return "cannot open";
    std::string out;
    for (const char* t : {"fts_names", "fts_names_tri"}) {
        const std::string sql = std::string("INSERT INTO ") + t + "(" + t + ", rank) VALUES('integrity-check', 1)";
        char* msg = nullptr;
        if (sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &msg) != SQLITE_OK) {
            out += std::string(t) + ": " + (msg ? msg : "?") + "; ";
            sqlite3_free(msg);
        }
    }
    sqlite3_close(db);
    return out;
}

}  // namespace

bool CompareDbs(const std::wstring& a, const std::wstring& b, std::string* report, int threads) {
    report->clear();
    Side sides[2];
    sides[0].path = a;
    sides[1].path = b;
    std::string error;
    for (auto& s : sides)
        if (!LoadSide(&s, &error)) {
            *report = error;
            return false;
        }
    bool same = true;
    // The layout: tables, columns, indexes, views.
    const auto sa = SchemaObjects(a, &error), sb = SchemaObjects(b, &error);
    if (sa != sb) {
        same = false;
        std::set<std::string> A(sa.begin(), sa.end()), B(sb.begin(), sb.end());
        for (const auto& o : A)
            if (!B.count(o)) *report += "schema only in a: " + o.substr(0, o.find('\x1f')) + "\n";
        for (const auto& o : B)
            if (!A.count(o)) *report += "schema only in b: " + o.substr(0, o.find('\x1f')) + "\n";
    }
    std::vector<std::string> tables;
    for (const auto& o : sa) {
        if (o.compare(0, 6, "table ") != 0) continue;
        std::string name = o.substr(6, o.find('\x1f') - 6);
        const std::string sql = o.substr(o.find('\x1f') + 1);
        if (name.compare(0, 7, "sqlite_") == 0) continue;
        if (sql.find("VIRTUAL TABLE") != std::string::npos) continue;  // fts: integrity-check below
        if (name.compare(0, 9, "fts_names") == 0) continue;            // fts shadow tables
        if (sides[0].physical.count(name)) continue;                    // compared through its view
        tables.push_back(name);
    }
    for (const auto& v : sides[0].views) tables.push_back(v);  // the views of the type and child tables, form_refs
    std::vector<TableResult> results(tables.size());
    for (size_t i = 0; i < tables.size(); ++i) results[i].name = tables[i];
    // Biggest work first is unknown here; plenty of tables keep the threads busy.
    std::atomic<size_t> next{0};
    const int n = threads > 0 ? threads : std::max(1, static_cast<int>(std::thread::hardware_concurrency()));
    std::vector<std::thread> pool;
    for (int t = 0; t < n; ++t)
        pool.emplace_back([&] {
            for (size_t i; (i = next++) < results.size();) CompareTable(sides, &results[i], false, nullptr);
        });
    for (auto& t : pool) t.join();
    int64_t rowsTotal = 0;
    for (auto& r : results) {
        rowsTotal += r.rows[0];
        if (!r.error.empty()) {
            same = false;
            *report += r.name + ": " + r.error + "\n";
            continue;
        }
        if (r.rows[0] == r.rows[1] && r.sum[0] == r.sum[1] && r.x[0] == r.x[1]) continue;
        same = false;
        // Which rows: per-row hashes of both, the multiset difference, then those rows' text.
        TableResult again;
        again.name = r.name;
        CompareTable(sides, &again, true, nullptr);
        std::sort(again.hashes[0].begin(), again.hashes[0].end());
        std::sort(again.hashes[1].begin(), again.hashes[1].end());
        std::vector<uint64_t> onlyA, onlyB;
        std::set_difference(again.hashes[0].begin(), again.hashes[0].end(), again.hashes[1].begin(), again.hashes[1].end(),
                            std::back_inserter(onlyA));
        std::set_difference(again.hashes[1].begin(), again.hashes[1].end(), again.hashes[0].begin(), again.hashes[0].end(),
                            std::back_inserter(onlyB));
        std::unordered_set<uint64_t> wanted(onlyA.begin(), onlyA.end());
        wanted.insert(onlyB.begin(), onlyB.end());
        TableResult third;
        third.name = r.name;
        CompareTable(sides, &third, false, &wanted);
        char buf[200];
        snprintf(buf, sizeof(buf), "%s: %lld rows in a, %lld in b; %zu only in a, %zu only in b\n", r.name.c_str(),
                 static_cast<long long>(r.rows[0]), static_cast<long long>(r.rows[1]), onlyA.size(), onlyB.size());
        *report += buf;
        for (int k = 0; k < 2; ++k)
            for (const auto& row : third.samples[k]) {
                std::string shown = row;
                std::replace(shown.begin(), shown.end(), '\x1f', '|');
                *report += std::string(k ? "  b: " : "  a: ") + shown.substr(0, 400) + "\n";
            }
    }
    // The full-text indexes against their content (form_names, compared above).
    for (int k = 0; k < 2; ++k) {
        const std::string f = FtsCheck(sides[k].path);
        if (!f.empty()) {
            same = false;
            *report += std::string(k ? "b" : "a") + " fts: " + f + "\n";
        }
    }
    char buf[160];
    snprintf(buf, sizeof(buf), "%zu tables, %lld rows compared: %s\n", tables.size(), static_cast<long long>(rowsTotal),
             same ? "the same" : "DIFFERENT");
    *report += buf;
    return same;
}

}  // namespace skqe
