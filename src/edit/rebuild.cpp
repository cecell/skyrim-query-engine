#include "edit/rebuild.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <unordered_map>

#include "db_build.h"
#include "db_schema.h"
#include "db_util.h"
#include "pattern_engine.h"
#include "plugin.h"
#include "sqlite3.h"

namespace skqe::edit {
namespace {

const std::map<int, std::pair<size_t, size_t>> kNoWindows;

void PutLE(uint64_t v, int width, Bytes* out) {
    for (int i = 0; i < width; ++i) out->push_back(static_cast<uint8_t>(v >> (8 * i)));
}

std::string Narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring Widen(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

// One read of a table's columns.
using Row = std::vector<Cell>;

Cell ReadCell(sqlite3_stmt* st, int c) {
    switch (sqlite3_column_type(st, c)) {
        case SQLITE_INTEGER: return Cell::Int(sqlite3_column_int64(st, c));
        case SQLITE_FLOAT: return Cell::Real(sqlite3_column_double(st, c));
        case SQLITE_TEXT: {
            const char* p = reinterpret_cast<const char*>(sqlite3_column_text(st, c));
            return Cell::Text(std::string(p ? p : "", static_cast<size_t>(sqlite3_column_bytes(st, c))));
        }
        case SQLITE_BLOB: {
            const void* p = sqlite3_column_blob(st, c);
            int n = sqlite3_column_bytes(st, c);
            return Cell::Bytes(std::string(static_cast<const char*>(p ? p : ""), static_cast<size_t>(n)));
        }
        default: return Cell();
    }
}

std::string HexOf(const std::string& b) {
    static const char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(b.size() * 2);
    for (unsigned char c : b) {
        out.push_back(kHex[c >> 4]);
        out.push_back(kHex[c & 15]);
    }
    return out;
}

// The value of one column, as the decoder produced it.
bool ColumnValue(const ColumnDef& col, const Cell& c, Value* out) {
    if (col.kind == "marker") return false;
    switch (c.t) {
        case Cell::T::Null: return false;
        case Cell::T::Int: *out = Value::Int(c.i); return true;
        case Cell::T::Real: *out = Value::Float(c.d); return true;
        case Cell::T::Blob: *out = Value::Str(HexOf(c.s)); return true;
        case Cell::T::Text:
            if (col.kind == "flags" || col.kind == "json" ||
                (col.kind == "any" && !c.s.empty() && (c.s[0] == '[' || c.s[0] == '{'))) {
                Value v;
                std::string err;
                if (ParseJson(c.s, &v, &err)) {
                    *out = std::move(v);
                    return true;
                }
            }
            if (col.kind == "uint64") {  // 20 digits with leading zeros: the value without them
                size_t z = c.s.find_first_not_of('0');
                *out = Value::Str(z == std::string::npos ? "0" : c.s.substr(z));
                return true;
            }
            *out = Value::Str(c.s);
            return true;
    }
    return false;
}

void PutPath(Value* v, const std::vector<PathStep>& st, size_t i, Value leaf) {
    if (i == st.size()) {
        *v = std::move(leaf);
        return;
    }
    if (st[i].index) {
        if (v->kind() != Value::Kind::List) *v = Value::List();
        if (v->Items().size() <= st[i].pos) v->Items().resize(st[i].pos + 1);
        PutPath(&v->Items()[st[i].pos], st, i + 1, std::move(leaf));
    } else {
        if (v->kind() != Value::Kind::Map) *v = Value::Map();
        if (!v->Find(st[i].key)) v->Set(st[i].key, Value());
        PutPath(v->FindMutable(st[i].key), st, i + 1, std::move(leaf));
    }
}

// Assembles a subrecord's value from its columns.
Value Assemble(const std::vector<ColumnDef>& cols, size_t first, size_t count, const Row& row, size_t rowOffset) {
    Value v;
    for (size_t k = 0; k < count; ++k) {
        Value leaf;
        if (ColumnValue(cols[first + k], row[rowOffset + first + k], &leaf)) PutPath(&v, cols[first + k].steps, 0, std::move(leaf));
    }
    return v;
}

bool ReadVar(const uint8_t*& p, const uint8_t* end, uint64_t* v) {
    *v = 0;
    for (int shift = 0; p < end && shift < 64; shift += 7) {
        uint8_t b = *p++;
        *v |= static_cast<uint64_t>(b & 0x7F) << shift;
        if (!(b & 0x80)) return true;
    }
    return false;
}

struct FieldExtras {
    std::vector<FieldEvent> events;
    std::string tail;
    bool hasSize = false;
    uint32_t size = 0;
    bool hasElements = false;
    size_t elements = 0;
    bool xxxxOdd = false;
    uint16_t xxxxSizeField = 0;
    std::string xxxxData;
    std::map<int, std::pair<size_t, size_t>> rowWindows;  // duplicated form: table -> first row, row count
};

constexpr int kKindTail = 20, kKindSize = 21, kKindXxxx = 22, kKindElements = 23, kKindRowWindow = 24;

bool ParseExtras(const std::string& blob, std::vector<FieldExtras>* out) {
    const uint8_t* p = reinterpret_cast<const uint8_t*>(blob.data());
    const uint8_t* end = p + blob.size();
    while (p < end) {
        uint64_t fieldIdx, ordinal, len;
        if (!ReadVar(p, end, &fieldIdx) || !ReadVar(p, end, &ordinal)) return false;
        if (p >= end) return false;
        int kind = *p++;
        if (!ReadVar(p, end, &len) || static_cast<uint64_t>(end - p) < len) return false;
        if (fieldIdx >= out->size()) return false;
        FieldExtras& f = (*out)[fieldIdx];
        std::string data(reinterpret_cast<const char*>(p), len);
        p += len;
        if (kind == kKindTail) {
            f.tail = std::move(data);
        } else if (kind == kKindSize) {
            const uint8_t* q = reinterpret_cast<const uint8_t*>(data.data());
            uint64_t v;
            if (!ReadVar(q, q + data.size(), &v)) return false;
            f.hasSize = true;
            f.size = static_cast<uint32_t>(v);
        } else if (kind == kKindXxxx) {
            f.xxxxOdd = true;
            if (data.size() < 2) return false;
            f.xxxxSizeField = static_cast<uint16_t>(static_cast<uint8_t>(data[0]) | static_cast<uint8_t>(data[1]) << 8);
            f.xxxxData = data.substr(2);
        } else if (kind == kKindRowWindow) {
            const uint8_t* q = reinterpret_cast<const uint8_t*>(data.data());
            const uint8_t* qe = q + data.size();
            uint64_t first, count;
            if (!ReadVar(q, qe, &first) || !ReadVar(q, qe, &count)) return false;
            f.rowWindows[static_cast<int>(ordinal)] = {static_cast<size_t>(first), static_cast<size_t>(count)};
        } else if (kind == kKindElements) {
            const uint8_t* q = reinterpret_cast<const uint8_t*>(data.data());
            uint64_t v;
            if (!ReadVar(q, q + data.size(), &v)) return false;
            f.hasElements = true;
            f.elements = static_cast<size_t>(v);
        } else {
            f.events.push_back({static_cast<uint32_t>(ordinal), static_cast<FieldEventKind>(kind), std::move(data)});
        }
    }
    return true;
}

// Signature text as stored in rb_layouts (\xHH for odd bytes) -> four bytes.
std::string UnescapeSig(const std::string& t) {
    std::string out;
    for (size_t i = 0; i < t.size();) {
        if (t[i] == '\\' && i + 3 < t.size() && t[i + 1] == 'x') {
            out.push_back(static_cast<char>(strtoul(t.substr(i + 2, 2).c_str(), nullptr, 16)));
            i += 4;
        } else {
            out.push_back(t[i++]);
        }
    }
    return out;
}

std::string Hex2(uint32_t v, int width) {
    char buf[16];
    snprintf(buf, sizeof(buf), "%0*X", width, v);
    return buf;
}

}  // namespace

struct Rebuilder::Impl {
    Db db;
    PatternCatalog catalog;
    Schema schema;
    std::vector<std::unique_ptr<Stmt>> tableStmts;
    Stmt nodes, layout, masters, overflow, raw;
    std::unordered_map<int64_t, std::vector<std::string>> layoutCache;

