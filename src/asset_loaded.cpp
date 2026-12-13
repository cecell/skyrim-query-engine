#include "asset_loaded.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string_view>
#include <tuple>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include <bsa/reader.hpp>

#include "db_build.h"
#include "platform/platform.h"
#include "platform/sqlite_open.h"
#include "sqlite3.h"

namespace skqe {
namespace assets {

namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

constexpr uint32_t kNone = 0xFFFFFFFFu;
constexpr int kAssetsSchema = 7;

std::string Lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}

double Since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }

// ---- SQLite, read only ----

struct Ro {
    sqlite3* h = nullptr;
    ~Ro() {
        if (h) sqlite3_close_v2(h);
    }
    bool Open(const std::wstring& path, std::string* error) {
        if (sqlite3_open_v2(SqlitePath(path).c_str(), &h, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
            *error = platform::ToUtf8(path) + ": " + (h ? sqlite3_errmsg(h) : "cannot open");
            return false;
        }
        sqlite3_exec(h, "PRAGMA query_only=1; PRAGMA cache_size=-262144; PRAGMA temp_store=MEMORY;", nullptr, nullptr, nullptr);
        return true;
    }
};

class Sql {
public:
    Sql(sqlite3* h, const std::string& sql, std::string* error) {
        if (sqlite3_prepare_v2(h, sql.c_str(), -1, &st_, nullptr) != SQLITE_OK) {
            if (error && error->empty()) *error = std::string(sqlite3_errmsg(h)) + " in: " + sql.substr(0, 160);
            st_ = nullptr;
        }
    }
    ~Sql() {
        if (st_) sqlite3_finalize(st_);
    }
    Sql(const Sql&) = delete;
    Sql& operator=(const Sql&) = delete;
    bool ok() const { return st_ != nullptr; }
    bool Next() { return st_ && sqlite3_step(st_) == SQLITE_ROW; }
    void Reset() { sqlite3_reset(st_); }
    Sql& Int(int i, int64_t v) {
        sqlite3_bind_int64(st_, i, v);
        return *this;
    }
    Sql& Text(int i, const std::string& v) {
        sqlite3_bind_text(st_, i, v.data(), static_cast<int>(v.size()), SQLITE_TRANSIENT);
        return *this;
    }
    int64_t I(int c) const { return sqlite3_column_int64(st_, c); }
    bool Null(int c) const { return sqlite3_column_type(st_, c) == SQLITE_NULL; }
    std::string S(int c) const {
        const unsigned char* t = sqlite3_column_text(st_, c);
        return t ? std::string(reinterpret_cast<const char*>(t), static_cast<size_t>(sqlite3_column_bytes(st_, c))) : std::string();
    }

private:
    sqlite3_stmt* st_ = nullptr;
};

std::string Meta(sqlite3* h, const char* key) {
    std::string e;
    Sql q(h, std::string("SELECT value FROM skqe_meta WHERE key='") + key + "'", &e);
    return q.Next() ? q.S(0) : std::string();
}

bool TableExists(sqlite3* h, const char* name) {
    std::string e;
    Sql q(h, std::string("SELECT 1 FROM sqlite_master WHERE name='") + name + "'", &e);
    return q.Next();
}

// A Data folder as a comparable text: lower case, one kind of separator, no trailing one.
std::string DataKey(std::string s) {
    for (auto& c : s) {
        if (c == '/') c = '\\';
        c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    }
    while (!s.empty() && s.back() == '\\') s.pop_back();
    return s;
}

bool CommaHas(const std::string& list, const char* item) {
    size_t at = 0;
    while (at <= list.size()) {
        size_t end = list.find(',', at);
        if (end == std::string::npos) end = list.size();
        if (list.compare(at, end - at, item) == 0 && end - at == strlen(item)) return true;
        at = end + 1;
    }
    return false;
}

}  // namespace

const char* LoadedName(Loaded l) {
    switch (l) {
        case Loaded::Proven: return "proven";
        case Loaded::PossibleScript: return "possible-script";
        case Loaded::UnusedRecords: return "unused-records";
        case Loaded::OverriddenOnly: return "overridden-only";
        case Loaded::Unreferenced: return "unreferenced";
        case Loaded::NotWinner: return "not-winner";
        case Loaded::Unknown: return "unknown";
    }
    return "unknown";
}

bool ParseLoaded(const std::string& name, Loaded* out) {
    for (int i = 0; i < 7; ++i)
        if (name == LoadedName(static_cast<Loaded>(i))) {
            *out = static_cast<Loaded>(i);
            return true;
        }
    return false;
}

std::string PairDataDir(const std::wstring& pluginDb, const std::wstring& assetsDb) {
    // One meta read of the pair's recorded Data folder (the plugin database's; the assets database's when that cannot be read). Nothing
    // else is read: this is what the caller asks before it lets a run start (the report file must not be inside it).
    for (const std::wstring* p : {&pluginDb, &assetsDb}) {
        std::error_code ec;
        if (!fs::is_regular_file(platform::LongFsPath(*p), ec)) continue;
        Ro db;
        std::string e;
        if (!db.Open(*p, &e) || !TableExists(db.h, "skqe_meta")) continue;
        const std::string dir = Meta(db.h, "data_dir");
        if (!dir.empty()) return dir;
    }
    return std::string();
}

bool CheckLoadedPair(const std::wstring& pluginDb, const std::wstring& assetsDb, std::string* error) {
    const std::string rebuildP = " (rebuild it with skqe build-db, and the assets database with skqe build-assets, both from the same Data folder and load order, with no plugin changed in between)";
    for (const auto* p : {&pluginDb, &assetsDb}) {
        std::error_code ec;
        if (!fs::is_regular_file(platform::LongFsPath(*p), ec)) {
            *error = platform::ToUtf8(*p) + ": no such database";
            return false;
        }
    }
    Ro a, b;
    if (!a.Open(pluginDb, error) || !b.Open(assetsDb, error)) return false;
    const std::string pName = platform::ToUtf8(pluginDb), aName = platform::ToUtf8(assetsDb);
    if (!TableExists(a.h, "skqe_meta") || Meta(a.h, "schema_version").empty() || Meta(a.h, "built_by").find("build-db") == std::string::npos) {
        *error = pName + " is not a build-db database (--plugin-db takes the plugin database, <stamp>_plugin.db)";
        return false;
    }
    if (!TableExists(b.h, "skqe_meta") || Meta(b.h, "schema_version").empty() || Meta(b.h, "built_by").find("build-assets") == std::string::npos) {
        *error = aName + " is not a build-assets database (--assets-db takes the assets database, <stamp>_assets.db)";
        return false;
    }
    const std::string pv = Meta(a.h, "schema_version"), av = Meta(b.h, "schema_version");
    if (pv != std::to_string(DbSchemaVersion())) {
        *error = pName + " has schema version " + pv + ", this skqe reads " + std::to_string(DbSchemaVersion()) + ": rebuild it with skqe build-db";
        return false;
    }
    if (av != std::to_string(kAssetsSchema)) {
        *error = aName + " has schema version " + av + ", this skqe reads " + std::to_string(kAssetsSchema) + ": rebuild it with skqe build-assets";
        return false;
    }
    const std::string state = Meta(a.h, "build_state");
    if (state == "early" || state == "superseded" || state == "failed") {
        *error = pName + " is " + (state == "failed" ? "a build that did not finish" : "still being built (an early database)") + rebuildP;
        return false;
    }
    const std::string notP = Meta(a.h, "modules_not_built"), notA = Meta(b.h, "modules_not_built");
    if (CommaHas(notP, "asset_refs") || !TableExists(a.h, "asset_refs")) {
        *error = pName + " was built with --skip asset_refs: it holds no record -> file names, so nothing can be proven loaded; rebuild it without that";
        return false;
    }
    if (CommaHas(notA, "nif_textures")) {
        *error = aName + " was built with --skip nif_textures: it holds no mesh -> texture names, so nothing can be proven loaded; rebuild it without that";
        return false;
    }
    if (DataKey(Meta(a.h, "data_dir")) != DataKey(Meta(b.h, "data_dir"))) {
        *error = "the two databases were built from different Data folders (" + Meta(a.h, "data_dir") + " and " + Meta(b.h, "data_dir") + ")" + rebuildP;
        return false;
    }
    // The load order: the same source, and as many plugins.
    auto source = [](std::string s) {
        if (s.rfind("every plugin in", 0) == 0) return std::string("every plugin");
        return DataKey(s);
    };
    if (source(Meta(a.h, "load_order_source")) != source(Meta(b.h, "load_order_source"))) {
        *error = "the two databases were built with different load orders (" + Meta(a.h, "load_order_source") + " and " + Meta(b.h, "load_order_source") + ")" + rebuildP;
        return false;
    }
    {
        std::string e;
        Sql q(a.h, "SELECT count(*) FROM plugins WHERE load_order IS NOT NULL AND load_order >= 0", &e);
        const int64_t n = q.Next() ? q.I(0) : -1;
        const std::string ac = Meta(b.h, "load_order_count");
        if (!ac.empty() && std::to_string(n) != ac) {
            *error = "the plugin database holds " + std::to_string(n) + " plugins in the load order, the assets database was built for " + ac + rebuildP;
            return false;
        }
    }
    // The same plugin files: the assets database recorded the load order's plugins (name, size, write time) when it was built, the
    // plugin database holds them in its plugins table (and db sync keeps that current). Two builds of one snapshot agree line for line.
    {
        const std::string recorded = Meta(b.h, "load_order_plugins");
        if (recorded.empty()) {
            *error = aName + " does not record the plugin files of its load order (it was built by a skqe before the pair check), so it cannot be matched to a plugin database: rebuild it with skqe build-assets";
            return false;
        }
        std::string now;
        std::string e;
        Sql q(a.h, "SELECT lower(name), size, mtime FROM plugins WHERE load_order IS NOT NULL AND load_order >= 0 ORDER BY load_order", &e);
        if (!q.ok()) {
            *error = pName + ": " + e;
            return false;
        }
        while (q.Next()) now += q.S(0) + "|" + (q.Null(1) || q.Null(2) ? std::string("-|-") : std::to_string(q.I(1)) + "|" + std::to_string(q.I(2))) + "\n";
        if (now != recorded) {
            // Name the first line that differs.
            size_t i = 0, j = 0, n = 0;
            std::string line1, line2;
            for (;; ++n) {
                const size_t ei = now.find('\n', i), ej = recorded.find('\n', j);
                line1 = ei == std::string::npos ? std::string() : now.substr(i, ei - i);
                line2 = ej == std::string::npos ? std::string() : recorded.substr(j, ej - j);
                if (ei == std::string::npos || ej == std::string::npos || line1 != line2) break;
                i = ei + 1;
                j = ej + 1;
            }
            auto show = [](const std::string& l) { return l.empty() ? std::string("(none)") : l; };
            const std::string stamps = Meta(a.h, "build_stamp").empty() || Meta(b.h, "build_stamp").empty()
                                           ? std::string()
                                           : " (build stamps " + Meta(a.h, "build_stamp") + " and " + Meta(b.h, "build_stamp") + ")";
            // What each side saw: its source (Data folder, MO2 profile, MO2 virtual Data, deployed Data) and the file it read.
            auto cells = [](const std::string& l, std::string* name, std::string* size, std::string* time) {
                const size_t p1 = l.find('|'), p2 = p1 == std::string::npos ? p1 : l.find('|', p1 + 1);
                *name = l.substr(0, p1);
                *size = p1 == std::string::npos ? std::string() : l.substr(p1 + 1, p2 == std::string::npos ? std::string::npos : p2 - p1 - 1);
                *time = p2 == std::string::npos ? std::string() : l.substr(p2 + 1);
            };
            auto when = [](const std::string& secs) {
                if (secs.empty() || secs == "-") return std::string("-");
                std::tm t{};
                platform::UtcTime(static_cast<std::time_t>(std::strtoll(secs.c_str(), nullptr, 10)), &t);
                char buf[64];
                snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d UTC", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
                return std::string(buf) + " (" + secs + ")";
            };
            std::string n1, s1, t1, n2, s2, t2;
            cells(line1, &n1, &s1, &t1);
            cells(line2, &n2, &s2, &t2);
            const std::string name = !n1.empty() ? n1 : n2;
            const bool pMo2 = !Meta(a.h, "mo2_instance").empty(), aMo2 = !Meta(b.h, "mo2_instance").empty();
            const bool deployed = aMo2 && Meta(b.h, "mo2_virtual_data") == "0";
            std::string pPath, aPath;
            if (!name.empty()) {
                std::string quoted;
                for (char c : name) {
                    quoted += c;
                    if (c == '\'') quoted += c;
                }
                std::string e2;
                Sql qp(a.h, "SELECT path FROM plugins WHERE lower(name) = '" + quoted + "'", &e2);
                if (qp.ok() && qp.Next() && !qp.Null(0)) pPath = qp.S(0);
                if (aMo2 && !deployed) {  // the virtual Data: the winning root's own path
                    Sql qa(b.h, "SELECT r.path, p.path FROM files f JOIN paths p ON p.path_id = f.path_id JOIN roots r ON r.root_id = f.root_id WHERE f.archive_id IS NULL AND f.in_data = 1 AND p.path = '" + quoted + "'", &e2);
                    if (qa.ok() && qa.Next()) aPath = qa.S(0) + qa.S(1);
                } else {  // build-assets looks at the file in the Data folder
                    const std::string dd = Meta(b.h, "data_dir");
                    if (!dd.empty()) aPath = dd + (dd.back() == '\\' || dd.back() == '/' ? std::string() : std::string(1, static_cast<char>(fs::path::preferred_separator))) + name;
                }
            }
            const std::string pView = pMo2 ? "the MO2 profile " + Meta(a.h, "mo2_profile") + " of " + Meta(a.h, "mo2_instance") : "the Data folder " + Meta(a.h, "data_dir");
            const std::string aView = !aMo2 ? "the Data folder " + Meta(b.h, "data_dir")
                                      : deployed ? "the Data folder " + Meta(b.h, "data_dir") + " as deployed by MO2 (" + Meta(b.h, "hardlink_matches") + " hard links: winners from Data, not from the profile)"
                                                 : "the MO2 virtual Data of " + Meta(b.h, "mo2_instance");
            auto seen = [&](const std::string& path, const std::string& size, const std::string& time) {
                return (path.empty() ? std::string("no file") : path) + ", size " + (size.empty() || size == "-" ? "-" : size) + ", written " + when(time);
            };
            *error = "the two databases were not built from the same plugin files" + stamps + ": at position " + std::to_string(n + 1) + " of the load order the plugin database has " +
                     show(line1) + " and the assets database " + show(line2) + " (name|size|write time).";
            if (pMo2 != aMo2 || deployed) {
                // The two builders looked at different views of the game's files, so a rebuild of both would give the same refusal.
                *error += std::string(" The two sides read different views of the files: the plugin database read ") + pView + ", the assets database read " + aView + ". Plugin database: " +
                          seen(pPath, s1, t1) + "; assets database: " + seen(aPath, s2, t2) +
                          ". Rebuilding as before gives this again: build both from the same view, either both from the MO2 virtual Data with nothing deployed in Data, or both from the deployed Data folder (build-db --data and build-assets --data, no --mo2)";
            } else if (!name.empty() && n1 == n2) {
                *error += " The plugin database read " + seen(pPath, s1, t1) + "; the assets database read " + seen(aPath, s2, t2) + "." + rebuildP;
            } else {
                *error += rebuildP;
            }
            return false;
        }
    }
    return true;
}

