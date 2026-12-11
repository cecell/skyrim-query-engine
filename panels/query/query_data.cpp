// The query panel's data layer. See query_data.h. Read-only SQL over the
// build-db schema (17-18): forms, plugins, plugin_masters, plugin_facts,
// form_refs, form_names/fts_names_tri, st_tables/st_columns and the per-type
// tables; winning_files in the asset database.
#include "query_data.h"

#include "data_files.h"
#include "dbq.h"
#include "pattern_engine.h"
#include "plugin.h"
#include "pattern_value.h"
#include "sqlite3.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <functional>
#include <sstream>
#include <unordered_map>

namespace skqe::panel {
namespace {

std::wstring Widen(const std::string& s) {
    std::wstring w;
    // UTF-8 -> UTF-16 (paths may hold any Unicode)
    size_t i = 0;
    while (i < s.size()) {
        unsigned char c = (unsigned char)s[i];
        uint32_t cp = 0;
        int n = 0;
        if (c < 0x80) { cp = c; n = 1; }
        else if ((c >> 5) == 6 && i + 1 < s.size()) { cp = ((c & 0x1F) << 6) | (s[i + 1] & 0x3F); n = 2; }
        else if ((c >> 4) == 14 && i + 2 < s.size()) { cp = ((c & 0x0F) << 12) | ((s[i + 1] & 0x3F) << 6) | (s[i + 2] & 0x3F); n = 3; }
        else if ((c >> 3) == 30 && i + 3 < s.size()) {
            cp = ((c & 0x07) << 18) | ((s[i + 1] & 0x3F) << 12) | ((s[i + 2] & 0x3F) << 6) | (s[i + 3] & 0x3F); n = 4;
        } else { cp = '?'; n = 1; }
        if (cp >= 0x10000) {
            cp -= 0x10000;
            w.push_back(wchar_t(0xD800 + (cp >> 10)));
            w.push_back(wchar_t(0xDC00 + (cp & 0x3FF)));
        } else {
            w.push_back(wchar_t(cp));
        }
        i += n;
    }
    return w;
}

std::string Lower(std::string s) {
    for (auto& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}
std::string Upper(std::string s) {
    for (auto& c : s) c = (char)std::toupper((unsigned char)c);
    return s;
}
std::string Trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace((unsigned char)s[a])) ++a;
    while (b > a && std::isspace((unsigned char)s[b - 1])) --b;
    return s.substr(a, b - a);
}
std::string Hex6(int64_t v) {
    char b[16];
    std::snprintf(b, sizeof b, "%06llX", (unsigned long long)(v & 0xFFFFFF));
    return b;
}
std::string Num(int64_t v) {
    // 1234567 -> "1,234,567"
    std::string s = std::to_string(v < 0 ? -v : v), out;
    int n = 0;
    for (auto it = s.rbegin(); it != s.rend(); ++it) {
        if (n && n % 3 == 0) out.push_back(',');
        out.push_back(*it);
        ++n;
    }
    if (v < 0) out.push_back('-');
    std::reverse(out.begin(), out.end());
    return out;
}
bool IsHex(const std::string& s) {
    if (s.empty()) return false;
    for (char c : s)
        if (!std::isxdigit((unsigned char)c)) return false;
    return true;
}
std::string SqlQuote(const std::string& s) {
    std::string o = "'";
    for (char c : s) {
        if (c == '\'') o += "''";
        else o += c;
    }
    return o + "'";
}

// A prepared statement with RAII and typed getters.
class Stmt {
public:
    Stmt(sqlite3* db, const std::string& sql) {
        if (sqlite3_prepare_v2(db, sql.c_str(), (int)sql.size(), &st_, nullptr) != SQLITE_OK) {
            err_ = sqlite3_errmsg(db);
            st_ = nullptr;
        }
    }
    ~Stmt() { sqlite3_finalize(st_); }
    Stmt(const Stmt&) = delete;
    Stmt& operator=(const Stmt&) = delete;
    bool ok() const { return st_ != nullptr; }
    const std::string& error() const { return err_; }
    Stmt& bind(int i, int64_t v) { sqlite3_bind_int64(st_, i, v); return *this; }
    Stmt& bind(int i, const std::string& v) { sqlite3_bind_text(st_, i, v.c_str(), (int)v.size(), SQLITE_TRANSIENT); return *this; }
    bool step() {
        if (!st_) return false;
        const int rc = sqlite3_step(st_);
        if (rc == SQLITE_ROW) return true;
        if (rc != SQLITE_DONE) err_ = sqlite3_errmsg(sqlite3_db_handle(st_));
        return false;
    }
    void reset() { sqlite3_reset(st_); sqlite3_clear_bindings(st_); }
    int cols() const { return sqlite3_column_count(st_); }
    std::string name(int i) const { return sqlite3_column_name(st_, i); }
    int type(int i) const { return sqlite3_column_type(st_, i); }
    bool isNull(int i) const { return sqlite3_column_type(st_, i) == SQLITE_NULL; }
    int64_t i64(int i) const { return sqlite3_column_int64(st_, i); }
    double f64(int i) const { return sqlite3_column_double(st_, i); }
    std::string text(int i) const {
        const unsigned char* t = sqlite3_column_text(st_, i);
        return t ? std::string((const char*)t, (size_t)sqlite3_column_bytes(st_, i)) : std::string();
    }
    std::string blobHex(int i) const {
        const auto* p = (const unsigned char*)sqlite3_column_blob(st_, i);
        const int n = sqlite3_column_bytes(st_, i);
        std::string o;
        static const char* hx = "0123456789ABCDEF";
        for (int k = 0; k < n && k < 64; ++k) {
            if (k) o.push_back(' ');
            o.push_back(hx[p[k] >> 4]);
            o.push_back(hx[p[k] & 15]);
        }
        if (n > 64) o += " ...";
        return o;
    }

private:
    sqlite3_stmt* st_ = nullptr;
    std::string err_;
};

// Words people type for record types, besides the 4-letter signature itself.
const std::map<std::string, std::string>& TypeWords() {
    static const std::map<std::string, std::string> m = {
        {"armor", "ARMO"}, {"armour", "ARMO"}, {"armors", "ARMO"}, {"weapon", "WEAP"}, {"weapons", "WEAP"},
        {"npc", "NPC_"}, {"npcs", "NPC_"}, {"book", "BOOK"}, {"books", "BOOK"}, {"spell", "SPEL"},
        {"spells", "SPEL"}, {"quest", "QUST"}, {"quests", "QUST"}, {"keyword", "KYWD"}, {"keywords", "KYWD"},
        {"cell", "CELL"}, {"cells", "CELL"}, {"potion", "ALCH"}, {"potions", "ALCH"}, {"ingredient", "INGR"},
        {"misc", "MISC"}, {"ammo", "AMMO"}, {"container", "CONT"}, {"door", "DOOR"}, {"race", "RACE"},
        {"leveled", "LVLI"}, {"outfit", "OTFT"}, {"perk", "PERK"}, {"enchantment", "ENCH"}, {"light", "LIGH"},
        {"static", "STAT"}, {"furniture", "FURN"}, {"faction", "FACT"}, {"global", "GLOB"}, {"gmst", "GMST"},
        {"reference", "REFR"}, {"refs", "REFR"}, {"actor", "ACHR"}};
    return m;
}

const char* kAssetExts[] = {".nif", ".dds", ".tga", ".wav", ".xwm", ".fuz", ".hkx", ".tri", ".pex",
                            ".swf", ".bgsm", ".bgem", ".lip", ".psc", ".seq", ".egm"};

std::string AssetPrefix(const std::string& lowerPath) {
    auto ends = [&](const char* e) {
        const size_t n = std::strlen(e);
        return lowerPath.size() >= n && lowerPath.compare(lowerPath.size() - n, n, e) == 0;
    };
    if (ends(".nif") || ends(".tri") || ends(".hkx") || ends(".egm") || ends(".bgsm") || ends(".bgem")) return "meshes\\";
    if (ends(".dds") || ends(".tga")) return "textures\\";
    if (ends(".wav") || ends(".xwm") || ends(".fuz") || ends(".lip")) return "sound\\";
    if (ends(".pex")) return "scripts\\";
    if (ends(".psc")) return "scripts\\source\\";
    if (ends(".swf")) return "interface\\";
    if (ends(".seq")) return "seq\\";
    return "";
}
bool LooksLikeAsset(const std::string& v) {
    const std::string l = Lower(v);
    for (const char* e : kAssetExts) {
        const size_t n = std::strlen(e);
        if (l.size() > n && l.compare(l.size() - n, n, e) == 0) return true;
    }
    return false;
}

}  // namespace

