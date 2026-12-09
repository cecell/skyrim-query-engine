// libpq helpers for skqe corpus add-files (src/corpus_assets_pg.cpp): a connection, results, parameters and COPY rows.
// The same small classes as corpus add's (src/corpus_pg.cpp, where they are file-local); kept apart so the two
// branches merge without touching each other's code. Merge them into one header once both are on main.
// Built only with SKQE_PG (libpq).
#pragma once

#include <libpq-fe.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "pattern_value.h"

namespace skqe {
namespace pgc {

class Result {
public:
    explicit Result(PGresult* r = nullptr) : r_(r) {}
    ~Result() {
        if (r_) PQclear(r_);
    }
    Result(Result&& o) noexcept : r_(o.r_) { o.r_ = nullptr; }
    Result& operator=(Result&& o) noexcept {
        if (this != &o) {
            if (r_) PQclear(r_);
            r_ = o.r_;
            o.r_ = nullptr;
        }
        return *this;
    }
    Result(const Result&) = delete;
    Result& operator=(const Result&) = delete;
    int Rows() const { return r_ ? PQntuples(r_) : 0; }
    bool Null(int row, int col) const { return PQgetisnull(r_, row, col) != 0; }
    std::string Text(int row, int col) const { return PQgetvalue(r_, row, col); }
    int64_t Int(int row, int col) const { return strtoll(PQgetvalue(r_, row, col), nullptr, 10); }
    // A bytea column in text output ("\x..." hex) as its bytes.
    std::string Bytes(int row, int col) const {
        const char* v = PQgetvalue(r_, row, col);
        std::string out;
        if (v[0] != '\\' || v[1] != 'x') return out;
        auto nib = [](char h) { return h <= '9' ? h - '0' : (h | 0x20) - 'a' + 10; };
        for (const char* p = v + 2; p[0] && p[1]; p += 2) out.push_back(static_cast<char>(nib(p[0]) << 4 | nib(p[1])));
        return out;
    }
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

inline void IgnoreNotice(void*, const char*) {}

inline std::string Trimmed(std::string m) {
    while (!m.empty() && (m.back() == '\n' || m.back() == ' ')) m.pop_back();
    return m;
}

class Conn {
public:
    Conn() = default;
    Conn(const Conn&) = delete;
    Conn& operator=(const Conn&) = delete;
    ~Conn() {
        if (c_) PQfinish(c_);
    }
    bool Connect(const std::string& conninfo, const char* applicationName, std::string* error) {
        // expand_dbname: conninfo may be "key=value ..." or a URI; client_encoding after it wins (skqe sends UTF-8).
        const char* keys[] = {"dbname", "application_name", "client_encoding", nullptr};
        const char* vals[] = {conninfo.c_str(), applicationName, "UTF8", nullptr};
        c_ = PQconnectdbParams(keys, vals, 1);
        if (!c_ || PQstatus(c_) != CONNECTION_OK) {
            *error = "cannot connect to PostgreSQL: " + Message();
            return false;
        }
        PQsetNoticeProcessor(c_, IgnoreNotice, nullptr);
        return Exec("SET idle_in_transaction_session_timeout = 0; SET statement_timeout = 0", error);
    }
    std::string Message() const { return Trimmed(c_ ? PQerrorMessage(c_) : "out of memory"); }
    bool Exec(const std::string& sql, std::string* error) {
        Result r(PQexec(c_, sql.c_str()));
        return Ok(r, sql, error);
    }
    bool Query(const std::string& sql, const std::vector<Param>& params, Result* out, std::string* error) {
        std::vector<const char*> values;
        std::vector<int> lengths, formats;
        for (const Param& p : params) {
            values.push_back(p.null ? nullptr : p.value.c_str());
            lengths.push_back(static_cast<int>(p.value.size()));
            formats.push_back(p.binary ? 1 : 0);
        }
        Result r(PQexecParams(c_, sql.c_str(), static_cast<int>(params.size()), nullptr, values.data(), lengths.data(),
                              formats.data(), 0));
        if (!Ok(r, sql, error)) return false;
        if (out) *out = std::move(r);
        return true;
    }
    // COPY ... FROM STDIN with rows in text format.
    bool Copy(const std::string& copySql, const std::string& data, std::string* error) {
        Result r(PQexec(c_, copySql.c_str()));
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
                const char* st = PQresultErrorField(res, PG_DIAG_SQLSTATE);
                state_ = st ? st : "";
            }
            PQclear(res);
        }
        if (!ok || !resultOk) {
            if (msg.empty()) msg = Message();
            *error = Trimmed(msg) + " (" + copySql + ")";
            return false;
        }
        return true;
    }
    bool Broken() const { return !c_ || PQstatus(c_) != CONNECTION_OK; }
    // The SQLSTATE of the last failed statement ('' when it gave none, e.g. a lost connection).
    const std::string& LastState() const { return state_; }

private:
    bool Ok(Result& r, const std::string& sql, std::string* error) {
        PGresult* raw = r.get();
        const ExecStatusType st = raw ? PQresultStatus(raw) : PGRES_FATAL_ERROR;
        if (st == PGRES_COMMAND_OK || st == PGRES_TUPLES_OK) return true;
        const char* code = raw ? PQresultErrorField(raw, PG_DIAG_SQLSTATE) : nullptr;
        state_ = code ? code : "";
        std::string m = Trimmed(raw ? PQresultErrorMessage(raw) : Message());
        *error = m + " (in: " + (sql.size() > 200 ? sql.substr(0, 200) + "..." : sql) + ")";
        return false;
    }
    PGconn* c_ = nullptr;
    std::string state_;
};

// Text PostgreSQL takes: valid UTF-8 (anything else read as Windows-1252, as skqe reads plugin text), no NUL.
inline std::string PgText(const std::string& s) {
    std::string t = IsValidUtf8(reinterpret_cast<const uint8_t*>(s.data()), s.size())
                        ? s
                        : TextToUtf8(reinterpret_cast<const uint8_t*>(s.data()), s.size());
    t.erase(std::remove(t.begin(), t.end(), '\0'), t.end());
    return t;
}

inline std::string RealText(double v) {
    if (std::isnan(v)) return "NaN";
    if (std::isinf(v)) return v > 0 ? "Infinity" : "-Infinity";
    char buf[48];
    snprintf(buf, sizeof(buf), "%.9g", v);
    return buf;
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
    CopyRows& Real(double v) {
        Sep();
        buf_ += RealText(v);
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
    // bytea, as "\x<hex>" (the backslash escaped for COPY).
    CopyRows& Bytes(const std::string& b) {
        Sep();
        static const char* d = "0123456789abcdef";
        buf_ += "\\\\x";
        for (unsigned char c : b) {
            buf_ += d[c >> 4];
            buf_ += d[c & 15];
        }
        return *this;
    }
    void End() {
        buf_ += '\n';
        first_ = true;
        ++rows_;
    }
    const std::string& data() const { return buf_; }
    int64_t rows() const { return rows_; }
    size_t bytes() const { return buf_.size(); }
    void Clear() {
        buf_.clear();
        first_ = true;
        rows_ = 0;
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

// "{1,2,3}" for a $n::bigint[] parameter.
inline std::string IntArray(const std::vector<int64_t>& v) {
    std::string s = "{";
    for (size_t i = 0; i < v.size(); ++i) s += (i ? "," : "") + std::to_string(v[i]);
    return s + "}";
}

// '{"a","b"}' for a $n::text[] parameter.
inline std::string TextArray(const std::vector<std::string>& v) {
    std::string s = "{";
    for (size_t i = 0; i < v.size(); ++i) {
        if (i) s += ',';
        s += '"';
        for (char c : PgText(v[i])) {
            if (c == '"' || c == '\\') s += '\\';
            s += c;
        }
        s += '"';
    }
    return s + "}";
}

}  // namespace pgc
}  // namespace skqe
