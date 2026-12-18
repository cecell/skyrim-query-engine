// skqe corpus build --full: build-db's engine over a mod collection (src/corpus.h, BuildCorpusDb). Included by
// src/db_build.cpp, inside namespace skqe, so it runs the same steps as BuildDb: the catalog and the schema it
// generates, DecodePlugin / DecodeAndWrite (every field of every record into forms, the type and child tables,
// t_form_refs, strings, subrecord_raw / _overflow), the extras that need no load order, the views and the data
// dictionary. What differs (a corpus has no load order and repeats names):
//   - every file is its own plugins row (plugin_no = its place in the listing; mod_id, rel_path, is_reference,
//     owner_no added); plugins.name is not unique; load_order and mod_index are NULL;
//   - form owners are names: owner_names(name_no, name); form_key = name_no * 2^24 + object ID, always 24 bits
//     (whether an owner is light depends on a load order); plugin_master_names lists each copy's masters by name_no
//     (plugin_masters stays empty: it names plugin_no);
//   - no winners (is_winner 0), no engine forms, no plugin_inputs (db sync refuses a corpus database);
//   - persistent refs: placed objects in a world's persistent cell are mapped to the grid cell they stand in, by their
//     DATA position (ref_cells, through grid_cells).

namespace {

const char kCorpusSchema[] = R"SQL(
ALTER TABLE plugins ADD COLUMN mod_id TEXT;
ALTER TABLE plugins ADD COLUMN rel_path TEXT;
ALTER TABLE plugins ADD COLUMN is_reference INTEGER NOT NULL DEFAULT 0;
ALTER TABLE plugins ADD COLUMN owner_no INTEGER;
-- Every plugin name seen as a form owner (a copy's own name or a master it names), once in any case.
CREATE TABLE owner_names(
  name_no INTEGER PRIMARY KEY,
  name    TEXT NOT NULL UNIQUE COLLATE NOCASE
);
CREATE TABLE plugin_master_names(
  plugin_no INTEGER NOT NULL REFERENCES plugins,
  idx       INTEGER NOT NULL,
  name_no   INTEGER NOT NULL REFERENCES owner_names,
  PRIMARY KEY(plugin_no, idx)
) WITHOUT ROWID;
)SQL";

// The views of a corpus database: kViews' readable keys by owner name; its flag views as they are.
std::string CorpusViews() {
    std::string sql = R"SQL(
CREATE VIEW forms_v AS
SELECT f.form_key,
       o.name || ':' || printf('%06X', f.form_key & 16777215) AS form,
       r.name AS recorded_in, r.mod_id, r.rel_path,
       f.type, f.edid, f.flags,
       f.flags & 32 <> 0 AS is_deleted,
       (f.form_key >> 24) <> r.owner_no AS is_override,
       f.parent_key, f.form_version, f.plugin_no, f.id
FROM forms f
JOIN owner_names o ON o.name_no = f.form_key >> 24
JOIN plugins r ON r.plugin_no = f.plugin_no;

CREATE VIEW form_refs_v AS
SELECT s.name || ':' || printf('%06X', f.form_key & 16777215) AS form,
       c.name AS recorded_in, c.rel_path,
       p.type, p.path,
       t.name || ':' || printf('%06X', r.ref_key & 16777215) AS ref,
       f.form_key, f.plugin_no, r.ref_key, r.form_id
FROM t_form_refs r
JOIN forms f ON f.id = r.form_id
JOIN ref_paths p USING (path_id)
JOIN owner_names s ON s.name_no = f.form_key >> 24
JOIN owner_names t ON t.name_no = r.ref_key >> 24
JOIN plugins c ON c.plugin_no = f.plugin_no;
)SQL";
    const std::string views = kViews;
    const size_t a = views.find("-- Record header flag names");
    const size_t b = views.find("-- The shell extension's columns");
    if (a != std::string::npos && b != std::string::npos && b > a) sql += views.substr(a, b - a);
    return sql;
}

// A type table's column by its export path ("XCLC.x"), quoted; empty when the schema has none.
std::string ColumnByPath(const TableDef& t, const char* path) {
    for (const auto& c : t.columns)
        if (c.path == path) return Quote(c.name);
    return std::string();
}

const TableDef* TypeTableOf(const Schema& schema, const std::string& rt) {
    const int tt = schema.TypeTable(rt);
    return tt >= 0 ? &schema.tables()[tt] : nullptr;
}