namespace {

// ---- the plugin database in memory ----

struct PluginRow {
    int64_t no = 0;
    std::string name, lower;
    int64_t loadOrder = -1, modIndex = -1;
    bool light = false;
};

struct Forms {
    std::vector<int64_t> id, key;              // winning occurrences, by forms.id
    std::vector<uint16_t> type;
    std::vector<uint32_t> flags;
    std::vector<uint32_t> parent;              // ordinal of the parent (CELL, WRLD, DIAL), kNone
    std::vector<std::pair<int64_t, uint32_t>> byKey;  // sorted
    std::vector<std::string> typeNames;
    std::unordered_map<std::string, uint16_t> typeOf;

    size_t size() const { return id.size(); }
    uint32_t OfKey(int64_t k) const {
        auto it = std::lower_bound(byKey.begin(), byKey.end(), std::make_pair(k, uint32_t{0}));
        return it != byKey.end() && it->first == k ? it->second : kNone;
    }
    uint32_t OfId(int64_t i) const {
        auto it = std::lower_bound(id.begin(), id.end(), i);
        return it != id.end() && *it == i ? static_cast<uint32_t>(it - id.begin()) : kNone;
    }
    uint16_t TypeId(const char* t) const {
        auto it = typeOf.find(t);
        return it == typeOf.end() ? uint16_t{0xFFFF} : it->second;
    }
};

struct Graph {
    std::vector<uint32_t> off, to;  // form references of winners: CSR by ordinal
};

struct FileRoots {
    std::string path;
};

// What a file's node knows: the winning copy of each path, which file ids win.
struct Files {
    std::vector<uint32_t> winnerOfPath;  // path_id -> file_id of the winning copy (0 = none; file ids start at 1)
    std::vector<uint8_t> isWinner;       // by file_id
    uint32_t maxFile = 0;
};

enum PredKind : uint8_t { kUnseen = 0, kFromRecord = 1, kFromFile = 2, kFromConvention = 3, kFromOverridden = 4 };

// One name a record holds that is a file in the load order.
struct RecFile {
    int64_t formId = 0;
    uint32_t rec = kNone;  // ordinal of the winning occurrence; kNone: an occurrence another plugin overrides
    uint32_t file = 0;
    uint32_t field = 0;    // ref_paths.path_id
};

struct ConvSeed {
    uint32_t file = 0;
    uint32_t rec = kNone;  // the form that decides (NPC_, INFO, WRLD); kNone: loaded by the engine or a folder convention
    uint8_t kind = 0;      // 1 facegen, 2 voice, 3 terrain, 4 interface, 5 DAR/OAR
};
const char* const kConvNames[] = {"", "FaceGen of", "voice of", "terrain LOD of", "engine: interface texture", "DAR/OAR animation folder"};

struct FileBfs {
    std::vector<uint32_t> pred;  // kFromRecord: index into recFiles; kFromFile: the file; kFromConvention: index into convs; kFromOverridden: index into recFiles
    std::vector<uint8_t> kind;
    bool Seen(uint32_t f) const { return kind[f] != kUnseen; }
};

struct ScriptRoot {
    uint32_t rec = kNone;
    std::string note;
};

// Everything the check works from.
struct World {
    std::vector<PluginRow> plugins;
    std::unordered_map<std::string, size_t> pluginByLower;
    std::unordered_map<int64_t, size_t> pluginByNo;
    std::map<int64_t, size_t> byModIndex, byLightSlot;
    Forms forms;
    Graph graph;
    std::vector<std::pair<uint32_t, uint32_t>> dialOfQuest, infoOfDial;  // sorted by the first
    // the used set (and the possible one)
    std::vector<uint8_t> used, possible;
    std::vector<uint8_t> usedLate, possibleLate;  // script-fetched forms that start a chain of their own (reached no other way)
    std::vector<uint32_t> usedPred, possiblePred;
    std::vector<uint16_t> usedDepth;
    std::unordered_map<uint32_t, std::string> rootNote, possibleNote;
    std::vector<std::string> fieldNames;  // by ref_paths.path_id: "STAT.MODL"
    Files files;
    std::vector<RecFile> recFiles;
    std::vector<ConvSeed> convs;
    std::vector<uint32_t> convOfFileOff, convOfFile;  // convs indexes by file (CSR), so a count looks only at the files it reached
    std::vector<uint32_t> fileOff, fileTo, revOff, revTo;  // file -> file, and back
    std::vector<uint32_t> recOfFile, recOfFileOff;         // recFiles indexes by file
    FileBfs proven, possibleBfs, unusedBfs, overriddenBfs;
    std::vector<std::string> notes;
};

std::string PluginName(const World& w, int64_t pluginNo) {
    auto it = w.pluginByNo.find(pluginNo);
    return it == w.pluginByNo.end() ? "?" : w.plugins[it->second].name;
}

bool LoadPlugins(sqlite3* h, World* w, std::string* error) {
    Sql q(h, "SELECT plugin_no, name, load_order, mod_index, is_light FROM plugins", error);
    if (!q.ok()) return false;
    while (q.Next()) {
        PluginRow p;
        p.no = q.I(0);
        p.name = q.S(1);
        p.lower = Lower(p.name);
        p.loadOrder = q.Null(2) ? -1 : q.I(2);
        p.modIndex = q.Null(3) ? -1 : q.I(3);
        p.light = q.I(4) != 0;
        w->plugins.push_back(p);
    }
    for (size_t i = 0; i < w->plugins.size(); ++i) {
        const PluginRow& p = w->plugins[i];
        w->pluginByLower[p.lower] = i;
        w->pluginByNo[p.no] = i;
        if (p.loadOrder >= 0 && p.modIndex >= 0) (p.light ? w->byLightSlot : w->byModIndex)[p.modIndex] = i;
    }
    return true;
}

bool LoadForms(sqlite3* h, World* w, std::string* error) {
    Forms& f = w->forms;
    Sql q(h, "SELECT id, form_key, type, flags, parent_key FROM forms WHERE is_winner = 1 ORDER BY id", error);
    if (!q.ok()) return false;
    std::vector<int64_t> parentKey;
    while (q.Next()) {
        f.id.push_back(q.I(0));
        f.key.push_back(q.I(1));
        const std::string t = q.S(2);
        auto it = f.typeOf.find(t);
        if (it == f.typeOf.end()) {
            it = f.typeOf.emplace(t, static_cast<uint16_t>(f.typeNames.size())).first;
            f.typeNames.push_back(t);
        }
        f.type.push_back(it->second);
        f.flags.push_back(static_cast<uint32_t>(q.I(3)));
        parentKey.push_back(q.Null(4) ? -1 : q.I(4));
    }
    f.byKey.reserve(f.id.size());
    for (size_t i = 0; i < f.id.size(); ++i) f.byKey.push_back({f.key[i], static_cast<uint32_t>(i)});
    std::sort(f.byKey.begin(), f.byKey.end());
    f.parent.assign(f.id.size(), kNone);
    for (size_t i = 0; i < f.id.size(); ++i)
        if (parentKey[i] >= 0) f.parent[i] = f.OfKey(parentKey[i]);
    return true;
}

// The form references of the winning occurrences, as a graph over ordinals (they arrive in forms.id order, which is the
// ordinal order, so the offsets fall out of the scan).
bool LoadEdges(sqlite3* h, World* w, std::string* error) {
    const Forms& f = w->forms;
    Graph& g = w->graph;
    g.off.assign(f.size() + 1, 0);
    // DIAL.QNAM: the quest a dialogue belongs to (used quest -> its dialogue).
    int64_t qnamPath = -1;
    {
        std::string e;
        Sql p(h, "SELECT path_id FROM ref_paths WHERE type = 'DIAL' AND path = 'QNAM'", &e);
        if (p.Next()) qnamPath = p.I(0);
    }
    const uint16_t dialType = f.TypeId("DIAL");
    Sql q(h, "SELECT form_id, ref_key, path_id FROM t_form_refs ORDER BY form_id", error);
    if (!q.ok()) return false;
    g.to.reserve(f.size() * 2);
    size_t p = 0;
    uint32_t cur = kNone;
    std::vector<uint32_t> degree(f.size(), 0);
    std::vector<std::pair<uint32_t, uint32_t>> pairs;
    pairs.reserve(f.size() * 2);
    while (q.Next()) {
        const int64_t fid = q.I(0);
        while (p < f.id.size() && f.id[p] < fid) ++p;
        if (p >= f.id.size()) break;
        if (f.id[p] != fid) continue;
        const uint32_t dst = f.OfKey(q.I(1));
        if (dst == kNone || dst == p) continue;
        pairs.push_back({static_cast<uint32_t>(p), dst});
        if (f.type[p] == dialType && qnamPath >= 0 && q.I(2) == qnamPath) w->dialOfQuest.push_back({dst, static_cast<uint32_t>(p)});
        (void)cur;
    }
    for (const auto& pr : pairs) ++degree[pr.first];
    for (size_t i = 0; i < f.size(); ++i) g.off[i + 1] = g.off[i] + degree[i];
    g.to.assign(pairs.size(), 0);
    std::vector<uint32_t> fill(g.off.begin(), g.off.end() - 1);
    for (const auto& pr : pairs) g.to[fill[pr.first]++] = pr.second;
    std::sort(w->dialOfQuest.begin(), w->dialOfQuest.end());
    const uint16_t infoType = f.TypeId("INFO");
    for (size_t i = 0; i < f.size(); ++i)
        if (f.type[i] == infoType && f.parent[i] != kNone) w->infoOfDial.push_back({f.parent[i], static_cast<uint32_t>(i)});
    std::sort(w->infoOfDial.begin(), w->infoOfDial.end());
    return true;
}

// ---- roots and the used set ----

constexpr uint32_t kDeleted = 0x20;

// `lateRoots` (script-fetched forms) start the search only after everything the ordinary roots reach has been reached, so a form
// that is also placed or referenced gets that chain, not "a script fetches it". `late` (optional) marks the late roots that did
// start a chain (they were not reached otherwise).
void BfsForms(World* w, const std::vector<uint32_t>& roots, const std::vector<uint32_t>& lateRoots, std::vector<uint8_t>* seen,
              std::vector<uint32_t>* pred, std::vector<uint16_t>* depth, std::vector<uint8_t>* late) {
    const Forms& f = w->forms;
    seen->assign(f.size(), 0);
    pred->assign(f.size(), kNone);
    if (depth) depth->assign(f.size(), 0);
    if (late) late->assign(f.size(), 0);
    std::vector<uint32_t> queue;
    queue.reserve(f.size() / 2);
    for (uint32_t r : roots)
        if (!(*seen)[r]) {
            (*seen)[r] = 1;
            (*pred)[r] = r;
            queue.push_back(r);
        }
    size_t nextLate = 0;
    auto visit = [&](uint32_t from, uint32_t to) {
        if (to == kNone || (*seen)[to]) return;
        (*seen)[to] = 1;
        (*pred)[to] = from;
        if (depth) (*depth)[to] = static_cast<uint16_t>(std::min<int>(65535, (*depth)[from] + 1));
        queue.push_back(to);
    };
    const uint16_t dialType = f.TypeId("DIAL"), questType = f.TypeId("QUST");
    for (size_t head = 0;; ++head) {
        if (head == queue.size()) {
            while (nextLate < lateRoots.size() && (*seen)[lateRoots[nextLate]]) ++nextLate;
            if (nextLate == lateRoots.size()) break;
            const uint32_t r = lateRoots[nextLate++];
            (*seen)[r] = 1;
            (*pred)[r] = r;
            if (late) (*late)[r] = 1;
            queue.push_back(r);
        }
        const uint32_t n = queue[head];
        for (uint32_t e = w->graph.off[n]; e < w->graph.off[n + 1]; ++e) visit(n, w->graph.to[e]);
        visit(n, f.parent[n]);  // a used REFR keeps its CELL, a CELL its WRLD, an INFO its DIAL
        if (f.type[n] == questType) {
            auto lo = std::lower_bound(w->dialOfQuest.begin(), w->dialOfQuest.end(), std::make_pair(n, uint32_t{0}));
            for (; lo != w->dialOfQuest.end() && lo->first == n; ++lo) visit(n, lo->second);
        }
        if (f.type[n] == dialType) {
            auto lo = std::lower_bound(w->infoOfDial.begin(), w->infoOfDial.end(), std::make_pair(n, uint32_t{0}));
            for (; lo != w->infoOfDial.end() && lo->first == n; ++lo) visit(n, lo->second);
        }
    }
}

// The ordinals of winning forms whose type table says a flag is set: Start Game Enabled quests, playable races and head parts.
bool FlaggedForms(sqlite3* h, const World& w, const char* sql, std::vector<uint32_t>* out, std::string* error) {
    Sql q(h, sql, error);
    if (!q.ok()) return false;
    while (q.Next()) {
        const uint32_t o = w.forms.OfId(q.I(0));
        if (o != kNone) out->push_back(o);
    }
    return true;
}

bool FindRoots(sqlite3* h, World* w, std::vector<uint32_t>* roots, std::string* error) {
    const Forms& f = w->forms;
    std::unordered_set<uint16_t> placed, byType;
    for (const char* t : {"REFR", "ACHR", "PGRE", "PHZD", "PMIS", "PARW", "PBAR", "PBEA", "PCON", "PFLA", "CELL", "WRLD", "LAND"})
        if (f.TypeId(t) != 0xFFFF) placed.insert(f.TypeId(t));
    for (const char* t : {"LSCR", "COBJ", "IDLE", "SMBN", "SMQN", "SMEN", "EQUP", "MOVT", "DOBJ", "CLFM", "WOOP"})
        if (f.TypeId(t) != 0xFFFF) byType.insert(f.TypeId(t));
    int64_t engine = -1, skyrim = -1;
    if (auto it = w->pluginByLower.find("skyrimse.exe"); it != w->pluginByLower.end()) engine = w->plugins[it->second].no;
    if (auto it = w->pluginByLower.find("skyrim.esm"); it != w->pluginByLower.end()) skyrim = w->plugins[it->second].no;
    std::vector<uint8_t> isRoot(f.size(), 0);
    for (size_t i = 0; i < f.size(); ++i) {
        if (f.flags[i] & kDeleted) continue;
        const int64_t owner = f.key[i] >> 24, id = f.key[i] & 0xFFFFFF;
        if (placed.count(f.type[i]) || byType.count(f.type[i])) isRoot[i] = 1;
        else if (owner == engine || (owner == skyrim && id < 0x800)) isRoot[i] = 1;
    }
    std::vector<uint32_t> flagged;
    if (!FlaggedForms(h, *w, "SELECT q.id FROM t_qust q JOIN forms f ON f.id = q.id WHERE f.is_winner = 1 AND (q.dnam_flags & 1) = 1", &flagged, error) ||
        !FlaggedForms(h, *w, "SELECT q.id FROM t_hdpt q JOIN forms f ON f.id = q.id WHERE f.is_winner = 1 AND (q.data_flags & 1) = 1", &flagged, error) ||
        !FlaggedForms(h, *w, "SELECT q.id FROM t_race q JOIN forms f ON f.id = q.id WHERE f.is_winner = 1 AND (q.data_flags & 1) = 1", &flagged, error))
        return false;
    for (uint32_t o : flagged)
        if (!(f.flags[o] & kDeleted)) isRoot[o] = 1;
    for (size_t i = 0; i < f.size(); ++i)
        if (isRoot[i]) roots->push_back(static_cast<uint32_t>(i));
    return true;
}

// ---- scripts ----

struct ScriptSites {
    uint64_t exact = 0, possibleRoots = 0, unresolved = 0;
};

// The form a script names by a plugin and an id (light plugins keep 12 bits).
uint32_t FormOf(const World& w, const PluginRow& p, int64_t id) {
    const int64_t obj = p.light ? (id & 0xFFF) : (id & 0xFFFFFF);
    return w.forms.OfKey(p.no * 16777216 + obj);
}

// Roots from the winning scripts: a literal (plugin, id) is fetched at run time; a computed id of a named plugin may reach any
// form of it; a computed plugin is held to the plugins of the script's own mod (the archive that holds it).
bool ScriptRoots(sqlite3* ph, sqlite3* ah, World* w, std::vector<uint32_t>* exact, std::vector<uint32_t>* possibleRoots, ScriptSites* sites, std::string* error) {
    const Forms& f = w->forms;
    // The plugin a script ships with: the plugin whose archive holds it; loose scripts have none we can name.
    auto ownerOf = [&](const std::string& archivePlugin) -> const PluginRow* {
        if (archivePlugin.empty()) return nullptr;
        auto it = w->pluginByLower.find(Lower(archivePlugin));
        return it == w->pluginByLower.end() ? nullptr : &w->plugins[it->second];
    };
    auto allOf = [&](const PluginRow& p, const std::string& note) {
        for (size_t i = 0; i < f.size(); ++i)
            if ((f.key[i] >> 24) == p.no && !(f.flags[i] & kDeleted)) {
                possibleRoots->push_back(static_cast<uint32_t>(i));
                w->possibleNote.emplace(static_cast<uint32_t>(i), note);
            }
    };
    std::set<std::string> allDone;  // one note per (plugin, script)
    Sql q(ah,
          "SELECT p.path, r.function, r.callee, r.kind, r.raw_id, r.form_id, r.plugin, r.plugin_kind, ap.plugin, r.ip "
          "FROM pex_form_refs r JOIN files f ON f.file_id = r.file_id AND f.is_winner = 1 JOIN paths p ON p.path_id = f.path_id "
          "LEFT JOIN archives ap ON ap.file_id = f.archive_id",
          error);
    if (!q.ok()) return false;
    while (q.Next()) {
        const std::string script = q.S(0), fn = q.S(1), callee = q.S(2), kind = q.S(3);
        const bool haveId = !q.Null(5) && kind != "dynamic";
        const int64_t rawId = q.Null(4) ? 0 : q.I(4), id = q.Null(5) ? 0 : q.I(5);
        const std::string plugin = q.Null(6) ? "" : q.S(6);
        const std::string pluginKind = q.S(7), archivePlugin = q.Null(8) ? "" : q.S(8);
        const std::string note = "script " + script + " (" + callee + (fn.empty() ? "" : " in " + fn) + ")";
        if (!plugin.empty()) {
            auto it = w->pluginByLower.find(Lower(plugin));
            if (it == w->pluginByLower.end()) continue;  // a plugin not in this load order
            const PluginRow& p = w->plugins[it->second];
            if (haveId) {
                const uint32_t o = FormOf(*w, p, id);
                if (o != kNone && !(f.flags[o] & kDeleted)) {
                    exact->push_back(o);
                    w->rootNote.emplace(o, note + " fetches it by number");
                    ++sites->exact;
                }
            } else if (allDone.insert(p.lower + "|" + script).second) {
                allOf(p, note + " takes a computed id of " + p.name);
                ++sites->possibleRoots;
            }
            continue;
        }
        if (pluginKind == "none" && haveId) {
            // Game.GetForm / GetFormEx: the number carries the load order byte. GetForm cannot take an id above kGetFormMax (the call
            // returns None at run time), so it fetches nothing.
            if (Lower(callee) == "game.getform" && static_cast<uint32_t>(rawId) > kGetFormMax) continue;
            const int64_t hi = (rawId >> 24) & 0xFF;
            const PluginRow* p = nullptr;
            int64_t obj = rawId & 0xFFFFFF;
            if (hi == 0xFE) {
                auto it = w->byLightSlot.find((rawId >> 12) & 0xFFF);
                if (it != w->byLightSlot.end()) p = &w->plugins[it->second];
                obj = rawId & 0xFFF;
            } else {
                auto it = w->byModIndex.find(hi);
                if (it != w->byModIndex.end()) p = &w->plugins[it->second];
            }
            if (!p) continue;
            const uint32_t o = w->forms.OfKey(p->no * 16777216 + obj);
            if (o != kNone && !(f.flags[o] & kDeleted)) {
                exact->push_back(o);
                w->rootNote.emplace(o, note + " fetches it by load order number");
                ++sites->exact;
            }
            continue;
        }
        // The plugin is computed: only the script's own mod counts.
        const PluginRow* own = ownerOf(archivePlugin);
        if (!own) {
            ++sites->unresolved;
            continue;
        }
        if (haveId) {
            const uint32_t o = FormOf(*w, *own, id);
            if (o != kNone && !(f.flags[o] & kDeleted)) {
                possibleRoots->push_back(o);
                w->possibleNote.emplace(o, note + " names its id and a computed plugin; its own mod's " + own->name);
                ++sites->possibleRoots;
            }
        } else if (allDone.insert(own->lower + "|" + script).second) {
            allOf(*own, note + " computes both the id and the plugin; its own mod's " + own->name);
            ++sites->possibleRoots;
        }
    }
    // By EditorID (a literal names the form; a computed one is held to the script's own mod, like a computed plugin).
    Sql l(ah,
          "SELECT p.path, r.callee, r.arg, ap.plugin FROM pex_lookups r JOIN files f ON f.file_id = r.file_id AND f.is_winner = 1 "
          "JOIN paths p ON p.path_id = f.path_id LEFT JOIN archives ap ON ap.file_id = f.archive_id WHERE r.kind = 'editor_id'",
          error);
    if (!l.ok()) return false;
    Sql byEdid(ph, "SELECT form_key FROM forms WHERE edid = ?1 AND is_winner = 1 AND (?2 = '' OR type = ?2)", error);
    if (!byEdid.ok()) return false;
    while (l.Next()) {
        const std::string script = l.S(0), callee = l.S(1), arg = l.Null(2) ? "" : l.S(2), archivePlugin = l.Null(3) ? "" : l.S(3);
        if (!arg.empty()) {
            const std::string lc = Lower(callee);  // (the callee is the class and function as compiled: any spelling)
            byEdid.Text(1, arg).Text(2, lc == "quest.getquest" ? "QUST" : lc == "keyword.getkeyword" ? "KYWD" : "");
            while (byEdid.Next()) {
                const uint32_t o = f.OfKey(byEdid.I(0));
                if (o == kNone || (f.flags[o] & kDeleted)) continue;
                exact->push_back(o);
                w->rootNote.emplace(o, "script " + script + " (" + callee + ") looks it up by EditorID \"" + arg + "\"");
                ++sites->exact;
            }
            byEdid.Reset();
            continue;
        }
        const PluginRow* own = ownerOf(archivePlugin);
        if (!own) {
            ++sites->unresolved;
            continue;
        }
        if (allDone.insert(own->lower + "|" + script + "|e").second) {
            allOf(*own, "script " + script + " (" + callee + ") takes a computed EditorID; its own mod's " + own->name);
            ++sites->possibleRoots;
        }
    }
    return true;
}


// ---- the file graph ----

struct Seed {
    uint32_t file;
    uint8_t kind;
    uint32_t pred;
};

void RunPass(const World& w, FileBfs* out, const std::vector<Seed>& seeds) {
    out->pred.assign(w.files.maxFile + 1, kNone);
    out->kind.assign(w.files.maxFile + 1, kUnseen);
    std::vector<uint32_t> queue;
    queue.reserve(seeds.size() * 2);
    for (const Seed& s : seeds)
        if (out->kind[s.file] == kUnseen) {
            out->kind[s.file] = s.kind;
            out->pred[s.file] = s.pred;
            queue.push_back(s.file);
        }
    for (size_t head = 0; head < queue.size(); ++head) {
        const uint32_t n = queue[head];
        for (uint32_t e = w.fileOff[n]; e < w.fileOff[n + 1]; ++e) {
            const uint32_t t = w.fileTo[e];
            if (out->kind[t] != kUnseen) continue;
            out->kind[t] = kFromFile;
            out->pred[t] = n;
            queue.push_back(t);
        }
    }
}

bool LoadFileGraph(sqlite3* ph, sqlite3* ah, World* w, std::string* error) {
    Files& fl = w->files;
    // The winning copy of every path.
    {
        Sql q(ah, "SELECT file_id, path_id FROM files WHERE is_winner = 1", error);
        if (!q.ok()) return false;
        std::vector<std::pair<uint32_t, uint32_t>> win;
        while (q.Next()) win.push_back({static_cast<uint32_t>(q.I(0)), static_cast<uint32_t>(q.I(1))});
        uint32_t maxPath = 0;
        for (const auto& p : win) {
            fl.maxFile = std::max(fl.maxFile, p.first);
            maxPath = std::max(maxPath, p.second);
        }
        {
            std::string e;
            Sql m(ah, "SELECT max(file_id) FROM files", &e);
            if (m.Next()) fl.maxFile = std::max<uint32_t>(fl.maxFile, static_cast<uint32_t>(m.I(0)));
        }
        fl.winnerOfPath.assign(maxPath + 1, 0);
        fl.isWinner.assign(fl.maxFile + 1, 0);
        for (const auto& p : win) {
            fl.winnerOfPath[p.second] = p.first;
            fl.isWinner[p.first] = 1;
        }
    }
    // Field names, for the chains.
    {
        Sql q(ph, "SELECT path_id, path FROM ref_paths", error);
        if (!q.ok()) return false;
        while (q.Next()) {
            const size_t id = static_cast<size_t>(q.I(0));
            if (w->fieldNames.size() <= id) w->fieldNames.resize(id + 1);
            w->fieldNames[id] = q.S(1);
        }
    }
    // Record -> file: every name an occurrence holds that is a winning file of the load order.
    {
        Sql q(ph, "SELECT form_id, path, path_id FROM asset_refs WHERE form_id IS NOT NULL", error);
        Sql lookup(ah, "SELECT path_id FROM paths WHERE path = ?1", error);
        if (!q.ok() || !lookup.ok()) return false;
        std::unordered_map<std::string, uint32_t> pathIds;
        std::set<std::tuple<int64_t, uint32_t, uint32_t>> seen;
        while (q.Next()) {
            std::string path = q.S(1);
            auto it = pathIds.find(path);
            uint32_t pid = 0;
            if (it == pathIds.end()) {
                lookup.Text(1, path);
                if (lookup.Next()) pid = static_cast<uint32_t>(lookup.I(0));
                lookup.Reset();
                pathIds.emplace(std::move(path), pid);
            } else {
                pid = it->second;
            }
            if (!pid || pid >= fl.winnerOfPath.size() || !fl.winnerOfPath[pid]) continue;
            RecFile rf;
            rf.formId = q.I(0);
            rf.rec = w->forms.OfId(rf.formId);
            rf.file = fl.winnerOfPath[pid];
            rf.field = static_cast<uint32_t>(q.I(2));
            if (!seen.insert({rf.formId, rf.file, rf.field}).second) continue;
            w->recFiles.push_back(rf);
        }
    }
    // File -> file: textures a mesh names, files its extra data names, files a Havok file names (resolved under a project), the script a
    // script extends.
    {
        std::vector<std::pair<uint32_t, uint32_t>> pairs;
        for (const char* sql : {"SELECT file_id, path_id FROM nif_textures WHERE path_id IS NOT NULL",
                                "SELECT file_id, path_id FROM nif_refs WHERE path_id IS NOT NULL",
                                "SELECT file_id, path_id FROM hkx_refs WHERE project_file_id IS NOT NULL AND path_id IS NOT NULL",
                                // a script that extends another runs the parent's code too: the parent loads with the child
                                "SELECT x.file_id, q.path_id FROM pex x JOIN paths q ON q.path = x.parent_path WHERE x.parent_path IS NOT NULL"}) {
            Sql q(ah, sql, error);
            if (!q.ok()) return false;
            while (q.Next()) {
                const uint32_t src = static_cast<uint32_t>(q.I(0)), pid = static_cast<uint32_t>(q.I(1));
                if (src >= fl.isWinner.size() || !fl.isWinner[src] || pid >= fl.winnerOfPath.size()) continue;
                const uint32_t dst = fl.winnerOfPath[pid];
                if (dst && dst != src) pairs.push_back({src, dst});
            }
        }
        std::sort(pairs.begin(), pairs.end());
        pairs.erase(std::unique(pairs.begin(), pairs.end()), pairs.end());
        w->fileOff.assign(fl.maxFile + 2, 0);
        w->revOff.assign(fl.maxFile + 2, 0);
        for (const auto& p : pairs) {
            ++w->fileOff[p.first + 1];
            ++w->revOff[p.second + 1];
        }
        for (size_t i = 1; i < w->fileOff.size(); ++i) {
            w->fileOff[i] += w->fileOff[i - 1];
            w->revOff[i] += w->revOff[i - 1];
        }
        w->fileTo.resize(pairs.size());
        w->revTo.resize(pairs.size());
        std::vector<uint32_t> fillR(w->revOff.begin(), w->revOff.end() - 1);
        size_t k = 0;
        for (const auto& p : pairs) w->fileTo[k++] = p.second;  // (sorted by source, so the offsets line up)
        for (const auto& p : pairs) w->revTo[fillR[p.second]++] = p.first;
    }
    // Records by file.
    {
        w->recOfFileOff.assign(fl.maxFile + 2, 0);
        for (const RecFile& r : w->recFiles) ++w->recOfFileOff[r.file + 1];
        for (size_t i = 1; i < w->recOfFileOff.size(); ++i) w->recOfFileOff[i] += w->recOfFileOff[i - 1];
        w->recOfFile.resize(w->recFiles.size());
        std::vector<uint32_t> fill(w->recOfFileOff.begin(), w->recOfFileOff.end() - 1);
        for (size_t i = 0; i < w->recFiles.size(); ++i) w->recOfFile[fill[w->recFiles[i].file]++] = static_cast<uint32_t>(i);
    }
    // Conventions: the files the game loads because of their name and place.
    {
        auto masked = [&](const PluginRow& p, int64_t id) { return p.light ? (id & 0xFFF) : (id & 0xFFFFFF); };
        for (const char* kind : {"facegen", "voice"}) {
            Sql q(ah, std::string("SELECT t.file_id, t.plugin, t.object_id FROM ") + kind + " t JOIN files f ON f.file_id = t.file_id WHERE f.is_winner = 1", error);
            if (!q.ok()) return false;
            while (q.Next()) {
                auto it = w->pluginByLower.find(Lower(q.S(1)));
                if (it == w->pluginByLower.end()) continue;
                const PluginRow& p = w->plugins[it->second];
                ConvSeed c;
                c.file = static_cast<uint32_t>(q.I(0));
                c.rec = w->forms.OfKey(p.no * 16777216 + masked(p, q.I(2)));
                c.kind = kind[0] == 'f' ? 1 : 2;
                if (c.rec != kNone) w->convs.push_back(c);
            }
        }
        std::unordered_map<std::string, uint32_t> wrld;
        {
            Sql q(ph, "SELECT lower(edid), form_key FROM forms WHERE type = 'WRLD' AND is_winner = 1 AND edid IS NOT NULL", error);
            if (!q.ok()) return false;
            while (q.Next()) wrld[q.S(0)] = w->forms.OfKey(q.I(1));
        }
        Sql q(ah,
              "SELECT f.file_id, p.path FROM files f JOIN paths p ON p.path_id = f.path_id WHERE f.is_winner = 1 AND ("
              "p.path LIKE 'meshes\\terrain\\%' OR p.path LIKE 'textures\\terrain\\%' OR p.path LIKE 'textures\\interface\\%' OR p.path LIKE 'interface\\%' OR "
              "(p.path LIKE 'meshes\\actors\\%' AND (instr(p.path, '\\dynamicanimationreplacer\\') > 0 OR instr(p.path, '\\openanimationreplacer\\') > 0)))",
              error);
        if (!q.ok()) return false;
        while (q.Next()) {
            const std::string path = q.S(1);
            ConvSeed c;
            c.file = static_cast<uint32_t>(q.I(0));
            if (path.rfind("meshes\\terrain\\", 0) == 0 || path.rfind("textures\\terrain\\", 0) == 0) {
                const size_t a = path.find('\\', path.find('\\') + 1) + 1, b = path.find('\\', a);
                if (b == std::string::npos) continue;
                auto it = wrld.find(path.substr(a, b - a));
                if (it == wrld.end() || it->second == kNone) continue;
                c.rec = it->second;
                c.kind = 3;
            } else if (path.rfind("textures\\interface\\", 0) == 0 || path.rfind("interface\\", 0) == 0) {
                c.kind = 4;
            } else {
                c.kind = 5;
            }
            w->convs.push_back(c);
        }
        w->convOfFileOff.assign(fl.maxFile + 2, 0);
        for (const ConvSeed& c : w->convs) ++w->convOfFileOff[c.file + 1];
        for (size_t i = 1; i < w->convOfFileOff.size(); ++i) w->convOfFileOff[i] += w->convOfFileOff[i - 1];
        w->convOfFile.resize(w->convs.size());
        std::vector<uint32_t> fillC(w->convOfFileOff.begin(), w->convOfFileOff.end() - 1);
        for (size_t i = 0; i < w->convs.size(); ++i) w->convOfFile[fillC[w->convs[i].file]++] = static_cast<uint32_t>(i);
    }
    // The four passes: what a used record reaches, what a possibly fetched one reaches, what any winning record names, what
    // only an overridden version names.
    {
        std::vector<Seed> p1, p2, p3, p4;
        for (size_t i = 0; i < w->recFiles.size(); ++i) {
            const RecFile& r = w->recFiles[i];
            if (r.rec == kNone) {
                p4.push_back({r.file, kFromOverridden, static_cast<uint32_t>(i)});
                continue;
            }
            if (w->used[r.rec]) p1.push_back({r.file, kFromRecord, static_cast<uint32_t>(i)});
            if (w->possible[r.rec]) p2.push_back({r.file, kFromRecord, static_cast<uint32_t>(i)});
            p3.push_back({r.file, kFromRecord, static_cast<uint32_t>(i)});
        }
        std::stable_sort(p1.begin(), p1.end(), [&](const Seed& a, const Seed& b) {
            return w->usedDepth[w->recFiles[a.pred].rec] < w->usedDepth[w->recFiles[b.pred].rec];
        });
        for (size_t i = 0; i < w->convs.size(); ++i) {
            const ConvSeed& c = w->convs[i];
            const Seed s{c.file, kFromConvention, static_cast<uint32_t>(i)};
            if (c.rec == kNone || w->used[c.rec]) p1.push_back(s);
            if (c.rec == kNone || w->possible[c.rec]) p2.push_back(s);
            p3.push_back(s);
        }
        RunPass(*w, &w->proven, p1);
        RunPass(*w, &w->possibleBfs, p2);
        RunPass(*w, &w->unusedBfs, p3);
        RunPass(*w, &w->overriddenBfs, p4);
    }
    return true;
}

Loaded LevelOf(const World& w, uint32_t file, bool winner) {
    if (!winner) return Loaded::NotWinner;
    if (w.proven.Seen(file)) return Loaded::Proven;
    if (w.possibleBfs.Seen(file)) return Loaded::PossibleScript;
    if (w.unusedBfs.Seen(file)) return Loaded::UnusedRecords;
    if (w.overriddenBfs.Seen(file)) return Loaded::OverriddenOnly;
    return Loaded::Unreferenced;
}

int EffTier(Loaded l, int ruleTier) { return l == Loaded::Proven || l == Loaded::PossibleScript ? ruleTier : 1; }

// ---- chains and counts ----

struct Namer {
    sqlite3* ph;
    sqlite3* ah;
    const World* w;
    std::unordered_map<uint32_t, std::string> recs, files;
    std::unique_ptr<Sql> edid, path, form, owner;

