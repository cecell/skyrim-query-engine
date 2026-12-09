// skqe's per-type tables in PostgreSQL: build-db's t_<type> family (src/db_schema.h), generated from skqe's catalog
// by skqe corpus pg-schema (schema_version component 'rec'), filled by corpus add. Included by src/corpus_pg.cpp
// inside its anonymous namespace.
//
// Mapping from build-db's SQLite tables:
//   key: a type table's forms.id -> (plugin_id, form_key, copy_no); a child table's (form_id, idx) ->
//        (plugin_id, form_key, copy_no, idx); the TES4 header tables' plugin_no -> plugin_id (+ idx).
//   column kinds: int, formid -> bigint (FormIDs are form_keys, owners by plugin_name.name_id); real -> double
//        precision; text, lstring, flags -> text; uint64 (zero-padded text in SQLite) -> numeric(20); bool, marker ->
//        boolean; bytes -> bytea; json, any -> jsonb (a text that is not JSON becomes a JSON string).
//   A value a column's type cannot hold (SQLite keeps any value in any column) is stored NULL and counted in
//   plugin_problem 'field_value_mismatch' ("t_x.col: n").
// Tables are created with IF NOT EXISTS and columns added (nullable) when the catalog grows; nothing is rewritten or
// dropped. The big ones are hash-partitioned by plugin_id (16), as skyrim.form.

// The layout of the generated DDL and of the rows; a change here needs the component's note to change.
constexpr int kRecLayout = 1;

enum class RecKind { Int, Real, Text, U64, Bool, Bytes, Json };

RecKind RecKindOf(const std::string& kind) {
    if (kind == "int" || kind == "formid") return RecKind::Int;
    if (kind == "real") return RecKind::Real;
    if (kind == "text" || kind == "lstring" || kind == "flags") return RecKind::Text;
    if (kind == "uint64") return RecKind::U64;
    if (kind == "bool" || kind == "marker") return RecKind::Bool;
    if (kind == "bytes") return RecKind::Bytes;
    return RecKind::Json;  // json, any
}

const char* RecPgType(RecKind k) {
    switch (k) {
        case RecKind::Int: return "bigint";
        case RecKind::Real: return "double precision";
        case RecKind::Text: return "text";
        case RecKind::U64: return "numeric";
        case RecKind::Bool: return "boolean";
        case RecKind::Bytes: return "bytea";
        case RecKind::Json: return "jsonb";
    }
    return "text";
}
const char* RecPgDdlType(RecKind k) { return k == RecKind::U64 ? "numeric(20)" : RecPgType(k); }

// Hash-partitioned by plugin_id: the tables with more than about 3 million rows in the SQLite corpus of 53,238
// plugin copies (sqlite_stat1 of plugin-corpus-full.db; about 10 million at the NAS's 183,603 plugins), and the
// byte-heavy landscape and navmesh tables. The rest are single tables.
const std::set<std::string> kRecPartitioned = {
    "t_refr",      "t_race_tinc", "t_race_tinv", "t_race_tirs", "t_npc__prkr", "t_race_phwt", "t_arma_modl",
    "t_cell_xclr", "t_npc__tini", "t_npc__tinc", "t_npc__tinv", "t_npc__tias", "t_flst_lnam", "t_wthr_tnam",
    "t_lvli_lvlo", "t_armo_kwda", "t_land_atxt", "t_land_vtxt", "t_npc__cnto", "t_info_ctda", "t_npc__splo",
    "t_cell",      "t_npc_",      "t_info",      "t_land",      "t_land_vhgt", "t_land_vnml", "t_land_vclr",
    "t_navm",      "t_navm_nvnm", "t_navi_nvmi", "t_achr",
};

std::string RecQ(const std::string& name) { return "\"" + name + "\""; }

struct RecLayout {
    std::string table;  // t_<name>
    std::string copySql;
    std::vector<RecKind> kinds;
    std::vector<std::string> columns;  // data columns, in order
    bool header = false, child = false;
    size_t first = 1;  // the first data column in a decoded row's cells
};