// grid_cells (which CELL each grid position of a world is), persistent_cells, ref_cells (the placed objects of each
// world's persistent cell, by position) and the indexes the cell and form queries use.
bool BuildCorpusCellTables(Db& db, const Schema& schema, std::string* error) {
    const TableDef* cell = TypeTableOf(schema, "CELL");
    const std::string gx = cell ? ColumnByPath(*cell, "XCLC.x") : "", gy = cell ? ColumnByPath(*cell, "XCLC.y") : "";
    if (gx.empty() || gy.empty()) {
        *error = "the schema has no CELL XCLC.x / XCLC.y columns";
        return false;
    }
    const std::string cellT = Quote(cell->PhysicalName());
    std::string sql = R"SQL(
CREATE INDEX forms_parent_type ON forms(parent_key, type) WHERE parent_key IS NOT NULL;
CREATE INDEX plugins_name ON plugins(name);
CREATE INDEX plugins_mod ON plugins(mod_id);
CREATE INDEX plugins_rel_path ON plugins(rel_path);
-- A world's persistent cell: a CELL in a world, flagged persistent (0x400), with no grid or grid 0,0. (A plugin keeps
-- it right in the world's children group; the flag and grid say the same for every corpus copy but two malformed
-- ones, which a group-depth reading of the files showed.)
CREATE TABLE persistent_cells(cell_key INTEGER PRIMARY KEY, world_key INTEGER NOT NULL);
INSERT OR IGNORE INTO persistent_cells
SELECT f.form_key, f.parent_key FROM forms f JOIN )SQL" + cellT + R"SQL( c ON c.id = f.id
WHERE f.type = 'CELL' AND f.parent_key IS NOT NULL AND f.flags & 1024
  AND (c.)SQL" + gx + R"SQL( IS NULL OR (c.)SQL" + gx + R"SQL( = 0 AND c.)SQL" + gy + R"SQL( = 0));
-- Which cell each grid position of a world is: one per (world, x, y), a reference copy's first, then the cell's own
-- plugin's, then the one with the most copies.
CREATE TABLE grid_cells(world_key INTEGER NOT NULL, grid_x INTEGER NOT NULL, grid_y INTEGER NOT NULL,
  cell_key INTEGER NOT NULL, PRIMARY KEY(world_key, grid_x, grid_y)) WITHOUT ROWID;
INSERT INTO grid_cells
WITH c AS (
  SELECT f.parent_key AS world_key, c.)SQL" + gx + R"SQL( AS gx, c.)SQL" + gy + R"SQL( AS gy, f.form_key AS cell_key,
         max(p.is_reference) AS ref, max(p.owner_no = f.form_key >> 24) AS own, count(*) AS n
  FROM forms f JOIN )SQL" + cellT + R"SQL( c ON c.id = f.id JOIN plugins p ON p.plugin_no = f.plugin_no
  WHERE f.type = 'CELL' AND f.parent_key IS NOT NULL AND c.)SQL" + gx + R"SQL( IS NOT NULL
    AND f.form_key NOT IN (SELECT cell_key FROM persistent_cells)
  GROUP BY 1, 2, 3, 4),
r AS (SELECT *, row_number() OVER (PARTITION BY world_key, gx, gy ORDER BY ref DESC, own DESC, n DESC, cell_key) AS k FROM c)
SELECT world_key, gx, gy, cell_key FROM r WHERE k = 1;
-- Placed objects of a world's persistent cell, with their position, the grid it falls in, and that grid's cell
-- (NULL when no copy of the world has a cell there).
CREATE TABLE ref_cells(form_id INTEGER PRIMARY KEY, world_key INTEGER NOT NULL, x REAL, y REAL,
  grid_x INTEGER, grid_y INTEGER, cell_key INTEGER);
)SQL";
    for (const auto& rt : kPlacedTypes) {
        const TableDef* t = TypeTableOf(schema, rt);
        if (!t) continue;
        const std::string px = ColumnByPath(*t, "DATA.pos_x"), py = ColumnByPath(*t, "DATA.pos_y");
        if (px.empty() || py.empty()) continue;
        sql += "INSERT INTO ref_cells(form_id, world_key, x, y, grid_x, grid_y) SELECT f.id, pc.world_key, t." + px + ", t." +
               py + ", CAST(floor(t." + px + " / 4096.0) AS INTEGER), CAST(floor(t." + py + " / 4096.0) AS INTEGER) FROM " +
               "persistent_cells pc JOIN forms f ON f.parent_key = pc.cell_key AND f.type = '" + rt + "' JOIN " +
               Quote(t->PhysicalName()) + " t ON t.id = f.id WHERE t." + px + " IS NOT NULL AND t." + py + " IS NOT NULL;\n";
    }
    sql += R"SQL(