    bool Open(const std::wstring& path, const std::wstring& patterns, std::string* error) {
        std::wstring p = patterns;
        FILE* fp = nullptr;
        std::string text;
        if (_wfopen_s(&fp, p.c_str(), L"rb") == 0 && fp) {
            char buf[65536];
            for (size_t n; (n = fread(buf, 1, sizeof(buf), fp)) > 0;) text.append(buf, n);
            fclose(fp);
        }
        std::string perr;
        if (text.empty() || !catalog.Load(text, &perr)) {
            *error = "patterns: " + (perr.empty() ? "cannot read " + Narrow(p) : perr);
            return false;
        }
        BuildSchemaForRebuild(catalog, &schema);
        std::wstring uri = path;
        if (GetFileAttributesW(uri.c_str()) == INVALID_FILE_ATTRIBUTES) {
            *error = "no database at " + Narrow(path);
            return false;
        }
        if (!db.Open(uri, error)) return false;
        std::string ignored;
        db.Exec("PRAGMA query_only=ON; PRAGMA temp_store=MEMORY; PRAGMA cache_size=-524288;", &ignored);
        {
            Stmt q{db.Prepare("SELECT 1 FROM skqe_modules WHERE name='rebuild'", error)};
            if (!q.st) return false;
            if (sqlite3_step(q.st) != SQLITE_ROW) {
                *error = "this database has no rebuild data: build it with skqe build-db --with rebuild";
                return false;
            }
        }
        {
            // Values are read back through this build's catalogue: a database another version wrote (other
            // columns, other names) would not encode back to its bytes.
            auto one = [&](const char* sql) {
                std::string ignored2, v;
                Stmt q{db.Prepare(sql, &ignored2)};
                if (q.st && sqlite3_step(q.st) == SQLITE_ROW && sqlite3_column_text(q.st, 0))
                    v = reinterpret_cast<const char*>(sqlite3_column_text(q.st, 0));
                return v;
            };
            const std::string schema = one("SELECT value FROM skqe_meta WHERE key='schema_version'");
            const std::string dml = one("SELECT dml_version FROM skqe_version");
            if (schema != std::to_string(DbSchemaVersion()) || dml != std::to_string(DbDmlVersion())) {
                *error = "the database has schema " + (schema.empty() ? std::string("?") : schema) + " / dml " +
                         (dml.empty() ? std::string("?") : dml) + "; this skqeedit reads schema " +
                         std::to_string(DbSchemaVersion()) + " / dml " + std::to_string(DbDmlVersion()) +
                         ": build the database again with this version's skqe build-db";
                return false;
            }
            if (one("SELECT 1 FROM sqlite_master WHERE type='index' AND name='forms_key'").empty()) {
                *error = "the database has no index forms_key (dropped with skqe db drop?); rebuild needs it: skqe db add idx_forms_key --db " +
                         Narrow(path);
                return false;
            }
        }
        nodes.st = db.Prepare(
            "SELECT depth, kind, sig, a, b, c, d, layout_id, form_key, dup_no, field_count, deflate_hdr, extras, tail, raw_body "
            "FROM rb_nodes WHERE plugin_no = ? ORDER BY seq",
            error);
        layout.st = db.Prepare("SELECT sigs FROM rb_layouts WHERE layout_id = ?", error);
        masters.st = db.Prepare("SELECT master_no FROM plugin_masters WHERE plugin_no = ? ORDER BY idx", error);
        overflow.st = db.Prepare("SELECT value FROM subrecord_overflow WHERE form_key = ? AND plugin_no = ? AND sig = ? ORDER BY rowid", error);
        raw.st = db.Prepare("SELECT idx, bytes FROM subrecord_raw WHERE form_key = ? AND plugin_no = ? ORDER BY rowid", error);
        if (!nodes.st || !layout.st || !masters.st || !overflow.st || !raw.st) return false;
        tableStmts.resize(schema.tables().size());
        return true;
    }

