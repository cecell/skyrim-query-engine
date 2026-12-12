// skqe corpus add / pg-schema with libpq (SKQE_PG). See src/corpus_pg.h and DESIGN.md "Loading: one command per
// plugin".
//
// One call, one plugin file:
//   1. hash it (SHA-256, CRC-32); skyrim.content (kind 'plugin');
//   2. its public.arch_out row (--arch-out, or its path under the share root) -> skyrim.file_content (upsert);
//   3. a localized plugin: the string files beside this copy, each a content (kind 'strings') whose entries are
//      stored once (skyrim.string_entry, under that content's lock), linked by name in skyrim.string_table;
//   4. unless skyrim.plugin holds (content, this file name) decoded by the current decoder (plugin.decoder_version, and
//      plugin.is_current; the database's current decoder is skyrim.data_version 'decoder', and a build of another refuses):
//      under the content's advisory lock, decode it with build-db's corpus engine (src/corpus_decode.h) and write the
//      plugin (is_current), its masters, problems, forms, references, asset paths, stat_mnam / vmad_scripts and texts in one
//      transaction (COPY); when it is
//      there, only link string files it does not use yet.
// Shared dictionaries (plugin_name, path, ref_field, text) are looked up and the missing rows inserted in short
// transactions of their own (a second connection while the first holds the lock), each in a fixed order, so
// parallel calls neither wait on each other's long transaction nor deadlock. A dictionary row whose writer then
// fails stays: it is only a name. Any failure to read (the file, memory, the connection) fails the add and stores
// nothing of it, so it is tried again; only the bytes' own damage is stored as a result.
#include "corpus_pg.h"

#include <libpq-fe.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <string_view>
#include <map>
#include <memory>
#include <set>
#include <unordered_map>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#endif

#include "corpus_assets_pg.h"
#include "corpus_decode.h"
#include "data_files.h"
#include "dump_strings.h"
#include "pattern_engine.h"
#include "pattern_value.h"
#include "platform/platform.h"
#include "plugin.h"
#include "plugin_skip.h"
#include "string_tables.h"

namespace skqe {

namespace {

// ---------------------------------------------------------------- libpq

class PgResult {
public:
    explicit PgResult(PGresult* r = nullptr) : r_(r) {}
    ~PgResult() {
        if (r_) PQclear(r_);
    }
    PgResult(PgResult&& o) noexcept : r_(o.r_) { o.r_ = nullptr; }
    PgResult& operator=(PgResult&& o) noexcept {
        if (this != &o) {
            if (r_) PQclear(r_);
            r_ = o.r_;
            o.r_ = nullptr;
        }
        return *this;
    }
    PgResult(const PgResult&) = delete;
    PgResult& operator=(const PgResult&) = delete;
    int Rows() const { return r_ ? PQntuples(r_) : 0; }
    bool Null(int row, int col) const { return PQgetisnull(r_, row, col) != 0; }
    std::string Text(int row, int col) const { return PQgetvalue(r_, row, col); }
    int64_t Int(int row, int col) const { return strtoll(PQgetvalue(r_, row, col), nullptr, 10); }
    int64_t Affected() const { return r_ ? strtoll(PQcmdTuples(r_), nullptr, 10) : 0; }
    PGresult* get() const { return r_; }

private:
    PGresult* r_;
};

// A parameter: text, or binary bytes (bytea), or NULL.
struct Param {
    std::string value;
    bool null = false, binary = false;
    Param(std::string v) : value(std::move(v)) {}  // NOLINT: implicit on purpose (params lists)
    Param(const char* v) : value(v) {}             // NOLINT
    static Param Int(int64_t v) { return Param(std::to_string(v)); }
    static Param Null() {
        Param p("");
        p.null = true;
        return p;
    }
    static Param Bytes(std::string v) {
        Param p(std::move(v));
        p.binary = true;
        return p;
    }
};

void IgnoreNotice(void*, const char*) {}

class Pg {
public:
    ~Pg() {
        if (c_) PQfinish(c_);
    }
    bool Connect(const std::string& conninfo, std::string* error) {
        // expand_dbname: conninfo may be "key=value ..." or a URI. client_encoding comes after it, so it wins over
        // the environment and the role's default: everything skqe sends is UTF-8.
        const char* keys[] = {"dbname", "application_name", "client_encoding", nullptr};
        const char* vals[] = {conninfo.c_str(), "skqe corpus add", "UTF8", nullptr};
        c_ = PQconnectdbParams(keys, vals, 1);
        if (!c_ || PQstatus(c_) != CONNECTION_OK) {
            *error = "cannot connect to PostgreSQL: " + Message();
            return false;
        }
        PQsetNoticeProcessor(c_, IgnoreNotice, nullptr);
        // A large plugin decodes for many seconds inside the transaction: no server or role timeout may cut it off.
        return Exec("SET idle_in_transaction_session_timeout = 0; SET statement_timeout = 0", error);
    }
    std::string Message() const {
        std::string m = c_ ? PQerrorMessage(c_) : "out of memory";
        while (!m.empty() && (m.back() == '\n' || m.back() == ' ')) m.pop_back();
        return m;
    }
    // Statements without parameters (several allowed).
    bool Exec(const std::string& sql, std::string* error) {
        PgResult r(PQexec(c_, sql.c_str()));
        return Ok(r, sql, error);
    }
    // One statement with parameters; rows (or a command's count) in *out.
    bool Query(const std::string& sql, const std::vector<Param>& params, PgResult* out, std::string* error) {
        std::vector<const char*> values;
        std::vector<int> lengths, formats;
        for (const Param& p : params) {
            values.push_back(p.null ? nullptr : p.value.c_str());
            lengths.push_back(static_cast<int>(p.value.size()));
            formats.push_back(p.binary ? 1 : 0);
        }
        PgResult r(PQexecParams(c_, sql.c_str(), static_cast<int>(params.size()), nullptr, values.data(),
                                lengths.data(), formats.data(), 0));
        if (!Ok(r, sql, error)) return false;
        if (out) *out = std::move(r);
        return true;
    }
    // COPY ... FROM STDIN with rows in text format, fed by `feed` (called until it returns an empty chunk; a chunk is
    // copied before the next call).
    // When *aborted is set after the feed (a read error), the COPY is ended with an error: the server keeps nothing.
    bool CopyFeed(const std::string& copySql, const std::function<std::string_view()>& feed, std::string* error,
                  const bool* aborted = nullptr) {
        PgResult r(PQexec(c_, copySql.c_str()));
        if (!r.get() || PQresultStatus(r.get()) != PGRES_COPY_IN) return Ok(r, copySql, error);
        bool ok = true;
        for (std::string_view chunk; ok && !(chunk = feed()).empty();) {
            for (size_t at = 0; ok && at < chunk.size();) {
                const size_t n = std::min<size_t>(chunk.size() - at, size_t{1} << 20);
                ok = PQputCopyData(c_, chunk.data() + at, static_cast<int>(n)) == 1;
                at += n;
            }
        }
        const bool abort = aborted && *aborted;
        if (PQputCopyEnd(c_, !ok ? "send failed" : abort ? "the data could not be read back" : nullptr) != 1) ok = false;
        bool resultOk = true;
        std::string msg;
        while (PGresult* res = PQgetResult(c_)) {
            if (PQresultStatus(res) != PGRES_COMMAND_OK) {
                resultOk = false;
                msg = PQresultErrorMessage(res);
            }
            PQclear(res);
        }
        if (!ok || !resultOk || abort) {
            if (msg.empty()) msg = Message();
            while (!msg.empty() && (msg.back() == '\n' || msg.back() == ' ')) msg.pop_back();
            *error = msg + " (" + copySql.substr(0, 200) + ")";
            return false;
        }
        return true;
    }
    // COPY ... FROM STDIN with rows in text format.
    bool Copy(const std::string& copySql, const std::string& data, std::string* error) {
        PgResult r(PQexec(c_, copySql.c_str()));
        if (!r.get() || PQresultStatus(r.get()) != PGRES_COPY_IN) return Ok(r, copySql, error);
        bool ok = true;
        for (size_t at = 0; ok && at < data.size();) {
            const size_t n = std::min<size_t>(data.size() - at, size_t{1} << 20);
            ok = PQputCopyData(c_, data.data() + at, static_cast<int>(n)) == 1;
            at += n;
        }
        if (PQputCopyEnd(c_, ok ? nullptr : "send failed") != 1) ok = false;
        bool resultOk = true;
        std::string msg;
        while (PGresult* res = PQgetResult(c_)) {
            if (PQresultStatus(res) != PGRES_COMMAND_OK) {
                resultOk = false;
                msg = PQresultErrorMessage(res);
            }
            PQclear(res);
        }
        if (!ok || !resultOk) {
            if (msg.empty()) msg = Message();
            while (!msg.empty() && (msg.back() == '\n' || msg.back() == ' ')) msg.pop_back();
            *error = msg + " (" + copySql + ")";
            return false;
        }
        return true;
    }

private:
    bool Ok(PgResult& r, const std::string& sql, std::string* error) {
        PGresult* raw = r.get();
        const ExecStatusType st = raw ? PQresultStatus(raw) : PGRES_FATAL_ERROR;
        if (st == PGRES_COMMAND_OK || st == PGRES_TUPLES_OK) return true;
        const char* code = raw ? PQresultErrorField(raw, PG_DIAG_SQLSTATE) : nullptr;
        state_ = code ? code : "";
        std::string m = raw ? PQresultErrorMessage(raw) : Message();
        while (!m.empty() && (m.back() == '\n' || m.back() == ' ')) m.pop_back();
        std::string shown = sql.size() > 200 ? sql.substr(0, 200) + "..." : sql;
        *error = m + " (in: " + shown + ")";
        return false;
    }
    PGconn* c_ = nullptr;
    std::string state_;

public:
    // The SQLSTATE of the last statement that failed ('' when none came).
    const std::string& LastState() const { return state_; }
};

// ---------------------------------------------------------------- text

// Text PostgreSQL takes: valid UTF-8 (anything else read as Windows-1252, as skqe reads plugin text), no NUL.
std::string PgText(const std::string& s) {
    std::string t = IsValidUtf8(reinterpret_cast<const uint8_t*>(s.data()), s.size())
                        ? s
                        : TextToUtf8(reinterpret_cast<const uint8_t*>(s.data()), s.size());
    t.erase(std::remove(t.begin(), t.end(), '\0'), t.end());
    return t;
}

// Rows for COPY ... FROM STDIN (text format).
class CopyRows {
public:
    CopyRows& Text(const std::string& s) {
        Sep();
        for (char c : PgText(s)) {
            switch (c) {
                case '\\': buf_ += "\\\\"; break;
                case '\t': buf_ += "\\t"; break;
                case '\n': buf_ += "\\n"; break;
                case '\r': buf_ += "\\r"; break;
                default: buf_ += c;
            }
        }
        return *this;
    }
    CopyRows& Int(int64_t v) {
        Sep();
        buf_ += std::to_string(v);
        return *this;
    }
    CopyRows& Null() {
        Sep();
        buf_ += "\\N";
        return *this;
    }
    CopyRows& Bool(bool v) {
        Sep();
        buf_ += v ? 't' : 'f';
        return *this;
    }
    void End() {
        buf_ += '\n';
        first_ = true;
        ++rows_;
    }
    const std::string& data() const { return buf_; }
    int64_t rows() const { return rows_; }
    // The text so far, to be sent or spilled; the row count stays.
    void ClearText() { buf_.clear(); }
    // A field already in COPY text form (escaped).
    CopyRows& Raw(const std::string& escaped) {
        Sep();
        buf_ += escaped;
        return *this;
    }

private:
    void Sep() {
        if (!first_) buf_ += '\t';
        first_ = false;
    }
    std::string buf_;
    bool first_ = true;
    int64_t rows_ = 0;
};

std::string Lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}

// A u32 / u16 from a file in a signed column: NULL when it does not fit.
Param FitInt(int64_t v, int64_t max) { return v >= 0 && v <= max ? Param::Int(v) : Param::Null(); }

std::string RealText(double v) {
    if (std::isnan(v)) return "NaN";
    if (std::isinf(v)) return v > 0 ? "Infinity" : "-Infinity";
    char buf[48];
    snprintf(buf, sizeof(buf), "%.9g", v);
    return buf;
}

double PeakMb() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS pmc{};
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) return pmc.PeakWorkingSetSize / 1048576.0;
    return 0;
#else
    FILE* f = fopen("/proc/self/status", "r");
    if (!f) return 0;
    char line[256];
    double mb = 0;
    while (fgets(line, sizeof(line), f))
        if (strncmp(line, "VmHWM:", 6) == 0) mb = atof(line + 6) / 1024.0;
    fclose(f);
    return mb;
#endif
}

// ---------------------------------------------------------------- what one decode collects

constexpr const char* kExtractor = "skqe-plugin";
constexpr const char* kStringsExtractor = "skqe-strings";
// The class key of skqe's advisory locks (two-key form: a key space of its own, apart from nas-corpus's one-key
// locks): "skqe".
constexpr int32_t kLockClass = 0x736B7165;

struct Dict {  // values -> local numbers, in first-seen order
    std::vector<std::string> keys;
    std::unordered_map<std::string, uint32_t> no;
    uint32_t Add(const std::string& k) {
        auto [it, fresh] = no.emplace(k, static_cast<uint32_t>(keys.size()));
        if (fresh) keys.push_back(k);
        return it->second;
    }
};

// A ref_field key: "TYPE\tTYPE.path".
std::string FieldKey(const std::string& type, const std::string& path) { return type + '\t' + type + '.' + path; }

struct RefRow {
    uint32_t index;
    int64_t refKey;
    uint32_t field;  // local ref_field number
};
struct AssetRow {
    uint32_t index;
    uint32_t path, field;
};
// A stat_mnam (mnam) or vmad_scripts row: the record, where the name sits, the name, its Data path (local path number).
struct NameRow {
    uint32_t index;
    bool mnam;
    uint32_t source;  // local number in Collector::sources (vmad_scripts)
    int64_t idx;
    std::string raw;
    uint32_t path;
};
struct Problem {
    std::string code, detail;
    int64_t formKey = -1;
};

// The sink: keeps what the decoder hands over, compactly (rows are sent after the dictionaries are interned).
class RecWriter;
class Collector : public CorpusDecodeSink {
public:
    RecWriter* rec = nullptr;                 // the per-type rows go here
    std::vector<int> copyOfIndex;             // record index -> copy_no
    std::unordered_map<int64_t, int> copies;  // key -> records so far
    std::vector<CorpusDecodedForm> forms;
    std::vector<int64_t> keyOfIndex;  // record index -> key (-1 = none)
    std::vector<RefRow> refs;
    std::vector<AssetRow> assets;
    std::vector<NameRow> names;  // stat_mnam, vmad_scripts
    Dict sources;                // vmad_scripts.source values
    Dict* fields = nullptr;  // shared with the texts
    Dict paths;              // asset paths
    std::map<std::pair<std::string, std::string>, std::pair<int64_t, int64_t>> raws;  // (code, TYPE.SIG) -> count, first key
    std::vector<uint32_t> inflateFailed;

