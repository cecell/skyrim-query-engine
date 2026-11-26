// skqe invalid-refs: see invalid_refs.h.
#include "invalid_refs.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <map>
#include <set>

#include "dbq.h"
#include "pattern_value.h"
#include "settings.h"
#include "snapshot.h"
#include "sqlite3.h"

namespace skqe {
namespace {

std::string ToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring ToWide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string Lower(std::string s) {
    for (char& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string Hex6(int64_t v) {
    char b[16];
    snprintf(b, sizeof b, "%06X", static_cast<unsigned>(v & 0xFFFFFF));
    return b;
}

// A read-only connection; closes itself.
struct RoDb {
    sqlite3* h = nullptr;
    ~RoDb() {
        if (h) sqlite3_close(h);
    }
    bool Open(const std::wstring& path, std::string* error) {
        if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
            *error = "no such file: " + ToUtf8(path);
            return false;
        }
        if (sqlite3_open_v2(ToUtf8(path).c_str(), &h, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
            *error = std::string("cannot open ") + ToUtf8(path) + ": " + (h ? sqlite3_errmsg(h) : "sqlite error");
            return false;
        }
        sqlite3_busy_timeout(h, 5000);
        return true;
    }
    bool HasTable(const char* name) const {
        sqlite3_stmt* st = nullptr;
        bool yes = false;
        if (sqlite3_prepare_v2(h, "SELECT 1 FROM sqlite_master WHERE name = ?", -1, &st, nullptr) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, name, -1, SQLITE_STATIC);
            yes = sqlite3_step(st) == SQLITE_ROW;
        }
        sqlite3_finalize(st);
        return yes;
    }
    std::string Meta(const char* key) const {
        sqlite3_stmt* st = nullptr;
        std::string v;
        if (sqlite3_prepare_v2(h, "SELECT value FROM skqe_meta WHERE key = ?", -1, &st, nullptr) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, key, -1, SQLITE_STATIC);
            if (sqlite3_step(st) == SQLITE_ROW && sqlite3_column_text(st, 0))
                v = reinterpret_cast<const char*>(sqlite3_column_text(st, 0));
        }
        sqlite3_finalize(st);
        return v;
    }
    int64_t Count(const char* sql) const {
        sqlite3_stmt* st = nullptr;
        int64_t n = -1;
        if (sqlite3_prepare_v2(h, sql, -1, &st, nullptr) == SQLITE_OK && sqlite3_step(st) == SQLITE_ROW)
            n = sqlite3_column_int64(st, 0);
        sqlite3_finalize(st);
        return n;
    }
};

std::string Col(sqlite3_stmt* st, int i) {
    const unsigned char* t = sqlite3_column_text(st, i);
    return t ? reinterpret_cast<const char*>(t) : std::string();
}

// Whether a file is a plugin database that has the invalid_refs table.
bool IsPluginDb(const std::wstring& path) {
    RoDb d;
    std::string err;
    return d.Open(path, &err) && d.HasTable("invalid_refs") && d.HasTable("plugins");
}

// The newest "<stamp>_plugin[_desc].db" in the output folder, or empty.
std::wstring NewestPluginSnapshot() {
    const std::string dir = GetSetting("output.dir");
    if (dir.empty()) return {};
    std::error_code ec;
    std::wstring best, bestName;
    for (const auto& e : std::filesystem::directory_iterator(std::filesystem::path(ToWide(dir)), ec)) {
        if (!e.is_regular_file(ec)) continue;
        const std::wstring name = e.path().filename().wstring();
        ParsedName p;
        if (!ParseSnapshotName(name, &p) || p.kind != "plugin" || p.ext != "db") continue;
        if (name > bestName) {
            bestName = name;
            best = e.path().wstring();
        }
    }
    return best;
}

// "2026-11-24T19:16:45Z" -> FILETIME (UTC). False when it doesn't parse.
bool ParseUtc(const std::string& s, FILETIME* ft) {
    SYSTEMTIME t{};
    int y, mo, d, h, mi, se;
    if (sscanf_s(s.c_str(), "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &se) != 6) return false;
    t.wYear = static_cast<WORD>(y);
    t.wMonth = static_cast<WORD>(mo);
    t.wDay = static_cast<WORD>(d);
    t.wHour = static_cast<WORD>(h);
    t.wMinute = static_cast<WORD>(mi);
    t.wSecond = static_cast<WORD>(se);
    return SystemTimeToFileTime(&t, ft) != 0;
}

// The load order file was written after the build.
bool LoadOrderNewer(const std::string& file, const std::string& builtAt) {
    FILETIME built;
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (file.empty() || !ParseUtc(builtAt, &built) ||
        !GetFileAttributesExW(ToWide(file).c_str(), GetFileExInfoStandard, &fa))
        return false;
    return CompareFileTime(&fa.ftLastWriteTime, &built) > 0;
}

std::string CsvField(const std::string& s) {
    if (s.find_first_of(",\"\r\n") == std::string::npos) return s;
    std::string o = "\"";
    for (char c : s) o += c == '"' ? std::string("\"\"") : std::string(1, c);
    return o + "\"";
}

}  // namespace

InvalidRefsResult FindInvalidRefs(const InvalidRefsOptions& opt) {
    InvalidRefsResult r;
    // Which database.
    if (!opt.db.empty()) {
        r.db = opt.db;
        r.dbSource = "--db";
    } else {
        dbq::CliState s;
        if (dbq::LoadState(&s)) {
            for (const auto& d : s.dbs) {
                if (IsPluginDb(d)) {
                    r.db = d;
                    r.dbSource = "remembered";
                    break;
                }
            }
        }
        if (r.db.empty()) {
            r.db = NewestPluginSnapshot();
            if (!r.db.empty()) r.dbSource = "newest snapshot";
        }
        if (r.db.empty()) {
            r.error = "no plugin database: give one with --db, remember one with `skqe db use <file.db>`, or build one "
                      "(skqe build-db, skqe db build)";
            return r;
        }
    }
    RoDb d;
    if (!d.Open(r.db, &r.error)) return r;
    if (!d.HasTable("plugins") || !d.HasTable("forms")) {
        r.error = ToUtf8(r.db) + " is not a plugin database (build-db makes one)";
        return r;
    }
    if (!d.HasTable("invalid_refs") || !d.HasTable("plugin_facts") ||
        (d.Count("SELECT count(*) FROM plugins WHERE load_order IS NOT NULL") > 0 &&
         d.Count("SELECT count(*) FROM plugin_facts WHERE invalid_refs IS NOT NULL") == 0)) {
        r.error = ToUtf8(r.db) + " has no invalid_refs module: skqe db add invalid_refs --db \"" + ToUtf8(r.db) + "\"";
        return r;
    }
    r.builtAt = d.Meta("built_at");
    r.schemaVersion = d.Meta("schema_version");
    r.loadOrderSource = d.Meta("load_order_source");
    r.stale = LoadOrderNewer(r.loadOrderSource, r.builtAt);

    // The plugin filter, by the names the database uses.
    std::set<std::string> want;  // lower case
    if (!opt.plugins.empty()) {
        sqlite3_stmt* st = nullptr;
        sqlite3_prepare_v2(d.h, "SELECT name FROM plugins WHERE name = ? COLLATE NOCASE", -1, &st, nullptr);
        std::string unknown;
        for (const auto& p : opt.plugins) {
            if (p.empty()) continue;
            sqlite3_reset(st);
            sqlite3_bind_text(st, 1, p.c_str(), static_cast<int>(p.size()), SQLITE_TRANSIENT);
            if (sqlite3_step(st) == SQLITE_ROW) {
                const std::string name = Col(st, 0);
                if (want.insert(Lower(name)).second) r.plugins.push_back(name);
            } else {
                unknown += (unknown.empty() ? "" : ", ") + p;
            }
        }
        sqlite3_finalize(st);
        if (!unknown.empty()) {
            r.error = "not in this database: " + unknown;
            return r;
        }
    }

    static const char* kSql =
        "SELECT p.name, p.load_order, o.name, i.form_key, f.type, f.edid, rp.path, t.name, i.ref_key, i.reason, "
        "       i.holder_referenced, i.holder_parent "
        "FROM invalid_refs i "
        "JOIN plugins p ON p.plugin_no = i.plugin_no "
        "LEFT JOIN plugins o ON o.plugin_no = i.form_key >> 24 "
        "LEFT JOIN plugins t ON t.plugin_no = i.ref_key >> 24 "
        "LEFT JOIN ref_paths rp ON rp.path_id = i.path_id "
        "LEFT JOIN forms f ON f.id = (SELECT min(h.id) FROM forms h WHERE h.form_key = i.form_key AND h.plugin_no = i.plugin_no) "
        "ORDER BY p.load_order IS NULL, p.load_order, p.name, i.form_key, rp.path, i.ref_key";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(d.h, kSql, -1, &st, nullptr) != SQLITE_OK) {
        r.error = std::string("reading invalid_refs: ") + sqlite3_errmsg(d.h);
        return r;
    }
    std::map<std::string, size_t> countAt;  // plugin -> index in perPlugin
    while (sqlite3_step(st) == SQLITE_ROW) {
        InvalidRef x;
        x.plugin = Col(st, 0);
        if (!want.empty() && !want.count(Lower(x.plugin))) continue;
        x.loadOrder = sqlite3_column_type(st, 1) == SQLITE_NULL ? -1 : sqlite3_column_int64(st, 1);
        const int64_t formKey = sqlite3_column_int64(st, 3), refKey = sqlite3_column_int64(st, 8);
        x.form = Col(st, 2) + ":" + Hex6(formKey);
        x.type = Col(st, 4);
        x.edid = Col(st, 5);
        x.field = Col(st, 6);
        x.target = Col(st, 7);
        x.pointsTo = x.target + ":" + Hex6(refKey);
        x.reason = Col(st, 9);
        x.holderUsed = sqlite3_column_int64(st, 10) != 0;
        x.holderInCell = sqlite3_column_int64(st, 11) != 0;
        if (!opt.includeEngineIds && Lower(x.target) == "skyrim.esm" && (refKey & 0xFFFFFF) < 0x800) {
            ++r.skippedEngineIds;
            continue;
        }
        if (opt.usedOnly && !x.holderUsed) {
            ++r.skippedUnused;
            continue;
        }
        auto it = countAt.find(x.plugin);
        if (it == countAt.end()) {
            it = countAt.emplace(x.plugin, r.perPlugin.size()).first;
            r.perPlugin.push_back({x.plugin, x.loadOrder, 0});
        }
        ++r.perPlugin[it->second].count;
        r.refs.push_back(std::move(x));
    }
    sqlite3_finalize(st);
    return r;
}

std::string InvalidRefsText(const InvalidRefsResult& r, bool summaryOnly) {
    std::string o = std::to_string(r.refs.size()) + " invalid reference" + (r.refs.size() == 1 ? "" : "s") + " in " +
                    std::to_string(r.perPlugin.size()) + " plugin" + (r.perPlugin.size() == 1 ? "" : "s");
    if (!r.plugins.empty()) {
        o += " (of";
        for (size_t i = 0; i < r.plugins.size(); ++i) o += (i ? ", " : " ") + r.plugins[i];
        o += ")";
    }
    o += "\ndatabase: " + ToUtf8(r.db) + " (" + r.dbSource + (r.builtAt.empty() ? "" : ", built " + r.builtAt) + ")\n";
    if (r.stale)
        o += "note: the load order (" + r.loadOrderSource + ") changed after this build: skqe db sync --db \"" + ToUtf8(r.db) +
             "\" brings it up to date\n";
    if (r.skippedEngineIds)
        o += "left out: " + std::to_string(r.skippedEngineIds) +
             " to Skyrim.esm object IDs below 000800 (engine forms; --include-engine-ids keeps them)\n";
    if (r.skippedUnused)
        o += "left out: " + std::to_string(r.skippedUnused) + " held by records nothing references (--used-only)\n";
    if (summaryOnly) {
        o += "\n";
        for (const auto& c : r.perPlugin) {
            char b[32];
            snprintf(b, sizeof b, "%8lld  ", static_cast<long long>(c.count));
            o += b + c.plugin + "\n";
        }
        return o;
    }
    size_t i = 0;
    for (const auto& c : r.perPlugin) {
        o += "\n" + c.plugin + " (" + std::to_string(c.count) + ")\n";
        for (; i < r.refs.size() && r.refs[i].plugin == c.plugin; ++i) {
            const InvalidRef& x = r.refs[i];
            o += "  " + x.form + "  " + x.type + (x.edid.empty() ? "" : "  " + x.edid) + "  " + x.field + " -> " + x.pointsTo +
                 "  " + (x.reason == "missing_master" ? "master not loaded" : "no such record") +
                 (x.holderUsed ? "" : "  (record unused)") + "\n";
        }
    }
    return o;
}

std::string InvalidRefsJson(const InvalidRefsResult& r, bool summaryOnly) {
    Value root = Value::Map();
    root.Set("database", Value::Str(ToUtf8(r.db)));
    root.Set("database_source", Value::Str(r.dbSource));
    root.Set("built_at", Value::Str(r.builtAt));
    root.Set("schema_version", Value::Str(r.schemaVersion));
    root.Set("load_order_source", Value::Str(r.loadOrderSource));
    root.Set("stale", Value::Bool(r.stale));
    std::vector<Value> filter;
    for (const auto& p : r.plugins) filter.push_back(Value::Str(p));
    root.Set("plugin_filter", r.plugins.empty() ? Value() : Value::List(std::move(filter)));
    root.Set("total", Value::Int(static_cast<int64_t>(r.refs.size())));
    root.Set("skipped_engine_ids", Value::Int(r.skippedEngineIds));
    root.Set("skipped_unused", Value::Int(r.skippedUnused));
    std::vector<Value> per;
    for (const auto& c : r.perPlugin) {
        Value v = Value::Map();
        v.Set("plugin", Value::Str(c.plugin));
        v.Set("load_order", c.loadOrder < 0 ? Value() : Value::Int(c.loadOrder));
        v.Set("count", Value::Int(c.count));
        per.push_back(std::move(v));
    }
    root.Set("plugins", Value::List(std::move(per)));
    if (!summaryOnly) {
        std::vector<Value> refs;
        refs.reserve(r.refs.size());
        for (const auto& x : r.refs) {
            Value v = Value::Map();
            v.Set("plugin", Value::Str(x.plugin));
            v.Set("form", Value::Str(x.form));
            v.Set("type", Value::Str(x.type));
            v.Set("edid", x.edid.empty() ? Value() : Value::Str(x.edid));
            v.Set("field", Value::Str(x.field));
            v.Set("points_to", Value::Str(x.pointsTo));
            v.Set("target_plugin", Value::Str(x.target));
            v.Set("reason", Value::Str(x.reason));
            v.Set("holder_used", Value::Bool(x.holderUsed));
            v.Set("holder_in_cell", Value::Bool(x.holderInCell));
            refs.push_back(std::move(v));
        }
        root.Set("refs", Value::List(std::move(refs)));
    }
    std::string out;
    WriteJson(root, &out);
    return out + "\n";
}

std::string InvalidRefsCsv(const InvalidRefsResult& r, bool summaryOnly) {
    std::string o;
    if (summaryOnly) {
        o = "plugin,load_order,count\r\n";
        for (const auto& c : r.perPlugin)
            o += CsvField(c.plugin) + "," + (c.loadOrder < 0 ? "" : std::to_string(c.loadOrder)) + "," + std::to_string(c.count) +
                 "\r\n";
        return o;
    }
    o = "plugin,form,type,edid,field,points_to,target_plugin,reason,holder_used,holder_in_cell\r\n";
    for (const auto& x : r.refs)
        o += CsvField(x.plugin) + "," + CsvField(x.form) + "," + CsvField(x.type) + "," + CsvField(x.edid) + "," +
             CsvField(x.field) + "," + CsvField(x.pointsTo) + "," + CsvField(x.target) + "," + x.reason + "," +
             (x.holderUsed ? "1" : "0") + "," + (x.holderInCell ? "1" : "0") + "\r\n";
    return o;
}

}  // namespace skqe