std::vector<RecLayout> RecLayouts(const Schema& schema) {
    std::vector<RecLayout> out;
    for (const TableDef& t : schema.tables()) {
        RecLayout l;
        l.table = t.PhysicalName();
        l.header = t.IsHeader();
        l.child = !t.fs.empty();
        l.first = l.child ? 2 : 1;
        std::string cols = "plugin_id";
        if (!l.header) cols += ", form_key, copy_no";
        if (l.child) cols += ", idx";
        for (const ColumnDef& c : t.columns) {
            cols += ", " + RecQ(c.name);
            l.kinds.push_back(RecKindOf(c.kind));
            l.columns.push_back(c.name);
        }
        l.copySql = "COPY skyrim." + RecQ(l.table) + " (" + cols + ") FROM STDIN";
        out.push_back(std::move(l));
    }
    return out;
}

// CREATE TABLE IF NOT EXISTS for one table (and its partitions).
std::vector<std::string> RecCreate(const TableDef& t, std::string* error) {
    const std::string name = t.PhysicalName();
    const bool header = t.IsHeader(), child = !t.fs.empty();
    std::string sql = "CREATE TABLE IF NOT EXISTS skyrim." + RecQ(name) + " (\n  plugin_id bigint NOT NULL";
    if (!header) sql += ",\n  form_key bigint NOT NULL,\n  copy_no integer NOT NULL";
    if (child) sql += ",\n  idx integer NOT NULL";
    for (const ColumnDef& c : t.columns) {
        if (c.name == "plugin_id" || c.name == "form_key" || c.name == "copy_no" || c.name == "idx" || c.name.size() > 63) {
            *error = name + "." + c.name + ": a column name PostgreSQL cannot take here";
            return {};
        }
        sql += ",\n  " + RecQ(c.name) + " " + RecPgDdlType(RecKindOf(c.kind));
    }
    sql += ",\n  PRIMARY KEY (plugin_id";
    if (!header) sql += ", form_key, copy_no";
    if (child) sql += ", idx";
    sql += ")\n)";
    const bool partitioned = kRecPartitioned.count(name) != 0;
    if (partitioned) sql += " PARTITION BY HASH (plugin_id)";
    std::vector<std::string> out{sql};
    if (partitioned) {
        for (int i = 0; i < 16; ++i) {
            char part[8];
            snprintf(part, sizeof(part), "_p%02d", i);
            out.push_back("CREATE TABLE IF NOT EXISTS skyrim." + RecQ(name + part) + " PARTITION OF skyrim." + RecQ(name) +
                          " FOR VALUES WITH (MODULUS 16, REMAINDER " + std::to_string(i) + ")");
        }
    }
    return out;
}

// The tables schema.sql makes, for the data dictionary (their columns are read from the catalog of the database).
const char* const kCoreDictionary[][3] = {
    {"schema_version", "bookkeeping", "Versions of the parts of this schema: core (schema.sql), rec (skqe's per-type tables)."},
    {"st_tables", "bookkeeping", "The data dictionary: tables."},
    {"st_columns", "bookkeeping", "The data dictionary: columns."},
    {"extractor", "bookkeeping", "A program that derives rows from contents, with its version."},
    {"run", "bookkeeping", "One run of a loader (skqe corpus add that wrote something)."},
    {"extraction", "bookkeeping", "Which content-level extractor read which content, and how it went (string files)."},
    {"content", "content", "One row per distinct file content (SHA-256)."},
    {"path", "content", "Game paths, interned (Data-relative)."},
    {"file_content", "content", "A file extracted from an archive (public.arch_out): its content and Data path."},
    {"bsa", "content", "A BSA / BA2 content and its facts."},
    {"bsa_file", "content", "A file inside a BSA."},
    {"plugin_name", "plugin", "Plugin and master names, interned (case-insensitive)."},
    {"plugin", "plugin", "A plugin: content + file name, with its TES4 header facts and decoder version."},
    {"plugin_master", "plugin", "A plugin's masters, in order."},
    {"plugin_problem", "plugin", "What skqe found wrong in a plugin's bytes."},
    {"plugin_strings", "plugin", "The string files a localized plugin's texts are read from."},
    {"string_table", "plugin", "A string file (content) found for a plugin name, in a language."},
    {"string_entry", "plugin", "The entries of a string file: ID -> text."},
    {"form", "record", "Every record of every plugin: key, copy, type, flags, EditorID, where it sits."},
    {"ref_field", "record", "A field (record type and path) references, asset paths and texts come from."},
    {"form_ref", "record", "Every FormID a record holds, by field."},
    {"asset_ref", "record", "Every asset path a record names, by field."},
    {"t_subrecord_overflow", "record", "Further occurrences of a subrecord the catalog says occurs once (JSON)."},
    {"t_subrecord_raw", "record", "Subrecords with no pattern, or whose bytes did not fit it."},
    {"text_language", "text", "The full-text configuration of each language."},
    {"text", "text", "Each distinct player-visible text, once per language."},
    {"text_use", "text", "Where a text appears: a record's field (inline or from a string file)."},
};