    void Form(const CorpusDecodedForm& f) override {
        if (keyOfIndex.size() <= f.index) {
            keyOfIndex.resize(f.index + 1, -1);
            copyOfIndex.resize(f.index + 1, 0);
        }
        keyOfIndex[f.index] = f.key;
        copyOfIndex[f.index] = copies[f.key]++;  // records come in file order: the n-th of its FormID
        forms.push_back(f);
    }
    void FieldRow(int table, const std::vector<Cell>& cells) override;
    void Ref(uint32_t index, int64_t refKey, const std::string& type, const std::string& path) override {
        refs.push_back({index, refKey, fields->Add(FieldKey(type, path))});
    }
    void Asset(uint32_t index, const std::string& type, const std::string& field, const std::string& path) override {
        assets.push_back({index, paths.Add(path), fields->Add(FieldKey(type, field))});
    }
    void Raw(int64_t formKey, const std::string& type, const std::string& sig, const std::string& reason) override {
        auto& e = raws[{reason == "no pattern" ? "field_unknown" : "field_not_decoded", type + "." + sig}];
        if (e.first++ == 0) e.second = formKey;
    }
    void AssetName(uint32_t index, bool mnam, const std::string& source, int64_t idx, const std::string& raw,
                   const std::string& path) override {
        names.push_back({index, mnam, mnam ? 0 : sources.Add(source), idx, raw, paths.Add(path)});
    }
    void InflateFailed(uint32_t index) override { inflateFailed.push_back(index); }
    void String(int, uint32_t, const std::string&) override {}  // string files are contents of their own (below)
    int64_t KeyOf(uint32_t index) const { return index < keyOfIndex.size() ? keyOfIndex[index] : -1; }
};

const char kKindLetter[3] = {'S', 'D', 'I'};

// The language a string file's texts are filed under when its bytes serve several (an untranslated DLSTRINGS in a
// translation): english when it is one of them, else the first by name. The same for every order of adds.
std::string PreferredLanguage(const std::vector<std::string>& langs) {
    std::string best;
    for (const auto& l : langs) {
        if (l == "english") return l;
        if (best.empty() || l < best) best = l;
    }
    return best;
}

int KindOfLetter(const std::string& s) {
    for (int c = 0; c < 3; ++c)
        if (!s.empty() && s[0] == kKindLetter[c]) return c;
    return -1;
}

// The DATA path and installer folder of a file in an archive: `rel` is arch_out.rel_path ("00 Core/Data", "Data",
// ""), the folder it sits in. A plugin is at the Data root, so its game path is its file name; the installer folder
// is what is left of `rel` once a trailing "Data" is taken off (NULL when nothing).
std::string InstallerFolder(std::string rel) {
    while (!rel.empty() && (rel.back() == '/' || rel.back() == '\\')) rel.pop_back();
    const size_t slash = rel.find_last_of("/\\");
    const std::string last = slash == std::string::npos ? rel : rel.substr(slash + 1);
    if (Lower(last) == "data") rel = slash == std::string::npos ? std::string() : rel.substr(0, slash);
    while (!rel.empty() && (rel.back() == '/' || rel.back() == '\\')) rel.pop_back();
    return rel;
}

struct PathParts {
    std::string path, key, dir, name, ext;
};
PathParts SplitGamePath(const std::string& p) {
    PathParts r;
    r.path = PgText(p);
    r.key = Lower(r.path);
    std::replace(r.key.begin(), r.key.end(), '/', '\\');
    const size_t slash = r.key.find_last_of('\\');
    r.dir = slash == std::string::npos ? std::string() : r.key.substr(0, slash);
    r.name = slash == std::string::npos ? r.key : r.key.substr(slash + 1);
    const size_t dot = r.name.find_last_of('.');
    r.ext = dot == std::string::npos ? std::string() : r.name.substr(dot + 1);
    return r;
}

// ---------------------------------------------------------------- the dictionaries (their own short transactions)

// Interns rows through a temporary table: COPY them in, INSERT only the ones the table lacks (looked up first, so
// no identity value is spent on a row that exists; ON CONFLICT only for a race with another add), in key order (so
// two writers lock in the same order), and read back every id. `select` gives n, id.
bool Intern(Pg& db, const std::string& tempDdl, const std::string& copySql, const CopyRows& rows,
            const std::vector<std::string>& inserts, const std::string& select, std::vector<int64_t>* ids, int64_t* inserted,
            std::string* error) {
    ids->clear();
    if (rows.rows() == 0) return true;
    PgResult r;
    if (!db.Exec(tempDdl, error) || !db.Copy(copySql, rows.data(), error)) return false;
    for (const auto& insert : inserts) {  // the last one's rows are counted
        if (!db.Query(insert, {}, &r, error)) return false;
    }
    *inserted += r.Affected();
    if (!db.Query(select, {}, &r, error)) return false;
    ids->assign(static_cast<size_t>(rows.rows()), 0);
    for (int i = 0; i < r.Rows(); ++i) {
        const int64_t n = r.Int(i, 0);
        if (n >= 0 && n < static_cast<int64_t>(ids->size())) (*ids)[static_cast<size_t>(n)] = r.Int(i, 1);
    }
    for (int64_t id : *ids)
        if (id == 0) {
            *error = "a dictionary row did not come back (" + select + ")";
            return false;
        }
    return true;
}

// Plugin names -> name_id, by lower case (first spelling kept). Unique by md5(lower(name)): a name of any length.
bool InternNames(Pg& db, const std::vector<std::string>& names, std::unordered_map<std::string, int64_t>* ids,
                 int64_t* inserted, std::string* error) {
    std::map<std::string, std::string> byLower;  // sorted: the insert order
    for (const auto& n : names) byLower.emplace(Lower(PgText(n)), PgText(n));
    CopyRows rows;
    std::vector<std::string> order;
    for (const auto& [low, name] : byLower) {
        rows.Int(static_cast<int64_t>(order.size())).Text(name).End();
        order.push_back(low);
    }
    std::vector<int64_t> got;
    if (!Intern(db, "CREATE TEMP TABLE IF NOT EXISTS skqe_in_name(n integer, name text); TRUNCATE skqe_in_name;",
                "COPY skqe_in_name FROM STDIN", rows,
                {"INSERT INTO skyrim.plugin_name (name) SELECT i.name FROM skqe_in_name i WHERE NOT EXISTS (SELECT 1 FROM "
                 "skyrim.plugin_name p WHERE md5(lower(p.name)) = md5(lower(i.name)) AND lower(p.name) = lower(i.name)) "
                 "ORDER BY md5(lower(i.name)) ON CONFLICT DO NOTHING"},
                "SELECT i.n, p.name_id FROM skqe_in_name i JOIN skyrim.plugin_name p ON md5(lower(p.name)) = md5(lower(i.name)) "
                "AND lower(p.name) = lower(i.name)",
                &got, inserted, error))
        return false;
    for (size_t i = 0; i < order.size(); ++i) (*ids)[order[i]] = got[i];
    return true;
}

bool InternFields(Pg& db, const Dict& fields, std::vector<int64_t>* ids, int64_t* inserted, std::string* error) {
    CopyRows rows;
    for (size_t i = 0; i < fields.keys.size(); ++i) {
        const std::string& k = fields.keys[i];
        const size_t tab = k.find('\t');
        rows.Int(static_cast<int64_t>(i)).Text(k.substr(0, tab)).Text(k.substr(tab + 1)).End();
    }
    // type is char(4): compared as char(4) both ways, so a type with trailing spaces finds its row.
    return Intern(db, "CREATE TEMP TABLE IF NOT EXISTS skqe_in_field(n integer, type text, path text); TRUNCATE skqe_in_field;",
                  "COPY skqe_in_field FROM STDIN", rows,
                  {"INSERT INTO skyrim.ref_field (type, path) SELECT DISTINCT i.type::char(4), i.path FROM skqe_in_field i "
                   "WHERE NOT EXISTS (SELECT 1 FROM skyrim.ref_field f WHERE f.type = i.type::char(4) AND f.path = i.path) "
                   "ORDER BY 1, 2 ON CONFLICT (type, path) DO NOTHING"},
                  "SELECT i.n, f.field_id FROM skqe_in_field i JOIN skyrim.ref_field f ON f.type = i.type::char(4) AND f.path = i.path",
                  ids, inserted, error);
}

bool InternPaths(Pg& db, const std::vector<std::string>& paths, std::vector<int64_t>* ids, int64_t* inserted, std::string* error) {
    CopyRows rows;
    for (size_t i = 0; i < paths.size(); ++i) {
        const PathParts p = SplitGamePath(paths[i]);
        rows.Int(static_cast<int64_t>(i)).Text(p.path).Text(p.key).Text(p.dir).Text(p.name).Text(p.ext).End();
    }
    return Intern(db,
                  "CREATE TEMP TABLE IF NOT EXISTS skqe_in_path(n integer, path text, key text, dir text, name text, ext text); "
                  "TRUNCATE skqe_in_path;",
                  "COPY skqe_in_path FROM STDIN", rows,
                  {"INSERT INTO skyrim.path (path, key, dir, name, ext) SELECT DISTINCT ON (md5(i.path)) i.path, i.key, i.dir, "
                   "i.name, i.ext FROM skqe_in_path i WHERE NOT EXISTS (SELECT 1 FROM skyrim.path p WHERE md5(p.path) = "
                   "md5(i.path) AND p.path = i.path) ORDER BY md5(i.path) ON CONFLICT DO NOTHING"},
                  "SELECT i.n, p.path_id FROM skqe_in_path i JOIN skyrim.path p ON md5(p.path) = md5(i.path) AND p.path = i.path",
                  ids, inserted, error);
}

// Texts: keys "language\tbody".
bool InternTexts(Pg& db, const Dict& texts, std::vector<int64_t>* ids, int64_t* inserted, std::string* error) {
    CopyRows rows;
    for (size_t i = 0; i < texts.keys.size(); ++i) {
        const std::string& k = texts.keys[i];
        const size_t tab = k.find('\t');
        rows.Int(static_cast<int64_t>(i)).Text(k.substr(0, tab)).Text(k.substr(tab + 1)).End();
    }
    return Intern(db, "CREATE TEMP TABLE IF NOT EXISTS skqe_in_text(n integer, language text, body text); TRUNCATE skqe_in_text;",
                  "COPY skqe_in_text FROM STDIN", rows,
                  // A language skyrim.text_language lacks is added with the 'simple' configuration.
                  {"INSERT INTO skyrim.text_language (language) SELECT DISTINCT i.language FROM skqe_in_text i WHERE NOT EXISTS "
                   "(SELECT 1 FROM skyrim.text_language l WHERE l.language = i.language) ORDER BY 1 ON CONFLICT DO NOTHING",
                   "INSERT INTO skyrim.text (language, ts_config, body, body_md5) "
                   "SELECT DISTINCT ON (i.language, md5(i.body)) i.language, l.ts_config, i.body, md5(i.body)::uuid "
                   "FROM skqe_in_text i JOIN skyrim.text_language l USING (language) WHERE NOT EXISTS (SELECT 1 FROM skyrim.text t "
                   "WHERE t.language = i.language AND t.body_md5 = md5(i.body)::uuid) "
                   "ORDER BY i.language, md5(i.body) ON CONFLICT (language, body_md5) DO NOTHING"},
                  "SELECT i.n, t.text_id FROM skqe_in_text i JOIN skyrim.text t ON t.language = i.language "
                  "AND t.body_md5 = md5(i.body)::uuid",
                  ids, inserted, error);
}

// The content's lock, in skqe's own key space (two keys: skqe's class and the content id).
bool LockContent(Pg& db, int64_t contentId, std::string* error) {
    return db.Query("SELECT pg_advisory_xact_lock($1::int4, ($2::bigint % 2147483648)::int4)",
                    {Param::Int(kLockClass), Param::Int(contentId)}, nullptr, error);
}

int64_t ExtractorId(Pg& db, const char* name, const std::string& version, const char* appliesTo, const char* writes,
                    const std::string& description, std::string* error) {
    PgResult r;
    const char* find = "SELECT extractor_id FROM skyrim.extractor WHERE name = $1 AND version = $2";
    if (!db.Query(find, {name, version}, &r, error)) return 0;
    if (r.Rows()) return r.Int(0, 0);
    if (!db.Query(std::string("INSERT INTO skyrim.extractor (name, version, applies_to, writes, description) VALUES ($1, $2, '") +
                      appliesTo + "', '" + writes + "', $3) ON CONFLICT (name, version) DO NOTHING",
                  {name, version, description}, nullptr, error) ||
        !db.Query(find, {name, version}, &r, error))
        return 0;
    if (r.Rows() == 0) {
        *error = "the extractor row vanished";
        return 0;
    }
    return r.Int(0, 0);
}

#include "corpus_pg_rec.inc"

void Collector::FieldRow(int table, const std::vector<Cell>& cells) {
    if (!rec) return;
    if (table < 0) {
        rec->Row(table, cells, 0, 0);
        return;
    }
    const int64_t id = cells.empty() || cells[0].t != Cell::T::Int ? 0 : cells[0].i;
    const int64_t base = FormRowId(0, 0);
    if (id < base) {  // a TES4 header table: keyed by the plugin only
        rec->Row(table, cells, 0, 0);
        return;
    }
    const uint32_t index = static_cast<uint32_t>(id - base);
    const int64_t key = KeyOf(index);
    if (key < 0) return;
    rec->Row(table, cells, key, copyOfIndex[index]);
}

// ---------------------------------------------------------------- localized texts

// A string file linked to a plugin.
struct StrContent {
    int64_t contentId;
    std::string language;
    int kind;  // 0 strings, 1 dl, 2 il
};

// One localized field of a localized plugin: its string ID.
struct LField {
    int64_t formKey;
    uint32_t field;  // local, in the fields Dict
    int idx;
    uint32_t id;
    int own;  // the table the catalog says it reads (0..2), -1 unknown
};

struct TextUse {
    uint32_t text;     // local text (inline) or, with strings, unused
    int64_t textId;    // a string entry's text_id (strings) or 0
    int64_t formKey;
    uint32_t field;
    int idx;
    char from;          // 0 inline
    int64_t strContent; // 0 inline
};