struct QueryData::Impl {
    sqlite3* db = nullptr;
    bool haveAssets = false;
    int schema = 0;
    std::unique_ptr<skqe::dbq::Engine> engine;
    bool engineOk = false;
    std::string engineError;
    skqe::dbq::Answer lastAnswer;  // for Choose()
    bool hasLastAnswer = false;
    std::atomic<sqlite3*> live{nullptr};  // for Interrupt from another thread
    std::string buildState;               // skqe_meta.build_state ("" = complete)
    // An early database has no field tables yet: records are decoded from their plugin files.
    std::unique_ptr<skqe::PatternCatalog> catalog;
    std::string catalogError;
    std::unordered_map<int64_t, std::string> pluginPath;      // plugin_no -> file (plugins.path)
    std::vector<std::pair<int64_t, std::shared_ptr<skqe::Plugin>>> openPlugins;  // a few, most recent last

    // plugin_no -> name / load order / masters (loaded once per Open)
    std::unordered_map<int64_t, std::string> pluginName;
    std::unordered_map<int64_t, int64_t> pluginLo;
    std::unordered_map<std::string, int64_t> pluginByLower;
    std::unordered_map<int64_t, std::set<int64_t>> masters;  // direct masters
    std::unordered_map<int64_t, int64_t> modIndex;           // mod_index -> plugin_no (full)
    std::unordered_map<int64_t, int64_t> lightIndex;         // light index -> plugin_no

    std::string Form(int64_t key) const {
        auto it = pluginName.find(key >> 24);
        return (it == pluginName.end() ? std::string("?") : it->second) + ":" + Hex6(key);
    }
    std::string PName(int64_t no) const {
        auto it = pluginName.find(no);
        return it == pluginName.end() ? std::string("#") + std::to_string(no) : it->second;
    }
    bool HasMasterTransitive(int64_t plugin, int64_t master) const {
        std::set<int64_t> seen;
        std::vector<int64_t> todo{plugin};
        while (!todo.empty()) {
            const int64_t p = todo.back();
            todo.pop_back();
            auto it = masters.find(p);
            if (it == masters.end()) continue;
            for (int64_t m : it->second) {
                if (m == master) return true;
                if (seen.insert(m).second) todo.push_back(m);
            }
        }
        return false;
    }
    // The winning EDID (or the form string) for a referenced key.
    std::string FormLabel(int64_t key) {
        if (key <= 0) return "";
        Stmt s(db, "SELECT type, edid FROM forms WHERE form_key=? ORDER BY is_winner DESC LIMIT 1");
        s.bind(1, key);
        if (s.step()) {
            const std::string e = s.text(1);
            return (e.empty() ? std::string() : e + " ") + "[" + s.text(0) + " " + Form(key) + "]";
        }
        return "[missing " + Form(key) + "]";
    }
};

QueryData::QueryData() : d_(new Impl) {}
QueryData::~QueryData() { Close(); }

bool QueryData::IsOpen() const { return d_->db != nullptr; }

void QueryData::Interrupt() {
    if (sqlite3* db = d_->live.load()) sqlite3_interrupt(db);
}

void QueryData::Close() {
    d_->live = nullptr;
    d_->engine.reset();
    d_->engineOk = false;
    if (d_->db) sqlite3_close(d_->db);
    d_->db = nullptr;
    d_->haveAssets = false;
    d_->hasLastAnswer = false;
    d_->pluginName.clear();
    d_->pluginLo.clear();
    d_->pluginByLower.clear();
    d_->masters.clear();
    d_->modIndex.clear();
    d_->lightIndex.clear();
    d_->buildState.clear();
    d_->pluginPath.clear();
    d_->openPlugins.clear();
}

std::string QueryData::BuildState() {
    if (!d_->db) return "?";
    Stmt s(d_->db, "SELECT value FROM skqe_meta WHERE key='build_state'");
    if (!s.ok()) return "?";
    return s.step() ? s.text(0) : std::string();
}

OpenResult QueryData::Open(const std::string& pluginsDb, const std::string& assetsDb) {
    Close();
    OpenResult r;
    if (pluginsDb.empty()) {
        r.error = "no plugin database configured";
        return r;
    }
    sqlite3* db = nullptr;
    const std::string uri = pluginsDb;
    if (sqlite3_open_v2(uri.c_str(), &db, SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX, nullptr) != SQLITE_OK) {
        r.error = db ? sqlite3_errmsg(db) : "cannot open";
        sqlite3_close(db);
        return r;
    }
    d_->db = db;
    sqlite3_exec(db, "PRAGMA query_only=1; PRAGMA cache_size=-65536; PRAGMA mmap_size=1073741824;", nullptr, nullptr, nullptr);
    {
        Stmt s(db, "SELECT value FROM skqe_meta WHERE key='schema_version'");
        if (!s.ok() || !s.step()) {
            r.error = "not a skqe plugin database (no skqe_meta.schema_version)";
            Close();
            return r;
        }
        r.schema = d_->schema = (int)std::atoi(s.text(0).c_str());
    }
    // Schema 20: forms.id and the physical t_<name> tables the queries below read (20 added columns to asset_refs only).
    if (d_->schema != 20) {
        r.error = pluginsDb + (d_->schema < 20 ? " was built by an older skqe" : " was built by a newer skqe") + " (schema " +
                  std::to_string(d_->schema) + "); " +
                  (d_->schema < 20 ? "rebuild it with skqe build-db" : "this panel reads schema 20");
        Close();
        return r;
    }
    {
        Stmt s(db, "SELECT value FROM skqe_meta WHERE key='built_by'");
        if (s.step() && s.text(0).find("build-db") == std::string::npos) {
            r.error = "this is not a plugin database (built by \"" + s.text(0) + "\")";
            Close();
            return r;
        }
    }
    if (!assetsDb.empty()) {
        const std::string sql = "ATTACH DATABASE " + SqlQuote(assetsDb) + " AS assets";
        char* err = nullptr;
        if (sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &err) == SQLITE_OK) {
            Stmt s(db, "SELECT value FROM assets.skqe_meta WHERE key='schema_version'");
            if (s.ok() && s.step()) {
                r.assetSchema = std::atoi(s.text(0).c_str());
                d_->haveAssets = true;
            } else {
                r.assetError = "not a skqe asset database";
                sqlite3_exec(db, "DETACH DATABASE assets", nullptr, nullptr, nullptr);
            }
        } else {
            r.assetError = err ? err : "cannot attach";
        }
        sqlite3_free(err);
    }
    {
        Stmt s(db, "SELECT value FROM skqe_meta WHERE key='build_state'");
        if (s.step()) r.buildState = d_->buildState = s.text(0);
    }
    {
        Stmt s(db, "SELECT plugin_no, coalesce(path,'') FROM plugins");
        while (s.step()) d_->pluginPath[s.i64(0)] = s.text(1);
    }
    {
        Stmt s(db, "SELECT plugin_no, name, coalesce(load_order,-1), coalesce(mod_index,-1), is_light FROM plugins");
        while (s.step()) {
            const int64_t no = s.i64(0);
            d_->pluginName[no] = s.text(1);
            d_->pluginLo[no] = s.i64(2);
            d_->pluginByLower[Lower(s.text(1))] = no;
            if (s.i64(3) >= 0 && s.i64(2) >= 0) (s.i64(4) ? d_->lightIndex : d_->modIndex)[s.i64(3)] = no;
            ++r.plugins;
        }
    }
    {
        Stmt s(db, "SELECT plugin_no, master_no FROM plugin_masters");
        while (s.step()) d_->masters[s.i64(0)].insert(s.i64(1));
    }
    {
        // An early database has no per-plugin counts yet.
        Stmt s(db, d_->buildState.empty() ? "SELECT coalesce(sum(form_count),0) FROM plugins" : "SELECT count(*) FROM forms");
        if (s.step()) r.forms = s.i64(0);
    }
    if (!d_->buildState.empty()) {   // early: no questions until the full build is done
        d_->engineError = "the database is still being built";
        r.ok = true;
        return r;
    }
    // dbq: its own read-only connections (same files).
    d_->engine = std::make_unique<skqe::dbq::Engine>();
    std::string err;
    if (!d_->engine->LoadFamilies(&err)) {
        d_->engineError = "dbq families: " + err;
    } else {
        std::vector<std::wstring> dbs{Widen(pluginsDb)};
        if (d_->haveAssets) dbs.push_back(Widen(assetsDb));
        if (!d_->engine->Open(dbs, &err)) d_->engineError = "dbq: " + err;
        else d_->engineOk = true;
    }
    r.ok = true;
    return r;
}