// Units of DDL in transactions: a unit is never split, a transaction takes units up to about 60 statements.
bool RunUnits(Pg& db, const std::vector<std::vector<std::string>>& units, std::string* error) {
    for (size_t at = 0; at < units.size();) {
        std::string sql = "BEGIN;\n";
        size_t n = 0;
        for (; at < units.size() && (n == 0 || n + units[at].size() <= 60); ++at) {
            for (const auto& s : units[at]) sql += s + ";\n";
            n += units[at].size();
        }
        sql += "COMMIT;";
        if (!db.Exec(sql, error)) {
            std::string ignored;
            db.Exec("ROLLBACK", &ignored);
            return false;
        }
    }
    return true;
}

// A unit of the missing partitions for each partitioned per-type table that has fewer than 16.
bool RepairPartitions(Pg& db, std::vector<std::vector<std::string>>* units, int* repaired, std::string* error) {
    PgResult r;
    if (!db.Query("SELECT c.relname, count(i.inhrelid) FROM pg_class c JOIN pg_namespace n ON n.oid = c.relnamespace AND "
                  "n.nspname = 'skyrim' LEFT JOIN pg_inherits i ON i.inhparent = c.oid WHERE c.relkind = 'p' GROUP BY 1",
                  {}, &r, error))
        return false;
    for (int i = 0; i < r.Rows(); ++i) {
        const std::string name = r.Text(i, 0);
        if (!kRecPartitioned.count(name) || r.Int(i, 1) >= 16) continue;
        std::vector<std::string> unit;
        for (int k = 0; k < 16; ++k) {
            char part[8];
            snprintf(part, sizeof(part), "_p%02d", k);
            unit.push_back("CREATE TABLE IF NOT EXISTS skyrim." + RecQ(name + part) + " PARTITION OF skyrim." + RecQ(name) +
                           " FOR VALUES WITH (MODULUS 16, REMAINDER " + std::to_string(k) + ")");
        }
        units->push_back(std::move(unit));
        ++*repaired;
    }
    return true;
}