// The text_use rows of a localized plugin's fields from string files, for the contents in `emit`, chosen among all of
// `all` as the game reads them: the field's own table of a language first, else the other tables of that language.
// Each string file of a language that holds the ID gives its own row (two translations, two rows). `entries`:
// content -> id -> text_id. Fields whose ID no file of a language holds are counted per language in *unresolved.
void StringUses(const std::vector<LField>& fields, const std::vector<StrContent>& all, const std::set<int64_t>& emit,
                const std::unordered_map<int64_t, std::unordered_map<uint32_t, int64_t>>& entries, std::vector<TextUse>* out,
                std::map<std::string, int64_t>* unresolved) {
    std::map<std::string, std::vector<const StrContent*>> byLang;
    for (const auto& c : all) byLang[c.language].push_back(&c);
    for (const LField& f : fields) {
        for (const auto& [lang, list] : byLang) {
            bool any = false;
            for (int pass = 0; pass < 2 && !any; ++pass) {
                for (const StrContent* c : list) {
                    if ((pass == 0) != (c->kind == f.own)) continue;
                    auto e = entries.find(c->contentId);
                    if (e == entries.end()) continue;
                    auto t = e->second.find(f.id);
                    if (t == e->second.end()) continue;
                    any = true;
                    if (emit.count(c->contentId))
                        out->push_back({0, t->second, f.formKey, f.field, f.idx, kKindLetter[c->kind], c->contentId});
                }
            }
            if (!any && unresolved) ++(*unresolved)[lang];
        }
    }
}

bool LoadEntries(Pg& db, const std::vector<int64_t>& contents,
                 std::unordered_map<int64_t, std::unordered_map<uint32_t, int64_t>>* entries, std::string* error) {
    if (contents.empty()) return true;
    std::string arr = "{";
    for (size_t i = 0; i < contents.size(); ++i) arr += (i ? "," : "") + std::to_string(contents[i]);
    arr += "}";
    PgResult r;
    if (!db.Query("SELECT content_id, id, text_id FROM skyrim.string_entry WHERE content_id = ANY($1::bigint[])", {arr}, &r, error))
        return false;
    for (int i = 0; i < r.Rows(); ++i) (*entries)[r.Int(i, 0)][static_cast<uint32_t>(r.Int(i, 1))] = r.Int(i, 2);
    return true;
}

bool SendTextUses(Pg& db, int64_t pid, const std::vector<TextUse>& uses, const std::vector<int64_t>& textIds,
                  const std::vector<int64_t>& fieldIds, int64_t* sent, std::string* error) {
    CopyRows tu;
    for (const TextUse& u : uses) {
        tu.Int(u.strContent ? u.textId : textIds[u.text]).Int(pid).Int(u.formKey).Int(fieldIds[u.field]).Int(u.idx);
        if (u.from) tu.Text(std::string(1, u.from)).Int(u.strContent);
        else tu.Null().Null();
        tu.End();
    }
    *sent = tu.rows();
    return tu.rows() == 0 ||
           db.Copy("COPY skyrim.text_use (text_id, plugin_id, form_key, field_id, idx, from_strings, strings_content_id) FROM STDIN",
                   tu.data(), error);
}

}  // namespace

// ---------------------------------------------------------------- entry points

bool CorpusPgBuilt() { return true; }

bool CorpusPgConninfo(const std::string& given, std::string* conninfo, std::string* error) {
    std::string c = given;
    if (c.empty()) platform::GetEnvUtf8("SKQE_PG", &c);
    // A password belongs in the pgpass file, never on a command line or in a variable others can read.
    if (!c.empty()) {
        char* err = nullptr;
        PQconninfoOption* opts = PQconninfoParse(c.c_str(), &err);
        if (!opts) {
            *error = std::string("the connection string does not read: ") + (err ? err : "");
            if (err) PQfreemem(err);
            return false;
        }
        bool hasPassword = false;
        for (PQconninfoOption* o = opts; o->keyword; ++o)
            if ((strcmp(o->keyword, "password") == 0 || strcmp(o->keyword, "sslpassword") == 0) && o->val && *o->val)
                hasPassword = true;
        PQconninfoFree(opts);
        if (hasPassword) {
            *error = "the connection string holds a password: put it in the pgpass file instead (never on the command line "
                     "or in SKQE_PG)";
            return false;
        }
    }
    *conninfo = c;
    return true;
}

bool CorpusPgQuery(const std::string& conninfo, const std::string& sql, std::vector<std::vector<std::string>>* rows,
                   std::string* error) {
    Pg db;
    if (!db.Connect(conninfo, error)) return false;
    if (!rows) return db.Exec(sql, error);
    PgResult r;
    if (!db.Query(sql, {}, &r, error)) return false;
    rows->clear();
    const int cols = r.get() ? PQnfields(r.get()) : 0;
    for (int i = 0; i < r.Rows(); ++i) {
        std::vector<std::string> row;
        for (int c = 0; c < cols; ++c) row.push_back(r.Null(i, c) ? "\\N" : r.Text(i, c));
        rows->push_back(std::move(row));
    }
    return true;
}

namespace {

// kUpgrades[v] takes schema core version v to v + 1 (each step is safe to run on a schema that already has parts of
// it). A database ends where a fresh schema.sql of the newest version would.
const std::map<int, const char*> kUpgrades = {
    {3, "ALTER TABLE skyrim.file_content ADD COLUMN IF NOT EXISTS crc integer;"},
    {4, R"SQL(
ALTER TABLE skyrim.plugin ADD COLUMN IF NOT EXISTS decoder_version text;
ALTER TABLE skyrim.form ALTER COLUMN copy_no TYPE integer;
ALTER TABLE skyrim.path DROP CONSTRAINT IF EXISTS path_path_key;
DROP INDEX IF EXISTS skyrim.path_key_idx;
DROP INDEX IF EXISTS skyrim.path_name_idx;
DROP INDEX IF EXISTS skyrim.path_ext_idx;
CREATE UNIQUE INDEX IF NOT EXISTS path_path_md5 ON skyrim.path (md5(path));
CREATE INDEX IF NOT EXISTS path_key_hash ON skyrim.path USING hash (key);
CREATE INDEX IF NOT EXISTS path_name_hash ON skyrim.path USING hash (name);
CREATE INDEX IF NOT EXISTS path_ext_hash ON skyrim.path USING hash (ext);
DROP INDEX IF EXISTS skyrim.plugin_name_lower;
CREATE UNIQUE INDEX IF NOT EXISTS plugin_name_lower_md5 ON skyrim.plugin_name (md5(lower(name)));
DROP INDEX IF EXISTS skyrim.text_tsv;
DROP INDEX IF EXISTS skyrim.text_body_trgm;
ALTER TABLE skyrim.text DROP COLUMN IF EXISTS tsv;
ALTER TABLE skyrim.text ADD COLUMN tsv tsvector GENERATED ALWAYS AS (CASE WHEN octet_length(body) <= 200000 THEN to_tsvector(ts_config, body) END) STORED;
CREATE INDEX text_tsv ON skyrim.text USING gin (tsv);
CREATE INDEX text_body_trgm ON skyrim.text USING gin (body public.gin_trgm_ops) WHERE octet_length(body) <= 200000;
ALTER TABLE skyrim.text_use ADD COLUMN IF NOT EXISTS strings_content_id bigint;
DROP TABLE IF EXISTS skyrim.plugin_string;
CREATE TABLE IF NOT EXISTS skyrim.string_table (
    content_id  bigint NOT NULL REFERENCES skyrim.content,
    name_id     integer NOT NULL REFERENCES skyrim.plugin_name,
    language    text NOT NULL,
    kind        char(1) NOT NULL CHECK (kind IN ('S', 'D', 'I')),
    PRIMARY KEY (content_id, name_id, language)
);
CREATE INDEX IF NOT EXISTS string_table_name_id_idx ON skyrim.string_table (name_id);
CREATE TABLE IF NOT EXISTS skyrim.string_entry (
    content_id  bigint NOT NULL REFERENCES skyrim.content,
    id          bigint NOT NULL,
    text_id     bigint NOT NULL REFERENCES skyrim.text,
    PRIMARY KEY (content_id, id)
);
CREATE INDEX IF NOT EXISTS string_entry_text_id_idx ON skyrim.string_entry (text_id);
)SQL"},
    {5, R"SQL(
CREATE TABLE IF NOT EXISTS skyrim.t_subrecord_overflow (
    plugin_id   bigint NOT NULL,
    form_key    bigint NOT NULL,
    type        text NOT NULL,
    sig         text NOT NULL,
    value       jsonb
) PARTITION BY HASH (plugin_id);
CREATE TABLE IF NOT EXISTS skyrim.t_subrecord_raw (
    plugin_id   bigint NOT NULL,
    form_key    bigint NOT NULL,
    type        text NOT NULL,
    sig         text NOT NULL,
    idx         integer NOT NULL,
    bytes       bytea NOT NULL,
    reason      text NOT NULL
) PARTITION BY HASH (plugin_id);
DO $$
DECLARE t text; i int;
BEGIN
  FOREACH t IN ARRAY ARRAY['t_subrecord_overflow', 't_subrecord_raw'] LOOP
    FOR i IN 0..15 LOOP
      EXECUTE format('CREATE TABLE IF NOT EXISTS skyrim.%I PARTITION OF skyrim.%I FOR VALUES WITH (MODULUS 16, REMAINDER %s)',
                     t || '_p' || lpad(i::text, 2, '0'), t, i);
    END LOOP;
  END LOOP;
END $$;
CREATE INDEX IF NOT EXISTS t_subrecord_overflow_plugin_id_form_key_idx ON skyrim.t_subrecord_overflow (plugin_id, form_key);
CREATE INDEX IF NOT EXISTS t_subrecord_raw_plugin_id_form_key_idx ON skyrim.t_subrecord_raw (plugin_id, form_key);
CREATE TABLE IF NOT EXISTS skyrim.plugin_strings (
    plugin_id   bigint NOT NULL REFERENCES skyrim.plugin ON DELETE CASCADE,
    content_id  bigint NOT NULL REFERENCES skyrim.content,
    language    text NOT NULL,
    kind        char(1) NOT NULL CHECK (kind IN ('S', 'D', 'I')),
    PRIMARY KEY (plugin_id, content_id)
);
CREATE INDEX IF NOT EXISTS plugin_strings_content_id_idx ON skyrim.plugin_strings (content_id);
-- The links phase 1 made, from its text_use rows (a file that gave a plugin no text is linked again on its next add).
INSERT INTO skyrim.plugin_strings (plugin_id, content_id, language, kind)
SELECT DISTINCT ON (u.plugin_id, u.strings_content_id) u.plugin_id, u.strings_content_id, t.language, u.from_strings
FROM skyrim.text_use u JOIN skyrim.text t USING (text_id)
WHERE u.strings_content_id IS NOT NULL AND u.from_strings IS NOT NULL
ORDER BY u.plugin_id, u.strings_content_id, t.language
ON CONFLICT DO NOTHING;
)SQL"},
    {6, "ALTER TABLE skyrim.plugin ADD COLUMN IF NOT EXISTS rec_tables text[];"},
    // 7 -> 8: freshness flags, versions in one place, plain name tables. Every big table is left as it is: the two flags are
    // ADD COLUMN with a constant default (no rewrite, no scan), the new tables start empty. Which existing rows are current
    // is decided after this step, by the data versions (RegisterVersions): none of the plugins (decoder 3 is new), the
    // extractions whose rows "assets 2" keeps.
    {7, R"SQL(
ALTER TABLE skyrim.plugin ADD COLUMN IF NOT EXISTS is_current boolean NOT NULL DEFAULT false;
ALTER TABLE skyrim.extraction ADD COLUMN IF NOT EXISTS is_current boolean NOT NULL DEFAULT false;
ALTER TABLE skyrim.extractor ADD COLUMN IF NOT EXISTS note text;
CREATE TABLE IF NOT EXISTS skyrim.data_version (
    component   text PRIMARY KEY,
    version     text NOT NULL,
    number      integer NOT NULL,
    applied_at  timestamptz NOT NULL DEFAULT now(),
    note        text
);
CREATE TABLE IF NOT EXISTS skyrim.table_status (
    table_name        text PRIMARY KEY,
    component         text,
    component_version integer,
    verified_release  text,
    verified_at       timestamptz,
    row_count         bigint,
    state             text CHECK (state IN ('current', 'upgrading', 'unknown'))
);
CREATE TABLE IF NOT EXISTS skyrim.docs (
    task        text PRIMARY KEY,
    path        text NOT NULL,
    description text NOT NULL,
    updated_at  timestamptz NOT NULL DEFAULT now()
);
-- The live table was made by hand (perhaps by another role): its comment is set only when it has none.
DO $$
BEGIN
  IF obj_description('skyrim.docs'::regclass, 'pg_class') IS NULL THEN
    COMMENT ON TABLE skyrim.docs IS 'Where the instructions for a task are: look up the task here, then read that one doc. Start here instead of long memory notes.';
  END IF;
END $$;
INSERT INTO skyrim.schema_version (component, version, note) VALUES ('docs', 1, 'skyrim.docs: task -> doc index') ON CONFLICT (component) DO NOTHING;
CREATE TABLE IF NOT EXISTS skyrim.nif_ref (
    content_id  bigint NOT NULL REFERENCES skyrim.asset_nif,
    idx         integer NOT NULL,
    block       text NOT NULL,
    field       text,
    kind        text NOT NULL,
    raw         text NOT NULL,
    name        text NOT NULL,
    path_id     bigint NOT NULL REFERENCES skyrim.path,
    PRIMARY KEY (content_id, idx)
);
CREATE INDEX IF NOT EXISTS nif_ref_path_id ON skyrim.nif_ref (path_id);
CREATE INDEX IF NOT EXISTS nif_ref_name ON skyrim.nif_ref USING hash (name);
CREATE TABLE IF NOT EXISTS skyrim.hkx_ref (
    content_id  bigint NOT NULL REFERENCES skyrim.asset_hkx,
    idx         integer NOT NULL,
    kind        text NOT NULL,
    raw         text NOT NULL,
    name        text NOT NULL,
    PRIMARY KEY (content_id, idx)
);
CREATE INDEX IF NOT EXISTS hkx_ref_name ON skyrim.hkx_ref USING hash (name);
CREATE TABLE IF NOT EXISTS skyrim.pex_form_ref (
    content_id  bigint NOT NULL REFERENCES skyrim.asset_pex,
    idx         integer NOT NULL,
    object      text, state text, function text,
    ip          integer,
    callee      text,
    kind        text,
    raw_id      bigint,
    form_id     bigint,
    plugin      text,
    plugin_kind text,
    variable    text,
    plugin_variable text,
    PRIMARY KEY (content_id, idx)
);
CREATE INDEX IF NOT EXISTS pex_form_ref_plugin ON skyrim.pex_form_ref USING hash (plugin);
CREATE INDEX IF NOT EXISTS pex_form_ref_form_id ON skyrim.pex_form_ref (form_id);
CREATE TABLE IF NOT EXISTS skyrim.pex_lookup (
    content_id  bigint NOT NULL REFERENCES skyrim.asset_pex,
    idx         integer NOT NULL,
    object      text, state text, function text,
    ip          integer,
    callee      text,
    kind        text,
    arg         text,
    PRIMARY KEY (content_id, idx)
);
CREATE INDEX IF NOT EXISTS pex_lookup_arg ON skyrim.pex_lookup USING hash (lower(arg));
CREATE TABLE IF NOT EXISTS skyrim.stat_mnam (
    plugin_id   bigint NOT NULL,
    form_key    bigint NOT NULL,
    copy_no     integer NOT NULL,
    idx         bigint NOT NULL,
    mnam        text NOT NULL,
    path_id     bigint NOT NULL
) PARTITION BY HASH (plugin_id);
CREATE TABLE IF NOT EXISTS skyrim.vmad_scripts (
    plugin_id   bigint NOT NULL,
    form_key    bigint NOT NULL,
    copy_no     integer NOT NULL,
    source      text NOT NULL,
    idx         bigint NOT NULL,
    name        text NOT NULL,
    path_id     bigint NOT NULL
) PARTITION BY HASH (plugin_id);
DO $$
DECLARE t text; i int;
BEGIN
  FOREACH t IN ARRAY ARRAY['stat_mnam', 'vmad_scripts'] LOOP
    FOR i IN 0..15 LOOP
      EXECUTE format('CREATE TABLE IF NOT EXISTS skyrim.%I PARTITION OF skyrim.%I FOR VALUES WITH (MODULUS 16, REMAINDER %s)',
                     t || '_p' || lpad(i::text, 2, '0'), t, i);
    END LOOP;
  END LOOP;
END $$;
CREATE INDEX IF NOT EXISTS stat_mnam_form ON skyrim.stat_mnam (plugin_id, form_key);
CREATE INDEX IF NOT EXISTS stat_mnam_path ON skyrim.stat_mnam (path_id);
CREATE INDEX IF NOT EXISTS stat_mnam_mnam ON skyrim.stat_mnam USING hash (lower(mnam));
CREATE INDEX IF NOT EXISTS vmad_scripts_form ON skyrim.vmad_scripts (plugin_id, form_key);
CREATE INDEX IF NOT EXISTS vmad_scripts_path ON skyrim.vmad_scripts (path_id);
CREATE INDEX IF NOT EXISTS vmad_scripts_name ON skyrim.vmad_scripts USING hash (lower(name));
-- Their plugin FKs: the tables are new and empty here, so the constraint is added valid at no cost (nothing to VALIDATE
-- later; PostgreSQL before 18 cannot add NOT VALID foreign keys to a partitioned table anyway).
DO $$
BEGIN
  IF NOT EXISTS (SELECT 1 FROM pg_constraint WHERE conname = 'stat_mnam_plugin_fk' AND conrelid = 'skyrim.stat_mnam'::regclass) THEN
    ALTER TABLE skyrim.stat_mnam ADD CONSTRAINT stat_mnam_plugin_fk FOREIGN KEY (plugin_id) REFERENCES skyrim.plugin;
  END IF;
  IF NOT EXISTS (SELECT 1 FROM pg_constraint WHERE conname = 'vmad_scripts_plugin_fk' AND conrelid = 'skyrim.vmad_scripts'::regclass) THEN
    ALTER TABLE skyrim.vmad_scripts ADD CONSTRAINT vmad_scripts_plugin_fk FOREIGN KEY (plugin_id) REFERENCES skyrim.plugin;
  END IF;
END $$;
CREATE OR REPLACE VIEW skyrim.db_version AS
    SELECT (SELECT jsonb_object_agg(component, version) FROM skyrim.schema_version) AS schema,
           (SELECT version FROM skyrim.schema_version WHERE component = 'core') AS core,
           (SELECT version FROM skyrim.data_version WHERE component = 'decoder') AS plugin_decoder,
           (SELECT version FROM skyrim.data_version WHERE component = 'assets') AS asset_extractor,
           (SELECT version FROM skyrim.data_version WHERE component = 'strings') AS strings_reader,
           (SELECT max(applied_at) FROM skyrim.schema_version) AS schema_changed_at;
)SQL"},
    // 8 -> 9: what prune-orphans needs (user, 2026-12-12: orphaned rows are removed and logged): skyrim.removed, the archive of
    // each link (file_content.arch_id: one ADD COLUMN, filled later in short batches by PgSchemaData), and the log of links
    // that went (file_content_gone, by a trigger). A database already at core 8 (af18b93) gets them here too.
    {8, R"SQL(
CREATE TABLE IF NOT EXISTS skyrim.removed (
    removed_id    bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    content_id    bigint NOT NULL,
    sha256        bytea NOT NULL,
    kind          text NOT NULL,
    size_bytes    bigint,
    what          text,
    rows_removed  bigint NOT NULL,
    texts_removed integer NOT NULL,
    removed_at    timestamptz NOT NULL DEFAULT now(),
    reason        text NOT NULL,
    source_archive text,
    source_mod_id integer,
    source_file_id bigint,
    source_version text,
    source_deleted_at timestamptz,
    source_reason text
);
CREATE INDEX IF NOT EXISTS removed_sha256 ON skyrim.removed (sha256);
ALTER TABLE skyrim.file_content ADD COLUMN IF NOT EXISTS arch_id bigint;
CREATE TABLE IF NOT EXISTS skyrim.file_content_gone (
    arch_out_id  bigint NOT NULL,
    content_id   bigint NOT NULL,
    arch_id      bigint,
    data_path_id bigint,
    option       text,
    size_bytes   bigint,
    crc          integer,
    gone_at      timestamptz NOT NULL DEFAULT now()
);
-- (a database a pre-release of core 9 made has the table without these two)
ALTER TABLE skyrim.file_content_gone ADD COLUMN IF NOT EXISTS size_bytes bigint, ADD COLUMN IF NOT EXISTS crc integer;
CREATE INDEX IF NOT EXISTS file_content_gone_content ON skyrim.file_content_gone (content_id);
CREATE OR REPLACE FUNCTION skyrim.file_content_gone_log() RETURNS trigger LANGUAGE plpgsql SECURITY DEFINER SET search_path = skyrim, pg_temp AS $f$
BEGIN
  IF TG_OP = 'DELETE' OR OLD.content_id IS DISTINCT FROM NEW.content_id THEN
    INSERT INTO skyrim.file_content_gone (arch_out_id, content_id, arch_id, data_path_id, option, size_bytes, crc)
    VALUES (OLD.arch_out_id, OLD.content_id, OLD.arch_id, OLD.data_path_id, OLD.option, OLD.size_bytes, OLD.crc);
  END IF;
  RETURN NULL;
END $f$;
REVOKE EXECUTE ON FUNCTION skyrim.file_content_gone_log() FROM PUBLIC;
CREATE OR REPLACE TRIGGER file_content_gone_log AFTER DELETE OR UPDATE OF content_id ON skyrim.file_content
    FOR EACH ROW EXECUTE FUNCTION skyrim.file_content_gone_log();
-- Owned, like file_content_gone, by the role running pg-schema, which owns every table of schema skyrim (pg-schema
-- refuses to run otherwise): the function can always write its log, whoever's delete cascaded here.
)SQL"},
};

}  // namespace