std::vector<ScopePlugin> QueryData::Scope() {
    std::vector<ScopePlugin> out;
    if (!d_->db) return out;
    Stmt s(d_->db,
           "SELECT p.plugin_no, p.name, coalesce(p.load_order,-1), p.is_light, p.is_master, coalesce(p.form_count,0),"
           " coalesce(f.missing_masters,0), coalesce(f.invalid_refs,0), coalesce(f.deleted_refs,0), coalesce(f.deleted_navm,0)"
           " FROM plugins p LEFT JOIN plugin_facts f USING(plugin_no)"
           " ORDER BY p.load_order IS NULL, p.load_order, p.name");
    while (s.step()) {
        ScopePlugin p;
        p.no = s.i64(0);
        p.name = s.text(1);
        p.loadOrder = s.i64(2);
        p.light = s.i64(3) != 0;
        p.master = s.i64(4) != 0;
        p.forms = s.i64(5);
        const int64_t mm = s.i64(6), ir = s.i64(7), dr = s.i64(8), dn = s.i64(9);
        p.issues = mm + ir + dr + dn;
        std::vector<std::string> parts;
        if (mm) parts.push_back(Num(mm) + (mm == 1 ? " missing master" : " missing masters"));
        if (ir) parts.push_back(Num(ir) + (ir == 1 ? " invalid ref" : " invalid refs"));
        if (dr) parts.push_back(Num(dr) + (dr == 1 ? " deleted ref" : " deleted refs"));
        if (dn) parts.push_back(Num(dn) + (dn == 1 ? " deleted navmesh" : " deleted navmeshes"));
        for (size_t i = 0; i < parts.size(); ++i) p.issueText += (i ? ", " : "") + parts[i];
        out.push_back(std::move(p));
    }
    return out;
}

// ---- chips -------------------------------------------------------------------

static const char* kChipKeys[] = {"type", "id", "name", "edid", "plugin", "changed-by", "winner",
                                  "from", "conflict", "injected", "deleted", "persistent", "overridden"};
static const char* kFlagWords[] = {"injected", "deleted", "persistent", "overridden", "conflict"};

void QueryData::SplitChips(const std::string& text, std::vector<Chip>* chips, std::string* rest) {
    chips->clear();
    rest->clear();
    size_t i = 0;
    const size_t n = text.size();
    while (i < n) {
        while (i < n && std::isspace((unsigned char)text[i])) ++i;
        if (i >= n) break;
        // one token, a quoted value may follow a colon
        size_t j = i;
        std::string tok;
        while (j < n && !std::isspace((unsigned char)text[j])) {
            if (text[j] == '"') {
                ++j;
                while (j < n && text[j] != '"') tok.push_back(text[j++]);
                if (j < n) ++j;
                continue;
            }
            tok.push_back(text[j++]);
        }
        bool isChip = false;
        const size_t colon = tok.find(':');
        if (colon != std::string::npos && colon > 0) {
            const std::string key = Lower(tok.substr(0, colon));
            for (const char* k : kChipKeys)
                if (key == k) {
                    chips->push_back({key, tok.substr(colon + 1)});
                    isChip = true;
                    break;
                }
        } else {
            const std::string w = Lower(tok);
            for (const char* f : kFlagWords)
                if (w == f) {
                    chips->push_back({w, ""});
                    isChip = true;
                    break;
                }
        }
        if (!isChip) {
            if (!rest->empty()) rest->push_back(' ');
            *rest += text.substr(i, j - i);
        }
        i = j;
    }
}

std::string QueryData::JoinChips(const std::vector<Chip>& chips, const std::string& rest) {
    std::string out = rest;
    for (const auto& c : chips) {
        if (!out.empty()) out.push_back(' ');
        if (c.value.empty()) {
            out += c.key;
        } else {
            out += c.key + ":";
            if (c.value.find(' ') != std::string::npos) out += "\"" + c.value + "\"";
            else out += c.value;
        }
    }
    return out;
}

// ---- asking --------------------------------------------------------------------

namespace {
// "Skyrim.esm:013105", "013105@Skyrim.esm"
bool ParsePluginForm(const std::string& s, std::string* plugin, std::string* hex) {
    const size_t c = s.rfind(':');
    if (c == std::string::npos || c == 0) return false;
    const std::string p = Trim(s.substr(0, c));
    std::string h = Trim(s.substr(c + 1));
    if (const size_t sp = h.find_first_of(" \t"); sp != std::string::npos) h = h.substr(0, sp);   // "Plugin.esm:000803 EDID"
    const std::string pl = Lower(p);
    if (!(pl.size() > 4 && (pl.compare(pl.size() - 4, 4, ".esm") == 0 || pl.compare(pl.size() - 4, 4, ".esp") == 0 ||
                            pl.compare(pl.size() - 4, 4, ".esl") == 0)))
        return false;
    std::string hh = h;
    if (hh.size() > 2 && (hh[0] == '0') && (hh[1] == 'x' || hh[1] == 'X')) hh = hh.substr(2);
    if (!IsHex(hh) || hh.size() > 8) return false;
    *plugin = p;
    *hex = hh;
    return true;
}
}  // namespace

int64_t QueryData::KeyOf(const std::string& plugin, const std::string& formid) {
    std::string h = formid;
    if (h.size() > 2 && h[0] == '0' && (h[1] == 'x' || h[1] == 'X')) h = h.substr(2);
    if (!IsHex(h)) return -1;
    auto it = d_->pluginByLower.find(Lower(plugin));
    if (it == d_->pluginByLower.end()) return -1;
    const int64_t id = (int64_t)std::stoull(h, nullptr, 16) & 0xFFFFFF;
    return (it->second << 24) | id;
}

int64_t QueryData::BareFormKey(const std::string& text) {
    const std::string rest = Trim(text);
    std::string plugin, hex;
    if (ParsePluginForm(rest, &plugin, &hex)) return KeyOf(plugin, hex);
    if (rest.size() == 8 && IsHex(rest)) {
        const uint32_t v = (uint32_t)std::stoul(rest, nullptr, 16);
        if ((v >> 24) == 0xFE) {
            auto it = d_->lightIndex.find((v >> 12) & 0xFFF);
            if (it != d_->lightIndex.end()) return (it->second << 24) | (v & 0xFFF);
        } else {
            auto it = d_->modIndex.find(v >> 24);
            if (it != d_->modIndex.end()) return (it->second << 24) | (v & 0xFFFFFF);
        }
    }
    return -1;
}