    Stmt* TableStmt(int t, std::string* error) {
        if (!tableStmts[t]) {
            const TableDef& td = schema.tables()[t];
            std::string sql = "SELECT ";
            if (!td.fs.empty()) sql += "t.idx";
            bool first = td.fs.empty();
            for (const auto& c : td.columns) {
                if (!first) sql += ",";
                first = false;
                sql += "t.\"" + c.name + "\"";
            }
            if (td.columns.empty() && td.fs.empty()) sql += "1";
            // The physical table (schema 19), joined to forms by id; file order = id order (a type table) or
            // (form_id, idx) (a child table); a form occurring twice in a plugin has two ids, so its copies stay apart
            // in file order. The header tables have no forms row: keyed by plugin_no (?1 is the form key, unused).
            sql += " FROM \"" + td.PhysicalName() + "\" t";
            if (td.IsHeader()) {
                sql += " WHERE ?1 = 0 AND t.plugin_no = ?2";
                if (!td.fs.empty()) sql += " ORDER BY t.idx";
            } else {
                sql += " JOIN forms f ON f.id = t." + std::string(td.KeyColumn()) + " WHERE f.form_key = ?1 AND f.plugin_no = ?2 ORDER BY t." +
                       td.KeyColumn() + (td.fs.empty() ? "" : ", t.idx");
            }
            auto s = std::make_unique<Stmt>();
            s->st = db.Prepare(sql.c_str(), error);
            if (!s->st) return nullptr;
            tableStmts[t] = std::move(s);
        }
        return tableStmts[t].get();
    }

    bool FetchRows(int t, int64_t key, int pluginNo, std::vector<Row>* rows, std::string* error) {
        Stmt* s = TableStmt(t, error);
        if (!s) return false;
        rows->clear();
        s->Int(1, key).Int(2, pluginNo);
        const int cols = sqlite3_column_count(s->st);
        while (sqlite3_step(s->st) == SQLITE_ROW) {
            Row r(static_cast<size_t>(cols));
            for (int c = 0; c < cols; ++c) r[static_cast<size_t>(c)] = ReadCell(s->st, c);
            rows->push_back(std::move(r));
        }
        sqlite3_reset(s->st);
        return true;
    }