    Namer(sqlite3* p, sqlite3* a, const World* world) : ph(p), ah(a), w(world) {
        std::string e;
        edid = std::make_unique<Sql>(ph, "SELECT edid FROM forms WHERE id = ?1", &e);
        form = std::make_unique<Sql>(ph, "SELECT type, form_key, plugin_no, edid FROM forms WHERE id = ?1", &e);
        owner = std::make_unique<Sql>(ph, "SELECT plugin_no FROM forms WHERE id = ?1", &e);
        path = std::make_unique<Sql>(ah, "SELECT p.path FROM files f JOIN paths p ON p.path_id = f.path_id WHERE f.file_id = ?1", &e);
    }
    static std::string Key(const World& w, int64_t key) {
        char buf[32];
        snprintf(buf, sizeof(buf), ":%06llX", static_cast<long long>(key & 0xFFFFFF));
        return PluginName(w, key >> 24) + buf;
    }
    std::string Rec(uint32_t ord) {
        auto it = recs.find(ord);
        if (it != recs.end()) return it->second;
        std::string s = w->forms.typeNames[w->forms.type[ord]] + " " + Key(*w, w->forms.key[ord]);
        edid->Int(1, w->forms.id[ord]);
        if (edid->Next() && !edid->Null(0) && !edid->S(0).empty()) s += " (" + edid->S(0) + ")";
        edid->Reset();
        return recs[ord] = s;
    }
    // A version of a form another plugin overrides: its type, the form, the plugin that holds this version and the plugin whose
    // version wins.
    std::string Version(int64_t formId) {
        form->Int(1, formId);
        std::string s = "?";
        if (form->Next()) {
            s = form->S(0) + " " + Key(*w, form->I(1)) + (!form->Null(3) && !form->S(3).empty() ? " (" + form->S(3) + ")" : "") + ", the version in " +
                PluginName(*w, form->I(2));
            const uint32_t win = w->forms.OfKey(form->I(1));
            if (win != kNone) {
                owner->Int(1, w->forms.id[win]);
                if (owner->Next()) s += " is overridden by " + PluginName(*w, owner->I(0));
                owner->Reset();
            }
        }
        form->Reset();
        return s;
    }
    std::string File(uint32_t id) {
        auto it = files.find(id);
        if (it != files.end()) return it->second;
        path->Int(1, id);
        std::string s = path->Next() ? path->S(0) : "?";
        path->Reset();
        return files[id] = s;
    }
};

// The chain from a root to a record, root first.
std::vector<uint32_t> RecordChain(const std::vector<uint32_t>& pred, uint32_t ord) {
    std::vector<uint32_t> chain;
    for (uint32_t cur = ord; cur != kNone && chain.size() < 4096; cur = pred[cur]) {
        chain.push_back(cur);
        if (pred[cur] == cur) break;
    }
    std::reverse(chain.begin(), chain.end());
    return chain;
}

// The script note of a chain's first form, when a script is what makes the form a root (a form the ordinary roots reach has none).
std::vector<std::string> RootNote(const World& w, Loaded level, uint32_t first) {
    std::vector<std::string> out;
    if (level == Loaded::Proven) {
        if (first < w.usedLate.size() && w.usedLate[first]) {
            auto it = w.rootNote.find(first);
            if (it != w.rootNote.end()) out.push_back(it->second);
        }
    } else if (level == Loaded::PossibleScript && first < w.possibleLate.size() && w.possibleLate[first]) {
        auto it = w.possibleNote.find(first);
        if (it != w.possibleNote.end()) {
            out.push_back(it->second);
        } else if ((it = w.rootNote.find(first)) != w.rootNote.end()) {
            out.push_back(it->second);
        }
    }
    return out;
}

std::string Via(const World& w, Namer* n, Loaded level, uint32_t file) {
    const FileBfs* b = level == Loaded::Proven ? &w.proven
                       : level == Loaded::PossibleScript ? &w.possibleBfs
                       : level == Loaded::UnusedRecords ? &w.unusedBfs
                       : level == Loaded::OverriddenOnly ? &w.overriddenBfs
                                                         : nullptr;
    if (!b || !b->Seen(file)) return std::string();
    std::vector<std::string> tail;  // files, last first
    std::vector<std::string> head;
    uint32_t cur = file;
    for (int guard = 0; guard < 64; ++guard) {
        tail.push_back(n->File(cur));
        const uint8_t k = b->kind[cur];
        const uint32_t pred = b->pred[cur];
        if (k == kFromFile) {
            cur = pred;
            continue;
        }
        if (k == kFromRecord || k == kFromOverridden) {
            const RecFile& rf = w.recFiles[pred];
            std::string last;
            if (k == kFromOverridden) {
                last = "overridden: " + n->Version(rf.formId);
            } else {
                const std::vector<uint32_t>* up = level == Loaded::Proven ? &w.usedPred : level == Loaded::PossibleScript ? &w.possiblePred : nullptr;
                if (up) {
                    const std::vector<uint32_t> chain = RecordChain(*up, rf.rec);
                    if (!chain.empty()) {
                        const std::vector<std::string> note = RootNote(w, level, chain.front());
                        head.insert(head.end(), note.begin(), note.end());
                    }
                    for (size_t i = 0; i + 1 < chain.size(); ++i) head.push_back(n->Rec(chain[i]));
                    last = n->Rec(rf.rec);
                } else {
                    last = "unused " + n->Rec(rf.rec);
                }
            }
            last += " " + (rf.field < w.fieldNames.size() ? w.fieldNames[rf.field] : std::string("?"));
            head.push_back(last);
        } else if (k == kFromConvention) {
            const ConvSeed& c = w.convs[pred];
            std::string t = kConvNames[c.kind];
            if (c.rec != kNone) {
                if (level == Loaded::Proven || level == Loaded::PossibleScript) {
                    const std::vector<uint32_t>& up = level == Loaded::Proven ? w.usedPred : w.possiblePred;
                    const std::vector<uint32_t> chain = RecordChain(up, c.rec);
                    if (!chain.empty()) {
                        const std::vector<std::string> note = RootNote(w, level, chain.front());
                        head.insert(head.end(), note.begin(), note.end());
                    }
                    for (size_t i = 0; i + 1 < chain.size(); ++i) head.push_back(n->Rec(chain[i]));
                }
                t += " " + n->Rec(c.rec);
            }
            head.push_back(t);
        }
        break;
    }
    std::vector<std::string> all = head;
    for (auto it = tail.rbegin(); it != tail.rend(); ++it) all.push_back(*it);
    if (all.size() > 10) {
        std::vector<std::string> cut(all.begin(), all.begin() + 4);
        cut.push_back("... (" + std::to_string(all.size() - 9) + " more)");
        cut.insert(cut.end(), all.end() - 5, all.end());
        all.swap(cut);
    }
    std::string s;
    for (const auto& e : all) s += (s.empty() ? "" : " -> ") + e;
    return s;
}

// The records that reach a file, by the level's own measure, found backwards through the files that name it.
void CountRecords(const World& w, Loaded level, uint32_t file, int64_t* count, bool* capped) {
    std::unordered_set<int64_t> recs;
    std::unordered_set<uint32_t> seen;
    std::vector<uint32_t> stack = {file};
    seen.insert(file);
    constexpr size_t kCap = 20000;
    auto relevant = [&](uint32_t rec) {
        switch (level) {
            case Loaded::Proven: return rec != kNone && w.used[rec] != 0;
            case Loaded::PossibleScript: return rec != kNone && w.possible[rec] != 0;
            case Loaded::UnusedRecords: return rec != kNone;
            case Loaded::OverriddenOnly: return rec == kNone;
            default: return false;
        }
    };
    *capped = false;
    while (!stack.empty()) {
        const uint32_t f = stack.back();
        stack.pop_back();
        for (uint32_t e = w.recOfFileOff[f]; e < w.recOfFileOff[f + 1]; ++e) {
            const RecFile& r = w.recFiles[w.recOfFile[e]];
            if (relevant(r.rec)) recs.insert(r.rec == kNone ? -r.formId : static_cast<int64_t>(r.rec));
        }
        for (uint32_t e = w.revOff[f]; e < w.revOff[f + 1]; ++e) {
            const uint32_t s = w.revTo[e];
            if (!seen.insert(s).second) continue;
            if (seen.size() > kCap) {
                *capped = true;
                stack.clear();
                break;
            }
            stack.push_back(s);
        }
    }
    for (uint32_t sf : seen) {
        if (sf + 1 >= w.convOfFileOff.size()) continue;
        for (uint32_t e = w.convOfFileOff[sf]; e < w.convOfFileOff[sf + 1]; ++e) {
            const ConvSeed& c = w.convs[w.convOfFile[e]];
            if (c.rec == kNone ? (level == Loaded::Proven || level == Loaded::PossibleScript || level == Loaded::UnusedRecords) : relevant(c.rec))
                recs.insert(c.rec == kNone ? ((static_cast<int64_t>(1) << 60) | c.kind) : static_cast<int64_t>(c.rec));
        }
    }
    *count = static_cast<int64_t>(recs.size());
}

// ---- the facts and the checks ----

struct Cand {
    uint32_t file = 0;
    uint8_t type = 0;  // 0 nif, 1 hkx, 2 dds, 3 pex
    bool winner = false;
    uint32_t archive = 0;  // files.file_id of the archive (0: loose)
    int64_t root = 0;
    std::string path, ext;
    uint64_t size = 0;
    Loaded level = Loaded::Unreferenced;
    FactVerdict verdict;
    bool read = false;
};

std::wstring JoinRoot(const std::string& root, const std::string& rel) {
    std::string s = root;
    if (!s.empty() && s.back() != '\\' && s.back() != '/') s += '\\';
    return platform::FromUtf8(s + rel);
}

void ReadCand(const Cand& c, const std::wstring& loosePath, const std::wstring& archivePath, std::vector<uint8_t>* buf, bsa::Reader* reader,
              std::wstring* openArchive, std::vector<AssetProblem>* out, bool* ok, std::string* err) {
    const size_t want = AssetBytesNeeded(c.ext);
    *ok = false;
    if (c.archive == 0) {
        uint64_t size = 0;
        platform::FileInfo info;
        const fs::path p = platform::LongFsPath(fs::path(loosePath));
        if (c.ext != "dds" && platform::Stat(p, &info) && info.size > want) {
            *err = "not checked: " + std::to_string(info.size) + " bytes, over the " + std::to_string(want) + " that are read";
            return;
        }
        if (!platform::ReadPrefix(p, want, buf, &size)) {
            *err = "cannot be read";
            return;
        }
        *out = CheckAsset(c.ext, buf->data(), buf->size(), size, c.path);
        *ok = true;
        return;
    }
    if (*openArchive != archivePath) {
        reader->close();
        const bsa::Status s = reader->open(platform::LongFsPath(fs::path(archivePath)));
        if (s != bsa::Status::Ok) {
            *err = std::string("the archive cannot be opened: ") + bsa::to_string(s);
            openArchive->clear();
            return;
        }
        *openArchive = archivePath;
    }
    bsa::Entry e;
    if (reader->find(c.path, e) != bsa::Status::Ok) {
        // (An archive whose hashes are not the game's, or a file name hashed another way: look through the names.)
        bool found = false;
        for (uint32_t i = 0; i < reader->header().fileCount && !found; ++i) {
            bsa::Entry t;
            std::string_view folder, file;
            if (reader->entry(i, t) != bsa::Status::Ok || reader->folder_name(t.folderIndex, folder) != bsa::Status::Ok ||
                reader->file_name(t, file) != bsa::Status::Ok)
                continue;
            std::string name = Lower(std::string(folder));
            if (!name.empty()) name += '\\';
            name += Lower(std::string(file));
            for (auto& ch : name)
                if (ch == '/') ch = '\\';
            if (name == c.path) {
                e = t;
                found = true;
            }
        }
        if (!found) {
            *err = "not found in its archive";
            return;
        }
    }
    if (c.ext == "dds" && !e.compressed) {
        // A stored texture is checked straight from the archive's mapping: the checks need the header and the file's size, not a
        // copy of the pixels (a 16384 x 16384 texture is hundreds of MB, times 16 threads).
        const uint8_t* data = nullptr;
        size_t stored = 0;
        const bsa::Status r = reader->raw(e, data, stored);
        if (r == bsa::Status::Ok) {
            *out = CheckAsset(c.ext, data, std::min<size_t>(stored, want), stored, c.path);
            *ok = true;
            return;
        }
    }
    uint32_t size = 0;
    bsa::Status s = reader->uncompressed_size(e, size);
    const size_t cap = c.ext == "dds" ? (size_t{512} << 20) : want;  // (a compressed texture is unpacked whole, as the file mode does)
    if (s == bsa::Status::Ok && size > cap) {
        *err = "not checked: " + std::to_string(size) + " bytes, over the " + std::to_string(cap) + " that are read";
        return;
    }
    if (s == bsa::Status::Ok) s = reader->read(e, *buf, cap);
    if (s != bsa::Status::Ok) {
        // The entry is there but does not unpack: the game cannot load it either.
        const char* id = c.ext == "nif" ? "AS-NIF-002" : c.ext == "hkx" ? "AS-HKX-002" : "AS-DDS-001";
        for (const auto& r : AssetRules())
            if (std::string(r.id) == id) out->push_back({&r, std::string("in the archive: ") + bsa::to_string(s)});
        *ok = true;
        return;
    }
    *out = CheckAsset(c.ext, buf->data(), buf->size(), buf->size(), c.path);
    *ok = true;
}

double PeakMegabytes() { return static_cast<double>(platform::PeakMemoryBytes()) / (1024.0 * 1024.0); }

}  // namespace