Result QueryData::Ask(const std::string& text, const std::set<int64_t>& excluded, int64_t offset, int64_t pageSize) {
    const auto t0 = std::chrono::steady_clock::now();
    Result r;
    auto done = [&](Result& x) -> Result {
        x.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        d_->live = nullptr;
        return x;
    };
    if (!d_->db) {
        r.kind = Result::Kind::Error;
        r.message = "No plugin database is open.";
        return done(r);
    }
    d_->live = d_->db;
    std::vector<Chip> chips;
    std::string rest;
    SplitChips(text, &chips, &rest);
    rest = Trim(rest);

    // A FormID typed in the bar: "Skyrim.esm:013105" or 8 hex digits (load-order FormID).
    {
        std::string plugin, hex;
        int64_t key = -1;
        if (chips.empty() && ParsePluginForm(rest, &plugin, &hex)) {
            key = KeyOf(plugin, hex);
        } else if (chips.empty() && rest.size() == 8 && IsHex(rest)) {
            const uint32_t v = (uint32_t)std::stoul(rest, nullptr, 16);
            if ((v >> 24) == 0xFE) {
                auto it = d_->lightIndex.find((v >> 12) & 0xFFF);
                if (it != d_->lightIndex.end()) key = (it->second << 24) | (v & 0xFFF);
            } else {
                auto it = d_->modIndex.find(v >> 24);
                if (it != d_->modIndex.end()) key = (it->second << 24) | (v & 0xFFFFFF);
            }
        }
        if (key >= 0) {
            r.source = "record";
            r.interpreted = "the record " + d_->Form(key);
            r.columns = {"form", "type", "edid", "winner", "copies"};
            Stmt s(d_->db, "SELECT type, edid, (SELECT name FROM plugins WHERE plugin_no=f.plugin_no),"
                           " (SELECT count(*) FROM forms c WHERE c.form_key=f.form_key)"
                           " FROM forms f WHERE form_key=? AND is_winner");
            s.bind(1, key);
            if (s.step()) {
                r.kind = Result::Kind::Rows;
                r.rows.push_back({d_->Form(key), s.text(0), s.text(1), s.text(2), std::to_string(s.i64(3))});
                r.keys.push_back(key);
                r.total = 1;
                r.facets[s.text(0)] = 1;
                r.openKey = key;
            } else {
                r.kind = Result::Kind::Message;
                r.message = "No record " + d_->Form(key) + " in this load order.";
            }
            return done(r);
        }
    }
    // A bare short hex number is an id: chip (the "FormID without the load-order byte" lookup).
    if (chips.empty() && !rest.empty() && rest.size() <= 6 && IsHex(rest) &&
        rest.find_first_of("0123456789") != std::string::npos) {
        chips.push_back({"id", rest});
        rest.clear();
    }

    if (!rest.empty()) {
        // Free text: dbq answers it, chips narrow its rows.
        r.source = "dbq";
        if (!d_->buildState.empty()) {
            r.kind = Result::Kind::Message;
            r.message = "Questions work when the full build finishes. Until then: names, FormIDs (Skyrim.esm:013105, D62) "
                        "and filters like type:ARMO plugin:Update or injected.";
            return done(r);
        }
        if (!d_->engineOk) {
            r.kind = Result::Kind::Error;
            r.message = "Questions are unavailable: " + d_->engineError;
            return done(r);
        }
        skqe::dbq::Answer a;
        // The three stable file questions SkQE's image tab sends are run straight from their family: matching them
        // against every wording of every family costs seconds on a real load order and teaches nothing.
        std::string fastFamily, fastSlot, fastKind, fastPath;
        {
            static const struct { const char* prefix; const char* family; const char* slot; const char* kind; } forms[] = {
                {"meshes using texture ", "a_meshes_using_texture", "texture", "texture"},
                {"records using texture ", "b_records_using_texture", "texture", "texture"},
                {"mods with file ", "a_mods_with_file", "file", "file"}};
            const std::string lr = Lower(rest);
            for (const auto& f : forms) {
                const std::string p = f.prefix;
                if (lr.size() > p.size() && lr.compare(0, p.size(), p) == 0) {
                    fastFamily = f.family, fastSlot = f.slot, fastKind = f.kind;
                    fastPath = Trim(rest.substr(p.size()));
                    if (fastPath.size() >= 2 && fastPath.front() == '"' && fastPath.back() == '"') fastPath = Trim(fastPath.substr(1, fastPath.size() - 2));
                    break;
                }
            }
        }
        if (!fastFamily.empty() && !fastPath.empty()) {
            if (!d_->haveAssets) {
                r.kind = Result::Kind::Message;
                r.message = "This question needs an asset database (skqe build-assets); none is attached.";
                return done(r);
            }
            skqe::dbq::Interpretation in;
            in.family = fastFamily;
            in.slots.push_back({fastSlot, fastKind, fastPath, -1});
            a = d_->engine->Run(in, offset, pageSize);
            a.interp = in;
        } else {
            a = d_->engine->Ask(rest, nullptr, offset, pageSize);
        }
        d_->lastAnswer = a;
        d_->hasLastAnswer = true;
        r.interpreted = a.interpreted;
        r.resolved = a.resolved;
        r.note = a.note;
        r.sql = a.sql;
        using K = skqe::dbq::Answer::Kind;
        if (a.kind == K::Ask || a.kind == K::Unknown) {
            r.kind = a.choices.empty() ? Result::Kind::Message : Result::Kind::Choices;
            r.message = a.message.empty() ? (a.kind == K::Ask ? "Which one did you mean?" : "Not sure what you're asking.") : a.message;
            r.choices = a.choices;
            return done(r);
        }
        if (a.kind == K::Error) {
            r.kind = Result::Kind::Error;
            r.message = a.message;
            return done(r);
        }
        if (a.kind == K::Info) {
            r.kind = Result::Kind::Message;
            r.info = true;
            r.message = a.message;
            if (a.countValue >= 0) r.message = Num(a.countValue) + " " + a.unit;
            return done(r);
        }
        // Rows or Detail: one table. Detail sections follow as their own rows.
        r.kind = Result::Kind::Rows;
        r.columns = a.table.columns;
        r.total = a.total;
        int formCol = -1, typeCol = -1, winnerCol = -1;
        for (size_t c = 0; c < r.columns.size(); ++c) {
            const std::string l = Lower(r.columns[c]);
            if (formCol < 0 && (l == "form" || l == "record" || l == "formid")) formCol = (int)c;
            if (typeCol < 0 && l == "type") typeCol = (int)c;
            if (winnerCol < 0 && l == "winner") winnerCol = (int)c;
        }
        std::string typeChip, pluginChip;
        for (const auto& c : chips) {
            if (c.key == "type") {
                auto it = TypeWords().find(Lower(c.value));
                typeChip = it != TypeWords().end() ? it->second : Upper(c.value);
            }
            if (c.key == "plugin" || c.key == "winner") pluginChip = Lower(c.value);
        }
        for (const auto& row : a.table.rows) {
            int64_t key = -1;
            if (formCol >= 0 && formCol < (int)row.size()) {
                std::string p, h;
                if (ParsePluginForm(row[formCol], &p, &h)) key = KeyOf(p, h);
            }
            if (key >= 0 && !excluded.empty() && excluded.count(key >> 24)) {
                ++r.hiddenByScope;
                continue;
            }
            if (!typeChip.empty() && typeCol >= 0 && Upper(row[typeCol]) != typeChip) continue;
            if (!pluginChip.empty()) {
                bool hit = false;
                if (winnerCol >= 0 && Lower(row[winnerCol]).find(pluginChip) != std::string::npos) hit = true;
                if (formCol >= 0 && Lower(row[formCol]).find(pluginChip) != std::string::npos) hit = true;
                if (!hit) continue;
            }
            if (typeCol >= 0) r.facets[row[typeCol]]++;
            r.rows.push_back(row);
            r.keys.push_back(key);
        }
        if (!chips.empty())
            r.note += std::string(r.note.empty() ? "" : " ") + "Chips narrow this page of dbq's answer.";
        if (r.rows.size() == 1 && r.keys[0] >= 0) r.openKey = r.keys[0];
        return done(r);
    }

    if (chips.empty()) {
        r.kind = Result::Kind::Message;
        r.message = "Ask a question, type a name or a FormID, or add a filter.";
        return done(r);
    }

    // Chips only: a filter over every record (one row per record, its winning copy).
    r.source = "filter";
    std::vector<std::string> where, said;
    std::string join;
    for (const auto& c : chips) {
        const std::string v = Trim(c.value);
        if (c.key == "type") {
            auto it = TypeWords().find(Lower(v));
            const std::string t = it != TypeWords().end() ? it->second : Upper(v);
            where.push_back("f.type=" + SqlQuote(t));
            said.push_back(t + " records");
        } else if (c.key == "id") {
            std::string h = v;
            if (h.size() > 2 && h[0] == '0' && (h[1] == 'x' || h[1] == 'X')) h = h.substr(2);
            if (!IsHex(h) || h.size() > 6) {
                r.kind = Result::Kind::Error;
                r.message = "id: takes up to 6 hex digits (the FormID without its load-order byte), e.g. id:D62";
                return done(r);
            }
            where.push_back("(f.form_key & 16777215)=" + std::to_string(std::stoll(h, nullptr, 16)));
            said.push_back("object id " + Upper(h));
        } else if (c.key == "name" || c.key == "edid") {
            if (v.size() >= 3 && c.key == "name") {
                std::string q = v;
                std::string esc = "\"";
                for (char ch : q) esc += (ch == '"') ? std::string("\"\"") : std::string(1, ch);
                esc += "\"";
                where.push_back("f.form_key IN (SELECT form_key FROM form_names WHERE id IN"
                                " (SELECT rowid FROM fts_names_tri WHERE fts_names_tri MATCH " + SqlQuote(esc) + "))");
            } else {
                where.push_back("f.edid LIKE " + SqlQuote("%" + v + "%"));
            }
            said.push_back(c.key + " contains \"" + v + "\"");
        } else if (c.key == "plugin" || c.key == "changed-by" || c.key == "winner" || c.key == "from") {
            // plugins whose name contains the value
            std::vector<int64_t> nos;
            const std::string lv = Lower(v);
            for (const auto& [lname, no] : d_->pluginByLower)
                if (lname.find(lv) != std::string::npos) nos.push_back(no);
            if (nos.empty()) {
                r.kind = Result::Kind::Message;
                r.message = "No plugin's name contains \"" + v + "\".";
                return done(r);
            }
            std::string in;
            for (size_t i = 0; i < nos.size(); ++i) in += (i ? "," : "") + std::to_string(nos[i]);
            if (c.key == "plugin") {
                where.push_back("EXISTS(SELECT 1 FROM forms c WHERE c.form_key=f.form_key AND c.plugin_no IN (" + in + "))");
                said.push_back("in " + (nos.size() == 1 ? d_->PName(nos[0]) : "plugins matching \"" + v + "\""));
            } else if (c.key == "changed-by") {
                where.push_back("EXISTS(SELECT 1 FROM forms c WHERE c.form_key=f.form_key AND c.plugin_no IN (" + in +
                                ") AND c.plugin_no <> (c.form_key>>24))");
                said.push_back("changed by " + (nos.size() == 1 ? d_->PName(nos[0]) : "plugins matching \"" + v + "\""));
            } else if (c.key == "winner") {
                where.push_back("f.plugin_no IN (" + in + ")");
                said.push_back("won by " + (nos.size() == 1 ? d_->PName(nos[0]) : "plugins matching \"" + v + "\""));
            } else {
                where.push_back("(f.form_key>>24) IN (" + in + ")");
                said.push_back("from " + (nos.size() == 1 ? d_->PName(nos[0]) : "plugins matching \"" + v + "\""));
            }
        } else if (c.key == "overridden" || c.key == "conflict") {
            where.push_back("EXISTS(SELECT 1 FROM forms c WHERE c.form_key=f.form_key AND c.plugin_no<>f.plugin_no)");
            said.push_back(c.key == "conflict" ? "with more than one copy" : "overridden");
        } else if (c.key == "injected") {
            where.push_back("(f.form_key>>24) <> f.plugin_no AND NOT EXISTS(SELECT 1 FROM forms o WHERE o.form_key=f.form_key"
                            " AND o.plugin_no=(f.form_key>>24))");
            said.push_back("injected (the plugin its FormID names doesn't have it)");
        } else if (c.key == "deleted") {
            where.push_back("(f.flags & 32)<>0");
            said.push_back("deleted");
        } else if (c.key == "persistent") {
            where.push_back("(f.flags & 1024)<>0");
            said.push_back("persistent");
        }
    }
    if (!excluded.empty()) {
        std::string in;
        size_t i = 0;
        for (int64_t no : excluded) in += (i++ ? "," : "") + std::to_string(no);
        where.push_back("EXISTS(SELECT 1 FROM forms s WHERE s.form_key=f.form_key AND s.plugin_no NOT IN (" + in + "))");
    }
    std::string w = "f.is_winner";
    for (const auto& x : where) w += " AND " + x;
    for (size_t i = 0; i < said.size(); ++i) r.interpreted += (i ? ", " : "") + said[i];

    const std::string sql =
        "SELECT f.form_key, f.type, f.edid,"
        " (SELECT name FROM form_names n WHERE n.form_key=f.form_key AND n.plugin_no=f.plugin_no LIMIT 1),"
        " f.plugin_no, (SELECT count(*) FROM forms c WHERE c.form_key=f.form_key)"
        " FROM forms f WHERE " + w + " LIMIT " + std::to_string(pageSize) + " OFFSET " + std::to_string(offset);
    r.sql = sql;
    Stmt s(d_->db, sql);
    if (!s.ok()) {
        r.kind = Result::Kind::Error;
        r.message = s.error();
        return done(r);
    }
    r.kind = Result::Kind::Rows;
    r.columns = {"form", "type", "edid", "name", "winner", "copies"};
    while (s.step()) {
        const int64_t key = s.i64(0);
        r.rows.push_back({d_->Form(key), s.text(1), s.text(2), s.text(3), d_->PName(s.i64(4)), std::to_string(s.i64(5))});
        r.keys.push_back(key);
    }
    if (!s.error().empty()) {
        r.kind = Result::Kind::Error;
        r.message = s.error() == "interrupted" ? "Cancelled." : s.error();
        return done(r);
    }
    // Facets and the total over the whole answer (not only the page).
    {
        Stmt c(d_->db, "SELECT f.type, count(*) FROM forms f WHERE " + w + " GROUP BY f.type ORDER BY 2 DESC");
        int64_t total = 0;
        while (c.step()) {
            r.facets[c.text(0)] = c.i64(1);
            total += c.i64(1);
        }
        r.total = total;
    }
    if (r.rows.size() == 1) r.openKey = r.keys[0];
    return done(r);
}