    const std::vector<std::string>* Layout(int64_t id, std::string* error) {
        auto it = layoutCache.find(id);
        if (it != layoutCache.end()) return &it->second;
        layout.Int(1, id);
        std::vector<std::string> sigs;
        if (sqlite3_step(layout.st) == SQLITE_ROW) {
            const unsigned char* t = sqlite3_column_text(layout.st, 0);
            std::string s(t ? reinterpret_cast<const char*>(t) : "");
            size_t start = 0;
            for (size_t i = 0; i <= s.size(); ++i) {
                if (i == s.size() || s[i] == ' ') {
                    if (i > start) sigs.push_back(UnescapeSig(s.substr(start, i - start)));
                    start = i + 1;
                }
            }
        } else {
            *error = "rb_layouts has no layout " + std::to_string(id);
        }
        sqlite3_reset(layout.st);
        if (!error->empty()) return nullptr;
        return &layoutCache.emplace(id, std::move(sigs)).first->second;
    }
};

Rebuilder::Rebuilder() : impl_(std::make_unique<Impl>()) {}
Rebuilder::~Rebuilder() = default;

bool Rebuilder::Open(const std::wstring& db, const std::wstring& patterns, std::string* error) {
    return impl_->Open(db, patterns, error);
}

const PatternCatalog& Rebuilder::catalog() const { return impl_->catalog; }

std::vector<Rebuilder::PluginRow> Rebuilder::ListPlugins(int limit, int offset, const std::string& onlyName, std::string* error) {
    std::vector<PluginRow> out;
    std::string sql = "SELECT plugin_no, name, size, path, is_localized FROM plugins WHERE load_error IS NULL AND load_order IS NOT NULL AND "
                      "load_order >= 0";
    if (!onlyName.empty()) sql += " AND name = ?1 COLLATE NOCASE";
    sql += " ORDER BY size, name";
    if (limit > 0) sql += " LIMIT " + std::to_string(limit);
    if (offset > 0) sql += (limit > 0 ? std::string() : std::string(" LIMIT -1")) + " OFFSET " + std::to_string(offset);
    Stmt q{impl_->db.Prepare(sql.c_str(), error)};
    if (!q.st) return out;
    if (!onlyName.empty()) q.Text(1, onlyName);
    while (sqlite3_step(q.st) == SQLITE_ROW) {
        PluginRow p;
        p.no = sqlite3_column_int(q.st, 0);
        p.name = reinterpret_cast<const char*>(sqlite3_column_text(q.st, 1));
        p.size = sqlite3_column_int64(q.st, 2);
        const unsigned char* t = sqlite3_column_text(q.st, 3);
        if (t) p.path = Widen(reinterpret_cast<const char*>(t));
        p.localized = sqlite3_column_int(q.st, 4) != 0;
        out.push_back(std::move(p));
    }
    return out;
}

bool Rebuilder::Build(const PluginRow& plugin, Bytes* out, std::string* error) {
    Impl& m = *impl_;
    out->clear();
    // Stored FormIDs from form keys: the plugin's masters, then itself.
    std::vector<int64_t> masterNos;
    m.masters.Int(1, plugin.no);
    while (sqlite3_step(m.masters.st) == SQLITE_ROW) masterNos.push_back(sqlite3_column_int64(m.masters.st, 0));
    sqlite3_reset(m.masters.st);
    std::function<bool(int64_t, uint32_t*)> formKey = [&](int64_t key, uint32_t* stored) {
        int64_t owner = key >> 24;
        for (size_t i = 0; i < masterNos.size(); ++i) {
            if (masterNos[i] == owner) {
                *stored = static_cast<uint32_t>(i << 24) | static_cast<uint32_t>(key & 0xFFFFFF);
                return true;
            }
        }
        if (owner != plugin.no) return false;
        *stored = static_cast<uint32_t>(masterNos.size() << 24) | static_cast<uint32_t>(key & 0xFFFFFF);
        return true;
    };

    // Open groups: where each one's header starts.
    std::vector<size_t> groupStack;
    auto closeGroupsDownTo = [&](size_t depth) {
        while (groupStack.size() > depth) {
            size_t at = groupStack.back();
            groupStack.pop_back();
            uint32_t size = static_cast<uint32_t>(out->size() - at);
            memcpy(out->data() + at + 4, &size, 4);
        }
    };

    int rows = 0;
    std::string fail;
    auto bad = [&](const std::string& why) {
        if (fail.empty()) fail = why;
    };

    m.nodes.Int(1, plugin.no);
    while (sqlite3_step(m.nodes.st) == SQLITE_ROW) {
        ++rows;
        sqlite3_stmt* st = m.nodes.st;
        const int depth = sqlite3_column_int(st, 0);
        const int kind = sqlite3_column_int(st, 1);
        const std::string sig = reinterpret_cast<const char*>(sqlite3_column_text(st, 2));
        const uint32_t a = static_cast<uint32_t>(sqlite3_column_int64(st, 3));
        const uint32_t b = static_cast<uint32_t>(sqlite3_column_int64(st, 4));
        const uint32_t c = static_cast<uint32_t>(sqlite3_column_int64(st, 5));
        const uint32_t d = static_cast<uint32_t>(sqlite3_column_int64(st, 6));
        closeGroupsDownTo(static_cast<size_t>(depth));
        if (kind == 0) {  // a group
            groupStack.push_back(out->size());
            out->insert(out->end(), sig.begin(), sig.end());
            PutLE(0, 4, out);  // size, patched when it closes
            PutLE(a, 4, out);
            PutLE(b, 4, out);
            PutLE(c, 4, out);
            PutLE(d, 4, out);
            continue;
        }
        // A record: its fields from the decoded tables.
        const int64_t layoutId = sqlite3_column_int64(st, 7);
        const int64_t key = sqlite3_column_int64(st, 8);
        const int dup = sqlite3_column_int(st, 9);
        const int fieldCount = sqlite3_column_int(st, 10);
        const bool hasHdr = sqlite3_column_type(st, 11) != SQLITE_NULL;
        const uint32_t deflateHdr = hasHdr ? static_cast<uint32_t>(sqlite3_column_int64(st, 11)) : 0;
        Cell extrasCell = ReadCell(st, 12);
        Cell tailCell = ReadCell(st, 13);
        Cell rawBody = ReadCell(st, 14);

        Bytes body;
        const std::vector<std::string>* sigs = fieldCount > 0 ? m.Layout(layoutId, error) : nullptr;
        if (fieldCount > 0 && !sigs) break;
        static const std::vector<std::string> kNoSigs;
        const auto& fields = sigs ? *sigs : kNoSigs;
        if (static_cast<int>(fields.size()) != fieldCount) {
            bad("layout: field count differs");
            continue;
        }
        std::vector<FieldExtras> extras(fields.size());
        if (extrasCell.t == Cell::T::Blob && !ParseExtras(extrasCell.s, &extras)) {
            bad("extras: undecodable");
            continue;
        }

        const std::map<int, std::pair<size_t, size_t>>& windows = extras.empty() ? kNoWindows : extras[0].rowWindows;
        const bool hasWindows = !windows.empty();

        // Rows of the tables this record uses, one fetch each.
        std::map<int, std::vector<Row>> rowsOf;
        std::map<int, size_t> consumed;
        std::map<int, int> occurrenceOfTable;
        auto rowsFor = [&](int t) -> std::vector<Row>& {
            auto it = rowsOf.find(t);
            if (it != rowsOf.end()) return it->second;
            std::vector<Row> rows2;
            std::string e2;
            if (!m.FetchRows(t, key, plugin.no, &rows2, &e2)) bad("query: " + e2);
            const TableDef& td = m.schema.tables()[t];
            if (td.fs.empty()) {
                if (dup > 0) {  // a duplicated form: its copy's own row
                    std::vector<Row> kept;
                    if (static_cast<size_t>(dup) < rows2.size()) kept.push_back(rows2[dup]);
                    rows2 = std::move(kept);
                }
            } else if (hasWindows) {  // a duplicated form: only this copy's rows
                std::vector<Row> kept;
                if (auto w = windows.find(t); w != windows.end())
                    for (size_t r = w->second.first; r < w->second.first + w->second.second && r < rows2.size(); ++r)
                        kept.push_back(std::move(rows2[r]));
                rows2 = std::move(kept);
            }
            return rowsOf.emplace(t, std::move(rows2)).first->second;
        };

        std::map<int64_t, Cell> rawByIdx;  // index -> bytes (the record's raw fields)
        {
            m.raw.Int(1, key).Int(2, plugin.no);
            int dupSeen = 0;
            int64_t last = -1;
            while (sqlite3_step(m.raw.st) == SQLITE_ROW) {
                int64_t idx = sqlite3_column_int64(m.raw.st, 0);
                if (idx <= last) ++dupSeen;
                last = idx;
                if (dupSeen == dup) rawByIdx[idx] = ReadCell(m.raw.st, 1);
            }
            sqlite3_reset(m.raw.st);
        }

        std::map<std::string, int> sigOccurrence;
        std::map<std::string, std::vector<Cell>> overflowOf;
        RecordContext rc(sig, d & 0xFFFF, plugin.localized);
        std::set<const SubrecordDef*> seenDefs;
        const Pattern* pat = nullptr;
        for (size_t f = 0; f < fields.size() && fail.empty(); ++f) {
            const std::string& fs = fields[f];
            const FieldExtras& fx = extras[f];
            int occurrence = sigOccurrence[fs]++;
            const DecodeContext& ctx = rc.Begin(fs);  // its bytes are known once it is encoded: Seen() below
            Bytes data;
            auto rawIt = rawByIdx.find(static_cast<int64_t>(f));
            if (rawIt != rawByIdx.end()) {
                data.assign(rawIt->second.s.begin(), rawIt->second.s.end());
            } else {
                const SubrecordDef* def = m.schema.Find(sig, fs);
                pat = m.catalog.Find(sig, fs);
                if (!def || !pat) {
                    bad("no_pattern:" + sig + "." + fs);
                    break;
                }
                const TableDef& t = m.schema.tables()[def->table];
                Value value;
                if (def->child) {
                    auto& rows2 = rowsFor(def->table);
                    size_t& at = consumed[def->table];
                    if (def->elementRows) {
                        size_t n = fx.hasElements ? fx.elements : rows2.size() - at;
                        if (at + n > rows2.size()) {
                            bad("rows:" + sig + "." + fs + " has too few rows");
                            break;
                        }
                        Value list = Value::List();
                        for (size_t e = 0; e < n; ++e, ++at)
                            list.Items().push_back(Assemble(t.columns, 0, t.columns.size(), rows2[at], 1));
                        value = std::move(list);
                    } else {
                        if (at >= rows2.size()) {
                            bad("rows:" + sig + "." + fs + " has no row");
                            break;
                        }
                        value = Assemble(t.columns, 0, t.columns.size(), rows2[at], 1);
                        ++at;
                    }
                } else if (seenDefs.insert(def).second) {
                    auto& rows2 = rowsFor(def->table);
                    if (rows2.empty()) {
                        bad("rows:" + sig + "." + fs + " has no row");
                        break;
                    }
                    value = Assemble(t.columns, def->firstColumn, def->columnCount, rows2[0], 0);
                } else {  // a further occurrence of a field the catalog says occurs once
                    auto& over = overflowOf[fs];
                    if (over.empty()) {
                        m.overflow.Int(1, key).Int(2, plugin.no).Text(3, fs);
                        while (sqlite3_step(m.overflow.st) == SQLITE_ROW) over.push_back(ReadCell(m.overflow.st, 0));
                        sqlite3_reset(m.overflow.st);
                    }
                    size_t n = static_cast<size_t>(occurrence - 1);
                    if (n >= over.size()) {
                        bad("rows:" + sig + "." + fs + " overflow missing");
                        break;
                    }
                    std::string err2;
                    if (over[n].t != Cell::T::Text || !ParseJson(over[n].s, &value, &err2)) {
                        bad("rows:" + sig + "." + fs + " overflow unreadable");
                        break;
                    }
                }
                std::string err2;
                std::optional<uint32_t> size;
                if (fx.hasSize) size = fx.size;
                if (!EncodeSubrecord(*pat, value, ctx, fx.events, formKey, size, &data, &err2)) {
                    bad("encode:" + sig + "." + fs + ": " + err2.substr(0, 120));
                    break;
                }
                data.insert(data.end(), fx.tail.begin(), fx.tail.end());
            }
            rc.Seen(data.data(), data.size());
            const bool viaXxxx = data.size() > 0xFFFF || fx.xxxxOdd;
            if (viaXxxx) {
                body.insert(body.end(), {'X', 'X', 'X', 'X'});
                if (fx.xxxxOdd && !fx.xxxxData.empty()) {
                    PutLE(fx.xxxxData.size(), 2, &body);
                    body.insert(body.end(), fx.xxxxData.begin(), fx.xxxxData.end());
                } else {
                    PutLE(4, 2, &body);
                    PutLE(data.size(), 4, &body);
                }
                body.insert(body.end(), fs.begin(), fs.end());
                PutLE(fx.xxxxOdd ? fx.xxxxSizeField : 0, 2, &body);
            } else {
                body.insert(body.end(), fs.begin(), fs.end());
                PutLE(data.size(), 2, &body);
            }
            body.insert(body.end(), data.begin(), data.end());
        }
        if (tailCell.t == Cell::T::Blob) body.insert(body.end(), tailCell.s.begin(), tailCell.s.end());
        if (!fail.empty()) break;

        Bytes stored;
        if (rawBody.t == Cell::T::Blob) {
            stored.assign(rawBody.s.begin(), rawBody.s.end());
        } else if (a & kFlagCompressed) {
            int level = 9;
            uint8_t flg = static_cast<uint8_t>(deflateHdr >> 8);
            switch (flg >> 6) {
                case 0: level = 1; break;
                case 1: level = 3; break;
                case 2: level = 6; break;
                default: level = 9; break;
            }
            Bytes z;
            if (!ZlibDeflate(body.data(), body.size(), &z, level)) {
                bad("deflate failed");
                break;
            }
            PutLE(body.size(), 4, &stored);
            stored.insert(stored.end(), z.begin(), z.end());
        } else {
            stored = std::move(body);
        }
        out->insert(out->end(), sig.begin(), sig.end());
        PutLE(stored.size(), 4, out);
        PutLE(a, 4, out);
        PutLE(b, 4, out);
        PutLE(c, 4, out);
        PutLE(d, 4, out);
        out->insert(out->end(), stored.begin(), stored.end());
    }
    sqlite3_reset(m.nodes.st);
    closeGroupsDownTo(0);
    if (!fail.empty()) {
        *error = fail;
        return false;
    }
    if (rows == 0) {
        *error = "no_rebuild_rows: rb_nodes holds nothing for this plugin";
        return false;
    }
    {
        std::string e2;
        Stmt q{m.db.Prepare("SELECT trailing FROM rb_files WHERE plugin_no = ?", &e2)};
        if (q.st) {
            q.Int(1, plugin.no);
            if (sqlite3_step(q.st) == SQLITE_ROW && sqlite3_column_type(q.st, 0) == SQLITE_BLOB) {
                Cell t = ReadCell(q.st, 0);
                out->insert(out->end(), t.s.begin(), t.s.end());
            }
        }
    }
    return true;
}

namespace {

bool ReadWhole(const std::wstring& path, Bytes* out) {
    FILE* fp = nullptr;
    if (_wfopen_s(&fp, path.c_str(), L"rb") != 0 || !fp) return false;
    fseek(fp, 0, SEEK_END);
    long long n = _ftelli64(fp);
    fseek(fp, 0, SEEK_SET);
    out->resize(static_cast<size_t>(n));
    size_t got = n ? fread(out->data(), 1, out->size(), fp) : 0;
    fclose(fp);
    return got == static_cast<size_t>(n);
}

std::string JsonText(const Value& v) {
    std::string s;
    WriteJson(v, &s);
    return s;
}

}  // namespace

CompareResult ComparePlugins(const std::wstring& rebuiltPath, const std::wstring& originalPath, const PatternCatalog& catalog) {
    CompareResult res;
    Bytes rebuilt, original;
    if (!ReadWhole(rebuiltPath, &rebuilt) || !ReadWhole(originalPath, &original)) {
        res.cause = "unreadable";
        return res;
    }
    std::string e1, e2;
    auto a = Plugin::FromMemory(original.data(), original.size(), "plugin.esp", catalog, &e1);
    auto b = Plugin::FromMemory(rebuilt.data(), rebuilt.size(), "plugin.esp", catalog, &e2);
    if (!a || !b) {
        res.cause = "rebuilt_or_original_unreadable";
        res.detail = e1 + " " + e2;
        return res;
    }
    bool identical = rebuilt.size() == original.size() && memcmp(rebuilt.data(), original.data(), rebuilt.size()) == 0;

    bool orderOk = true, dataOk = true;
    std::string orderCause, dataCause;
    auto noteOrder = [&](const std::string& c) {
        orderOk = false;
        if (orderCause.empty()) orderCause = c;
    };
    auto noteData = [&](const std::string& c) {
        dataOk = false;
        if (dataCause.empty()) dataCause = c;
    };
    const auto& ra = a->records();
    const auto& rb = b->records();
    if (ra.size() != rb.size()) {
        noteData("record_count");
    } else {
        for (size_t i = 0; i < ra.size() && dataOk; ++i) {
            const Record& x = ra[i];
            const Record& y = rb[i];
            if (x.type != y.type || x.formId != y.formId) {
                noteData("record_identity");
                break;
            }
            if ((x.flags & ~kFlagCompressed) != (y.flags & ~kFlagCompressed)) noteData("record_flags:" + x.type);
            if (x.formVersion != y.formVersion) noteData("form_version:" + x.type);
            std::vector<Field> fa = a->Fields(x), fb = b->Fields(y);
            bool sameSeq = fa.size() == fb.size();
            for (size_t k = 0; sameSeq && k < fa.size(); ++k) sameSeq = fa[k].sig == fb[k].sig;
            bool same = sameSeq;
            for (size_t k = 0; same && k < fa.size(); ++k) {
                if (fa[k].decoded != fb[k].decoded || JsonText(fa[k].value) != JsonText(fb[k].value)) same = false;
            }
            if (same) continue;
            // Not the same in order; the same if each signature's occurrences match?
            std::multimap<std::string, std::string> ma, mb;
            for (auto& f : fa) ma.emplace(f.sig, f.decoded ? JsonText(f.value) : f.value.AsString());
            for (auto& f : fb) mb.emplace(f.sig, f.decoded ? JsonText(f.value) : f.value.AsString());
            if (ma == mb) {
                noteOrder("field_order:" + x.type);
                continue;
            }
            // The first field that differs, for the cause.
            std::string which = "?";
            for (size_t k = 0; k < std::max(fa.size(), fb.size()); ++k) {
                bool has = k < fa.size() && k < fb.size();
                if (!has || fa[k].sig != fb[k].sig || JsonText(fa[k].value) != JsonText(fb[k].value)) {
                    which = k < fa.size() ? fa[k].sig : fb[k].sig;
                    break;
                }
            }
            noteData("value:" + x.type + "." + which);
            res.detail = "form " + Hex2(x.formId, 8);
        }
    }
    if (!dataOk) {
        res.step = 0;
        res.cause = dataCause;
        return res;
    }
    if (!orderOk) {
        res.step = 1;
        res.cause = orderCause;
        return res;
    }
    if (identical) {
        res.step = 3;
        return res;
    }
    res.step = 2;
    // Node by node (the structure matches, as above), the first difference that
    // is not a group's size: a size only follows from what is inside it.
    const auto& nodesA = a->nodes();
    const auto& nodesB = b->nodes();
    res.cause = "size_only";
    if (nodesA.size() != nodesB.size()) {
        res.cause = "structure";
    } else {
        for (size_t i = 0; i < nodesA.size(); ++i) {
            const FileNode& na = nodesA[i];
            const FileNode& nb = nodesB[i];
            const uint8_t* ha = original.data() + na.offset;
            const uint8_t* hb = rebuilt.data() + nb.offset;
            auto differsAt = [&](size_t from, size_t to) { return memcmp(ha + from, hb + from, to - from) != 0; };
            if (na.isGroup) {
                if (differsAt(0, 4) || differsAt(8, 24)) {
                    res.cause = differsAt(16, 24) ? "group_header_timestamp" : "group_header";
                    break;
                }
                continue;
            }
            const std::string& t = ra[na.recordIndex].type;
            if (differsAt(16, 20)) {
                res.cause = "record_version_control";
                break;
            }
            if (differsAt(20, 24)) {
                res.cause = "record_version_control2";
                break;
            }
            if (differsAt(8, 12)) {
                res.cause = "record_flags";
                break;
            }
            uint32_t sa, sb;
            memcpy(&sa, ha + 4, 4);
            memcpy(&sb, hb + 4, 4);
            if (sa != sb || memcmp(ha + 24, hb + 24, sa) != 0) {
                res.cause = (ra[na.recordIndex].flags & kFlagCompressed) ? "compressed_stream" : "field_bytes:" + t;
                res.detail = "form " + Hex2(ra[na.recordIndex].formId, 8);
                break;
            }
        }
    }
    if (res.cause == "compressed_stream") {
        // Every compressed record that differs: its zlib header, and which
        // levels (if any) give the original stream from the same data.
        int total = 0, differs = 0;
        std::map<std::string, int> hdrs;
        std::vector<uint8_t> scratch, z;
        for (size_t i = 1; i < ra.size(); ++i) {
            if (!(ra[i].flags & kFlagCompressed)) continue;
            ++total;
            uint32_t sa, sb;
            const uint8_t* ha = original.data() + ra[i].offset;
            const uint8_t* hb = rebuilt.data() + rb[i].offset;
            memcpy(&sa, ha + 4, 4);
            memcpy(&sb, hb + 4, 4);
            if (sa == sb && memcmp(ha + 24, hb + 24, sa) == 0) continue;
            ++differs;
            const uint8_t* body;
            size_t size;
            std::string levels;
            if (a->Body(ra[i], &scratch, &body, &size)) {
                for (int level = 1; level <= 9 && levels.empty(); ++level) {
                    for (int mem = 1; mem <= 9 && levels.empty(); ++mem) {
                        for (int strat = 0; strat <= 1 && levels.empty(); ++strat) {
                            if (ZlibDeflateWith(body, size, &z, level, mem, strat) && z.size() + 4 == sa &&
                                memcmp(z.data(), ha + 28, z.size()) == 0)
                                levels = "L" + std::to_string(level) + "M" + std::to_string(mem) + "S" + std::to_string(strat);
                        }
                    }
                }
            }
            char h[8];
            snprintf(h, sizeof(h), "%02X%02X", sa >= 6 ? ha[28] : 0, sa >= 6 ? ha[29] : 0);
            hdrs[std::string(h) + " reproduces at " + (levels.empty() ? "none" : levels)]++;
        }
        res.detail = std::to_string(differs) + " of " + std::to_string(total) + " compressed records differ;";
        for (const auto& h : hdrs) res.detail += " " + h.first + " x" + std::to_string(h.second);
    }
    if (res.cause == "size_only" && rebuilt.size() != original.size()) res.cause = "file_trailing";
    if (rebuilt.size() != original.size()) res.detail += " sizes " + std::to_string(rebuilt.size()) + " vs " + std::to_string(original.size());
    return res;
}

}  // namespace skqe::edit