namespace {
// The per-type tables of the catalog the data files hold, after the core schema.
bool PgSchemaRec(Pg& db, const std::wstring& patterns, std::string* message, std::string* error) {
    std::string patternsText;
    const std::string version = CorpusExtractorVersion(patterns, 0, &patternsText, error);
    if (version.empty()) return false;
    PatternCatalog catalog;
    std::string perr;
    if (!catalog.Load(patternsText, &perr)) {
        *error = "patterns: " + perr;
        return false;
    }
    const std::string note = "layout " + std::to_string(kRecLayout) + "; " + version.substr(version.find("catalog"));
    return EnsureRec(db, catalog, note, message, error);
}

#include "corpus_pg_status.inc"

// After the structure: the per-type tables, the data versions (and with them the freshness flags), the table_status lines.
bool PgSchemaData(Pg& db, const std::wstring& patterns, const CorpusPgSchemaOptions& options, std::string* message, std::string* error) {
    std::string recMessage, verMessage;
    DataVersions versions;
    int64_t lines = 0;
    if (!PgSchemaRec(db, patterns, &recMessage, error) ||
        !BuildDataVersions(patterns, options.decoderVersionForTest, options.assetVersionForTest, options.stringsVersionForTest, &versions,
                           error) ||
        !RegisterVersions(db, versions, options.setDataVersions, &verMessage, error) || !FillTableStatus(db, &lines, error))
        return false;
    *message = recMessage + "\n" + verMessage;
    // file_content.arch_id (core 9) for links made before it: the archive of each link, so a link that goes later still
    // names it. In short statements of 50,000 arch_out ids each (row locks held for well under a second, so a nas-corpus
    // delete meets at most one batch; a lock wait past lock_timeout costs only that batch); a stopped run resumes where
    // it was (only rows still NULL). After the first run only links whose arch_out row is gone stay NULL.
    PgResult r;
    if (!db.Query("SELECT min(arch_out_id), max(arch_out_id) FROM skyrim.file_content WHERE arch_id IS NULL", {}, &r, error)) return false;
    if (r.Rows() && !r.Null(0, 0)) {
        int64_t filled = 0;
        const int64_t hi = r.Int(0, 1);
        for (int64_t lo = r.Int(0, 0); lo <= hi; lo += 50000) {
            PgResult u;
            if (!db.Query("UPDATE skyrim.file_content fc SET arch_id = o.fk_arch FROM public.arch_out o WHERE o.id = fc.arch_out_id AND "
                          "fc.arch_id IS NULL AND fc.arch_out_id >= $1 AND fc.arch_out_id < $2",
                          {Param::Int(lo), Param::Int(lo + 50000)}, &u, error))
                return false;
            filled += u.Affected();
        }
        if (filled) *message += "\n" + std::to_string(filled) + " file_content rows got their archive (arch_id)";
    }
    if (lines) *message += "\n" + std::to_string(lines) + " table_status lines added (state 'unknown')";
    return true;
}
}  // namespace

CorpusPgSchemaResult CorpusPgSchema(const std::string& conninfo, const std::wstring& patterns, const CorpusPgSchemaOptions& options) {
    CorpusPgSchemaResult res;
    auto fail = [&](const std::string& e) {
        res.exitCode = 1;
        res.error = e;
        return res;
    };
    int version = 0;
    const std::string sql = CorpusPgSchemaText(&version);
    if (sql.empty() || version <= 0) return fail("cannot find corpus_pg_schema.sql (in SKQE_DATA, next to the exe, or built in)");
    Pg db;
    std::string error;
    if (!db.Connect(conninfo, &error)) return fail(error);
    // No statement waits long for a lock (a long reader of skyrim.plugin would otherwise queue every other query behind an
    // ALTER): past lock_timeout the step rolls back whole and the sessions holding locks in schema skyrim are named.
    if (options.lockTimeoutMs > 0 && !db.Exec("SET lock_timeout = " + std::to_string(options.lockTimeoutMs), &error)) return fail(error);
    auto failLocked = [&](const std::string& e) {
        if (db.LastState() != "55P03") return fail(e);
        std::string holders;
        std::vector<std::vector<std::string>> rows;
        std::string qerr;
        if (CorpusPgQuery(conninfo,
                          "SELECT a.pid::text, coalesce(a.usename, ''), coalesce(a.application_name, ''), coalesce(a.state, ''), "
                          "coalesce(a.xact_start::text, '-'), string_agg(DISTINCT c.relname || ' ' || l.mode, ', '), "
                          "left(regexp_replace(coalesce(a.query, ''), '\\s+', ' ', 'g'), 120) FROM pg_locks l JOIN pg_class c ON c.oid = "
                          "l.relation JOIN pg_namespace n ON n.oid = c.relnamespace AND n.nspname = 'skyrim' JOIN pg_stat_activity a ON a.pid = "
                          "l.pid WHERE l.granted AND l.pid <> pg_backend_pid() GROUP BY 1, 2, 3, 4, 5, 7 "
                          "ORDER BY 5 LIMIT 20",
                          &rows, &qerr))
            for (const auto& h : rows)
                holders += "\n  pid " + h[0] + " (" + h[1] + (h[2].empty() ? "" : ", " + h[2]) + ", " + h[3] + ", transaction since " + h[4] +
                           ") holds " + h[5] + (h[6].empty() ? "" : ": " + h[6]);
        return fail("a lock in schema skyrim was not granted within " + std::to_string(options.lockTimeoutMs) +
                    " ms (lock_timeout); nothing of the step that waited was kept: " + e +
                    (holders.empty() ? std::string("\n(the session holding it is gone now)") : "\nheld by:" + holders) +
                    "\nEnd those transactions (pg_stat_activity, pg_terminate_backend) or wait for them, then run pg-schema again.");
    };
    PgResult r;
    // Only the owner of schema skyrim and of every table in it (role skyrim) may run it: what it creates (the trigger
    // function and the log it writes, ...) then belongs to the same role as the rest, so nothing it adds can fail for want of
    // a right (a superuser's run would own the new objects and leave the old ones to skyrim).
    if (!db.Query("SELECT pg_get_userbyid(n.nspowner), current_user, (SELECT count(*) FROM pg_class c WHERE c.relnamespace = n.oid AND "
                  "c.relkind IN ('r', 'p', 'v', 'S') AND c.relowner <> n.nspowner), (SELECT string_agg(x.relname || ' (' || x.o || ')', ', ') FROM "
                  "(SELECT c.relname, pg_get_userbyid(c.relowner) AS o FROM pg_class c WHERE c.relnamespace = n.oid AND c.relkind IN ('r', 'p', "
                  "'v', 'S') AND c.relowner <> n.nspowner ORDER BY 1 LIMIT 5) x) FROM pg_namespace n WHERE n.nspname = 'skyrim'",
                  {}, &r, &error))
        return fail(error);
    if (r.Rows()) {
        const std::string owner = r.Text(0, 0), me = r.Text(0, 1);
        if (owner != me)
            return fail("schema skyrim belongs to " + owner + ": run pg-schema as " + owner + " (connected as " + me +
                        "; nothing changed). Everything pg-schema creates must belong to the schema's owner.");
        if (r.Int(0, 2) > 0)
            return fail(std::to_string(r.Int(0, 2)) + " objects in schema skyrim belong to another role than its owner " + owner + " (" +
                        r.Text(0, 3) + "): give them to " + owner + " first (ALTER TABLE ... OWNER TO " + owner + "); nothing changed");
    }
    if (!db.Query("SELECT to_regclass('skyrim.schema_version') IS NOT NULL", {}, &r, &error)) return fail(error);
    if (r.Text(0, 0) == "t") {
        if (!db.Query("SELECT version FROM skyrim.schema_version WHERE component = 'core'", {}, &r, &error)) return fail(error);
        const int have = r.Rows() ? static_cast<int>(r.Int(0, 0)) : 0;
        std::string recMessage;
        if (have == version) {
            if (!PgSchemaData(db, patterns, options, &recMessage, &error)) return failLocked(error);
            res.message = "schema skyrim is up to date (core version " + std::to_string(have) + ")\n" + recMessage;
            return res;
        }
        if (have > version)
            return fail("schema skyrim is core version " + std::to_string(have) + ", newer than this skqe's " +
                        std::to_string(version));
        for (int at = have; at < version; ++at) {
            auto step = kUpgrades.find(at);
            if (step == kUpgrades.end())
                return fail("schema skyrim is core version " + std::to_string(at) + " and this skqe has no upgrade from it to " +
                            std::to_string(version));
            const std::string up = std::string("BEGIN; ") + step->second +
                                   " UPDATE skyrim.schema_version SET version = " + std::to_string(at + 1) +
                                   ", applied_at = now(), note = coalesce(note, '') || '; upgraded to " +
                                   std::to_string(at + 1) + " by skqe' WHERE component = 'core'; COMMIT;";
            if (!db.Exec(up, &error)) {
                std::string ignored;
                db.Exec("ROLLBACK", &ignored);
                return failLocked(error);
            }
        }
        if (!PgSchemaData(db, patterns, options, &recMessage, &error)) return failLocked(error);
        res.message = "upgraded schema skyrim from core version " + std::to_string(have) + " to " + std::to_string(version) + "\n" +
                      recMessage;
        if (have <= 5)
            res.message += "\nnote: the 5 -> 6 step held locks on skyrim.plugin and skyrim.content for its whole run (it reads "
                           "text_use once to fill plugin_strings): every corpus add waited meanwhile. Stop the workers and the "
                           "watcher before it runs.";
        return res;
    }
    // schema.sql indexes with gin_trgm_ops (pg_trgm, in public as nas-corpus keeps it).
    if (!db.Query("SELECT 1 FROM pg_extension WHERE extname = 'pg_trgm'", {}, &r, &error)) return fail(error);
    if (r.Rows() == 0 && !db.Exec("CREATE EXTENSION IF NOT EXISTS pg_trgm WITH SCHEMA public", &error))
        return fail("pg_trgm is not installed and cannot be created by this role (an admin: CREATE EXTENSION pg_trgm WITH "
                    "SCHEMA public): " + error);
    if (!db.Exec("BEGIN", &error)) return fail(error);
    if (!db.Exec(sql, &error)) {
        std::string ignored;
        db.Exec("ROLLBACK", &ignored);
        return fail(error);
    }
    if (!db.Exec("COMMIT", &error)) return fail(error);
    std::string recMessage;
    if (!PgSchemaData(db, patterns, options, &recMessage, &error)) return fail(error);
    res.message = "created schema skyrim (core version " + std::to_string(version) + ")\n" + recMessage;
    return res;
}

