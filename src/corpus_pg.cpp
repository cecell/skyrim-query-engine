// skqe corpus add / pg-schema with libpq (SKQE_PG). See src/corpus_pg.h and DESIGN.md "Loading: one command per
// plugin".
//
// One call, one plugin file:
//   1. hash it (SHA-256); skyrim.content (kind 'plugin') ON CONFLICT (sha256) DO NOTHING;
//   2. its public.arch_out row (--arch-out, or its path under the share root) -> skyrim.file_content (upsert);
//   3. unless skyrim.extraction holds (content, this skqe) and skyrim.plugin holds (content, this file name): under
//      pg_advisory_xact_lock(content_id), decode it with build-db's corpus engine (src/corpus_decode.h) and write the
//      plugin, its masters, problems, string tables, forms, references, asset paths, texts and the extraction row in
//      one transaction (bulk rows with COPY).
// Shared dictionaries (plugin_name, path, ref_field, text) are interned in short transactions of their own (a second
// connection while the first holds the lock), each in a fixed order, so parallel calls neither wait on each other's
// long transaction nor deadlock. A dictionary row whose writer then fails stays: it is only a name.
#include "corpus_pg.h"

#include <libpq-fe.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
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
        const char* keys[] = {"dbname", "application_name", nullptr};
        const char* vals[] = {conninfo.c_str(), "skqe corpus add", nullptr};
        c_ = PQconnectdbParams(keys, vals, 1);  // expand_dbname: conninfo may be "key=value ..." or a URI
        if (!c_ || PQstatus(c_) != CONNECTION_OK) {
            *error = "cannot connect to PostgreSQL: " + Message();
            return false;
        }
        PQsetNoticeProcessor(c_, IgnoreNotice, nullptr);
        return true;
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
        std::string m = raw ? PQresultErrorMessage(raw) : Message();
        while (!m.empty() && (m.back() == '\n' || m.back() == ' ')) m.pop_back();
        std::string shown = sql.size() > 200 ? sql.substr(0, 200) + "..." : sql;
        *error = m + " (in: " + shown + ")";
        return false;
    }
    PGconn* c_ = nullptr;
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

std::string Hex(const std::string& bytes) {
    static const char* d = "0123456789abcdef";
    std::string out;
    for (unsigned char c : bytes) {
        out += d[c >> 4];
        out += d[c & 15];
    }
    return out;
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

struct Dict {  // values -> local numbers, in first-seen order
    std::vector<std::string> keys;
    std::unordered_map<std::string, uint32_t> no;
    uint32_t Add(const std::string& k) {
        auto [it, fresh] = no.emplace(k, static_cast<uint32_t>(keys.size()));
        if (fresh) keys.push_back(k);
        return it->second;
    }
};

struct RefRow {
    uint32_t index;
    int64_t refKey;
    uint32_t field;  // local ref_field number
};
struct AssetRow {
    uint32_t index;
    uint32_t path, field;
};
struct Problem {
    std::string code, detail;
    int64_t formKey = -1;
};

// The sink: keeps what the decoder hands over, compactly (rows are sent after the dictionaries are interned).
class Collector : public CorpusDecodeSink {
public:
    std::vector<CorpusDecodedForm> forms;
    std::vector<int64_t> keyOfIndex;  // record index -> key (-1 = none)
    std::vector<RefRow> refs;
    std::vector<AssetRow> assets;
    Dict fields;  // "TYPE\tTYPE.path"
    Dict paths;   // asset paths
    std::map<std::pair<std::string, std::string>, std::pair<int64_t, int64_t>> raws;  // (code, TYPE.SIG) -> count, first key
    std::vector<uint32_t> inflateFailed;

    uint32_t Field(const std::string& type, const std::string& path) { return fields.Add(type + '\t' + type + '.' + path); }

    void Form(const CorpusDecodedForm& f) override {
        if (keyOfIndex.size() <= f.index) keyOfIndex.resize(f.index + 1, -1);
        keyOfIndex[f.index] = f.key;
        forms.push_back(f);
    }
    void Ref(uint32_t index, int64_t refKey, const std::string& type, const std::string& path) override {
        refs.push_back({index, refKey, Field(type, path)});
    }
    void Asset(uint32_t index, const std::string& type, const std::string& field, const std::string& path) override {
        assets.push_back({index, paths.Add(path), Field(type, field)});
    }
    void Raw(int64_t formKey, const std::string& type, const std::string& sig, const std::string& reason) override {
        auto& e = raws[{reason == "no pattern" ? "field_unknown" : "field_not_decoded", type + "." + sig}];
        if (e.first++ == 0) e.second = formKey;
    }
    void InflateFailed(uint32_t index) override { inflateFailed.push_back(index); }
    void String(int, uint32_t, const std::string&) override {}  // string tables are read per language below
    int64_t KeyOf(uint32_t index) const { return index < keyOfIndex.size() ? keyOfIndex[index] : -1; }
};

// A localized plugin's string tables in one language, as skqe finds them (Strings\ beside it, its BSA, the
// interface BSA).
struct LangTables {
    std::string language;
    StringTables tables;
};

const char kKindLetter[3] = {'S', 'D', 'I'};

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

// Interns rows through a temporary table: COPY them in, INSERT the missing ones in key order (so two writers lock
// in the same order), read back every id. `cols`: the temp table's columns after n; `insert`: the INSERT .. SELECT
// from t; `select`: n, id.
bool Intern(Pg& db, const std::string& tempDdl, const std::string& copySql, const CopyRows& rows,
            const std::vector<std::string>& inserts, const std::string& select, std::vector<int64_t>* ids, int64_t* inserted,
            std::string* error) {
    if (rows.rows() == 0) return true;
    PgResult r;
    if (!db.Exec(tempDdl, error) || !db.Copy(copySql, rows.data(), error)) return false;
    for (const auto& insert : inserts)  // the last one's rows are counted
        if (!db.Query(insert, {}, &r, error)) return false;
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

// Plugin names -> name_id (case-insensitive, first spelling kept).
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
                {"INSERT INTO skyrim.plugin_name (name) SELECT name FROM skqe_in_name ORDER BY lower(name) ON CONFLICT DO NOTHING"},
                "SELECT i.n, p.name_id FROM skqe_in_name i JOIN skyrim.plugin_name p ON lower(p.name) = lower(i.name)", &got,
                inserted, error))
        return false;
    for (size_t i = 0; i < order.size(); ++i) (*ids)[order[i]] = got[i];
    return true;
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
            if (strcmp(o->keyword, "password") == 0 && o->val && *o->val) hasPassword = true;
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