UPDATE ref_cells SET cell_key = g.cell_key FROM grid_cells g
WHERE g.world_key = ref_cells.world_key AND g.grid_x = ref_cells.grid_x AND g.grid_y = ref_cells.grid_y;
CREATE INDEX ref_cells_cell ON ref_cells(cell_key) WHERE cell_key IS NOT NULL;
)SQL";
    return db.Exec(sql, error);
}

const char* kCorpusTables[][2] = {
    {"owner_names", "Corpus: every plugin name seen as a form owner, once in any case. form_key >> 24 = name_no."},
    {"plugin_master_names", "Corpus: each copy's masters, in order, by owner_names.name_no."},
    {"persistent_cells", "Corpus: each world's persistent cell (a CELL in a world flagged persistent, grid none or 0,0)."},
    {"grid_cells", "Corpus: which CELL each grid position of each world is (a reference copy's first)."},
    {"ref_cells", "Corpus: placed objects of a world's persistent cell, with their position, grid and the grid's cell "
                  "(floor(x / 4096), floor(y / 4096)); form_id = forms.id."},
};

}  // namespace

CorpusDbResult BuildCorpusDb(const CorpusDbOptions& opt) {
    CorpusDbResult res;
    std::string* error = &res.error;
    const Logger say(opt.quiet);
    if (std::string why; !MayBuildDatabase(opt.out, {L".building"}, {opt.patterns, SettingsFile()}, &why)) {
        res.error = why + "; nothing was written";
        return res;
    }

    PatternCatalog catalog;
    std::string inputsHash;
    if (!LoadCatalog(opt.patterns, &catalog, error, &inputsHash)) return res;
    Schema schema;
    schema.Build(catalog, UsableName);

    // The files: the reference plugins first, then the corpus by path (or an even sample of it).
    std::vector<CorpusFile> files;
    if (!CorpusListFiles(opt.in, opt.reference, opt.quiet, &files, error)) return res;
    if (opt.sample > 0) {
        std::vector<CorpusFile> kept;
        std::vector<CorpusFile> corpus;
        for (auto& f : files) (f.reference ? kept : corpus).push_back(std::move(f));
        const size_t n = std::min(corpus.size(), static_cast<size_t>(opt.sample));
        for (size_t i = 0; i < n; ++i) kept.push_back(std::move(corpus[i * corpus.size() / n]));
        files = std::move(kept);
    }
    if (files.size() >= static_cast<size_t>(kFormIdBase / kFormIdSpan)) {
        *error = "too many plugin files for forms.id (" + std::to_string(files.size()) + ")";
        return res;
    }

    // Phase 1: every header (masters, facts), in parallel.
    std::vector<PluginInfo> all(files.size());
    for (size_t i = 0; i < files.size(); ++i) {
        PluginInfo& p = all[i];
        p.no = static_cast<int>(i);
        p.path = files[i].path;
        p.name = Utf8(p.path.substr(p.path.find_last_of(L"\\/") + 1));
    }
    {
        std::atomic<size_t> next{0};
        std::vector<std::thread> pool;
        for (int t = 0; t < 16; ++t)
            pool.emplace_back([&] {
                for (size_t i; (i = next++) < all.size();) ReadHeader(&all[i]);
            });
        for (auto& t : pool) t.join();
    }
    // Owner names, numbered from 1 (the reference plugins' own names first).
    std::unordered_map<std::string, int> nameNo;
    std::vector<std::string> names;  // [name_no - 1]
    auto ownerOf = [&](const std::string& name) {
        auto [it, fresh] = nameNo.emplace(Lower(name), static_cast<int>(names.size()) + 1);
        if (fresh) names.push_back(name);
        return it->second;
    };
    for (auto& p : all) {
        p.ownerNo = ownerOf(p.name);
        for (const auto& m : p.masters) p.masterOwnerNos.push_back(ownerOf(m));
        res.inputBytes += p.size;
        (files[static_cast<size_t>(p.no)].reference ? res.referencePlugins : res.plugins)++;
    }
    say("corpus: %lld copies + %lld reference plugins, %.1f GB, %zu owner names", static_cast<long long>(res.plugins),
        static_cast<long long>(res.referencePlugins), res.inputBytes / 1e9, names.size());

    std::wstring tmp = opt.out + L".building";
    platform::RemoveFile(tmp);
    std::vector<int> failed;
    {
        Db db;
        if (!db.Open(tmp, error)) return res;
        sqlite3_busy_timeout(db.raw(), kBuildBusyMs);
        std::string schemaSql = kSchema;
        const std::string uniqueName = "name           TEXT NOT NULL UNIQUE COLLATE NOCASE,";
        const size_t at = schemaSql.find(uniqueName);
        if (at == std::string::npos) {
            *error = "the plugins table changed: corpus mode needs updating";
            return res;
        }
        schemaSql.replace(at, uniqueName.size(), "name           TEXT NOT NULL COLLATE NOCASE,");
        if (!db.Exec("PRAGMA page_size=8192; PRAGMA journal_mode=OFF; PRAGMA synchronous=OFF;"
                     "PRAGMA locking_mode=EXCLUSIVE; PRAGMA temp_store=MEMORY; PRAGMA cache_size=-1048576; PRAGMA threads=8;",
                     error) ||
            !db.Exec(schemaSql, error) || !db.Exec(kCorpusSchema, error) || !db.Exec("BEGIN", error) ||
            !LoadReference(db, opt.patterns, error, &inputsHash) || !CreateDataTables(db, schema, error))
            return res;
        RowSink sink;
        if (!sink.Prepare(db, schema, error)) return res;
        {
            Stmt insName{db.Prepare("INSERT INTO owner_names VALUES(?,?)", error)};
            Stmt insPlugin{db.Prepare(
                "INSERT INTO plugins(plugin_no, name, load_order, mod_index, is_light, is_master, is_localized, header_flags,"
                " hedr_version, num_records, next_object_id, author, description, file_exists, path, size, mtime, mod_id,"
                " rel_path, is_reference, owner_no) VALUES(?,?,NULL,NULL,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)", error)};
            Stmt insMaster{db.Prepare("INSERT INTO plugin_master_names VALUES(?,?,?)", error)};
            if (!insName.st || !insPlugin.st || !insMaster.st) return res;
            for (size_t i = 0; i < names.size(); ++i) insName.Int(1, static_cast<int64_t>(i) + 1).Text(2, names[i]).Run();
            for (const auto& p : all) {
                const CorpusFile& f = files[static_cast<size_t>(p.no)];
                std::wstring shown = p.path.compare(0, 4, L"\\\\?\\") == 0 ? p.path.substr(4) : p.path;
                insPlugin.Int(1, p.no).Text(2, p.name).Int(3, p.light).Int(4, p.master).Int(5, p.localized);
                if (p.exists) insPlugin.Int(6, p.flags).Real(7, p.hedrVersion).Int(8, p.numRecords).Int(9, p.nextObjectId).Text(10, p.author).Text(11, p.description);
                else insPlugin.Null(6).Null(7).Null(8).Null(9).Null(10).Null(11);
                insPlugin.Int(12, p.exists).Text(13, Utf8(shown));
                if (p.exists) insPlugin.Int(14, p.size).Int(15, p.mtime);
                else insPlugin.Null(14).Null(15);
                if (f.modId.empty()) insPlugin.Null(16);
                else insPlugin.Text(16, f.modId);
                insPlugin.Text(17, f.relPath).Int(18, f.reference ? 1 : 0).Int(19, p.ownerNo);
                if (!insPlugin.Run()) {
                    *error = db.Message();
                    return res;
                }
                for (size_t k = 0; k < p.masterOwnerNos.size(); ++k)
                    insMaster.Int(1, p.no).Int(2, static_cast<int64_t>(k)).Int(3, p.masterOwnerNos[k]).Run();
            }
        }

        // Phase 2: build-db's decode workers -> this thread writes.
        std::vector<int> work;
        for (const auto& p : all) work.push_back(p.no);
        DecodeRun run;
        const int threads = opt.threads > 0 ? std::min(opt.threads, 16)
                                            : std::max(1, std::min(16, static_cast<int>(std::thread::hardware_concurrency()) - 1));
        // A thread reports the decode's progress meanwhile (DecodeAndWrite reports only at the end).
        std::atomic<bool> decoding{true};
        std::thread progress([&] {
            int ticks = 0;
            while (decoding) {
                platform::SleepMs(250);
                if (++ticks % 240 || opt.quiet) continue;  // every minute
                platform::FileInfo a;
                const int64_t bytes = platform::Stat(tmp, &a) ? static_cast<int64_t>(a.size) : 0;
                say("decoding: %zu of %zu plugins written, database %.1f GB", run.done, all.size(), bytes / 1e9);
            }
        });
        // Every field of every record: the optional modules (navmesh, landscape, ...) too.
        std::set<std::string> modules;
        for (const auto& m : Schema::Modules()) modules.insert(m.first);
        const bool decoded = DecodeAndWrite(db, sink, all, {}, work, opt.language, catalog, schema, modules, false, threads,
                                            say, &run, error);
        decoding = false;
        progress.join();
        if (!decoded) return res;
        failed = run.failed;
        for (int no : failed) {
            std::string del = "DELETE FROM forms WHERE plugin_no=" + std::to_string(no) + ";" +
                              "DELETE FROM strings WHERE plugin_no=" + std::to_string(no) + ";" + DeleteDataRows(schema, no) +
                              "DELETE FROM subrecord_overflow WHERE plugin_no=" + std::to_string(no) + ";" +
                              "DELETE FROM subrecord_raw WHERE plugin_no=" + std::to_string(no) + ";";
            if (!db.Exec(del, error)) return res;
        }
        if (!ResolveCoed(db, sink, failed, error)) return res;
        res.forms = run.forms;
        res.strings = run.strings;
        res.fieldRows = sink.rows;
        res.refs = sink.refs;
        say("wrote %lld forms, %lld field rows, %lld references, %lld strings from %zu plugins (%zu failed)",
            static_cast<long long>(res.forms), static_cast<long long>(res.fieldRows), static_cast<long long>(res.refs),
            static_cast<long long>(res.strings), run.done, failed.size());

        // The extras that need no load order. forms_parent_type (BuildCorpusCellTables) serves what idx_forms_parent
        // would.
        const std::set<std::string> extras = {"idx_forms_key", "idx_forms_plugin", "idx_forms_type", "idx_forms_edid",
                                              "idx_forms_flags", "idx_leftovers", "idx_refs_to", "asset_refs",
                                              "idx_asset_refs", "fts_names"};
        if (!FillAssetNameTables(db, schema, false, error)) return res;
        ExtraContext ctx{db, schema, catalog, threads};
        if (!BuildExtras(ctx, extras, [&](const char* name) { say("%s", name); }, error)) return res;
        if (!BuildCorpusCellTables(db, schema, error)) return res;
        say("cell tables");
        const bool tes4FormVersion = schema.TypeTable("TES4") >= 0;
        if (tes4FormVersion) {
            if (!db.Exec("ALTER TABLE t_tes4 ADD COLUMN form_version INTEGER", error)) return res;
            Stmt up{db.Prepare("UPDATE t_tes4 SET form_version = ? WHERE plugin_no = ?", error)};
            if (!up.st) return res;
            for (const auto& p : all)
                if (p.hasFormVersion) up.Int(1, p.formVersion).Int(2, p.no).Run();
        }
        if (!WriteViewsAndDictionary(db, schema, catalog, tes4FormVersion, CorpusViews(), false, error)) return res;
        {
            Stmt insT{db.Prepare("INSERT INTO st_tables VALUES(?,?,?,?,?,?,?)", error)};
            if (!insT.st) return res;
            for (const auto& ct : kCorpusTables) insT.Text(1, ct[0]).Text(2, "corpus").Null(3).Null(4).Null(5).Text(6, ct[1]).Text(7, ct[0]).Run();
            if (!db.Exec("INSERT OR IGNORE INTO st_columns SELECT m.table_name, p.name, p.cid, p.type, NULL, NULL, NULL, NULL,"
                         " NULL, NULL, NULL, NULL, NULL FROM st_tables m, pragma_table_info(m.table_name) p WHERE m.kind = 'corpus';"
                         "INSERT OR IGNORE INTO st_columns SELECT 'plugins', p.name, p.cid, p.type, NULL, NULL, NULL, NULL,"
                         " NULL, NULL, NULL, NULL, NULL FROM pragma_table_info('plugins') p;",
                         error))
                return res;
        }

        Stmt meta{db.Prepare("INSERT INTO skqe_meta VALUES(?,?)", error)};
        auto putMeta = [&](const char* k, const std::string& v) { meta.Text(1, k).Text(2, v).Run(); };
        putMeta("schema_version", std::to_string(kSchemaVersion));
        putMeta("built_by", "skqe corpus build --full");
        putMeta("built_at", NowIso());
        putMeta("sqlite_version", sqlite3_libversion());
        putMeta("corpus_root", Utf8(opt.in));
        putMeta("corpus_reference", Utf8(opt.reference));
        if (opt.sample > 0) putMeta("corpus_sample", std::to_string(opt.sample));
        putMeta("language", opt.language);
        putMeta("inputs_hash", InputsHash(inputsHash));
        putMeta("key_scheme", "form_key = owner_names.name_no * 16777216 + object id (24 bits; owners by name, no load order)");
        putMeta("id_scheme", "forms.id = 2^40 + plugin_no * 2^24 + the record's index in its plugin");
        putMeta("child_tables", "without_rowid");
        std::string skipped;
        for (const auto& e : kExtras)
            if (!extras.count(e.name)) skipped += (skipped.empty() ? "" : ",") + std::string(e.name);
        putMeta("modules_not_built", skipped);
        putMeta("plugins_failed", std::to_string(failed.size()));
        {
            if (!db.Exec(kVersionTable, error)) return res;
            const std::string by = std::string("skqe ") + SKQE_VERSION + " corpus build --full", when = NowIso();
            Stmt v{db.Prepare("INSERT INTO skqe_version VALUES(?,?,?,?,?,?)", error)};
            v.Text(1, by).Text(2, when).Text(3, by).Text(4, when).Int(5, kSchemaVersion).Int(6, kDmlVersion).Run();
        }
        Stmt mod{db.Prepare("INSERT INTO skqe_modules VALUES(?, ?, NULL)", error)};
        mod.Text(1, "core").Text(2, NowIso()).Run();
        for (const auto& m : modules) mod.Text(1, m).Text(2, NowIso()).Run();
        for (const auto& e : extras) mod.Text(1, e).Text(2, NowIso()).Run();
        mod.Text(1, "corpus").Text(2, NowIso()).Run();
        {
            Stmt q{db.Prepare("SELECT count(*), count(cell_key) FROM ref_cells", error)};
            if (q.st && sqlite3_step(q.st) == SQLITE_ROW) {
                res.refCells = sqlite3_column_int64(q.st, 0);
                res.refCellsMapped = sqlite3_column_int64(q.st, 1);
            }
        }
        {
            Stmt q{db.Prepare("SELECT rel_path, load_error FROM plugins WHERE load_error IS NOT NULL ORDER BY rel_path", error)};
            while (q.st && sqlite3_step(q.st) == SQLITE_ROW)
                res.failed.emplace_back(reinterpret_cast<const char*>(sqlite3_column_text(q.st, 0)),
                                        reinterpret_cast<const char*>(sqlite3_column_text(q.st, 1)));
        }
        // ANALYZE samples each index (a full ANALYZE reads every one of a corpus' indexes end to end).
        if (!db.Exec("COMMIT; PRAGMA analysis_limit=1000; ANALYZE main;", error)) return res;
        say("committed");
    }
    if (!platform::MoveReplacing(tmp, opt.out)) {
        *error = "cannot replace " + Utf8(opt.out) + " (open in another program?)";
        return res;
    }
    platform::FileInfo a;
    if (platform::Stat(opt.out, &a)) res.dbBytes = static_cast<int64_t>(a.size);
    res.seconds = say.Seconds();
    say("done: %s", Utf8(opt.out).c_str());
    return res;
}