Result QueryData::Choose(int index, const std::set<int64_t>& excluded, int64_t pageSize) {
    Result r;
    if (!d_->hasLastAnswer || !d_->engineOk || index < 0 || index >= (int)d_->lastAnswer.choiceInterps.size()) {
        r.kind = Result::Kind::Error;
        r.message = "That choice is no longer available.";
        return r;
    }
    const auto t0 = std::chrono::steady_clock::now();
    skqe::dbq::Answer a = d_->engine->Run(d_->lastAnswer.choiceInterps[index], 0, pageSize);
    d_->lastAnswer = a;
    r.source = "dbq";
    r.interpreted = a.interpreted;
    r.resolved = a.resolved;
    r.note = a.note;
    r.sql = a.sql;
    using K = skqe::dbq::Answer::Kind;
    if (a.kind == K::Ask || a.kind == K::Unknown) {
        r.kind = a.choices.empty() ? Result::Kind::Message : Result::Kind::Choices;
        r.message = a.message.empty() ? "Which one did you mean?" : a.message;
        r.choices = a.choices;
    } else if (a.kind == K::Error || a.kind == K::Info) {
        r.kind = a.kind == K::Error ? Result::Kind::Error : Result::Kind::Message;
        r.info = a.kind == K::Info;
        r.message = a.countValue >= 0 ? Num(a.countValue) + " " + a.unit : a.message;
    } else {
        r.kind = Result::Kind::Rows;
        r.columns = a.table.columns;
        r.total = a.total;
        int formCol = -1, typeCol = -1;
        for (size_t c = 0; c < r.columns.size(); ++c) {
            const std::string l = Lower(r.columns[c]);
            if (formCol < 0 && (l == "form" || l == "record" || l == "formid")) formCol = (int)c;
            if (typeCol < 0 && l == "type") typeCol = (int)c;
        }
        for (const auto& row : a.table.rows) {
            int64_t key = -1;
            std::string p, h;
            if (formCol >= 0 && ParsePluginForm(row[formCol], &p, &h)) key = KeyOf(p, h);
            if (key >= 0 && excluded.count(key >> 24)) {
                ++r.hiddenByScope;
                continue;
            }
            if (typeCol >= 0) r.facets[row[typeCol]]++;
            r.rows.push_back(row);
            r.keys.push_back(key);
        }
    }
    r.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return r;
}