bool CheckAssetsLoaded(const LoadedOptions& opt, LoadedReport* out, std::string* error) {
    auto say = [&](const std::string& s) {
        if (opt.progress) opt.progress(s);
    };
    if (!CheckLoadedPair(opt.pluginDb, opt.assetsDb, error)) return false;
    Ro pdb, adb;
    if (!pdb.Open(opt.pluginDb, error) || !adb.Open(opt.assetsDb, error)) return false;
    out->pluginDb = platform::ToUtf8(opt.pluginDb);
    out->assetsDb = platform::ToUtf8(opt.assetsDb);
    out->dataDir = Meta(pdb.h, "data_dir");
    const auto t0 = Clock::now();
    auto w = std::make_unique<World>();
    if (!LoadPlugins(pdb.h, w.get(), error) || !LoadForms(pdb.h, w.get(), error) || !LoadEdges(pdb.h, w.get(), error)) return false;
    say("forms: " + std::to_string(w->forms.size()) + " winning occurrences, " + std::to_string(w->graph.to.size()) + " references");
    // Roots: the script ones first (they decide root notes), then the types and flags.
    std::vector<uint32_t> exact, possibleRoots, roots;
    ScriptSites sites;
    if (!ScriptRoots(pdb.h, adb.h, w.get(), &exact, &possibleRoots, &sites, error)) return false;
    // Counts are of distinct forms (many scripts name the same form, many sites name the same plugin).
    for (auto* v : {&exact, &possibleRoots}) {
        std::sort(v->begin(), v->end());
        v->erase(std::unique(v->begin(), v->end()), v->end());
    }
    if (!FindRoots(pdb.h, w.get(), &roots, error)) return false;
    BfsForms(w.get(), roots, exact, &w->used, &w->usedPred, &w->usedDepth, &w->usedLate);
    {
        std::vector<uint32_t> late = exact;  // what is used may as well be fetched
        late.insert(late.end(), possibleRoots.begin(), possibleRoots.end());
        BfsForms(w.get(), roots, late, &w->possible, &w->possiblePred, nullptr, &w->possibleLate);
    }
    for (size_t i = 0; i < w->used.size(); ++i) out->usedForms += w->used[i];
    out->winnerForms = w->forms.size();
    {
        // Roots: the ordinary ones and the forms only a script fetches (a form that is both counts once).
        std::vector<uint32_t> all = roots;
        all.insert(all.end(), exact.begin(), exact.end());
        std::sort(all.begin(), all.end());
        out->rootForms = static_cast<uint64_t>(std::unique(all.begin(), all.end()) - all.begin());
    }
    out->edges = w->graph.to.size();
    out->scriptExact = exact.size();
    out->scriptPossibleRoots = possibleRoots.size();
    out->scriptUnresolved = sites.unresolved;
    out->secondsUsed = Since(t0);
    say("used set: " + std::to_string(out->usedForms) + " of " + std::to_string(out->winnerForms) + " forms from " + std::to_string(out->rootForms) + " roots");
    const auto t1 = Clock::now();
    if (!LoadFileGraph(pdb.h, adb.h, w.get(), error)) return false;
    out->fileNodes = w->files.maxFile;
    out->fileEdges = w->fileTo.size() + w->recFiles.size();
    out->secondsFiles = Since(t1);
    for (const ConvSeed& c : w->convs) ++out->conventions[c.kind];
    say("file graph: " + std::to_string(w->recFiles.size()) + " record -> file names, " + std::to_string(w->fileTo.size()) + " file -> file names, " +
        std::to_string(w->convs.size()) + " by convention");
    {
        // Scripts the Papyrus reader refused (files.error 'pex calls: ...'): their GetFormFromFile / lookups are not in the database, so a
        // form only they fetch is not rooted.
        std::string e;
        Sql q(adb.h, "SELECT count(*) FROM files WHERE is_winner = 1 AND error LIKE 'pex calls:%'", &e);
        const int64_t bad = q.Next() ? q.I(0) : 0;
        if (bad > 0)
            out->notes.push_back(std::to_string(bad) +
                                 " winning script(s) could not be read for their form lookups (files.error 'pex calls: ...'): a form only they fetch is not counted as loaded, "
                                 "so some files may show as less than proven, and their Game.GetForm calls (AS-PEX-*) are not checked");
    }
    if (sites.unresolved)
        out->notes.push_back(std::to_string(sites.unresolved) +
                             " script lookup(s) compute the plugin or the EditorID and sit in a script whose mod is not known (a loose script, or one in an archive no plugin "
                             "loads): they are not counted against any plugin");
    if (!possibleRoots.empty())
        out->notes.push_back(std::to_string(possibleRoots.size()) +
                             " form(s) may be fetched by a script that computes the form (its own mod's plugin): files only they reach are 'possible-script'");

    // ---- the problem files ----
    const auto t2 = Clock::now();
    std::unordered_map<int64_t, std::string> rootPathMap;
    {
        Sql q(adb.h, "SELECT root_id, path FROM roots", error);
        if (!q.ok()) return false;
        while (q.Next()) rootPathMap[q.I(0)] = q.S(1);
    }
    // (The worker threads only read this map, through find(): operator[] would insert a missing root and race.)
    const std::unordered_map<int64_t, std::string>& rootPath = rootPathMap;
    auto fullPath = [&](int64_t root, const std::string& rel, std::wstring* out) {
        auto r = rootPath.find(root);
        if (r == rootPath.end()) return false;
        *out = JoinRoot(r->second, rel);
        return true;
    };
    struct ArchiveRow {
        int64_t root;
        std::string path;
    };
    std::unordered_map<uint32_t, ArchiveRow> archives;
    {
        Sql q(adb.h, "SELECT a.file_id, f.root_id, p.path FROM archives a JOIN files f ON f.file_id = a.file_id JOIN paths p ON p.path_id = f.path_id", error);
        if (!q.ok()) return false;
        while (q.Next()) archives[static_cast<uint32_t>(q.I(0))] = {q.I(1), q.S(2)};
    }
    std::vector<Cand> cands;
    auto addCands = [&](uint8_t type, const char* ext, const char* sql) -> bool {
        Sql q(adb.h, sql, error);
        if (!q.ok()) return false;
        while (q.Next()) {
            Cand c;
            c.file = static_cast<uint32_t>(q.I(0));
            c.type = type;
            c.winner = q.I(1) != 0;
            c.archive = q.Null(2) ? 0 : static_cast<uint32_t>(q.I(2));
            c.root = q.I(3);
            c.size = static_cast<uint64_t>(q.I(4));
            c.path = q.S(5);
            c.ext = ext;
            AssetFacts f;
            f.ext = ext;
            f.path = c.path;
            f.size = c.size;
            f.haveRow = !q.Null(6);
            f.error = q.Null(type == 2 ? 15 : 9) ? std::string() : q.S(type == 2 ? 15 : 9);
            if (type == 0) {
                f.game = q.Null(7) ? "" : q.S(7);
                f.skinStrips = !q.Null(8) && q.I(8) != 0;
            } else if (type == 1) {
                f.pointerSize = q.Null(7) ? 0 : static_cast<int>(q.I(7));
                f.valid = !q.Null(8) && q.I(8) != 0;
            } else {
                f.width = static_cast<uint32_t>(q.I(7));
                f.height = static_cast<uint32_t>(q.I(8));
                f.format = q.Null(9) ? "" : q.S(9);
                f.dxgi = q.Null(10) ? -1 : q.I(10);
                f.mips = static_cast<uint32_t>(std::max<int64_t>(1, q.I(11)));
                f.cubemap = q.I(12) != 0;
                f.dx10 = q.I(13) != 0;
                f.arraySize = static_cast<uint32_t>(std::max<int64_t>(1, q.I(14)));
            }
            c.verdict = CheckFromFacts(f);
            if (c.winner) ++out->checked[type];
            if (c.verdict.problems.empty() && !c.verdict.needsRead && !c.verdict.mayHideMore) continue;
            c.level = LevelOf(*w, c.file, c.winner);
            cands.push_back(std::move(c));
        }
        return true;
    };
    if (!addCands(0, "nif",
                  "SELECT f.file_id, f.is_winner, f.archive_id, f.root_id, f.size, p.path, n.file_id, n.game, n.skin_strips, f.error FROM files f JOIN paths p ON p.path_id = f.path_id "
                  "LEFT JOIN nif n ON n.file_id = f.file_id WHERE p.ext = 'nif' AND f.in_data = 1") ||
        !addCands(1, "hkx",
                  "SELECT f.file_id, f.is_winner, f.archive_id, f.root_id, f.size, p.path, h.file_id, h.pointer_size, h.is_valid, f.error FROM files f JOIN paths p ON p.path_id = f.path_id "
                  "LEFT JOIN hkx h ON h.file_id = f.file_id WHERE p.ext = 'hkx' AND f.in_data = 1") ||
        !addCands(2, "dds",
                  "SELECT f.file_id, f.is_winner, f.archive_id, f.root_id, f.size, p.path, d.file_id, d.width, d.height, d.format, d.dxgi, d.mips, d.is_cubemap, d.is_dx10, d.array_size, f.error "
                  "FROM files f JOIN paths p ON p.path_id = f.path_id LEFT JOIN dds d ON d.file_id = f.file_id WHERE p.ext = 'dds' AND f.in_data = 1"))
        return false;
    // Scripts: every Game.GetForm / Game.GetFormEx call site (pex_form_refs holds one row per call: the literal or "dynamic"), judged from
    // the rows alone; no script is read. A script is as loaded as a record that attaches it (VMAD) makes it, through the file graph.
    {
        Sql q(adb.h,
              "SELECT f.file_id, f.is_winner, f.archive_id, f.root_id, f.size, p.path, r.object, r.state, r.function, r.ip, r.callee, r.kind, r.raw_id, r.variable "
              "FROM pex_form_refs r JOIN files f ON f.file_id = r.file_id JOIN paths p ON p.path_id = f.path_id "
              "WHERE f.in_data = 1 AND r.plugin_kind = 'none' AND lower(r.callee) IN ('game.getform', 'game.getformex') ORDER BY r.file_id, r.idx",
              error);
        if (!q.ok()) return false;
        uint32_t current = 0;
        while (q.Next()) {
            const uint32_t file = static_cast<uint32_t>(q.I(0));
            if (cands.empty() || cands.back().type != 3 || file != current) {
                Cand c;
                c.file = file;
                c.type = 3;
                c.winner = q.I(1) != 0;
                c.archive = q.Null(2) ? 0 : static_cast<uint32_t>(q.I(2));
                c.root = q.I(3);
                c.size = static_cast<uint64_t>(q.I(4));
                c.path = q.S(5);
                c.ext = "pex";
                c.level = LevelOf(*w, c.file, c.winner);
                cands.push_back(std::move(c));
                current = file;
            }
            ScriptFormCall call;
            call.object = q.Null(6) ? "" : q.S(6);
            call.state = q.Null(7) ? "" : q.S(7);
            call.function = q.Null(8) ? "" : q.S(8);
            call.ip = static_cast<uint32_t>(q.I(9));
            call.callee = q.S(10);
            call.kind = q.S(11);
            call.rawId = q.Null(12) ? 0 : static_cast<uint32_t>(q.I(12));
            call.variable = q.Null(13) ? "" : q.S(13);
            AssetProblem p;
            if (CheckScriptCall(call, &p)) cands.back().verdict.problems.push_back(std::move(p));
        }
        Sql n(adb.h, "SELECT count(*) FROM files f JOIN paths p ON p.path_id = f.path_id WHERE p.ext = 'pex' AND f.is_winner = 1 AND f.in_data = 1", error);
        if (!n.ok() || !n.Next()) return false;
        out->checkedScripts = static_cast<uint64_t>(n.I(0));
    }
    say("facts: " + std::to_string(cands.size()) + " files to look at (of " + std::to_string(out->checked[0] + out->checked[1] + out->checked[2]) + " winning nif, hkx, dds, and " +
        std::to_string(out->checkedScripts) + " winning scripts)");

    auto permitted = [&](Loaded l) {
        return opt.show == LoadedFilter::All || l == Loaded::Proven || (opt.show == LoadedFilter::Possible && l == Loaded::PossibleScript);
    };
    auto shownAt = [&](Loaded l, int ruleTier) { return permitted(l) && checks::HasTier(opt.tiers, EffTier(l, ruleTier)); };
    // Which files are read again: the facts could not settle them (or a mesh the facts call "both" may hold a skinned shape).
    // Not what --loaded and --tier ask for: those only choose what is shown, never what is found, so every run gives a file the
    // same verdict and the same counts.
    std::vector<size_t> toRead;
    for (size_t i = 0; i < cands.size(); ++i)
        if (cands[i].verdict.needsRead || cands[i].verdict.mayHideMore) toRead.push_back(i);  // (a copy another file hides is judged the way the file mode would)
    say("reading " + std::to_string(toRead.size()) + " files again");
    {
        // Groups: every file of one archive together (one open), loose files in runs.
        std::map<uint32_t, std::vector<size_t>> byArchive;
        std::vector<std::vector<size_t>> groups;
        for (size_t i : toRead) {
            if (cands[i].archive) {
                byArchive[cands[i].archive].push_back(i);
            } else {
                if (groups.empty() || groups.back().size() >= 64 || cands[groups.back()[0]].archive) groups.emplace_back();
                groups.back().push_back(i);
            }
        }
        for (auto& g : byArchive) groups.push_back(std::move(g.second));
        std::atomic<size_t> next{0};
        std::mutex mu;
        std::vector<std::string> errs;
        std::vector<std::vector<AssetProblem>> results(cands.size());
        std::vector<uint8_t> done(cands.size(), 0);
        int threads = opt.threads > 0 ? opt.threads : static_cast<int>(std::thread::hardware_concurrency());
        threads = std::max(1, std::min(threads, 16));
        auto work = [&]() {
            std::vector<uint8_t> buf;
            bsa::Reader reader;
            std::wstring openArchive;
            for (;;) {
                const size_t g = next++;
                if (g >= groups.size()) return;
                for (size_t i : groups[g]) {
                    const Cand& c = cands[i];
                    std::wstring loose, arch;
                    std::string missing;
                    if (c.archive) {
                        auto a = archives.find(c.archive);
                        if (a == archives.end())
                            missing = "its archive (file " + std::to_string(c.archive) + ") has no archives row in the assets database";
                        else if (!fullPath(a->second.root, a->second.path, &arch))
                            missing = "its archive's root (" + std::to_string(a->second.root) + ") has no roots row in the assets database";
                    } else if (!fullPath(c.root, c.path, &loose)) {
                        missing = "its root (" + std::to_string(c.root) + ") has no roots row in the assets database";
                    }
                    if (!missing.empty()) {
                        std::lock_guard<std::mutex> lk(mu);
                        errs.push_back(c.path + ": " + missing);
                        continue;
                    }
                    std::vector<AssetProblem> res;
                    bool ok = false;
                    std::string err;
                    try {
                        ReadCand(c, loose, arch, &buf, &reader, &openArchive, &res, &ok, &err);
                    } catch (const std::exception& ex) {
                        err = ex.what();
                    }
                    if (ok) {
                        results[i] = std::move(res);
                        done[i] = 1;
                    } else {
                        std::lock_guard<std::mutex> lk(mu);
                        errs.push_back(c.path + ": " + err);
                    }
                    if (buf.capacity() > (size_t{32} << 20)) std::vector<uint8_t>().swap(buf);
                }
            }
        };
        std::vector<std::thread> pool;
        for (int t = 1; t < threads; ++t) pool.emplace_back(work);
        work();
        for (auto& t : pool) t.join();
        for (size_t i : toRead)
            if (done[i]) {
                cands[i].verdict.problems = std::move(results[i]);
                cands[i].read = true;
                ++out->reread;
            }
        std::sort(errs.begin(), errs.end());
        for (auto& e : errs) out->errors.push_back(std::move(e));
    }
    out->secondsChecks = Since(t2);

    // ---- findings ----
    const auto& rules = AssetRules();
    out->counts.assign(rules.size(), 0);
    out->byRuleLevel.assign(rules.size(), {});
    Namer namer(pdb.h, adb.h, w.get());
    for (Cand& c : cands) {
        for (const AssetProblem& p : c.verdict.problems) {
            const size_t ri = static_cast<size_t>(p.rule - rules.data());
            ++out->counts[ri];
            ++out->perLevel[static_cast<int>(c.level)];
            ++out->byRuleLevel[ri][static_cast<int>(c.level)];
            LoadedFinding f;
            f.rule = p.rule;
            f.tier = EffTier(c.level, p.rule->tier);
            f.loaded = c.level;
            f.path = c.path;
            f.detail = p.detail;
            f.shown = shownAt(c.level, p.rule->tier);
            if (!f.shown) continue;
            if (c.archive) {
                auto a = archives.find(c.archive);
                std::wstring full;
                f.file = a != archives.end() && fullPath(a->second.root, a->second.path, &full) ? platform::ToUtf8(full) : "?";
                f.entry = c.path;
            } else {
                std::wstring full;
                f.file = fullPath(c.root, c.path, &full) ? platform::ToUtf8(full) : "?";
            }
            f.via = Via(*w, &namer, c.level, c.file);
            CountRecords(*w, c.level, c.file, &f.records, &f.recordsCapped);
            out->findings.push_back(std::move(f));
        }
    }
    std::stable_sort(out->findings.begin(), out->findings.end(), [](const LoadedFinding& a, const LoadedFinding& b) {  // (stable: the call sites of one script stay in call order)
        if (a.tier != b.tier) return a.tier > b.tier;
        if (a.rule != b.rule) return a.rule < b.rule;
        if (a.loaded != b.loaded) return a.loaded < b.loaded;
        if (a.path != b.path) return a.path < b.path;
        return a.file < b.file;
    });
    {
        // What the script level means: only a record's VMAD (or a script that extends the script) attaches a script here.
        uint64_t unreferenced = 0;
        for (const auto& c : cands) {
            if (c.type != 3) continue;
            out->scriptCalls += c.verdict.problems.size();
            if (c.level == Loaded::Unreferenced) unreferenced += c.verdict.problems.size();
        }
        if (unreferenced)
            out->notes.push_back(std::to_string(unreferenced) +
                                 " Game.GetForm / GetFormEx call(s) sit in scripts no record attaches (no VMAD names them, no attached script extends them): a script another script "
                                 "only calls a global function of (a shared helper library) looks like this, so they are not shown by default (--loaded all)");
    }
    out->peakMegabytes = PeakMegabytes();
    return true;
}

}  // namespace assets
}  // namespace skqe