// Creates the per-type tables the catalog has and the database lacks, adds missing columns, rewrites the data
// dictionary and records the component. `note`: "layout N; catalog <hex>". *message says what it did.
bool EnsureRec(Pg& db, const PatternCatalog& catalog, const std::string& note, std::string* message, std::string* error) {
    PgResult r;
    if (!db.Query("SELECT version, note FROM skyrim.schema_version WHERE component = 'rec'", {}, &r, error)) return false;
    const int have = r.Rows() ? static_cast<int>(r.Int(0, 0)) : 0;
    if (r.Rows() && !r.Null(0, 1) && r.Text(0, 1) == note) {
        std::vector<std::vector<std::string>> units;
        int repaired = 0;
        if (!RepairPartitions(db, &units, &repaired, error) || !RunUnits(db, units, error)) return false;
        *message = "per-type tables up to date (rec version " + std::to_string(have) + ", " + note + ")" +
                   (repaired ? "; " + std::to_string(repaired) + " partitioned tables completed" : std::string());
        return true;
    }
    const int version = have + 1;
    Schema schema;
    CorpusSchema(catalog, &schema);
    // What is there.
    std::map<std::string, std::map<std::string, std::string>> existing;  // table -> column -> data type
    if (!db.Query("SELECT c.table_name, c.column_name, c.data_type FROM information_schema.columns c JOIN pg_class k ON "
                  "k.relname = c.table_name JOIN pg_namespace n ON n.oid = k.relnamespace AND n.nspname = 'skyrim' "
                  "WHERE c.table_schema = 'skyrim' AND c.table_name LIKE 't\\_%' AND NOT k.relispartition",
                  {}, &r, error))
        return false;
    for (int i = 0; i < r.Rows(); ++i) existing[r.Text(i, 0)][r.Text(i, 1)] = r.Text(i, 2);
    // What to do, in batches of statements (each batch one transaction: few locks at a time, and a stop half way
    // leaves only whole tables, which the next run completes).
    // Units: the statements of one table (a partitioned table with its 16 partitions), never split between
    // transactions; several units per transaction.
    std::vector<std::vector<std::string>> units;
    int created = 0, added = 0;
    std::vector<std::string> differing;
    for (const TableDef& t : schema.tables()) {
        auto have = existing.find(t.PhysicalName());
        if (have == existing.end()) {
            std::vector<std::string> ddl = RecCreate(t, error);
            if (ddl.empty()) return false;
            units.push_back(std::move(ddl));
            ++created;
            continue;
        }
        for (const ColumnDef& c : t.columns) {
            const RecKind k = RecKindOf(c.kind);
            auto col = have->second.find(c.name);
            if (col == have->second.end()) {
                units.push_back({"ALTER TABLE skyrim." + RecQ(t.PhysicalName()) + " ADD COLUMN IF NOT EXISTS " + RecQ(c.name) +
                                 " " + RecPgDdlType(k)});
                ++added;
            } else if (col->second != RecPgType(k)) {
                differing.push_back(t.PhysicalName() + "." + c.name + " is " + col->second + ", the catalog says " + RecPgType(k));
            }
        }
    }
    // A partitioned table missing partitions (a run stopped half way by an older skqe, or by hand): they are added.
    int repaired = 0;
    if (!RepairPartitions(db, &units, &repaired, error)) return false;
    if (!RunUnits(db, units, error)) return false;
    // The data dictionary, rewritten whole (added_in kept).
    std::map<std::string, int64_t> addedIn;
    if (!db.Query("SELECT table_name, added_in FROM skyrim.st_tables", {}, &r, error)) return false;
    for (int i = 0; i < r.Rows(); ++i)
        if (!r.Null(i, 1)) addedIn[r.Text(i, 0)] = r.Int(i, 1);
    CopyRows tables, columns;
    auto addTable = [&](const std::string& name, const std::string& kind, const std::string& description) {
        auto a = addedIn.find(name);
        tables.Text(name).Text(kind).Text(description).Int(a == addedIn.end() ? version : a->second).End();
    };
    for (const auto& c : kCoreDictionary) addTable(c[0], c[1], c[2]);
    for (const TableDef& t : schema.tables()) {
        std::string d = t.description;
        if (!d.empty() && d.back() != '.') d += '.';
        d += (d.empty() ? "" : " ") + std::string("Record type ") + t.rt;
        if (!t.fs.empty()) d += ", subrecord " + t.fs;
        if (!t.module.empty()) d += ", module " + t.module;
        d += ".";
        addTable(t.PhysicalName(), t.IsHeader() ? (t.fs.empty() ? "header" : "header child") : (t.fs.empty() ? "type" : "child"), d);
        int pos = 0;
        auto key = [&](const char* name, const char* refers, const char* desc) {
            columns.Text(t.PhysicalName()).Text(name).Int(pos++).Text(desc).Null();
            if (refers) columns.Text(refers);
            else columns.Null();
            columns.End();
        };
        key("plugin_id", "skyrim.plugin", "the plugin this occurrence is recorded in");
        if (!t.IsHeader()) {
            key("form_key", "skyrim.form", "the form (owner plugin_name.name_id * 16777216 + object ID)");
            key("copy_no", "skyrim.form", "which record of that FormID in the plugin (0 for nearly all)");
        }
        if (!t.fs.empty()) key("idx", nullptr, "position within the record");
        for (const ColumnDef& c : t.columns) {
            const std::string fs = c.path.substr(0, c.path.find_first_of(".["));
            std::string desc = c.kind + " " + c.path;
            const std::string display = catalog.Display(t.rt, fs);
            if (!display.empty()) desc += "; " + display;
            if (!c.disp.empty()) desc += "; the Creation Kit shows it as " + c.disp;
            columns.Text(t.PhysicalName()).Text(c.name).Int(pos++).Text(desc).Null();
            if (c.kind == "formid") columns.Text("skyrim.form.form_key");
            else columns.Null();
            columns.End();
        }
    }
    if (!db.Exec("BEGIN; CREATE TEMP TABLE IF NOT EXISTS skqe_st_tables (table_name text, kind text, description text, added_in "
                 "integer); TRUNCATE skqe_st_tables; CREATE TEMP TABLE IF NOT EXISTS skqe_st_columns (table_name text, column_name "
                 "text, position integer, description text, unit text, refers_to text); TRUNCATE skqe_st_columns;",
                 error) ||
        !db.Copy("COPY skqe_st_tables FROM STDIN", tables.data(), error) ||
        !db.Copy("COPY skqe_st_columns FROM STDIN", columns.data(), error) ||
        // The core tables' columns, as the database has them.
        !db.Exec("INSERT INTO skqe_st_columns SELECT c.table_name, c.column_name, c.ordinal_position - 1, c.data_type, NULL, NULL "
                 "FROM information_schema.columns c JOIN skqe_st_tables t USING (table_name) WHERE c.table_schema = 'skyrim' "
                 "AND t.kind IN ('bookkeeping', 'content', 'plugin', 'record', 'text') AND NOT EXISTS (SELECT 1 FROM "
                 "skqe_st_columns x WHERE x.table_name = c.table_name);"
                 "DELETE FROM skyrim.st_columns; DELETE FROM skyrim.st_tables;"
                 "INSERT INTO skyrim.st_tables SELECT * FROM skqe_st_tables;"
                 "INSERT INTO skyrim.st_columns SELECT * FROM skqe_st_columns;",
                 error))
        return false;
    if (!db.Query("INSERT INTO skyrim.schema_version (component, version, note) VALUES ('rec', $1, $2) ON CONFLICT (component) DO "
                  "UPDATE SET version = EXCLUDED.version, note = EXCLUDED.note, applied_at = now()",
                  {Param::Int(version), note}, nullptr, error) ||
        !db.Exec("COMMIT", error))
        return false;
    *message = "per-type tables: " + std::to_string(created) + " created, " + std::to_string(added) + " columns added" +
               (repaired ? ", " + std::to_string(repaired) + " partitioned tables completed" : std::string()) + " (rec version " +
               std::to_string(version) + ", " + note + ")";
    for (const auto& d : differing) *message += "\n  warning: " + d + " (left as it is)";
    return true;
}