// ---- the record view ---------------------------------------------------------------

RecordView QueryData::Record(int64_t key) {
    RecordView v;
    v.key = key;
    if (!d_->db) {
        v.error = "No plugin database is open.";
        return v;
    }
    d_->live = d_->db;
    struct Copy { int64_t plugin; int64_t lo; int64_t flags; bool winner; std::string edid, type; int64_t stored; int64_t id; };
    std::vector<Copy> copies;
    {
        Stmt s(d_->db, "SELECT f.plugin_no, coalesce(p.load_order, 1000000+f.plugin_no), f.flags, f.is_winner, f.edid, f.type,"
                       " f.stored_formid, f.id FROM forms f JOIN plugins p USING(plugin_no) WHERE f.form_key=? ORDER BY 2, f.id");
        s.bind(1, key);
        while (s.step()) copies.push_back({s.i64(0), s.i64(1), s.i64(2), s.i64(3) != 0, s.text(4), s.text(5), s.i64(6), s.i64(7)});
    }
    if (copies.empty()) {
        v.error = "No record " + d_->Form(key) + " in this database.";
        d_->live = nullptr;
        return v;
    }
    v.form = d_->Form(key);
    v.type = copies.back().type;
    for (const auto& c : copies) {
        v.copies.push_back(d_->PName(c.plugin));
        v.copyPlugins.push_back(c.plugin);
        if (c.winner) {
            v.winner = d_->PName(c.plugin);
            v.edid = c.edid;
            v.deleted = (c.flags & 32) != 0;
        }
    }
    if (v.winner.empty()) {
        v.winner = v.copies.back();
        v.edid = copies.back().edid;
    }
    {
        bool ownerHas = false;
        for (const auto& c : copies)
            if (c.plugin == (key >> 24)) ownerHas = true;
        v.injected = !ownerHas;
    }
    {
        Stmt s(d_->db, "SELECT name FROM form_names WHERE form_key=? AND name IS NOT NULL AND name<>'' ORDER BY id DESC LIMIT 1");
        s.bind(1, key);
        if (s.step()) v.name = s.text(0);
    }
    const size_t nc = copies.size();
    const std::string table = Lower(v.type) == "npc_" ? "npc_" : Lower(v.type);

    // Record header flags first.
    {
        FieldRow f;
        f.label = "Record Flags";
        f.description = "record header flags";
        for (const auto& c : copies) {
            char b[16];
            std::snprintf(b, sizeof b, "0x%08llX", (unsigned long long)c.flags);
            f.perCopy.push_back(b);
        }
        v.fields.push_back(std::move(f));
    }

    // An early database: no field tables yet, so each copy is decoded from its plugin file.
    const bool fromFiles = !d_->buildState.empty();
    if (fromFiles) {
        if (!d_->catalog && d_->catalogError.empty()) {
            std::string text, err;
            auto cat = std::make_unique<skqe::PatternCatalog>();
            if (!skqe::ReadDataFile(L"patterns.json", &text) || !cat->Load(text, &err))
                d_->catalogError = err.empty() ? "patterns.json not found" : err;
            else
                d_->catalog = std::move(cat);
        }
        if (!d_->catalog) {
            v.error = "Cannot decode records from the plugin files: " + d_->catalogError;
            d_->live = nullptr;
            return v;
        }
        auto openPlugin = [&](int64_t no) -> std::shared_ptr<skqe::Plugin> {
            for (auto& op : d_->openPlugins)
                if (op.first == no) return op.second;
            auto it = d_->pluginPath.find(no);
            if (it == d_->pluginPath.end() || it->second.empty()) return nullptr;
            std::string err;
            std::shared_ptr<skqe::Plugin> pl(skqe::Plugin::Open(Widen(it->second), *d_->catalog, &err).release());
            if (!pl) return nullptr;
            d_->openPlugins.push_back({no, pl});
            if (d_->openPlugins.size() > 6) d_->openPlugins.erase(d_->openPlugins.begin());
            return pl;
        };
        // Fields by signature (repeats numbered), in first-seen order across the copies.
        std::vector<std::string> order;
        std::map<std::string, std::vector<std::string>> byLabel;
        for (size_t ci = 0; ci < nc; ++ci) {
            auto pl = openPlugin(copies[ci].plugin);
            const skqe::Record* rec = pl ? pl->Find(static_cast<uint32_t>(copies[ci].stored)) : nullptr;
            if (!rec) continue;
            std::map<std::string, int> seen;
            for (const auto& f : pl->Fields(*rec)) {
                const int n = seen[f.sig]++;
                const std::string label = n ? f.sig + "#" + std::to_string(n + 1) : f.sig;
                std::string val;
                if (f.value.IsString()) val = f.value.AsString();
                else WriteJson(f.value, &val);
                auto& slot = byLabel[label];
                if (slot.empty()) {
                    slot.assign(nc, "");
                    order.push_back(label);
                }
                slot[ci] = val;
            }
        }
        for (const auto& label : order) {
            FieldRow f;
            f.label = label;
            f.description = "decoded from the plugin file";
            f.perCopy = byLabel[label];
            // A winning value that names a form ("Skyrim.esm:012EB7") can be opened.
            std::string pp, hh;
            if (ParsePluginForm(f.perCopy.back(), &pp, &hh)) f.refKey = KeyOf(pp, hh);
            v.fields.push_back(std::move(f));
        }
    }
    // The type table: one column per field.
    struct ColInfo { std::string name, kind, path, desc; };
    auto columnsOf = [&](const std::string& t) {
        std::vector<ColInfo> cols;
        Stmt s(d_->db, "SELECT column_name, coalesce(kind,''), coalesce(path,''), coalesce(description,'')"
                       " FROM st_columns WHERE table_name=? ORDER BY position");
        s.bind(1, t);
        while (s.step()) {
            ColInfo ci{s.text(0), s.text(1), s.text(2), s.text(3)};
            if (ci.kind == "key" || ci.name == "form_key" || ci.name == "plugin_no" || ci.name == "idx" || ci.name == "id" ||
                ci.name == "form_id")
                continue;
            cols.push_back(ci);
        }
        return cols;
    };
    auto render = [&](Stmt& s, int i, const std::string& kind, int64_t* refOut) -> std::string {
        if (s.isNull(i)) return "";
        if (kind == "formid") {
            const int64_t k = s.i64(i);
            if (refOut) *refOut = k;
            return d_->FormLabel(k);
        }
        switch (s.type(i)) {
        case SQLITE_INTEGER: return std::to_string(s.i64(i));
        case SQLITE_FLOAT: {
            char b[64];
            std::snprintf(b, sizeof b, "%.6g", s.f64(i));
            return b;
        }
        case SQLITE_BLOB: return s.blobHex(i);
        default: return s.text(i);
        }
    };

    std::string idList;
    for (const auto& c : copies) idList += (idList.empty() ? "" : ",") + std::to_string(c.id);
    auto physOf = [&](const std::string& natural) {
        Stmt s(d_->db, "SELECT coalesce(data_table, table_name) FROM st_tables WHERE table_name=?");
        s.bind(1, natural);
        return s.step() ? s.text(0) : "t_" + natural;
    };
    const auto cols = fromFiles ? std::vector<ColInfo>() : columnsOf(table);
    if (!cols.empty()) {
        std::string sel;
        for (size_t i = 0; i < cols.size(); ++i) sel += (i ? ", " : "") + std::string("\"") + cols[i].name + "\"";
        std::vector<FieldRow> rows(cols.size());
        std::vector<std::vector<int64_t>> refs(cols.size(), std::vector<int64_t>(nc, -1));
        for (size_t i = 0; i < cols.size(); ++i) {
            rows[i].label = cols[i].path.empty() ? Upper(cols[i].name) : cols[i].path;
            rows[i].description = cols[i].desc;
            rows[i].perCopy.assign(nc, "");
        }
        // The physical table (schema 19 and later: t_<name>, keyed by forms.id); each copy has its own row.
        Stmt s(d_->db, "SELECT id, " + sel + " FROM \"" + physOf(table) + "\" WHERE id IN (" + idList + ")");
        if (s.ok()) {
            while (s.step()) {
                const int64_t p = s.i64(0);
                size_t ci = 0;
                for (; ci < nc; ++ci)
                    if (copies[ci].id == p) break;
                if (ci == nc) continue;
                for (size_t i = 0; i < cols.size(); ++i) rows[i].perCopy[ci] = render(s, (int)i + 1, cols[i].kind, &refs[i][ci]);
            }
        }
        for (size_t i = 0; i < rows.size(); ++i) {
            rows[i].refKey = refs[i][nc - 1];
            v.fields.push_back(std::move(rows[i]));
        }
    }
    // Child tables: lists and repeated structures, one field each.
    if (!fromFiles) {
        Stmt s(d_->db, "SELECT table_name, coalesce(subrecord,''), coalesce(description,''), coalesce(data_table, table_name) FROM st_tables"
                       " WHERE kind='child' AND record_type=? ORDER BY table_name");
        s.bind(1, v.type);
        std::vector<std::array<std::string, 4>> kids;
        while (s.step()) kids.push_back({s.text(0), s.text(1), s.text(2), s.text(3)});
        for (const auto& k : kids) {
            const auto ccols = columnsOf(k[0]);
            if (ccols.empty()) continue;
            std::string sel;
            for (size_t i = 0; i < ccols.size(); ++i) sel += (i ? ", " : "") + std::string("\"") + ccols[i].name + "\"";
            Stmt q(d_->db, "SELECT form_id, " + sel + " FROM \"" + k[3] + "\" WHERE form_id IN (" + idList + ") ORDER BY form_id, idx");
            if (!q.ok()) continue;
            std::vector<std::vector<std::string>> items(nc);
            bool any = false;
            while (q.step()) {
                const int64_t p = q.i64(0);
                size_t ci = 0;
                for (; ci < nc; ++ci)
                    if (copies[ci].id == p) break;
                if (ci == nc) continue;
                std::string item;
                for (size_t i = 0; i < ccols.size(); ++i) {
                    const std::string val = render(q, (int)i + 1, ccols[i].kind, nullptr);
                    if (ccols.size() > 1) item += (i ? ", " : "") + ccols[i].name + "=" + val;
                    else item = val;
                }
                items[ci].push_back(item);
                any = true;
            }
            if (!any) continue;
            FieldRow f;
            f.label = k[1].empty() ? k[0] : k[1] + "[]";
            // "ARMO.KWDA (Keywords): one row per list element" -> "Keywords"
            f.description = k[2];
            {
                const size_t o = f.description.find('('), c = f.description.find(')');
                if (o != std::string::npos && c != std::string::npos && c > o + 1) f.description = f.description.substr(o + 1, c - o - 1);
            }
            f.isList = true;
            for (size_t ci = 0; ci < nc; ++ci) {
                std::string joined;
                if (!items[ci].empty()) {
                    joined = std::to_string(items[ci].size()) + (items[ci].size() == 1 ? " item: " : " items: ");
                    for (size_t j = 0; j < items[ci].size(); ++j) joined += (j ? " | " : "") + items[ci][j];
                }
                f.perCopy.push_back(joined);
            }
            // The chain for a list: the first copy's count, then what each later copy
            // that changed it added (+) and removed (-).
            {
                std::string chain;
                for (size_t ci = 0; ci < nc; ++ci) {
                    if (ci > 0 && items[ci] == items[ci - 1]) continue;
                    std::string step = d_->PName(copies[ci].plugin) + " ";
                    if (ci == 0) {
                        step += std::to_string(items[ci].size());
                    } else {
                        std::multiset<std::string> before(items[ci - 1].begin(), items[ci - 1].end()), after(items[ci].begin(), items[ci].end());
                        std::vector<std::string> added, removed;
                        for (const auto& x : after) {
                            auto it = before.find(x);
                            if (it == before.end()) added.push_back(x); else before.erase(it);
                        }
                        removed.assign(before.begin(), before.end());
                        std::string d;
                        auto shorten = [](std::string x) {   // "EDID [TYPE Plugin:XXXXXX]" -> "EDID"
                            const size_t b = x.find(" [");
                            if (b != std::string::npos && b > 0) x = x.substr(0, b);
                            return x.size() > 40 ? x.substr(0, 37) + "..." : x;
                        };
                        for (size_t i = 0; i < added.size() && i < 4; ++i) d += (d.empty() ? "+" : ", +") + shorten(added[i]);
                        if (added.size() > 4) d += ", +" + std::to_string(added.size() - 4) + " more";
                        for (size_t i = 0; i < removed.size() && i < 4; ++i) d += (d.empty() ? "-" : ", -") + shorten(removed[i]);
                        if (removed.size() > 4) d += ", -" + std::to_string(removed.size() - 4) + " more";
                        if (d.empty()) d = "reordered";
                        step += "(" + d + ")";
                    }
                    chain += (chain.empty() ? "" : "  ->  ") + step;
                }
                f.listChain = chain;
            }
            v.fields.push_back(std::move(f));
        }
    }

    // How each field got its final value.
    for (auto& f : v.fields) {
        f.finalValue = f.perCopy.empty() ? "" : f.perCopy.back();
        if (f.isList) {   // the full list stays in perCopy (tooltip); the column shows the count
            const std::string& last = f.finalValue;
            const size_t colon = last.find(": ");
            f.fullValue = last;
            if (colon != std::string::npos) f.finalValue = last.substr(0, colon);
        }
        bool allSame = true, anyValue = false;
        for (const auto& x : f.perCopy) {
            if (x != f.perCopy[0]) allSame = false;
            if (!x.empty()) anyValue = true;
        }
        if (!anyValue) {
            f.state = FieldRow::State::Absent;
            continue;
        }
        if (allSame) {
            f.state = FieldRow::State::Same;
            f.chain = nc == 1 ? "only copy" : "same in all " + std::to_string(nc) + " copies";
            continue;
        }
        f.state = FieldRow::State::Changed;
        // chain: the first copy, then each copy whose value differs from the one before it
        std::string chain;
        std::string prev;
        for (size_t ci = 0; ci < nc; ++ci) {
            const std::string& val = f.perCopy[ci];
            if (ci == 0 || val != prev) {
                std::string shown = val.empty() ? "(none)" : val;
                if (shown.size() > 60) shown = shown.substr(0, 57) + "...";
                chain += (ci ? "  ->  " : "") + d_->PName(copies[ci].plugin) + " " + shown;
            }
            prev = val;
        }
        f.chain = f.listChain.empty() ? chain : f.listChain;
        // LOST: the winner holds an earlier copy's value, overwriting a different
        // change made in between by a plugin the winner doesn't have as a master
        // (so it couldn't have meant to undo it).
        const size_t w = nc - 1;
        for (size_t j = 1; j < w && f.state != FieldRow::State::Lost; ++j) {
            if (f.perCopy[j] == f.perCopy[j - 1]) continue;  // copy j changed nothing
            if (f.perCopy[w] == f.perCopy[j]) continue;      // the winner kept j's change
            for (size_t i = 0; i < j; ++i) {
                if (f.perCopy[i] != f.perCopy[w]) continue;
                if (d_->HasMasterTransitive(copies[w].plugin, copies[j].plugin)) break;
                f.state = FieldRow::State::Lost;
                f.lostNote = d_->PName(copies[j].plugin) + " set " + (f.perCopy[j].empty() ? "(none)" : f.perCopy[j]) +
                             "; " + d_->PName(copies[w].plugin) + " (which doesn't have it as a master) put back " +
                             d_->PName(copies[i].plugin) + "'s value";
                break;
            }
        }
    }
    v.ok = true;
    d_->live = nullptr;
    return v;
}