CorpusPgSchemaResult CorpusPgSchema(const std::string& conninfo) {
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
    PgResult r;
    if (!db.Query("SELECT to_regclass('skyrim.schema_version') IS NOT NULL", {}, &r, &error)) return fail(error);
    if (r.Text(0, 0) == "t") {
        if (!db.Query("SELECT version FROM skyrim.schema_version WHERE component = 'core'", {}, &r, &error)) return fail(error);
        const int have = r.Rows() ? static_cast<int>(r.Int(0, 0)) : 0;
        if (have == version) {
            res.message = "schema skyrim is up to date (core version " + std::to_string(have) + ")";
            return res;
        }
        if (have > version)
            return fail("schema skyrim is core version " + std::to_string(have) + ", newer than this skqe's " +
                        std::to_string(version));
        // Upgrades: kUpgrades[v] takes core version v to v + 1, each in its own transaction with its schema_version
        // row, so a database ends where a fresh schema.sql of `version` would.
        static const std::map<int, const char*> kUpgrades = {
            {3, "ALTER TABLE skyrim.file_content ADD COLUMN IF NOT EXISTS crc integer;"},
        };
        int at = have;
        while (at < version) {
            auto step = kUpgrades.find(at);
            if (step == kUpgrades.end())
                return fail("schema skyrim is core version " + std::to_string(at) + " and this skqe has no upgrade from it to " +
                            std::to_string(version));
            const std::string sql = std::string("BEGIN; ") + step->second +
                                    " UPDATE skyrim.schema_version SET version = " + std::to_string(at + 1) +
                                    ", applied_at = now(), note = coalesce(note, '') || '; upgraded to " +
                                    std::to_string(at + 1) + " by skqe' WHERE component = 'core'; COMMIT;";
            if (!db.Exec(sql, &error)) {
                std::string ignored;
                db.Exec("ROLLBACK", &ignored);
                return fail(error);
            }
            ++at;
        }
        res.message = "upgraded schema skyrim from core version " + std::to_string(have) + " to " + std::to_string(version);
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
    res.message = "created schema skyrim (core version " + std::to_string(version) + ")";
    return res;
}

CorpusAddResult CorpusAdd(const CorpusAddOptions& opt) {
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
        db.Query("UPDATE skyrim.run SET finished_at = now(), status = $2, stats = $3::jsonb, note = $4 WHERE run_id = $1",
                 {Param::Int(runId), status, stats.empty() ? Param::Null() : Param(stats), note.empty() ? Param::Null() : Param(note)},
                 nullptr, &ignored);
    };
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

    // The file: name, bytes' hash.
    const std::wstring path = opt.plugin;
    const std::string fileName = platform::ToUtf8(std::filesystem::path(path).filename().wstring());
    // macOS junk ("._Name.esp": a resource fork AppleDouble file, not a plugin): nothing is read or written.
    if (fileName.rfind("._", 0) == 0) {
        Value v = Value::Map();
        res.skipped = "macos_resource_fork";
        v.Set("skipped", Value::Str(res.skipped));
        v.Set("file", Value::Str(PgText(fileName)));
        v.Set("decoded", Value::Bool(false));
        v.Set("ms", Value::Int(static_cast<int64_t>(
                        std::llround(std::chrono::duration<double, std::milli>(Clock::now() - t0).count()))));
        WriteJson(v, &res.json);
        return res;
    }
    std::string sha;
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
            size += static_cast<int64_t>(got);
        }
        sha = h.Finish();
        if (sha.size() != 32) return fail("cannot hash " + platform::ToUtf8(path));
    }

    if (!db.Connect(opt.conninfo, &error)) return fail(error);
    PgResult r;
    if (!db.Query("SELECT version FROM skyrim.schema_version WHERE component = 'core'", {}, &r, &error))
        return fail("schema skyrim is not there (run skqe corpus pg-schema first): " + error);
    {
        int want = 0;
        CorpusPgSchemaText(&want);
        if (r.Rows() == 0 || (want > 0 && r.Int(0, 0) != want))
            return fail("schema skyrim is core version " + (r.Rows() ? r.Text(0, 0) : std::string("?")) + ", this skqe writes " +
                        std::to_string(want) + " (skqe corpus pg-schema)");
    }
    auto newRun = [&]() -> bool {
        if (runId) return true;
        PgResult rr;
        if (!db.Query("INSERT INTO skyrim.run (command) VALUES ($1) RETURNING run_id",
                      {"skqe corpus add " + platform::ToUtf8(path)}, &rr, &error))
            return false;
        runId = rr.Int(0, 0);
        return true;
    };

    // 1. The content.
    int64_t contentId = 0;
    bool contentNew = false;
    if (!db.Query("SELECT content_id FROM skyrim.content WHERE sha256 = $1", {Param::Bytes(sha)}, &r, &error)) return fail(error);
    if (r.Rows()) {
        contentId = r.Int(0, 0);
    } else {
        if (!newRun()) return fail(error);
        if (!db.Query("INSERT INTO skyrim.content (sha256, size_bytes, kind, first_run) VALUES ($1, $2, 'plugin', $3) "
                      "ON CONFLICT (sha256) DO NOTHING RETURNING content_id",
                      {Param::Bytes(sha), Param::Int(size), Param::Int(runId)}, &r, &error))
            return fail(error);
        if (r.Rows()) {
            contentId = r.Int(0, 0);
            contentNew = true;
        } else if (!db.Query("SELECT content_id FROM skyrim.content WHERE sha256 = $1", {Param::Bytes(sha)}, &r, &error) ||
                   r.Rows() == 0) {
            return fail(error.empty() ? "the content row vanished" : error);
        } else {
            contentId = r.Int(0, 0);
        }
    }
    res.contentId = contentId;

    // 2. Its arch_out row, and the archive's language.
    int64_t archOut = 0;
    std::string archLang, archRel, archNote;
    Param archMtime = Param::Null(), archCrc = Param::Null();
    const std::string selArch = "SELECT o.id, o.rel_path, o.filename, o.mtime, a.lang, o.crc FROM public.arch_out o "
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
                                  "ORDER BY o.id LIMIT 1",
                              {ps, as, rs, parts.back()}, &r, &error))
                    return fail(error);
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
        if (!r.Null(0, 5)) archCrc = Param(r.Text(0, 5));
        if (opt.hasArchOut && Lower(r.Text(0, 2)) != Lower(fileName))
            res.warnings.push_back("arch_out " + std::to_string(archOut) + " is named " + r.Text(0, 2) + ", the file " + fileName);
    } else {
        res.warnings.push_back(archNote + ": the content and plugin are stored without a file_content row");
    }
    res.archOutId = archOut;

    std::string fileContent = "none";
    if (archOut) {
        const PathParts dp = SplitGamePath(fileName);
        int64_t pathId = 0;
        if (!db.Query("SELECT path_id FROM skyrim.path WHERE path = $1", {dp.path}, &r, &error)) return fail(error);
        if (r.Rows() == 0 &&
            !db.Query("INSERT INTO skyrim.path (path, key, dir, name, ext) VALUES ($1, $2, $3, $4, $5) ON CONFLICT (path) DO NOTHING",
                      {dp.path, dp.key, dp.dir, dp.name, dp.ext}, nullptr, &error))
            return fail(error);
        if (!db.Query("SELECT path_id FROM skyrim.path WHERE path = $1", {dp.path}, &r, &error) || r.Rows() == 0)
            return fail(error.empty() ? "the path row vanished" : error);
        pathId = r.Int(0, 0);
        const std::string option = InstallerFolder(archRel);
        // The file was hashed just now, so a row whose crc or size no longer matches arch_out (nas-corpus keeps an
        // arch_out id when an archive is replaced under its name) is linked again to what the bytes are now.
        if (!db.Query("INSERT INTO skyrim.file_content AS fc (arch_out_id, content_id, data_path_id, option, size_bytes, mtime, crc) "
                      "VALUES ($1, $2, $3, $4, $5, $6, $7) ON CONFLICT (arch_out_id) DO UPDATE SET content_id = EXCLUDED.content_id, "
                      "data_path_id = EXCLUDED.data_path_id, option = EXCLUDED.option, size_bytes = EXCLUDED.size_bytes, "
                      "mtime = EXCLUDED.mtime, crc = EXCLUDED.crc, hashed_at = now() "
                      "WHERE (fc.content_id, fc.data_path_id, fc.option, fc.size_bytes, fc.mtime, fc.crc) IS DISTINCT FROM "
                      "(EXCLUDED.content_id, EXCLUDED.data_path_id, EXCLUDED.option, EXCLUDED.size_bytes, EXCLUDED.mtime, EXCLUDED.crc) "
                      "RETURNING (xmax = 0)",
                      {Param::Int(archOut), Param::Int(contentId), Param::Int(pathId), option.empty() ? Param::Null() : Param(option),
                       Param::Int(size), archMtime, archCrc},
                      &r, &error))
            return fail(error);
        fileContent = r.Rows() == 0 ? "unchanged" : r.Text(0, 0) == "t" ? "inserted" : "updated";
    }

    // 3. The extractor (what decides the decoded rows: the decoder's version and the data files), and whether this
    // content and name are decoded by it. Which skqe build first used a version is kept in its description.
    int64_t extractorId = 0;
    std::string patternsText;
    const std::string extractorVersion = CorpusExtractorVersion(opt.patterns, opt.decoderVersionForTest, &patternsText, &error);
    if (extractorVersion.empty()) return fail(error);
    const char* findExtractor = "SELECT extractor_id FROM skyrim.extractor WHERE name = $1 AND version = $2";
    if (!db.Query(findExtractor, {kExtractor, extractorVersion}, &r, &error)) return fail(error);
    if (r.Rows() == 0) {
        if (!db.Query("INSERT INTO skyrim.extractor (name, version, applies_to, writes, description) VALUES ($1, $2, "
                      "'{plugin}', '{plugin_name,plugin,plugin_master,plugin_problem,plugin_string,form,form_ref,ref_field,"
                      "asset_ref,path,text,text_use}', 'skqe corpus add: one plugin decoded by skqe''s corpus engine; first "
                      "used by skqe ' || $3) ON CONFLICT (name, version) DO NOTHING",
                      {kExtractor, extractorVersion, opt.skqeBuild.empty() ? std::string("(unknown build)") : opt.skqeBuild},
                      nullptr, &error) ||
            !db.Query(findExtractor, {kExtractor, extractorVersion}, &r, &error) || r.Rows() == 0)
            return fail(error.empty() ? "the extractor row vanished" : error);
    }
    extractorId = r.Int(0, 0);
    const std::string checkSql =
        "SELECT (SELECT status FROM skyrim.extraction WHERE content_id = $1 AND extractor_id = $2), "
        "(SELECT p.plugin_id FROM skyrim.plugin p JOIN skyrim.plugin_name n USING (name_id) WHERE p.content_id = $1 "
        "AND lower(n.name) = lower($3)), (SELECT p.decode_status FROM skyrim.plugin p JOIN skyrim.plugin_name n USING (name_id) "
        "WHERE p.content_id = $1 AND lower(n.name) = lower($3))";
    const std::vector<Param> checkParams = {Param::Int(contentId), Param::Int(extractorId), PgText(fileName)};
    if (!db.Query(checkSql, checkParams, &r, &error)) return fail(error);
    bool haveExtraction = !r.Null(0, 0), havePlugin = !r.Null(0, 1);

    Value counts = Value::Map();
    std::string status;
    auto output = [&](bool decoded) {
        res.decoded = decoded;
        Value v = Value::Map();
        v.Set("content_id", Value::Int(contentId));
        v.Set("plugin_id", res.pluginId ? Value::Int(res.pluginId) : Value());
        v.Set("arch_out_id", archOut ? Value::Int(archOut) : Value());
        v.Set("decoded", Value::Bool(decoded));
        v.Set("content_new", Value::Bool(contentNew));
        v.Set("file_content", Value::Str(fileContent));
        if (!status.empty()) v.Set("decode_status", Value::Str(status));
        v.Set("counts", counts);
        v.Set("extractor", Value::Str(extractorVersion));
        if (!opt.skqeBuild.empty()) v.Set("skqe", Value::Str(opt.skqeBuild));
        if (!archNote.empty()) v.Set("note", Value::Str(archNote));
        const double ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
        v.Set("ms", Value::Int(static_cast<int64_t>(std::llround(ms))));
        v.Set("peak_mb", Value::Int(static_cast<int64_t>(std::llround(PeakMb()))));
        WriteJson(v, &res.json);
        res.decodeStatus = status;
    };
    if (haveExtraction && havePlugin) {
        res.pluginId = r.Int(0, 1);
        status = r.Null(0, 2) ? "" : r.Text(0, 2);
        finishRun("ok", std::string(), "already there");
        output(false);
        return res;
    }

    // 4. Decode, under the content's lock, in one transaction.
    if (!newRun()) return fail(error);
    if (!db.Exec("BEGIN", &error)) return fail(error);
    inTx = true;
    if (!db.Query("SELECT pg_advisory_xact_lock($1)", {Param::Int(contentId)}, nullptr, &error)) return fail(error);
    if (opt.afterLockForTest) opt.afterLockForTest();
    if (!db.Query(checkSql, checkParams, &r, &error)) return fail(error);
    haveExtraction = !r.Null(0, 0);
    havePlugin = !r.Null(0, 1);
    if (haveExtraction && havePlugin) {  // another call did it while this one waited for the lock
        res.pluginId = r.Int(0, 1);
        status = r.Null(0, 2) ? "" : r.Text(0, 2);
        if (!db.Exec("COMMIT", &error)) return fail(error);
        inTx = false;
        finishRun("ok", std::string(), "already there (decoded by another call meanwhile)");
        output(false);
        return res;
    }
    if (!haveExtraction) {
        // Not decoded by this skqe: whatever an older one wrote for this content goes, every file name of it (each is
        // decoded again when its own file is added).
        if (!db.Query("SELECT array_agg(plugin_id)::text FROM skyrim.plugin WHERE content_id = $1", {Param::Int(contentId)}, &r,
                      &error))
            return fail(error);
        if (!r.Null(0, 0)) {
            const std::string ids = r.Text(0, 0);
            for (const char* t : {"form", "form_ref", "asset_ref", "text_use"})
                if (!db.Query(std::string("DELETE FROM skyrim.") + t + " WHERE plugin_id = ANY($1::bigint[])", {ids}, nullptr, &error))
                    return fail(error);
            if (!db.Query("DELETE FROM skyrim.plugin WHERE content_id = $1", {Param::Int(contentId)}, nullptr, &error))
                return fail(error);
        }
    }

    // The catalog (read with the extractor version above) and the decoder.
    PatternCatalog catalog;
    {
        std::string perr;
        if (!catalog.Load(patternsText, &perr)) return fail("patterns: " + perr);
    }
    Schema schema;
    CorpusSchema(catalog, &schema);

    const CorpusHeader hdr = CorpusReadHeader(path);
    // Names: this plugin's own and its masters'.
    std::unordered_map<std::string, int64_t> nameIds;
    int64_t namesNew = 0;
    {
        std::vector<std::string> names{fileName};
        for (const auto& m : hdr.masters) names.push_back(m);
        // A second connection, so the names are committed now and other calls never wait on this transaction for them.
        Pg dict;
        if (!dict.Connect(opt.conninfo, &error) || !InternNames(dict, names, &nameIds, &namesNew, &error)) return fail(error);
    }
    const int64_t selfName = nameIds.at(Lower(PgText(fileName)));
    if (selfName >= (int64_t{1} << 31) / 2) return fail("plugin_name ids ran past what a form_key holds");

    // The language: the archive's when it names one, else english; a localized plugin reads every language whose
    // tables it has, and the archive's language, english, then the first found decides the decode's.
    const std::wstring dir = platform::LongPath(path.substr(0, path.find_last_of(L"\\/") + 1), platform::kMaxPath - 40);
    const std::string base = fileName.substr(0, fileName.find_last_of('.'));
    std::string language = archLang.empty() ? "english" : archLang;
    std::vector<LangTables> langs;
    Collector col;
    std::vector<Problem> problems;
    CorpusDecodeResult dec;
    std::unique_ptr<Plugin> plugin;  // its records and header facts, for the texts
    if (hdr.read && hdr.localized) {
        std::vector<std::string> probe;
        if (!archLang.empty()) probe.push_back(archLang);
        for (const char* l : kGameLanguages)
            if (std::find(probe.begin(), probe.end(), l) == probe.end()) probe.push_back(l);
        for (const auto& l : probe) {
            LangTables t;
            t.language = l;
            t.tables.Load(dir, base, l);
            if (!t.tables.anyFound()) continue;
            for (int c = 0; c < 3; ++c) {
                const StringFile& f = t.tables.file(c);
                if (!f.damage.empty())
                    problems.push_back({"strings_damaged", l + " " + StringsExt(c) + ": " + f.damage, -1});
                if (!f.conflicts.empty())
                    problems.push_back({"strings_conflict", l + " " + StringsExt(c) + ": " + std::to_string(f.conflicts.size()) +
                                                                " IDs with two different texts", -1});
            }
            langs.push_back(std::move(t));
        }
        language.clear();
        for (const char* want : {archLang.c_str(), "english"})
            for (const auto& t : langs)
                if (language.empty() && t.language == want) language = want;
        if (language.empty()) language = langs.empty() ? "english" : langs.front().language;
        if (langs.empty()) problems.push_back({"strings_missing", "localized, but no string tables beside it or in its BSAs", -1});
    }

    // The decoder needs a number for every master; nameIds has them.
    if (hdr.read) {
        CorpusDecodeInput in;
        in.path = path;
        in.ownerNo = static_cast<int>(selfName);
        for (const auto& m : hdr.masters) in.masterOwnerNos.push_back(static_cast<int>(nameIds.at(Lower(PgText(m)))));
        in.language = language;
        dec = DecodeCorpusPlugin(in, catalog, schema, &col);
    } else {
        dec.error = hdr.exists ? "not a plugin (its TES4 header does not read)" : "cannot open the file";
    }
    if (dec.error.empty()) {
        std::string perr;
        plugin = Plugin::Open(path, catalog, &perr, "none-no-such-language");  // string IDs stay IDs
        if (!plugin) dec.error = perr;
    }
    const bool unreadable = !dec.error.empty();
    if (unreadable) {
        problems.insert(problems.begin(), {"unreadable", dec.error, -1});
        col = Collector();
        langs.clear();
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
    if (plugin && plugin->trailingOffset() < plugin->size())
        problems.push_back({"trailing_bytes", std::to_string(plugin->size() - plugin->trailingOffset()) + " bytes after the last record", -1});
    // A finding is damage unless it only says the catalog lacks a pattern or string tables are missing (missing
    // string IDs, strings_unresolved, are found below and are not damage either).
    bool damaged = false;
    for (const auto& p : problems)
        if (p.code != "field_unknown" && p.code != "strings_missing" && p.code != "unreadable") damaged = true;
    status = unreadable ? "unreadable" : damaged ? "damaged" : "ok";

    // Texts: the player-visible localized fields (dump-strings' list): inline in a plain plugin, from each language's
    // tables in a localized one.
    struct TextUse {
        uint32_t text;  // local
        int64_t formKey;
        uint32_t field;
        int idx;
        char from;  // 0 inline
    };
    Dict textDict;  // language '\t' body
    std::vector<TextUse> uses;
    std::map<std::string, int64_t> unresolved;  // language -> fields whose ID no table holds
    if (plugin) {
        const LocalizedFieldReader reader(catalog);
        std::vector<LocalizedFieldText> found;
        std::string edid;
        const auto& recs = plugin->records();
        for (size_t i = 1; i < recs.size(); ++i) {
            if (!reader.Handles(recs[i].type)) continue;
            const int64_t key = col.KeyOf(static_cast<uint32_t>(i));
            if (key < 0) continue;
            reader.Read(*plugin, recs[i], &found, &edid);
            for (const LocalizedFieldText& lf : found) {
                const uint32_t field = col.Field(lf.type, lf.sig);
                if (!lf.lstring) {
                    if (lf.text.empty()) continue;
                    uses.push_back({textDict.Add(language + '\t' + PgText(lf.text)), key, field, lf.index, 0});
                    continue;
                }
                for (const LangTables& t : langs) {
                    const int own = StringsClassIndex(lf.cls);
                    const std::string* text = own >= 0 ? t.tables.FindOwn(lf.id, lf.cls) : nullptr;
                    int kind = own;
                    for (int c = 0; !text && c < 3; ++c) {
                        auto it = t.tables.table(c).find(lf.id);
                        if (it != t.tables.table(c).end()) {
                            text = &it->second;
                            kind = c;
                        }
                    }
                    if (!text) {
                        ++unresolved[t.language];
                        continue;
                    }
                    if (text->empty()) continue;
                    uses.push_back({textDict.Add(t.language + '\t' + PgText(*text)), key, field, lf.index, kKindLetter[kind]});
                }
            }
        }
    }
    for (const auto& [l, n] : unresolved)
        problems.push_back({"strings_unresolved", l + ": " + std::to_string(n) + " localized fields name a string ID no table holds", -1});

    // The dictionaries, committed on a connection of their own.
    std::vector<int64_t> fieldIds, pathIds, textIds;
    int64_t fieldsNew = 0, pathsNew = 0, textsNew = 0;
    {
        Pg dict;
        if (!dict.Connect(opt.conninfo, &error)) return fail(error);
        CopyRows fr, pr, tr;
        for (size_t i = 0; i < col.fields.keys.size(); ++i) {
            const std::string& k = col.fields.keys[i];
            const size_t tab = k.find('\t');
            fr.Int(static_cast<int64_t>(i)).Text(k.substr(0, tab)).Text(k.substr(tab + 1)).End();
        }
        for (size_t i = 0; i < col.paths.keys.size(); ++i) {
            const PathParts p = SplitGamePath(col.paths.keys[i]);
            pr.Int(static_cast<int64_t>(i)).Text(p.path).Text(p.key).Text(p.dir).Text(p.name).Text(p.ext).End();
        }
        for (size_t i = 0; i < textDict.keys.size(); ++i) {
            const std::string& k = textDict.keys[i];
            const size_t tab = k.find('\t');
            tr.Int(static_cast<int64_t>(i)).Text(k.substr(0, tab)).Text(k.substr(tab + 1)).End();
        }
        if (!Intern(dict, "CREATE TEMP TABLE IF NOT EXISTS skqe_in_field(n integer, type text, path text); TRUNCATE skqe_in_field;",
                    "COPY skqe_in_field FROM STDIN", fr,
                    {"INSERT INTO skyrim.ref_field (type, path) SELECT DISTINCT type, path FROM skqe_in_field ORDER BY type, path "
                     "ON CONFLICT (type, path) DO NOTHING"},
                    "SELECT i.n, f.field_id FROM skqe_in_field i JOIN skyrim.ref_field f ON f.type = i.type AND f.path = i.path",
                    &fieldIds, &fieldsNew, &error) ||
            !Intern(dict,
                    "CREATE TEMP TABLE IF NOT EXISTS skqe_in_path(n integer, path text, key text, dir text, name text, ext text); "
                    "TRUNCATE skqe_in_path;",
                    "COPY skqe_in_path FROM STDIN", pr,
                    {"INSERT INTO skyrim.path (path, key, dir, name, ext) SELECT DISTINCT ON (path) path, key, dir, name, ext "
                     "FROM skqe_in_path ORDER BY path ON CONFLICT (path) DO NOTHING"},
                    "SELECT i.n, p.path_id FROM skqe_in_path i JOIN skyrim.path p ON p.path = i.path", &pathIds, &pathsNew, &error) ||
            !Intern(dict,
                    "CREATE TEMP TABLE IF NOT EXISTS skqe_in_text(n integer, language text, body text); TRUNCATE skqe_in_text;",
                    "COPY skqe_in_text FROM STDIN", tr,
                    // A language skyrim.text_language lacks is added with the 'simple' configuration.
                    {"INSERT INTO skyrim.text_language (language) SELECT DISTINCT language FROM skqe_in_text ORDER BY language "
                     "ON CONFLICT DO NOTHING",
                     "INSERT INTO skyrim.text (language, ts_config, body, body_md5) "
                     "SELECT DISTINCT ON (i.language, md5(i.body)) i.language, l.ts_config, i.body, md5(i.body)::uuid "
                     "FROM skqe_in_text i JOIN skyrim.text_language l USING (language) "
                     "ORDER BY i.language, md5(i.body) ON CONFLICT (language, body_md5) DO NOTHING"},
                    "SELECT i.n, t.text_id FROM skqe_in_text i JOIN skyrim.text t ON t.language = i.language "
                    "AND t.body_md5 = md5(i.body)::uuid",
                    &textIds, &textsNew, &error))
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
        };
        if (!db.Query("INSERT INTO skyrim.plugin (content_id, name_id, is_reference, hedr_version, form_version, header_flags, "
                      "is_master, is_light, is_localized, record_count, next_object_id, author, description, intv, incc, "
                      "onam_count, decode_status) VALUES ($1, $2, $3, $4, $5, $6, $7, $8, $9, $10, $11, $12, $13, $14, $15, $16, $17) "
                      "RETURNING plugin_id",
                      p, &r, &error))
            return fail(error);
        res.pluginId = r.Int(0, 0);
    }
    const int64_t pid = res.pluginId;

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
        CopyRows s;
        for (const auto& t : langs)
            for (int c = 0; c < 3; ++c) {
                std::vector<std::pair<uint32_t, const std::string*>> sorted;
                for (const auto& [id, text] : t.tables.table(c)) sorted.emplace_back(id, &text);
                std::sort(sorted.begin(), sorted.end());
                for (const auto& [id, text] : sorted)
                    s.Int(pid).Text(t.language).Text(std::string(1, kKindLetter[c])).Int(id).Text(*text).End();
            }
        if (!send("plugin_string", "COPY skyrim.plugin_string (plugin_id, language, kind, id, text) FROM STDIN", s)) return fail(error);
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
        CopyRows tu;
        for (const TextUse& u : uses) {
            tu.Int(textIds[u.text]).Int(pid).Int(u.formKey).Int(fieldIds[u.field]).Int(u.idx);
            if (u.from) tu.Text(std::string(1, u.from));
            else tu.Null();
            tu.End();
        }
        if (!send("text_use", "COPY skyrim.text_use (text_id, plugin_id, form_key, field_id, idx, from_strings) FROM STDIN", tu))
            return fail(error);
    }
    // Phase 2 (skqe's per-type tables, skyrim.t_<type>...) goes here: the same Collector would keep its FieldRow rows.
    counts.Set("plugin_name_new", Value::Int(namesNew));
    counts.Set("ref_field_new", Value::Int(fieldsNew));
    counts.Set("path_new", Value::Int(pathsNew));
    counts.Set("text_new", Value::Int(textsNew));

    // The extraction row: written by the call that decoded the content for this skqe (a second file name of the same
    // bytes leaves it as it is).
    if (!haveExtraction) {
        std::string message;
        for (const auto& p : problems) {
            if (message.size() > 400) break;
            message += (message.empty() ? "" : "; ") + p.code + ": " + p.detail;
        }
        if (!db.Query("INSERT INTO skyrim.extraction (content_id, extractor_id, run_id, status, message) VALUES ($1, $2, $3, $4, $5) "
                      "ON CONFLICT (content_id, extractor_id) DO UPDATE SET run_id = EXCLUDED.run_id, status = EXCLUDED.status, "
                      "message = EXCLUDED.message, at = now()",
                      {Param::Int(contentId), Param::Int(extractorId), Param::Int(runId),
                       unreadable ? "unreadable" : damaged ? "partial" : "ok", message.empty() ? Param::Null() : Param(PgText(message))},
                      nullptr, &error))
            return fail(error);
    }
    if (!db.Exec("COMMIT", &error)) return fail(error);
    inTx = false;
    output(true);
    finishRun("ok", res.json, std::string());
    return res;
}

}  // namespace skqe