// ---------------------------------------------------------------- the rows

std::string SqliteRealText(double d) {  // what SQLite stores for a REAL in a TEXT column ("%!.15g")
    char buf[64];
    snprintf(buf, sizeof(buf), "%.15g", d);
    std::string s = buf;
    if (s.find_first_of(".eEni") == std::string::npos) s += ".0";
    return s;
}

std::string DoubleText(double d) {
    char buf[64];
    snprintf(buf, sizeof(buf), "%.17g", d);
    return buf;
}

bool IsIntegerText(const std::string& s) {
    size_t i = s.size() && (s[0] == '-' || s[0] == '+') ? 1 : 0;
    if (i == s.size() || s.size() - i > 19) return false;
    for (; i < s.size(); ++i)
        if (s[i] < '0' || s[i] > '9') return false;
    return true;
}

bool IsRealText(const std::string& s) {
    if (s.empty()) return false;
    char* end = nullptr;
    const double d = strtod(s.c_str(), &end);
    return end && *end == 0 && std::isfinite(d);
}

void StripNul(Value* v) {
    switch (v->kind()) {
        case Value::Kind::String: {
            std::string t = v->AsString();
            t.erase(std::remove(t.begin(), t.end(), '\0'), t.end());
            *v = Value::Str(std::move(t));
            break;
        }
        case Value::Kind::List:
            for (auto& x : v->Items()) StripNul(&x);
            break;
        case Value::Kind::Map: {
            Value out = Value::Map();
            for (const auto& m : v->Members()) {
                Value c = m.second;
                StripNul(&c);
                out.Set(m.first, std::move(c));
            }
            *v = std::move(out);
            break;
        }
        default: break;
    }
}