// ---- One plugin, decoded for a sink (src/corpus_decode.h: skqe corpus add) ----

CorpusHeader CorpusReadHeader(const std::wstring& path) {
    PluginInfo p;
    p.path = path;
    p.name = Utf8(path.substr(path.find_last_of(L"\\/") + 1));
    CorpusHeader h;
    h.read = ReadHeader(&p);
    h.exists = p.exists;
    h.size = p.size;
    h.master = p.master;
    h.light = p.light;
    h.localized = p.localized;
    h.flags = p.flags;
    h.hasFormVersion = p.hasFormVersion;
    h.formVersion = p.formVersion;
    h.hedrVersion = p.hedrVersion;
    h.numRecords = p.numRecords;
    h.nextObjectId = p.nextObjectId;
    h.author = p.author;
    h.description = p.description;
    h.masters = p.masters;
    return h;
}

void CorpusSchema(const PatternCatalog& catalog, Schema* schema) { schema->Build(catalog, UsableName); }

namespace {

// A type or child table's columns that hold file paths (build-db's asset_refs, BuildAssetRefs): where each column's
// value sits in a row's cells and how its names are read.
struct AssetCol {
    size_t cell;
    std::string field;
    const char* root;
    bool vmad, fragments, text;
};

std::vector<std::vector<AssetCol>> AssetColumns(const Schema& schema) {
    std::vector<std::vector<AssetCol>> out(schema.tables().size());
    for (size_t t = 0; t < schema.tables().size(); ++t) {
        const TableDef& td = schema.tables()[t];
        // Cells: the key (forms.id or plugin_no), the child row's n for a child table, then the columns.
        const size_t first = td.fs.empty() || td.IsHeader() ? 1 : 2;
        for (size_t k = 0; k < td.columns.size(); ++k) {
            const ColumnDef& col = td.columns[k];
            AssetCol a;
            if (!AssetColumn(td, col, &a.field, &a.root, &a.vmad)) continue;
            a.cell = first + k;
            a.fragments = col.path == "VMAD[4]";
            a.text = col.kind == "text";
            out[t].push_back(a);
        }
    }
    return out;
}

// The columns FillAssetNameTables reads (build-db schema 20's t_stat_mnam and t_vmad_scripts): STAT.MNAM and every VMAD
// script list, with the extended reading (AssetColumn's `extended`), JSON columns only.
struct NameCol {
    size_t cell;
    const ColumnDef* col;
    const char* root;
    bool vmad;
    std::string source;  // the physical column: t_acti.vmad_scripts
};

std::vector<std::vector<NameCol>> NameColumns(const Schema& schema) {
    std::vector<std::vector<NameCol>> out(schema.tables().size());
    for (size_t t = 0; t < schema.tables().size(); ++t) {
        const TableDef& td = schema.tables()[t];
        if (td.IsHeader()) continue;
        const size_t first = td.fs.empty() ? 1 : 2;
        for (size_t k = 0; k < td.columns.size(); ++k) {
            const ColumnDef& col = td.columns[k];
            std::string field;
            const char* root = nullptr;
            bool vmad = false;
            if (!AssetColumn(td, col, &field, &root, &vmad, true) || col.kind == "text") continue;
            const bool isMnam = td.rt == "STAT" && td.fs.empty() && field == "MNAM";
            if (!vmad && !isMnam) continue;
            out[t].push_back({first + k, &col, root, vmad, td.PhysicalName() + "." + col.name});
        }
    }
    return out;
}

// A cell as SQLite's sqlite3_column_text would give it back (what BuildAssetRefs reads).
bool CellText(const Cell& c, std::string* out) {
    switch (c.t) {
        case Cell::T::Text:
        case Cell::T::Blob: *out = c.s; return true;
        case Cell::T::Int: *out = std::to_string(c.i); return true;
        case Cell::T::Real: {
            char buf[64];
            snprintf(buf, sizeof(buf), "%.15g", c.d);
            *out = buf;
            if (out->find_first_of(".eEn") == std::string::npos) *out += ".0";
            return true;
        }
        default: return false;
    }
}

}  // namespace