namespace {

CorpusAddResult CorpusAddImpl(const CorpusAddOptions& opt) {
    using Clock = std::chrono::steady_clock;
    const auto t0 = Clock::now();
    CorpusAddResult res;
    std::string error;
    Pg db;
    int64_t runId = 0;
    bool inTx = false;
    auto finishRun = [&](const char* status, const std::string& stats, const std::string& note) {
        if (!runId) return;
        std::string ignored;
        if (inTx) {
            db.Exec("ROLLBACK", &ignored);
            inTx = false;
        }
        db.Query("UPDATE skyrim.run SET finished_at = now(), status = $2, stats = $3::jsonb, note = $4 WHERE run_id = $1",
                 {Param::Int(runId), status, stats.empty() ? Param::Null() : Param(stats), note.empty() ? Param::Null() : Param(note)},
                 nullptr, &ignored);
    };
    // Every failure: nothing of this call's unfinished work stays (the transaction is rolled back), exit 1, so the add
    // is tried again later. Failures about reading (the file, memory, the connection) all come here.
    auto fail = [&](const std::string& e) {
        res.exitCode = 1;
        res.error = e;
        if (inTx) {
            std::string ignored;
            db.Exec("ROLLBACK", &ignored);
            inTx = false;
        }
        finishRun("failed", std::string(), e);
        return res;
    };
    auto ms = [&] {
        return static_cast<int64_t>(std::llround(std::chrono::duration<double, std::milli>(Clock::now() - t0).count()));
    };

    // The file: name, and the bytes' SHA-256 and CRC-32.
    const std::wstring path = opt.plugin;
    const std::string fileName = platform::ToUtf8(std::filesystem::path(path).filename().wstring());
    // macOS junk ("._Name.esp": an AppleDouble resource fork, not a plugin): nothing is read or written.
    if (fileName.rfind("._", 0) == 0) {
        Value v = Value::Map();
        res.skipped = "macos_resource_fork";
        v.Set("skipped", Value::Str(res.skipped));
        v.Set("file", Value::Str(PgText(fileName)));
        v.Set("decoded", Value::Bool(false));
        v.Set("ms", Value::Int(ms()));
        WriteJson(v, &res.json);
        return res;
    }
    platform::FileInfo before;
    if (!platform::Stat(platform::LongPath(path, platform::kMaxPath), &before)) return fail("cannot open " + platform::ToUtf8(path));
    std::string sha;
    uint32_t crc = 0;
    int64_t size = 0;
    {
        platform::InputFile in;
        std::string why;
        if (!in.Open(platform::LongPath(path, platform::kMaxPath), &why))
            return fail("cannot open " + platform::ToUtf8(path) + (why.empty() ? "" : " (" + why + ")"));
        platform::Sha256 h;
        std::vector<uint8_t> buf(size_t{1} << 20);
        for (size_t got = 0;;) {
            if (!in.Read(buf.data(), buf.size(), &got)) return fail("cannot read " + platform::ToUtf8(path));
            if (got == 0) break;
            h.Add(buf.data(), got);
            crc = CorpusCrc32(crc, buf.data(), got);
            size += static_cast<int64_t>(got);
        }
        sha = h.Finish();
        if (sha.size() != 32) return fail("cannot hash " + platform::ToUtf8(path));
    }
    // The file must not change while it is read (hash, header, decode, texts): checked again after the decode.
    auto unchanged = [&] {
        platform::FileInfo now;
        return platform::Stat(platform::LongPath(path, platform::kMaxPath), &now) && now.size == before.size &&
               now.writeTime == before.writeTime && static_cast<int64_t>(now.size) == size;
    };

    // The versions: what decides the rows (see CorpusExtractorVersion); skqe's build is information only.
    std::string patternsText;
    const std::string extractorVersion = CorpusExtractorVersion(opt.patterns, opt.decoderVersionForTest, &patternsText, &error);
    if (extractorVersion.empty()) return fail(error);
    const std::string stringsVersion = "strings " + std::to_string(opt.stringsVersionForTest > 0 ? opt.stringsVersionForTest : kCorpusStringsVersion);

    if (!db.Connect(opt.conninfo, &error)) return fail(error);
    PgResult r;
    if (!db.Query("SELECT version FROM skyrim.schema_version WHERE component = 'core'", {}, &r, &error))
        return fail("schema skyrim is not there (run skqe corpus pg-schema first): " + error);
    {
        int want = 0;
        CorpusPgSchemaText(&want);
        if (r.Rows() == 0 || (want > 0 && r.Int(0, 0) != want))
            return fail("schema skyrim is core version " + (r.Rows() ? r.Text(0, 0) : std::string("?")) + ", this skqe writes " +
                        std::to_string(want) + " (skqe corpus pg-schema upgrades it)");
        const std::string recNote = "layout " + std::to_string(kRecLayout) + "; " + extractorVersion.substr(extractorVersion.find("catalog"));
        if (!db.Query("SELECT note FROM skyrim.schema_version WHERE component = 'rec'", {}, &r, &error)) return fail(error);
        if (r.Rows() == 0 || r.Null(0, 0) || r.Text(0, 0) != recNote)
            return fail("schema skyrim's per-type tables are not those of this skqe's catalog (" +
                        (r.Rows() && !r.Null(0, 0) ? r.Text(0, 0) : std::string("none")) + ", this skqe: " + recNote +
                        "): run skqe corpus pg-schema");
        // What the database calls current (pg-schema records it, SCHEMA_UPGRADE.md rule 1): this build writes only that.
        if (!db.Query("SELECT component, version FROM skyrim.data_version WHERE component IN ('decoder', 'strings')", {}, &r, &error))
            return fail(error);
        std::string dbDecoder = "not recorded", dbStrings = "not recorded";
        for (int i = 0; i < r.Rows(); ++i) (r.Text(i, 0) == "decoder" ? dbDecoder : dbStrings) = r.Text(i, 1);
        if (dbDecoder != extractorVersion || dbStrings != stringsVersion)
            return fail("the database's current plugin decoder is " + dbDecoder + " and string file reader " + dbStrings + ", this skqe's are " +
                        extractorVersion + " and " + stringsVersion + " (skqe corpus pg-schema with this build records them)");
    }
    // Inside each write transaction: the database still calls this build's version current. FOR SHARE holds it so until
    // the commit: a pg-schema recording another version waits for this transaction (and a run started before it stops at
    // its next transaction), so no row of an old version is committed as current.
    auto stillCurrent = [&](const char* component, const std::string& version) -> bool {
        PgResult q;
        if (!db.Query("SELECT 1 FROM skyrim.data_version WHERE component = $1 AND version = $2 FOR SHARE", {component, version}, &q, &error))
            return false;
        if (q.Rows() == 0) {
            error = std::string("the database's current ") + (std::string(component) == "decoder" ? "plugin decoder" : "string file reader") +
                    " is no longer " + version + " (pg-schema recorded another while this add ran): nothing of it stored; add it again "
                    "with the build of the recorded version";
            return false;
        }
        return true;
    };
    auto newRun = [&]() -> bool {
        if (runId) return true;
        PgResult rr;
        if (!db.Query("INSERT INTO skyrim.run (command) VALUES ($1) RETURNING run_id",
                      {"skqe corpus add " + PgText(platform::ToUtf8(path))}, &rr, &error))
            return false;
        runId = rr.Int(0, 0);
        return true;
    };
    // A content row by its hash: (id, new).
    auto contentRow = [&](const std::string& hash, int64_t bytes, const char* kind, int64_t* id, bool* fresh) -> bool {
        *fresh = false;
        PgResult q;
        if (!db.Query("SELECT content_id FROM skyrim.content WHERE sha256 = $1", {Param::Bytes(hash)}, &q, &error)) return false;
        if (q.Rows()) {
            *id = q.Int(0, 0);
            return true;
        }
        if (!newRun()) return false;
        if (!db.Query("INSERT INTO skyrim.content (sha256, size_bytes, kind, first_run) VALUES ($1, $2, $3, $4) "
                      "ON CONFLICT (sha256) DO NOTHING RETURNING content_id",
                      {Param::Bytes(hash), Param::Int(bytes), kind, Param::Int(runId)}, &q, &error))
            return false;
        if (q.Rows()) {
            *id = q.Int(0, 0);
            *fresh = true;
            return true;
        }
        if (!db.Query("SELECT content_id FROM skyrim.content WHERE sha256 = $1", {Param::Bytes(hash)}, &q, &error)) return false;
        if (q.Rows() == 0) {
            error = "the content row vanished";
            return false;
        }
        *id = q.Int(0, 0);
        return true;
    };
    // A Data path's path_id (looked up first).
    auto pathId = [&](const std::string& gamePath, int64_t* id) -> bool {
        const PathParts dp = SplitGamePath(gamePath);
        PgResult q;
        const char* find = "SELECT path_id FROM skyrim.path WHERE md5(path) = md5($1) AND path = $1";
        if (!db.Query(find, {dp.path}, &q, &error)) return false;
        if (q.Rows() == 0 &&
            (!db.Query("INSERT INTO skyrim.path (path, key, dir, name, ext) VALUES ($1, $2, $3, $4, $5) ON CONFLICT DO NOTHING",
                       {dp.path, dp.key, dp.dir, dp.name, dp.ext}, nullptr, &error) ||
             !db.Query(find, {dp.path}, &q, &error)))
            return false;
        if (q.Rows() == 0) {
            error = "the path row vanished";
            return false;
        }
        *id = q.Int(0, 0);
        return true;
    };
    // file_content: the file was hashed just now, so a row whose bytes changed under the same arch_out id (an archive
    // replaced under its name) is linked again. Returns "inserted", "updated" or "unchanged".
    auto fileContent = [&](int64_t archOut, int64_t contentId, int64_t dataPath, const std::string& option, int64_t bytes,
                           const Param& mtime, uint32_t fileCrc, std::string* what) -> bool {
        PgResult q;
        if (!db.Query("INSERT INTO skyrim.file_content AS fc (arch_out_id, content_id, data_path_id, option, size_bytes, mtime, crc, arch_id) "
                      "VALUES ($1, $2, $3, $4, $5, $6, $7, (SELECT fk_arch FROM public.arch_out WHERE id = $1)) ON CONFLICT (arch_out_id) DO "
                      "UPDATE SET content_id = EXCLUDED.content_id, "
                      "data_path_id = EXCLUDED.data_path_id, option = EXCLUDED.option, size_bytes = EXCLUDED.size_bytes, "
                      "mtime = EXCLUDED.mtime, crc = EXCLUDED.crc, arch_id = EXCLUDED.arch_id, hashed_at = now() "
                      "WHERE (fc.content_id, fc.data_path_id, fc.option, fc.size_bytes, fc.mtime, fc.crc, fc.arch_id) IS DISTINCT FROM "
                      "(EXCLUDED.content_id, EXCLUDED.data_path_id, EXCLUDED.option, EXCLUDED.size_bytes, EXCLUDED.mtime, EXCLUDED.crc, "
                      "EXCLUDED.arch_id) RETURNING (xmax = 0)",
                      {Param::Int(archOut), Param::Int(contentId), Param::Int(dataPath), option.empty() ? Param::Null() : Param(option),
                       Param::Int(bytes), mtime, Param::Int(static_cast<int32_t>(fileCrc))},
                      &q, &error))
            return false;
        *what = q.Rows() == 0 ? "unchanged" : q.Text(0, 0) == "t" ? "inserted" : "updated";
        return true;
    };

    // 1. The content.
    int64_t contentId = 0;
    bool contentNew = false;
    if (!contentRow(sha, size, "plugin", &contentId, &contentNew)) return fail(error);
    res.contentId = contentId;

    // 2. Its arch_out row, its archive and the archive's language.
    int64_t archOut = 0, archId = 0;
    std::string archLang, archRel, archNote;
    Param archMtime = Param::Null();
    Value crcMismatch;
    const std::string selArch = "SELECT o.id, o.rel_path, o.filename, o.mtime, a.lang, o.crc, o.size, a.id FROM public.arch_out o "
                                "JOIN public.archives a ON a.id = o.fk_arch ";
    if (opt.hasArchOut) {
        if (!db.Query(selArch + "WHERE o.id = $1", {Param::Int(opt.archOutId)}, &r, &error)) return fail(error);
        if (r.Rows() == 0) archNote = "no public.arch_out row " + std::to_string(opt.archOutId);
    } else {
        // The file's path under the share root: <paths.path>/<archives.name>/<rel_path>/<filename>, rel_path maybe empty.
        std::string abs = platform::ToUtf8(std::filesystem::absolute(std::filesystem::path(path)).generic_wstring());
        std::string root = opt.shareRoot;
        std::replace(root.begin(), root.end(), '\\', '/');
        while (!root.empty() && root.back() == '/') root.pop_back();
        if (abs.size() > root.size() + 1 && abs.compare(0, root.size(), root) == 0 && abs[root.size()] == '/') {
            std::vector<std::string> parts;
            std::string rel = abs.substr(root.size() + 1);
            for (size_t a = 0; a <= rel.size();) {
                size_t b = rel.find('/', a);
                if (b == std::string::npos) b = rel.size();
                if (b > a) parts.push_back(rel.substr(a, b - a));
                a = b + 1;
            }
            // Every split: paths.path = parts[0..k), archives.name = parts[k], rel_path = parts(k..n-1).
            std::string ps = "{", as = "{", rs = "{";
            auto arr = [](std::string* s, const std::string& v) {
                if (s->size() > 1) *s += ',';
                *s += '"';
                for (char c : v) {
                    if (c == '"' || c == '\\') *s += '\\';
                    *s += c;
                }
                *s += '"';
            };
            for (size_t k = 1; k + 1 < parts.size(); ++k) {
                std::string p, rp;
                for (size_t i = 0; i < k; ++i) p += (i ? "/" : "") + parts[i];
                for (size_t i = k + 1; i + 1 < parts.size(); ++i) rp += (rp.empty() ? "" : "/") + parts[i];
                arr(&ps, p);
                arr(&as, parts[k]);
                arr(&rs, rp);
            }
            ps += '}';
            as += '}';
            rs += '}';
            if (parts.size() >= 3) {
                if (!db.Query(selArch.substr(0, selArch.find(" FROM ")) +
                                  " FROM unnest($1::text[], $2::text[], $3::text[]) AS s(p, a, r) "
                                  "JOIN public.paths pa ON pa.path = s.p "
                                  "JOIN public.archives a ON a.fk_out_path = pa.id AND a.name = s.a "
                                  "JOIN public.arch_out o ON o.fk_arch = a.id AND o.filename = $4 AND coalesce(o.rel_path, '') = s.r "
                                  "ORDER BY o.id LIMIT 2",
                              {PgText(ps), PgText(as), PgText(rs), PgText(parts.back())}, &r, &error))
                    return fail(error);
                if (r.Rows() > 1) res.warnings.push_back("more than one arch_out row matches " + abs + ": the first (id " + r.Text(0, 0) + ") is used");
            } else {
                r = PgResult();
            }
            if (r.Rows() == 0) archNote = "no public.arch_out row matches " + abs;
        } else {
            r = PgResult();
            archNote = abs + " is not under the share root " + root;
        }
    }
    if (archNote.empty()) {
        archOut = r.Int(0, 0);
        archRel = r.Null(0, 1) ? std::string() : r.Text(0, 1);
        if (!r.Null(0, 3)) archMtime = Param(r.Text(0, 3));
        archLang = r.Null(0, 4) ? std::string() : Lower(r.Text(0, 4));
        archId = r.Int(0, 7);
        if (opt.hasArchOut && Lower(r.Text(0, 2)) != Lower(fileName))
            res.warnings.push_back("arch_out " + std::to_string(archOut) + " is named " + r.Text(0, 2) + ", the file " + fileName);
        // The CRC-32 and size of the bytes against what nas-corpus recorded: a mismatch is said, and the row still
        // records what the bytes are (file_content.crc is this file's CRC-32).
        const bool crcKnown = !r.Null(0, 5);
        const uint32_t archCrc = crcKnown ? static_cast<uint32_t>(r.Int(0, 5)) : 0;
        if ((crcKnown && archCrc != crc) || r.Int(0, 6) != size) {
            crcMismatch = Value::Map();
            crcMismatch.Set("arch_out_crc", crcKnown ? Value::Int(static_cast<int32_t>(archCrc)) : Value());
            crcMismatch.Set("file_crc", Value::Int(static_cast<int32_t>(crc)));
            crcMismatch.Set("arch_out_size", Value::Int(r.Int(0, 6)));
            crcMismatch.Set("file_size", Value::Int(size));
            res.warnings.push_back("the file's CRC-32 or size differs from arch_out " + std::to_string(archOut) + "'s");
        }
    } else {
        res.warnings.push_back(archNote + ": the content and plugin are stored without a file_content row");
    }
    res.archOutId = archOut;
    const std::string option = InstallerFolder(archRel);

    std::string fileContentWhat = "none";
    if (archOut) {
        int64_t dataPath = 0;
        if (!pathId(fileName, &dataPath) || !fileContent(archOut, contentId, dataPath, option, size, archMtime, crc, &fileContentWhat))
            return fail(error);
    }

    // 3. The extractors, and whether this (content, file name) is decoded by the current decoder.
    const int64_t extractorId =
        ExtractorId(db, kExtractor, extractorVersion, "{plugin}",
                    "{plugin_name,plugin,plugin_master,plugin_problem,form,form_ref,ref_field,asset_ref,path,text,text_use}",
                    "skqe corpus add: one plugin decoded by skqe's corpus engine; first used by skqe " +
                        (opt.skqeBuild.empty() ? std::string("(unknown build)") : opt.skqeBuild),
                    &error);
    if (!extractorId) return fail(error);
    const std::string checkSql =
        "SELECT p.plugin_id, p.decoder_version, p.decode_status, p.is_current FROM skyrim.plugin p JOIN skyrim.plugin_name n USING (name_id) "
        "WHERE p.content_id = $1 AND md5(lower(n.name)) = md5(lower($2)) AND lower(n.name) = lower($2)";
    const std::vector<Param> checkParams = {Param::Int(contentId), PgText(fileName)};
    int64_t havePlugin = 0;
    bool current = false;
    std::string status;
    auto check = [&]() -> bool {
        PgResult q;
        if (!db.Query(checkSql, checkParams, &q, &error)) return false;
        havePlugin = q.Rows() ? q.Int(0, 0) : 0;
        current = havePlugin && !q.Null(0, 1) && q.Text(0, 1) == extractorVersion && q.Text(0, 3) == "t";
        status = havePlugin && !q.Null(0, 2) ? q.Text(0, 2) : std::string();
        return true;
    };
    if (!check()) return fail(error);

    const CorpusHeader hdr = CorpusReadHeader(path);
    if (!hdr.exists) return fail("cannot open " + platform::ToUtf8(path) + " (it went away after it was hashed)");

    Value counts = Value::Map();
    Value strings;
    // Names: this plugin's own and its masters' (looked up, inserted when missing), committed on a connection of their
    // own so other calls never wait on this one's transaction for them.
    std::unordered_map<std::string, int64_t> nameIds;
    int64_t namesNew = 0;
    auto internNames = [&]() -> bool {
        if (!nameIds.empty()) return true;
        std::vector<std::string> names{fileName};
        for (const auto& m : hdr.masters) names.push_back(m);
        Pg dict;
        return dict.Connect(opt.conninfo, &error) && InternNames(dict, names, &nameIds, &namesNew, &error);
    };

    // 4. The string files of a localized plugin: each a content of kind 'strings', its entries stored once per content.
    // Found beside this copy (Strings\ loose, its BSA, the interface BSA), in every game language and the archive's.
    const std::wstring dir = platform::LongPath(path.substr(0, path.find_last_of(L"\\/") + 1), platform::kMaxPath - 40);
    const std::string base = fileName.substr(0, fileName.find_last_of('.'));
    struct LangTables {
        std::string language;
        StringTables tables;
    };
    std::vector<std::unique_ptr<LangTables>> langs;
    std::vector<StrContent> found;  // the string files beside this copy
    std::string language = archLang.empty() ? "english" : archLang;  // the decode's (and plain inline text's)
    if (hdr.read && hdr.localized) {
        std::vector<std::string> probe;
        if (!archLang.empty()) probe.push_back(archLang);
        for (const char* l : kGameLanguages)
            if (std::find(probe.begin(), probe.end(), l) == probe.end()) probe.push_back(l);
        for (const auto& l : probe) {
            auto t = std::make_unique<LangTables>();
            t->language = l;
            t->tables.Load(dir, base, l);
            if (t->tables.anyFound()) langs.push_back(std::move(t));
        }
        language.clear();
        for (const std::string& want : {archLang, std::string("english")})
            for (const auto& t : langs)
                if (language.empty() && t->language == want) language = want;
        if (language.empty()) language = langs.empty() ? "english" : langs.front()->language;
        int64_t files = 0, fresh = 0, decodedFiles = 0, refiled = 0;
        int64_t stringsExtractor = 0;
        std::map<int64_t, StrContent> foundBy;  // one per content: its preferred language
        for (const auto& t : langs) {
            for (int c = 0; c < 3; ++c) {
                const StringFile& f = t->tables.file(c);
                if (!f.found) continue;
                ++files;
                platform::Sha256 h;
                h.Add(f.bytes.data(), f.bytes.size());
                const std::string fsha = h.Finish();
                if (fsha.size() != 32) return fail("cannot hash a string file");
                const uint32_t fcrc = CorpusCrc32(0, f.bytes.data(), f.bytes.size());
                int64_t sid = 0;
                bool sfresh = false;
                if (!contentRow(fsha, static_cast<int64_t>(f.bytes.size()), "strings", &sid, &sfresh)) return fail(error);
                fresh += sfresh;
                // A loose file in the plugin's archive: its own file_content row (Data path Strings\<file name>).
                if (!f.inBsa && archId) {
                    const std::filesystem::path fp(f.path);
                    const std::string fname = platform::ToUtf8(fp.filename().wstring());
                    const std::string sdir = platform::ToUtf8(fp.parent_path().filename().wstring());
                    const std::string rel = archRel.empty() ? sdir : archRel + "/" + sdir;
                    PgResult q;
                    if (!db.Query("SELECT id, mtime FROM public.arch_out WHERE fk_arch = $1 AND filename = $2 AND coalesce(rel_path, '') = $3",
                                  {Param::Int(archId), PgText(fname), PgText(rel)}, &q, &error))
                        return fail(error);
                    if (q.Rows()) {
                        int64_t dp = 0;
                        std::string what;
                        if (!pathId(sdir + "\\" + fname, &dp) ||
                            !fileContent(q.Int(0, 0), sid, dp, option, static_cast<int64_t>(f.bytes.size()),
                                         q.Null(0, 1) ? Param::Null() : Param(q.Text(0, 1)), fcrc, &what))
                            return fail(error);
                    }
                }
                if (!internNames()) return fail(error);
                const int64_t selfName = nameIds.at(Lower(PgText(fileName)));
                if (!db.Query("INSERT INTO skyrim.string_table (content_id, name_id, language, kind) SELECT $1, $2, $3, $4 "
                              "WHERE NOT EXISTS (SELECT 1 FROM skyrim.string_table WHERE content_id = $1 AND name_id = $2 AND "
                              "language = $3) ON CONFLICT DO NOTHING",
                              {Param::Int(sid), Param::Int(selfName), t->language, std::string(1, kKindLetter[c])}, nullptr, &error))
                    return fail(error);
                // The language its texts are filed under: the preferred one of every name it is registered under.
                std::string best;
                {
                    PgResult q;
                    if (!db.Query("SELECT DISTINCT language FROM skyrim.string_table WHERE content_id = $1", {Param::Int(sid)}, &q, &error))
                        return fail(error);
                    std::vector<std::string> ls;
                    for (int i = 0; i < q.Rows(); ++i) ls.push_back(q.Text(i, 0));
                    best = PreferredLanguage(ls);
                }
                foundBy[sid] = {sid, best, c};
                // Its entries, once per content and strings version, under the content's lock.
                if (!stringsExtractor) {
                    stringsExtractor = ExtractorId(db, kStringsExtractor, stringsVersion, "{strings}", "{string_entry,text}",
                                                   "skqe corpus add: a localized plugin's string file", &error);
                    if (!stringsExtractor) return fail(error);
                }
                const char* haveEntries = "SELECT 1 FROM skyrim.extraction WHERE content_id = $1 AND extractor_id = $2 AND is_current";
                PgResult q;
                if (!db.Query(haveEntries, {Param::Int(sid), Param::Int(stringsExtractor)}, &q, &error)) return fail(error);
                if (q.Rows()) {
                    // Entries there: filed under another language than the preferred one now (a new name of the same
                    // bytes came) -> filed again, with the text_use rows that point at them.
                    PgResult l;
                    if (!db.Query("SELECT t.language FROM skyrim.string_entry e JOIN skyrim.text t USING (text_id) WHERE "
                                  "e.content_id = $1 LIMIT 1",
                                  {Param::Int(sid)}, &l, &error))
                        return fail(error);
                    if (l.Rows() == 0 || l.Text(0, 0) == best) continue;
                    if (!newRun() || !db.Exec("BEGIN", &error)) return fail(error);
                    inTx = true;
                    PgResult e;
                    if (!stillCurrent("strings", stringsVersion) || !LockContent(db, sid, &error) ||
                        !db.Query("SELECT e.id, e.text_id, t.body, t.language FROM skyrim.string_entry e JOIN skyrim.text t "
                                  "USING (text_id) WHERE e.content_id = $1 ORDER BY e.id",
                                  {Param::Int(sid)}, &e, &error))
                        return fail(error);
                    if (e.Rows() && e.Text(0, 3) != best) {
                        Dict texts;
                        std::vector<std::pair<int64_t, uint32_t>> rows;  // id, local text
                        std::vector<int64_t> olds;
                        for (int i = 0; i < e.Rows(); ++i) {
                            rows.emplace_back(e.Int(i, 0), texts.Add(best + '\t' + e.Text(i, 2)));
                            olds.push_back(e.Int(i, 1));
                        }
                        std::vector<int64_t> textIds;
                        int64_t textsNew = 0;
                        {
                            Pg dict;
                            if (!dict.Connect(opt.conninfo, &error) || !InternTexts(dict, texts, &textIds, &textsNew, &error))
                                return fail(error);
                        }
                        std::string ids = "{", news = "{", oldA = "{", newA = "{";
                        std::set<std::pair<int64_t, int64_t>> pairs;
                        for (size_t i = 0; i < rows.size(); ++i) {
                            ids += (i ? "," : "") + std::to_string(rows[i].first);
                            news += (i ? "," : "") + std::to_string(textIds[rows[i].second]);
                            pairs.insert({olds[i], textIds[rows[i].second]});
                        }
                        bool first = true;
                        for (const auto& [o, n] : pairs) {
                            oldA += (first ? "" : ",") + std::to_string(o);
                            newA += (first ? "" : ",") + std::to_string(n);
                            first = false;
                        }
                        ids += "}";
                        news += "}";
                        oldA += "}";
                        newA += "}";
                        if (!db.Query("UPDATE skyrim.string_entry e SET text_id = m.n FROM unnest($2::bigint[], $3::bigint[]) "
                                      "AS m(id, n) WHERE e.content_id = $1 AND e.id = m.id",
                                      {Param::Int(sid), ids, news}, nullptr, &error) ||
                            !db.Query("UPDATE skyrim.text_use u SET text_id = m.n FROM unnest($2::bigint[], $3::bigint[]) AS m(o, n) "
                                      "WHERE u.plugin_id IN (SELECT plugin_id FROM skyrim.plugin_strings WHERE content_id = $1) "
                                      "AND u.strings_content_id = $1 AND u.text_id = m.o",
                                      {Param::Int(sid), oldA, newA}, nullptr, &error) ||
                            !db.Query("UPDATE skyrim.plugin_strings SET language = $2 WHERE content_id = $1",
                                      {Param::Int(sid), best}, nullptr, &error))
                            return fail(error);
                        ++refiled;
                    }
                    if (!db.Exec("COMMIT", &error)) return fail(error);
                    inTx = false;
                    continue;
                }
                if (!newRun() || !db.Exec("BEGIN", &error)) return fail(error);
                inTx = true;
                if (!stillCurrent("strings", stringsVersion) || !LockContent(db, sid, &error) ||
                    !db.Query(haveEntries, {Param::Int(sid), Param::Int(stringsExtractor)}, &q, &error))
                    return fail(error);
                if (q.Rows() == 0) {
                    Dict texts;
                    std::vector<std::pair<uint32_t, uint32_t>> rows;  // id, local text
                    std::vector<std::pair<uint32_t, const std::string*>> sorted;
                    for (const auto& [id, text] : t->tables.table(c)) sorted.emplace_back(id, &text);
                    std::sort(sorted.begin(), sorted.end());
                    for (const auto& [id, text] : sorted) rows.emplace_back(id, texts.Add(best + '\t' + PgText(*text)));
                    std::vector<int64_t> textIds;
                    int64_t textsNew = 0;
                    {
                        Pg dict;
                        if (!dict.Connect(opt.conninfo, &error) || !InternTexts(dict, texts, &textIds, &textsNew, &error))
                            return fail(error);
                    }
                    CopyRows e;
                    for (const auto& [id, n] : rows) e.Int(sid).Int(id).Int(textIds[n]).End();
                    std::string message = f.damage;
                    if (!f.conflicts.empty())
                        message += (message.empty() ? "" : "; ") + std::to_string(f.conflicts.size()) +
                                   " IDs with two different texts (left out)";
                    // Read again (a new string reader version, or marked stale): its entries and the extraction rows of other
                    // versions are replaced, so string_entry holds one version's rows.
                    if (!db.Query("DELETE FROM skyrim.string_entry WHERE content_id = $1", {Param::Int(sid)}, nullptr, &error) ||
                        !db.Query("DELETE FROM skyrim.extraction x USING skyrim.extractor e WHERE x.content_id = $1 AND e.extractor_id = "
                                  "x.extractor_id AND e.name = $2 AND x.extractor_id <> $3",
                                  {Param::Int(sid), kStringsExtractor, Param::Int(stringsExtractor)}, nullptr, &error) ||
                        (e.rows() && !db.Copy("COPY skyrim.string_entry (content_id, id, text_id) FROM STDIN", e.data(), &error)) ||
                        !db.Query("INSERT INTO skyrim.extraction (content_id, extractor_id, run_id, status, message, is_current) VALUES "
                                  "($1, $2, $3, $4, $5, true) ON CONFLICT (content_id, extractor_id) DO UPDATE SET run_id = EXCLUDED.run_id, "
                                  "status = EXCLUDED.status, message = EXCLUDED.message, at = now(), is_current = true",
                                  {Param::Int(sid), Param::Int(stringsExtractor), Param::Int(runId), message.empty() ? "ok" : "partial",
                                   message.empty() ? Param::Null() : Param(PgText(message))},
                                  nullptr, &error))
                        return fail(error);
                    ++decodedFiles;
                }
                if (!db.Exec("COMMIT", &error)) return fail(error);
                inTx = false;
            }
        }
        for (const auto& [sid, sc] : foundBy) found.push_back(sc);
        strings = Value::Map();
        strings.Set("files", Value::Int(files));
        if (refiled) strings.Set("refiled", Value::Int(refiled));
        strings.Set("new_contents", Value::Int(fresh));
        strings.Set("decoded", Value::Int(decodedFiles));
    }

    // The catalog: needed to decode, and to read a localized plugin's string IDs.
    std::unique_ptr<PatternCatalog> catalog;
    auto loadCatalog = [&]() -> bool {
        if (catalog) return true;
        catalog = std::make_unique<PatternCatalog>();
        std::string perr;
        if (!catalog->Load(patternsText, &perr)) {
            error = "patterns: " + perr;
            return false;
        }
        return true;
    };
    // A plugin's localized fields: inline texts (plain plugin) into `inlineUses`, string IDs (localized) into `lfields`.
    Dict fields;
    Dict textDict;  // inline texts: language '\t' body
    std::vector<TextUse> inlineUses;
    std::vector<LField> lfields;
    auto readTexts = [&](const Plugin& plugin, const std::function<int64_t(uint32_t)>& keyOf) {
        const LocalizedFieldReader reader(*catalog);
        std::vector<LocalizedFieldText> lf;
        std::string edid;
        const auto& recs = plugin.records();
        for (size_t i = 1; i < recs.size(); ++i) {
            if (!reader.Handles(recs[i].type)) continue;
            const int64_t key = keyOf(static_cast<uint32_t>(i));
            if (key < 0) continue;
            reader.Read(plugin, recs[i], &lf, &edid);
            for (const LocalizedFieldText& t : lf) {
                const uint32_t field = fields.Add(FieldKey(t.type, t.sig));
                if (t.lstring) lfields.push_back({key, field, t.index, t.id, StringsClassIndex(t.cls)});
                else if (!t.text.empty())
                    inlineUses.push_back({textDict.Add(language + '\t' + PgText(t.text)), 0, key, field, t.index, 0, 0});
            }
        }
    };
    std::map<std::string, int64_t> unresolved;
    // Links string files to a plugin's fields: text_use rows for the files in `emit`, read among `all`.
    auto stringUses = [&](const std::vector<StrContent>& all, const std::set<int64_t>& emit, std::vector<TextUse>* out) -> bool {
        std::vector<int64_t> ids;
        for (const auto& c : all) ids.push_back(c.contentId);
        std::unordered_map<int64_t, std::unordered_map<uint32_t, int64_t>> entries;
        if (!LoadEntries(db, ids, &entries, &error)) return false;
        unresolved.clear();
        StringUses(lfields, all, emit, entries, out, &unresolved);
        return true;
    };
    auto linkedTo = [&](int64_t pid, std::vector<StrContent>* out) -> bool {
        PgResult q;
        if (!db.Query("SELECT content_id, language, kind FROM skyrim.plugin_strings WHERE plugin_id = $1 ORDER BY content_id",
                      {Param::Int(pid)}, &q, &error))
            return false;
        for (int i = 0; i < q.Rows(); ++i) out->push_back({q.Int(i, 0), q.Text(i, 1), KindOfLetter(q.Text(i, 2))});
        return true;
    };
    auto recordLinks = [&](int64_t pid, const std::vector<StrContent>& list, const std::set<int64_t>& which) -> bool {
        CopyRows ps;
        for (const auto& c : list)
            if (which.count(c.contentId)) ps.Int(pid).Int(c.contentId).Text(c.language).Text(std::string(1, kKindLetter[c.kind])).End();
        return ps.rows() == 0 || db.Copy("COPY skyrim.plugin_strings (plugin_id, content_id, language, kind) FROM STDIN", ps.data(), &error);
    };
    auto finishStrings = [&](int64_t linked) {
        if (strings.IsNull()) return;
        strings.Set("linked", Value::Int(linked));
        int64_t u = 0;
        for (const auto& [l, n] : unresolved) u += n;
        strings.Set("unresolved", Value::Int(u));
    };

    auto output = [&](bool decoded) {
        res.decoded = decoded;
        Value v = Value::Map();
        v.Set("content_id", Value::Int(contentId));
        v.Set("plugin_id", res.pluginId ? Value::Int(res.pluginId) : Value());
        v.Set("arch_out_id", archOut ? Value::Int(archOut) : Value());
        v.Set("decoded", Value::Bool(decoded));
        v.Set("content_new", Value::Bool(contentNew));
        v.Set("file_content", Value::Str(fileContentWhat));
        if (!crcMismatch.IsNull()) v.Set("crc_mismatch", crcMismatch);
        if (!status.empty()) v.Set("decode_status", Value::Str(status));
        v.Set("counts", counts);
        if (!strings.IsNull()) v.Set("strings", strings);
        v.Set("extractor", Value::Str(extractorVersion));
        if (!opt.skqeBuild.empty()) v.Set("skqe", Value::Str(PgText(opt.skqeBuild)));
        if (!archNote.empty()) v.Set("note", Value::Str(PgText(archNote)));
        v.Set("ms", Value::Int(ms()));
        v.Set("peak_mb", Value::Int(static_cast<int64_t>(std::llround(PeakMb()))));
        WriteJson(v, &res.json);
        res.decodeStatus = status;
    };

    // An "already there" plugin: only string files found beside this copy that it does not use yet are linked.
    auto linkOnly = [&]() -> bool {
        res.pluginId = havePlugin;
        if (found.empty() || status == "unreadable") return true;
        std::vector<StrContent> linked;
        if (!linkedTo(havePlugin, &linked)) return false;
        std::set<int64_t> have, emit;
        for (const auto& c : linked) have.insert(c.contentId);
        std::vector<StrContent> all = linked;
        for (const auto& c : found)
            if (!have.count(c.contentId) && emit.insert(c.contentId).second) all.push_back(c);
        if (emit.empty()) {
            finishStrings(0);
            return true;
        }
        // The plugin's string IDs; its keys from its stored forms (stored FormID -> form_key, as decoded).
        if (!loadCatalog()) return false;
        std::string perr;
        auto plugin = Plugin::Open(path, *catalog, &perr, "none-no-such-language");
        if (!plugin || !unchanged()) {
            error = "cannot read " + platform::ToUtf8(path) + " again (" + (perr.empty() ? "it changed" : perr) + ")";
            return false;
        }
        std::unordered_map<uint32_t, int64_t> keyOfStored;
        {
            PgResult q;
            if (!db.Query("SELECT DISTINCT stored_formid, form_key FROM skyrim.form WHERE plugin_id = $1", {Param::Int(havePlugin)}, &q, &error))
                return false;
            for (int i = 0; i < q.Rows(); ++i) keyOfStored[static_cast<uint32_t>(q.Int(i, 0))] = q.Int(i, 1);
        }
        const auto& recs = plugin->records();
        readTexts(*plugin, [&](uint32_t i) {
            auto it = keyOfStored.find(recs[i].formId);
            return it == keyOfStored.end() ? int64_t{-1} : it->second;
        });
        std::vector<int64_t> fieldIds;
        int64_t fieldsNew = 0;
        {
            Pg dict;
            if (!dict.Connect(opt.conninfo, &error) || !InternFields(dict, fields, &fieldIds, &fieldsNew, &error)) return false;
        }
        if (!newRun() || !db.Exec("BEGIN", &error)) return false;
        inTx = true;
        if (!LockContent(db, contentId, &error) || !check() || !stillCurrent("decoder", extractorVersion)) return false;
        if (!current || havePlugin != res.pluginId) {
            error = "the plugin was decoded again meanwhile; add it again";
            return false;
        }
        linked.clear();
        if (!linkedTo(havePlugin, &linked)) return false;  // another call may have linked some meanwhile
        for (const auto& c : linked) emit.erase(c.contentId);
        std::vector<TextUse> uses;
        int64_t sent = 0;
        if (emit.empty()) {  // all linked meanwhile
            if (!db.Exec("COMMIT", &error)) return false;
            inTx = false;
            finishStrings(0);
            return true;
        }
        if (!stringUses(all, emit, &uses) || !SendTextUses(db, havePlugin, uses, {}, fieldIds, &sent, &error) ||
            !recordLinks(havePlugin, all, emit))
            return false;
        if (!db.Exec("COMMIT", &error)) return false;
        inTx = false;
        counts.Set("text_use", Value::Int(sent));
        counts.Set("ref_field_new", Value::Int(fieldsNew));
        finishStrings(static_cast<int64_t>(emit.size()));
        return true;
    };

    if (current) {
        if (!linkOnly()) return fail(error);
        output(false);
        finishRun("ok", res.json, "already there; string files linked");  // a run row only when something was written
        return res;
    }

    // 5. Decode, under the content's lock, in one transaction.
    if (!internNames()) return fail(error);
    const int64_t selfName = nameIds.at(Lower(PgText(fileName)));
    if (selfName >= (int64_t{1} << 31) / 2) return fail("plugin_name ids ran past what a form_key holds");
    if (!newRun() || !db.Exec("BEGIN", &error)) return fail(error);
    inTx = true;
    if (!LockContent(db, contentId, &error)) return fail(error);
    if (opt.afterLockForTest) opt.afterLockForTest();
    if (!check() || !stillCurrent("decoder", extractorVersion)) return fail(error);
    if (current) {  // another call did it while this one waited for the lock
        if (!db.Exec("COMMIT", &error)) return fail(error);
        inTx = false;
        if (!linkOnly()) return fail(error);
        output(false);
        finishRun("ok", res.json, "already there (decoded by another call meanwhile)");
        return res;
    }
    // Decoded by another version: only this (content, name)'s rows go; the string files it used are linked again.
    std::vector<StrContent> carried;
    if (havePlugin) {
        if (!linkedTo(havePlugin, &carried)) return fail(error);
        // Its per-type rows: from the tables it recorded; a plugin of a build that did not record them (rec_tables
        // NULL) but may have per-type rows (any decoder version past 1) is looked for in every t_ table.
        {
            PgResult q;
            if (!db.Query("SELECT rec_tables, decoder_version FROM skyrim.plugin WHERE plugin_id = $1", {Param::Int(havePlugin)}, &q, &error))
                return fail(error);
            std::vector<std::string> tables;
            if (q.Rows() && !q.Null(0, 0)) {
                std::string a = q.Text(0, 0);  // {t_a,t_b}
                std::string cur;
                for (char ch : a.substr(1, a.size() >= 2 ? a.size() - 2 : 0)) {
                    if (ch == ',') {
                        tables.push_back(cur);
                        cur.clear();
                    } else if (ch != '"') {
                        cur += ch;
                    }
                }
                if (!cur.empty()) tables.push_back(cur);
            } else if (q.Rows() && !q.Null(0, 1) && q.Text(0, 1).rfind("decoder 1;", 0) != 0) {
                PgResult all;
                if (!db.Query("SELECT c.relname FROM pg_class c JOIN pg_namespace n ON n.oid = c.relnamespace AND n.nspname = 'skyrim' "
                              "WHERE c.relname LIKE 't\\_%' AND c.relkind IN ('r', 'p') AND NOT c.relispartition",
                              {}, &all, &error))
                    return fail(error);
                for (int i = 0; i < all.Rows(); ++i) tables.push_back(all.Text(i, 0));
            }
            for (const auto& t : tables) {
                if (t.empty() || t.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") != std::string::npos) continue;
                if (!db.Query("DELETE FROM skyrim." + RecQ(t) + " WHERE plugin_id = $1", {Param::Int(havePlugin)}, nullptr, &error))
                    return fail(error);
            }
        }
        for (const char* t : {"form", "form_ref", "asset_ref", "text_use", "stat_mnam", "vmad_scripts"})
            if (!db.Query(std::string("DELETE FROM skyrim.") + t + " WHERE plugin_id = $1", {Param::Int(havePlugin)}, nullptr, &error))
                return fail(error);
        if (!db.Query("DELETE FROM skyrim.plugin WHERE plugin_id = $1", {Param::Int(havePlugin)}, nullptr, &error)) return fail(error);
    }

    if (!loadCatalog()) return fail(error);
    Schema schema;
    CorpusSchema(*catalog, &schema);
    // The plugin's id now, so its per-type rows are written as COPY text while it decodes.
    int64_t pid = 0;
    if (!db.Query("SELECT nextval(pg_get_serial_sequence('skyrim.plugin', 'plugin_id'))", {}, &r, &error)) return fail(error);
    pid = r.Int(0, 0);
    RecWriter rec(schema);
    rec.pluginId = pid;
    if (opt.spillBytesForTest) rec.spillBytes = opt.spillBytesForTest;
    Collector col;
    col.fields = &fields;
    col.rec = &rec;
    std::vector<Problem> problems;
    CorpusDecodeResult dec;
    std::unique_ptr<Plugin> plugin;  // its records and header facts, for the texts
    if (hdr.read) {
        CorpusDecodeInput in;
        in.path = path;
        in.ownerNo = static_cast<int>(selfName);
        for (const auto& m : hdr.masters) in.masterOwnerNos.push_back(static_cast<int>(nameIds.at(Lower(PgText(m)))));
        in.language = language;
        dec = DecodeCorpusPlugin(in, *catalog, schema, &col);
    } else {
        dec.error = "not a plugin (its TES4 header does not read)";
    }
    if (dec.transient) return fail("cannot decode " + platform::ToUtf8(path) + " now: " + dec.error + " (nothing stored; try again)");
    if (dec.error.empty()) {
        std::string perr;
        plugin = Plugin::Open(path, *catalog, &perr, "none-no-such-language");  // string IDs stay IDs
        if (!plugin) return fail("cannot read " + platform::ToUtf8(path) + " again: " + perr + " (nothing stored; try again)");
    }
    if (!unchanged()) return fail(platform::ToUtf8(path) + " changed while it was read (nothing stored; try again)");
    const bool unreadable = !dec.error.empty();
    if (unreadable) {
        problems.insert(problems.begin(), {"unreadable", dec.error, -1});
        col = Collector();
        col.fields = &fields;
    }

    // Per-record facts: duplicates (copy_no), inflate failures, fields kept raw, bytes past the last record.
    std::unordered_map<int64_t, int> copies;
    std::vector<int> copyNo(col.forms.size(), 0);
    for (size_t i = 0; i < col.forms.size(); ++i) {
        const int n = copies[col.forms[i].key]++;
        copyNo[i] = n;
        if (n == 1) problems.push_back({"duplicate_formid", "more than one record of this FormID", col.forms[i].key});
    }
    for (uint32_t i : col.inflateFailed) problems.push_back({"record_inflate_failed", "a compressed record does not inflate", col.KeyOf(i)});
    for (const auto& [k, v] : col.raws)
        problems.push_back({k.first, k.second + ": " + std::to_string(v.first) + (v.first == 1 ? " occurrence" : " occurrences"), v.second});
    if (!unreadable)
        for (const auto& [where, n] : rec.mismatches)
            problems.push_back({"field_value_mismatch", where + ": " + std::to_string(n) + " values its column's type cannot hold (stored NULL)", -1});
    if (plugin && plugin->trailingOffset() < plugin->size())
        problems.push_back({"trailing_bytes", std::to_string(plugin->size() - plugin->trailingOffset()) + " bytes after the last record", -1});
    // A finding is damage unless it only says the catalog lacks a pattern or a column's type lacks room.
    bool damaged = false;
    for (const auto& p : problems)
        if (p.code != "field_unknown" && p.code != "unreadable" && p.code != "field_value_mismatch") damaged = true;
    status = unreadable ? "unreadable" : damaged ? "damaged" : "ok";

    // Texts: the player-visible localized fields (dump-strings' list): inline in a plain plugin, by string ID in a
    // localized one, whose texts come from the string files found beside it now and those its earlier version used.
    if (plugin) readTexts(*plugin, [&](uint32_t i) { return col.KeyOf(i); });
    std::vector<StrContent> allStrings = carried;
    std::set<int64_t> emitStrings;
    for (const auto& c : carried) emitStrings.insert(c.contentId);
    for (const auto& c : found)
        if (emitStrings.insert(c.contentId).second) allStrings.push_back(c);
    std::vector<TextUse> stringUseRows;
    if (plugin && plugin->localized() && !stringUses(allStrings, emitStrings, &stringUseRows)) return fail(error);

    // The dictionaries, committed on a connection of their own.
    std::vector<int64_t> fieldIds, pathIds, textIds;
    int64_t fieldsNew = 0, pathsNew = 0, textsNew = 0;
    {
        Pg dict;
        if (!dict.Connect(opt.conninfo, &error) || !InternFields(dict, fields, &fieldIds, &fieldsNew, &error) ||
            !InternPaths(dict, col.paths.keys, &pathIds, &pathsNew, &error) ||
            !InternTexts(dict, textDict, &textIds, &textsNew, &error))
            return fail(error);
    }

    // The plugin row.
    {
        const PluginHeader* info = plugin ? &plugin->info() : nullptr;
        std::vector<Param> p = {
            Param::Int(contentId),
            Param::Int(selfName),
            profile::IsBethesdaPlugin(fileName) ? "true" : "false",
            hdr.read ? Param(RealText(hdr.hedrVersion)) : Param::Null(),
            hdr.hasFormVersion ? FitInt(hdr.formVersion, 32767) : Param::Null(),
            hdr.read ? Param::Int(hdr.flags) : Param::Null(),
            hdr.read ? Param(hdr.master ? "true" : "false") : Param::Null(),
            hdr.read ? Param(hdr.light ? "true" : "false") : Param::Null(),
            hdr.read ? Param(hdr.localized ? "true" : "false") : Param::Null(),
            hdr.read ? FitInt(hdr.numRecords, 2147483647) : Param::Null(),
            hdr.read ? Param::Int(hdr.nextObjectId) : Param::Null(),
            hdr.read ? Param(PgText(hdr.author)) : Param::Null(),
            hdr.read ? Param(PgText(hdr.description)) : Param::Null(),
            info && info->intv ? FitInt(*info->intv, 2147483647) : Param::Null(),
            info && info->incc ? FitInt(*info->incc, 2147483647) : Param::Null(),
            info ? Param::Int(info->overrideCount) : Param::Null(),
            status,
            extractorVersion,
            Param::Int(pid),
            unreadable ? std::string("{}") : rec.WrittenArray(),
        };
        if (!db.Query("INSERT INTO skyrim.plugin (content_id, name_id, is_reference, hedr_version, form_version, header_flags, "
                      "is_master, is_light, is_localized, record_count, next_object_id, author, description, intv, incc, "
                      "onam_count, decode_status, decoder_version, plugin_id, rec_tables, is_current) OVERRIDING SYSTEM VALUE VALUES ($1, $2, "
                      "$3, $4, $5, $6, $7, $8, $9, $10, $11, $12, $13, $14, $15, $16, $17, $18, $19, $20::text[], true) RETURNING plugin_id",
                      p, &r, &error))
            return fail(error);
        res.pluginId = r.Int(0, 0);
    }

    // Bulk rows.
    auto send = [&](const char* table, const std::string& copySql, const CopyRows& rows) {
        counts.Set(table, Value::Int(rows.rows()));
        return rows.rows() == 0 || db.Copy(copySql, rows.data(), &error);
    };
    {
        CopyRows m;
        for (size_t k = 0; k < hdr.masters.size(); ++k) {
            m.Int(pid).Int(static_cast<int64_t>(k)).Int(nameIds.at(Lower(PgText(hdr.masters[k]))));
            if (plugin && k < plugin->info().masterSizes.size() && plugin->info().masterSizes[k] <= static_cast<uint64_t>(INT64_MAX))
                m.Int(static_cast<int64_t>(plugin->info().masterSizes[k]));
            else
                m.Null();
            m.End();
        }
        if (!send("plugin_master", "COPY skyrim.plugin_master (plugin_id, idx, name_id, size_bytes) FROM STDIN", m)) return fail(error);
    }
    {
        CopyRows pr;
        for (const auto& p : problems) {
            pr.Int(pid).Text(p.code).Text(p.detail);
            if (p.formKey >= 0) pr.Int(p.formKey);
            else pr.Null();
            pr.End();
        }
        if (!send("plugin_problem", "COPY skyrim.plugin_problem (plugin_id, code, detail, form_key) FROM STDIN", pr)) return fail(error);
    }
    {
        CopyRows f;
        for (size_t i = 0; i < col.forms.size(); ++i) {
            const CorpusDecodedForm& d = col.forms[i];
            f.Int(pid).Int(d.key).Int(copyNo[i]).Int(d.storedId).Text(platform::ToUtf8(platform::From1252(std::string(d.type, 4))))
                .Int(d.flags);
            if (d.formVersion <= 32767) f.Int(d.formVersion);
            else f.Null();
            if (d.edid.empty()) f.Null();
            else f.Text(d.edid);
            if (d.parent >= 0) f.Int(d.parent);
            else f.Null();
            f.Bool((d.key >> 24) == selfName).End();
        }
        if (!send("form", "COPY skyrim.form (plugin_id, form_key, copy_no, stored_formid, type, flags, form_version, edid, "
                          "parent_key, is_new) FROM STDIN", f))
            return fail(error);
        col.forms.clear();
        col.forms.shrink_to_fit();
    }
    {
        CopyRows fr;
        for (const RefRow& x : col.refs) {
            const int64_t key = col.KeyOf(x.index);
            if (key < 0) continue;
            fr.Int(pid).Int(key).Int(x.refKey).Int(fieldIds[x.field]).End();
        }
        col.refs.clear();
        col.refs.shrink_to_fit();
        if (!send("form_ref", "COPY skyrim.form_ref (plugin_id, form_key, ref_key, field_id) FROM STDIN", fr)) return fail(error);
    }
    {
        CopyRows ar;
        for (const AssetRow& x : col.assets) {
            const int64_t key = col.KeyOf(x.index);
            if (key < 0) continue;
            ar.Int(pid).Int(key).Int(pathIds[x.path]).Int(fieldIds[x.field]).End();
        }
        if (!send("asset_ref", "COPY skyrim.asset_ref (plugin_id, form_key, path_id, field_id) FROM STDIN", ar)) return fail(error);
    }
    {
        // stat_mnam / vmad_scripts: one plain name per row (build-db schema 20's t_stat_mnam / t_vmad_scripts).
        CopyRows mn, vs;
        for (const NameRow& x : col.names) {
            const int64_t key = col.KeyOf(x.index);
            if (key < 0) continue;
            const int copy = x.index < col.copyOfIndex.size() ? col.copyOfIndex[x.index] : 0;
            CopyRows& o = x.mnam ? mn : vs;
            o.Int(pid).Int(key).Int(copy);
            if (!x.mnam) o.Text(col.sources.keys[x.source]);
            o.Int(x.idx).Text(x.raw).Int(pathIds[x.path]).End();
        }
        if (!send("stat_mnam", "COPY skyrim.stat_mnam (plugin_id, form_key, copy_no, idx, mnam, path_id) FROM STDIN", mn) ||
            !send("vmad_scripts", "COPY skyrim.vmad_scripts (plugin_id, form_key, copy_no, source, idx, name, path_id) FROM STDIN", vs))
            return fail(error);
    }
    {
        std::vector<TextUse> uses = inlineUses;
        uses.insert(uses.end(), stringUseRows.begin(), stringUseRows.end());
        int64_t sent = 0;
        if (!SendTextUses(db, pid, uses, textIds, fieldIds, &sent, &error)) return fail(error);
        if (plugin && plugin->localized() && !recordLinks(pid, allStrings, emitStrings)) return fail(error);
        counts.Set("text_use", Value::Int(sent));
    }
    // skqe's per-type tables (skyrim.t_<type>...) and the overflow / raw subrecords.
    {
        int64_t rows = 0, tables = 0;
        if (!unreadable && !rec.Send(db, &rows, &tables, &error)) return fail("cannot store the per-type rows: " + error);
        counts.Set("t_rows", Value::Int(rows));
        counts.Set("t_tables", Value::Int(tables));
    }
    counts.Set("plugin_name_new", Value::Int(namesNew));
    counts.Set("ref_field_new", Value::Int(fieldsNew));
    counts.Set("path_new", Value::Int(pathsNew));
    counts.Set("text_new", Value::Int(textsNew));
    if (opt.beforeCommitForTest) opt.beforeCommitForTest();
    if (!db.Exec("COMMIT", &error)) return fail(error);
    inTx = false;
    finishStrings(static_cast<int64_t>(emitStrings.size()));
    output(true);
    finishRun("ok", res.json, std::string());
    return res;
}

}  // namespace

CorpusAddResult CorpusAdd(const CorpusAddOptions& opt) {
    // Out of memory, say, anywhere: the add fails (exit 1) and stores nothing unfinished (the connections close, so
    // an open transaction rolls back), so it is tried again.
    try {
        return CorpusAddImpl(opt);
    } catch (const std::exception& e) {
        CorpusAddResult r;
        r.exitCode = 1;
        r.error = std::string("failed: ") + e.what() + " (nothing stored; try again)";
        return r;
    } catch (...) {
        CorpusAddResult r;
        r.exitCode = 1;
        r.error = "failed: unexpected error (nothing stored; try again)";
        return r;
    }
}

}  // namespace skqe