// JSON text jsonb takes for a cell: JSON lists / maps as they are (a \u0000 taken out of their strings), numbers as
// numbers, any other text as a JSON string.
std::string JsonText(const Cell& c) {
    std::string out;
    switch (c.t) {
        case Cell::T::Int: return std::to_string(c.i);
        case Cell::T::Real: return DoubleText(c.d);
        case Cell::T::Text: {
            if (!c.s.empty() && (c.s[0] == '[' || c.s[0] == '{')) {
                Value v;
                std::string ignored;
                if (ParseJson(c.s, &v, &ignored)) {
                    if (c.s.find("\\u0000") == std::string::npos) return PgText(c.s);
                    StripNul(&v);
                    WriteJson(v, &out);
                    return PgText(out);
                }
            }
            WriteJson(Value::Str(PgText(c.s)), &out);
            return out;
        }
        default: break;
    }
    return std::string();
}

// One cell into a row; false when the column's type cannot hold it (written NULL).
bool PutCell(CopyRows& row, const Cell& c, RecKind k) {
    if (c.t == Cell::T::Null) {
        row.Null();
        return true;
    }
    switch (k) {
        case RecKind::Int:
            if (c.t == Cell::T::Int) { row.Int(c.i); return true; }
            if (c.t == Cell::T::Real && c.d == std::floor(c.d) && std::fabs(c.d) < 9.2e18) { row.Int(static_cast<int64_t>(c.d)); return true; }
            if (c.t == Cell::T::Text && IsIntegerText(c.s)) { row.Raw(c.s); return true; }
            break;
        case RecKind::Real:
            if (c.t == Cell::T::Int) { row.Int(c.i); return true; }
            if (c.t == Cell::T::Real) { row.Raw(DoubleText(c.d)); return true; }
            if (c.t == Cell::T::Text && IsRealText(c.s)) { row.Raw(DoubleText(strtod(c.s.c_str(), nullptr))); return true; }
            break;
        case RecKind::Text:
            if (c.t == Cell::T::Text) { row.Text(c.s); return true; }
            if (c.t == Cell::T::Int) { row.Raw(std::to_string(c.i)); return true; }
            if (c.t == Cell::T::Real) { row.Raw(SqliteRealText(c.d)); return true; }
            break;
        case RecKind::U64: {
            std::string d = c.t == Cell::T::Int && c.i >= 0 ? std::to_string(c.i) : c.t == Cell::T::Text ? c.s : std::string();
            if (!d.empty() && d.size() <= 20 && d.find_first_not_of("0123456789") == std::string::npos) {
                const size_t nz = d.find_first_not_of('0');
                row.Raw(nz == std::string::npos ? "0" : d.substr(nz));
                return true;
            }
            break;
        }
        case RecKind::Bool:
            if (c.t == Cell::T::Int && (c.i == 0 || c.i == 1)) { row.Bool(c.i == 1); return true; }
            break;
        case RecKind::Bytes:
            if (c.t == Cell::T::Blob) {
                static const char* hx = "0123456789abcdef";
                std::string s = "\\\\x";  // COPY text: "\\x" is the bytea input "\x"
                s.reserve(3 + c.s.size() * 2);
                for (unsigned char b : c.s) {
                    s += hx[b >> 4];
                    s += hx[b & 15];
                }
                row.Raw(s);
                return true;
            }
            break;
        case RecKind::Json: {
            if (c.t == Cell::T::Blob) break;
            row.Text(JsonText(c));
            return true;
        }
    }
    row.Null();
    return false;
}