CorpusDecodeResult DecodeCorpusPlugin(const CorpusDecodeInput& in, const PatternCatalog& catalog, const Schema& schema,
                                      CorpusDecodeSink* sink) {
    CorpusDecodeResult res;
    std::vector<PluginInfo> all(1);
    PluginInfo& info = all[0];
    info.no = 0;
    info.path = in.path;
    info.name = Utf8(in.path.substr(in.path.find_last_of(L"\\/") + 1));
    info.ownerNo = in.ownerNo;
    info.masterOwnerNos = in.masterOwnerNos;
    const std::unordered_map<std::string, int> noByName;
    // Every field of every record: the optional modules too, as corpus build --full decodes them.
    std::set<std::string> modules;
    for (const auto& m : Schema::Modules()) modules.insert(m.first);

    BatchQueue queue;
    queue.SetProducers(1);
    std::thread worker([&] {
        std::string failure;
        try {
            DecodePlugin(info, all, noByName, in.language, catalog, schema, modules, true, false, &queue);
        } catch (const std::exception& e) {
            failure = e.what();
        } catch (...) {
            failure = "unexpected error";
        }
        if (!failure.empty()) {
            Batch fail;
            fail.last = true;
            fail.error = "failed while decoding: " + failure;
            queue.Push(std::move(fail));
        }
        queue.ProducerDone();
    });

    const std::vector<std::vector<AssetCol>> assetCols = AssetColumns(schema);
    const std::vector<std::vector<NameCol>> nameCols = NameColumns(schema);
    std::vector<AssetName> assetNames;
    const int64_t idBase = FormRowId(0, 0);
    auto indexOf = [&](int64_t id) { return static_cast<uint32_t>(id - idBase); };
    std::unordered_map<int64_t, std::string> typeOf;  // form key -> record type (COED owners in this plugin)
    std::vector<std::vector<Cell>> coed;
    std::vector<std::string> names;
    std::set<std::string> seen;
    std::string text;
    std::string consumerError;  // the sink or this loop failed (out of memory): the rest is drained, not consumed
    auto consume = [&](Batch& b) {
        for (const auto& f : b.forms) {
            CorpusDecodedForm d;
            d.index = indexOf(f.id);
            d.key = f.key;
            d.storedId = f.storedId;
            d.flags = f.flags;
            d.formVersion = f.formVersion;
            memcpy(d.type, f.type, 4);
            d.parent = f.parent;
            d.edid = f.edid;
            typeOf[f.key] = std::string(f.type, 4);  // copies of one key differ in type only in broken files: the last wins
            sink->Form(d);
        }
        for (uint32_t i : b.inflateFailed) sink->InflateFailed(i);
        for (const auto& s : b.strings) sink->String(s.kind, s.id, s.text);
        for (const auto& r : b.rows) {
            switch (r.table) {
                case kRefsTable:  // forms.id, n, ref_key, type, path
                    sink->Ref(indexOf(r.cells[0].i), r.cells[2].i, r.cells[3].s, r.cells[4].s);
                    continue;
                case kCoedTable: coed.push_back(r.cells); continue;
                case kRawTable:  // form_key, plugin_no, type, sig, idx, bytes, reason
                    sink->Raw(r.cells[0].i, r.cells[2].s, r.cells[3].s, r.cells[6].s);
                    sink->FieldRow(-2, r.cells);
                    continue;
                case kOverflowTable: sink->FieldRow(-1, r.cells); continue;
                default: break;
            }
            if (r.table < 0) continue;
            sink->FieldRow(r.table, r.cells);
            const TableDef& td = schema.tables()[static_cast<size_t>(r.table)];
            if (td.IsHeader()) continue;  // the TES4 header: not a form (BuildAssetRefs keys its rows 0)
            // The older reading of build-db's asset_refs (AssetColumn without `extended`, a distinct name once per cell, no .xwm
            // alternative rows, no DEBR / LENS / WRLD / RGDL fields): what the PostgreSQL corpus holds. BuildCorpusDb (the SQLite
            // corpus) fills asset_refs with BuildAssetRefs instead (schema 20), so the two differ; see corpus.h.
            for (const AssetCol& a : assetCols[static_cast<size_t>(r.table)]) {
                if (a.cell >= r.cells.size() || !CellText(r.cells[a.cell], &text)) continue;
                names.clear();
                if (a.vmad || !a.text) {
                    Value v;
                    std::string ignored;
                    if (text.empty() || text[0] != '[' || !ParseJson(text, &v, &ignored)) continue;
                    if (a.vmad) ScriptNames(v, a.fragments, &names);
                    else Strings(v, &names);
                } else {
                    names.push_back(text);
                }
                seen.clear();
                for (const auto& n : names) {
                    std::string p = assets::NormalizeAssetPath(n, a.root);
                    if (p.empty() || p == a.root) continue;
                    if (a.vmad) p += ".pex";
                    if (!seen.insert(p).second) continue;
                    sink->Asset(indexOf(r.cells[0].i), td.rt, a.field, p);
                }
            }
            // stat_mnam / vmad_scripts: one row per name, as FillAssetNameTables makes them from the stored cell.
            for (const NameCol& a : nameCols[static_cast<size_t>(r.table)]) {
                if (a.cell >= r.cells.size() || !CellText(r.cells[a.cell], &text)) continue;
                const int64_t rowIdx = td.fs.empty() || r.cells.size() < 2 ? 0 : r.cells[1].i;
                CellAssetNames(text.c_str(), td, *a.col, a.root, a.vmad, rowIdx, &assetNames);
                for (const AssetName& an : assetNames)
                    sink->AssetName(indexOf(r.cells[0].i), !a.vmad, a.source, an.idx, an.raw, an.path);
            }
        }
    };
    Batch b;
    while (queue.Pop(&b)) {
        if (consumerError.empty()) {
            try {
                consume(b);
            } catch (const std::exception& e) {
                consumerError = e.what();
            } catch (...) {
                consumerError = "unexpected error";
            }
        }
        if (b.last) {
            if (!b.error.empty()) res.error = b.error;
            res.records = b.formCount;
            res.crc32 = b.crc;
        }
    }
    worker.join();
    if (!consumerError.empty() && res.error.empty()) res.error = "failed while decoding: " + consumerError;
    // Reading errors are not verdicts about the bytes: Plugin::Open's "cannot open / cannot read the file", an
    // exception while decoding (out of memory, say), and a master list that changed between two reads.
    if (!res.error.empty())
        res.transient = res.error == "cannot open the file" || res.error == "cannot read the file" ||
                        res.error.rfind("failed while decoding", 0) == 0 ||
                        res.error == "its master list does not read the same twice";
    if (!res.error.empty()) return res;
    // ResolveCoed with this plugin's forms: +4 is a Global's FormID when the owner is an NPC_.
    for (const auto& c : coed) {
        auto it = typeOf.find(c[2].i);
        const uint32_t owner = static_cast<uint32_t>(c[2].i & 0xFFFFFF) | 1;
        const uint32_t second = static_cast<uint32_t>(c[5].i);
        if (CoedSecondKind(owner, it == typeOf.end() ? std::string() : it->second, second) != CoedSecond::Global) continue;
        sink->Ref(indexOf(c[0].i), c[3].i, c[4].s, kCoedGlobalOrRankPath);
    }
    return res;
}