Inspect QueryData::InspectRecord(int64_t key) {
    Inspect in;
    if (!d_->db) return in;
    d_->live = d_->db;
    int64_t winnerId = -1;  // forms.id of the winning copy
    {
        Stmt s(d_->db, "SELECT id FROM forms WHERE form_key=? ORDER BY is_winner DESC LIMIT 1");
        s.bind(1, key);
        if (s.step()) winnerId = s.i64(0);
    }
    // Refs: what the winning copy uses, grouped by type; what uses it (any copy), grouped by type.
    auto group = [&](const std::string& sql, int64_t arg, std::vector<InspectGroup>* out, int64_t* total) {
        Stmt s(d_->db, sql);
        s.bind(1, arg);
        std::map<std::string, InspectGroup> byType;
        while (s.step()) {
            const int64_t k = s.i64(0);
            const std::string type = s.isNull(1) ? std::string("(missing)") : s.text(1);
            const std::string edid = s.text(2);
            auto& g = byType[type];
            if (g.items.size() < 200)
                g.items.push_back({(edid.empty() ? std::string() : edid + "  ") + d_->Form(k), s.isNull(1) ? -1 : k});
            ++*total;
            g.title = type;
        }
        std::vector<InspectGroup> gs;
        for (auto& [t, g] : byType) gs.push_back(std::move(g));
        std::sort(gs.begin(), gs.end(), [](const InspectGroup& a, const InspectGroup& b) { return a.items.size() > b.items.size(); });
        *out = std::move(gs);
    };
    group("SELECT DISTINCT r.ref_key, t.type, t.edid FROM t_form_refs r"
          " LEFT JOIN forms t ON t.form_key=r.ref_key AND t.is_winner"
          " WHERE r.form_id=?1",
          winnerId, &in.refsUses, &in.usesTotal);
    group("SELECT DISTINCT f.form_key, t.type, t.edid FROM t_form_refs r JOIN forms f ON f.id=r.form_id"
          " LEFT JOIN forms t ON t.form_key=f.form_key AND t.is_winner"
          " WHERE r.ref_key=?1 LIMIT 5000",
          key, &in.refsUsedBy, &in.usedByTotal);

    // Files: every text value of the winning copy that looks like an asset path.
    in.haveAssets = d_->haveAssets;
    {
        RecordView rv = Record(key);
        d_->live = d_->db;
        std::set<std::string> seen;
        for (const auto& f : rv.fields) {
            std::vector<std::string> vals;
            const std::string& fv = f.finalValue;
            // child lists join items with " | "
            size_t a = 0;
            while (a <= fv.size()) {
                size_t b = fv.find(" | ", a);
                if (b == std::string::npos) b = fv.size();
                std::string item = fv.substr(a, b - a);
                const size_t colon = item.find(": ");
                if (a == 0 && colon != std::string::npos && item.find(" item") != std::string::npos) item = item.substr(colon + 2);
                vals.push_back(item);
                a = b + 3;
            }
            for (auto val : vals) {
                const size_t eq = val.rfind('=');
                if (eq != std::string::npos) val = val.substr(eq + 1);
                val = Trim(val);
                if (!LooksLikeAsset(val)) continue;
                std::string p = Lower(val);
                std::replace(p.begin(), p.end(), '/', '\\');
                const std::string prefix = AssetPrefix(p);
                if (!prefix.empty() && p.compare(0, prefix.size(), prefix) != 0) p = prefix + p;
                if (!seen.insert(p).second) continue;
                std::string where = "-", status = in.haveAssets ? "missing" : "no asset database";
                if (in.haveAssets) {
                    Stmt s(d_->db, "SELECT root, archive FROM assets.winning_files WHERE path=? LIMIT 1");
                    s.bind(1, p);
                    if (s.step()) {
                        where = s.isNull(1) ? s.text(0) + " (loose)" : s.text(1);
                        status = "ok";
                    }
                }
                in.files.push_back({f.label + ": " + p, where, status});
            }
        }
        // Issues and text
        if (rv.ok) {
            if (rv.deleted) in.issues.push_back({"Deleted", "the winning copy has the Deleted flag"});
            if (rv.injected)
                in.issues.push_back({"Injected", "its FormID names " + d_->PName(key >> 24) + ", which doesn't have the record"});
            for (const auto& f : rv.fields)
                if (f.state == FieldRow::State::Lost) in.issues.push_back({"Lost change: " + f.label, f.lostNote});
            for (const auto& f : rv.fields) {
                if (f.label.find("FULL") == 0 || f.label.find("DESC") == 0 || f.label.find("CNAM") == 0 ||
                    f.label.find("ITXT") == 0 || f.label.find("RNAM") == 0 || f.label.find("NAM1") == 0) {
                    for (size_t ci = 0; ci < rv.copies.size(); ++ci)
                        if (!f.perCopy[ci].empty()) in.text.push_back({f.label, rv.copies[ci], f.perCopy[ci]});
                }
            }
        }
        for (int64_t p : rv.copyPlugins) {
            Stmt s(d_->db, "SELECT missing_masters, invalid_refs, deleted_refs FROM plugin_facts WHERE plugin_no=?");
            s.bind(1, p);
            if (s.step()) {
                if (s.i64(0) > 0) in.issues.push_back({d_->PName(p), Num(s.i64(0)) + " missing master(s)"});
                if (s.i64(1) > 0) in.issues.push_back({d_->PName(p), Num(s.i64(1)) + " invalid reference(s) in the plugin"});
            }
        }
        // references this record holds to forms that don't exist
        for (const auto& g : in.refsUses)
            if (g.title == "(missing)")
                in.issues.push_back({"Invalid references", std::to_string(g.items.size()) + " FormID(s) it uses don't exist"});
    }
    d_->live = nullptr;
    return in;
}

}  // namespace skqe::panel