// The per-type rows of one decode, as COPY text per table; a table's text past 32 MB goes to a temporary file, so
// memory stays bounded for the largest plugins.
class RecWriter {
public:
    explicit RecWriter(const Schema& schema) : layouts_(RecLayouts(schema)), bufs_(layouts_.size() + 2) {}
    ~RecWriter() {
        for (auto& b : bufs_) {
            if (b.spill) fclose(b.spill);
            if (!b.path.empty()) std::remove(b.path.c_str());  // (Windows; elsewhere it was unlinked when opened)
        }
    }
    RecWriter(const RecWriter&) = delete;
    RecWriter& operator=(const RecWriter&) = delete;
    int64_t pluginId = 0;
    size_t spillBytes = size_t{32} << 20;  // a table's COPY text past this goes to its spill file
    // A spill file could not be written: the add must fail (nothing of it is stored).
    bool ok() const { return error_.empty(); }
    const std::string& error() const { return error_; }
    // The tables that have rows, as a PostgreSQL text[] literal (plugin.rec_tables).
    std::string WrittenArray() const {
        std::string a = "{";
        for (size_t i = 0; i < bufs_.size(); ++i) {
            if (bufs_[i].rows.rows() == 0) continue;
            a += (a.size() > 1 ? "," : "") + Name(i);
        }
        return a + "}";
    }
    std::map<std::string, int64_t> mismatches;  // "t_x.col" -> n

    // A type / child / header row (table >= 0), an overflow row (-1: key, plugin_no, type, sig, json) or a raw row
    // (-2: key, plugin_no, type, sig, idx, bytes, reason). key / copyNo: the record's (unused for header rows).
    void Row(int table, const std::vector<Cell>& cells, int64_t key, int copyNo) {
        if (table == -1 || table == -2) {
            Buf& b = bufs_[layouts_.size() + (table == -1 ? 0 : 1)];
            b.rows.Int(pluginId).Int(cells[0].i).Text(cells[2].s).Text(cells[3].s);
            if (table == -1) {
                b.rows.Text(cells[4].t == Cell::T::Text ? JsonText(cells[4]) : std::string("null"));
            } else {
                b.rows.Int(cells[4].i);
                PutCell(b.rows, cells[5], RecKind::Bytes);
                b.rows.Text(cells[6].s);
            }
            End(b);
            return;
        }
        const RecLayout& l = layouts_[static_cast<size_t>(table)];
        Buf& b = bufs_[static_cast<size_t>(table)];
        b.rows.Int(pluginId);
        if (!l.header) b.rows.Int(key).Int(copyNo);
        if (l.child) b.rows.Int(cells.size() > 1 ? cells[1].i : 0);
        for (size_t k = 0; k < l.kinds.size(); ++k) {
            const size_t at = l.first + k;
            if (!PutCell(b.rows, at < cells.size() ? cells[at] : Cell(), l.kinds[k])) ++mismatches[l.table + "." + l.columns[k]];
        }
        End(b);
    }

    // Sends every table that has rows; counts: rows and tables written.
    bool Send(Pg& db, int64_t* rows, int64_t* tables, std::string* error) {
        if (!error_.empty()) {
            *error = error_;
            return false;
        }
        for (size_t i = 0; i < bufs_.size(); ++i) {
            Buf& b = bufs_[i];
            if (b.rows.rows() == 0) continue;
            std::string sql = i < layouts_.size() ? layouts_[i].copySql
                              : i == layouts_.size()
                                  ? "COPY skyrim.t_subrecord_overflow (plugin_id, form_key, type, sig, value) FROM STDIN"
                                  : "COPY skyrim.t_subrecord_raw (plugin_id, form_key, type, sig, idx, bytes, reason) FROM STDIN";
            std::vector<char> chunk(size_t{1} << 20);
            bool fileDone = b.spill == nullptr, memDone = false, aborted = false;
            int64_t readBack = 0;
            if (b.spill) {
                if (fflush(b.spill) != 0 || ferror(b.spill) || fseek(b.spill, 0, SEEK_SET) != 0) {
                    *error = "cannot read back the spill file " + b.path + ": " + strerror(errno);
                    return false;
                }
            }
            if (!db.CopyFeed(sql,
                             [&]() -> std::string_view {
                                 if (!fileDone) {
                                     const size_t n = fread(chunk.data(), 1, chunk.size(), b.spill);
                                     readBack += static_cast<int64_t>(n);
                                     if (n > 0) return std::string_view(chunk.data(), n);
                                     fileDone = true;
                                     if (ferror(b.spill) || readBack != b.spilled) {  // an error, or the file is short
                                         aborted = true;
                                         return std::string_view();
                                     }
                                 }
                                 if (!memDone) {
                                     memDone = true;
                                     if (!b.rows.data().empty()) return b.rows.data();
                                 }
                                 return std::string_view();
                             },
                             error, &aborted)) {
                if (aborted)
                    *error = "the spill file " + b.path + " did not read back whole (" + std::to_string(readBack) + " of " +
                             std::to_string(b.spilled) + " bytes): " + *error;
                return false;
            }
            *rows += b.rows.rows();
            ++*tables;
        }
        return true;
    }

private:
    struct Buf {
        CopyRows rows;
        FILE* spill = nullptr;
        std::string path;     // the spill file (removed when the writer goes; on POSIX already unlinked)
        int64_t spilled = 0;  // bytes written to it
    };
    std::string Name(size_t i) const {
        return i < layouts_.size() ? layouts_[i].table : i == layouts_.size() ? "t_subrecord_overflow" : "t_subrecord_raw";
    }
    // Where spill files go: $SKQE_TMP, else $TMPDIR, else /tmp (Windows: %TEMP%, else the current folder).
    static std::string SpillDir() {
        for (const char* v : {"SKQE_TMP", "TMPDIR", "TEMP", "TMP"}) {
            std::string d;
            if (platform::GetEnvUtf8(v, &d) && !d.empty()) return d;
        }
#ifdef _WIN32
        return ".";
#else
        return "/tmp";
#endif
    }
    void End(Buf& b) {
        b.rows.End();
        if (!error_.empty() || b.rows.data().size() < spillBytes) return;
        if (!b.spill) {
            static std::atomic<unsigned> counter{0};
            b.path = SpillDir() + "/skqe_spill_" + std::to_string(platform::ProcessId()) + "_" + std::to_string(++counter) + "_" +
                     Name(static_cast<size_t>(&b - bufs_.data())) + ".tmp";
            b.spill = fopen(b.path.c_str(), "w+b");
            if (!b.spill) {
                error_ = "cannot create the spill file " + b.path + ": " + strerror(errno) + " (SKQE_TMP names the folder)";
                return;
            }
#ifndef _WIN32
            std::remove(b.path.c_str());  // gone when closed, whatever happens to this process
#endif
        }
        const size_t n = b.rows.data().size();
        if (fwrite(b.rows.data().data(), 1, n, b.spill) != n || fflush(b.spill) != 0) {
            error_ = "cannot write the spill file " + b.path + ": " + strerror(errno) + " (full? SKQE_TMP names the folder)";
            return;
        }
        b.spilled += static_cast<int64_t>(n);
        b.rows.ClearText();
    }
    std::string error_;
    std::vector<RecLayout> layouts_;
    std::vector<Buf> bufs_;
};
