// skqe db sync: brings a build-db database up to date with its Data folder and
// load order in place, so that it holds what a fresh build of the same inputs
// holds (plugin numbers, row ids and ANALYZE statistics apart).
//
// Included at the end of db_build.cpp: it reuses the build's own steps
// (ResolvePlugins, InsertPluginRows, DecodeAndWrite, the extras in their
// partial mode), so a synced plugin's rows come from the same code as a
// build's.
//
// How it stays fast:
// - plugin_no is stable per plugin name (a new plugin gets the next free
//   number), so a reorder or an added plugin re-keys nothing. Load order is
//   plugins.load_order.
// - A plugin's rows are removed by its forms.id range (kFormIdBase + plugin_no
//   * 2^24 ...): a primary key range in each physical type and child table and
//   in t_form_refs, never a scan for plugin_no.
// - Derived data is recomputed only where it can change: winners of the form
//   keys whose occurrences changed or whose plugins moved relative to each
//   other; fts_names, asset_refs, eslable, deleted of the decoded plugins;
//   invalid_refs of the references to keys that appeared or disappeared.
// - When the change is too big for that to win (a mode switch), or the
//   database can't be compared (another schema, catalog or Data folder), it
//   builds fresh instead, and says why.

namespace {

struct OldPlugin {
    int no = 0;
    std::string name;
    bool loaded = false;  // load_order >= 0
    int loadOrder = INT_MIN;  // INT_MIN = NULL
    bool light = false, exists = false;
    int64_t size = 0;
    bool hasCrc = false, hasCount = false, hasError = false, hasInputs = false;
    int64_t crc = 0, formCount = 0, fileTime = 0;
    std::string loadError, stringsStamp;
};

std::string MetaValue(Db& db, const char* key) {
    std::string e, v;
    Stmt q{db.Prepare("SELECT value FROM skqe_meta WHERE key=?", &e)};
    if (!q.st) return v;
    q.Text(1, key);
    if (sqlite3_step(q.st) == SQLITE_ROW && sqlite3_column_text(q.st, 0))
        v = reinterpret_cast<const char*>(sqlite3_column_text(q.st, 0));
    return v;
}

bool HasObject(Db& db, const char* type, const std::string& name) {
    std::string e;
    Stmt q{db.Prepare("SELECT 1 FROM sqlite_master WHERE type=? AND name=?", &e)};
    if (!q.st) return false;
    q.Text(1, type).Text(2, name);
    return sqlite3_step(q.st) == SQLITE_ROW;
}

int64_t QueryInt(Db& db, const std::string& sql, int64_t fallback = -1) {
    std::string e;
    Stmt q{db.Prepare(sql.c_str(), &e)};
    if (!q.st || sqlite3_step(q.st) != SQLITE_ROW) return fallback;
    return sqlite3_column_int64(q.st, 0);
}

// The CRC-32 of a whole file (as DecodePlugin computes it), or -1.
int64_t FileCrc(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return -1;
    LARGE_INTEGER size{};
    GetFileSizeEx(h, &size);
    int64_t result = -1;
    HANDLE m = size.QuadPart > 0 ? CreateFileMappingW(h, nullptr, PAGE_READONLY, 0, 0, nullptr) : nullptr;
    if (m) {
        if (const void* v = MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0)) {
            result = Crc32(static_cast<const uint8_t*>(v), static_cast<size_t>(size.QuadPart));
            UnmapViewOfFile(v);
        }
        CloseHandle(m);
    } else if (size.QuadPart == 0) {
        result = Crc32(nullptr, 0);
    }
    CloseHandle(h);
    return result;
}

// Positions (into `seq`) of one longest strictly increasing subsequence.
std::vector<size_t> LongestIncreasing(const std::vector<int>& seq) {
    std::vector<size_t> tails, prev(seq.size(), SIZE_MAX);
    for (size_t i = 0; i < seq.size(); ++i) {
        size_t lo = 0, hi = tails.size();
        while (lo < hi) {
            size_t mid = (lo + hi) / 2;
            if (seq[tails[mid]] < seq[i]) lo = mid + 1;
            else hi = mid;
        }
        if (lo > 0) prev[i] = tails[lo - 1];
        if (lo == tails.size()) tails.push_back(i);
        else tails[lo] = i;
    }
    std::vector<size_t> out;
    for (size_t i = tails.empty() ? SIZE_MAX : tails.back(); i != SIZE_MAX; i = prev[i]) out.push_back(i);
    std::reverse(out.begin(), out.end());
    return out;
}

std::string JoinNames(const std::vector<std::string>& names, size_t max = 8) {
    std::string s;
    for (size_t i = 0; i < names.size() && i < max; ++i) s += (i ? ", " : "") + names[i];
    if (names.size() > max) s += ", ... (" + std::to_string(names.size()) + ")";
    return s;
}

// Removes every row of the plugins in temp table `planTable` (plugin_no):
// each one's forms.id range in the physical type and child tables and
// t_form_refs (the types come from its forms), the TES4 header tables by
// plugin_no. Their occurrences are kept in `captureTable` (form_key,
// plugin_no, type) first; the TES4 header is (0, plugin_no, 'TES4'). Extras'
// rows go too; fts entries are deleted before their form_names rows.
bool DeletePluginRows(Db& db, const Schema& schema, const std::set<std::string>& built, const std::string& planTable,
                      const std::string& captureTable, std::string* error) {
    const std::string inPlan = " IN (SELECT plugin_no FROM temp." + planTable + ")";
    const std::string occ = "(form_key, plugin_no) IN (SELECT form_key, plugin_no FROM temp." + captureTable + ")";
    if (!db.Exec("INSERT INTO temp." + captureTable + " SELECT form_key, plugin_no, type FROM forms WHERE plugin_no" + inPlan +
                     ";INSERT INTO temp." + captureTable + " SELECT 0, plugin_no, 'TES4' FROM temp." + planTable + ";",
                 error))
        return false;
    std::vector<int> nos;
    std::vector<std::pair<int, std::string>> kinds;  // (plugin_no, record type) of its forms
    {
        Stmt q{db.Prepare(("SELECT plugin_no FROM temp." + planTable).c_str(), error)};
        if (!q.st) return false;
        while (sqlite3_step(q.st) == SQLITE_ROW) nos.push_back(sqlite3_column_int(q.st, 0));
    }
    {
        Stmt q{db.Prepare(("SELECT DISTINCT plugin_no, type FROM temp." + captureTable + " WHERE type <> 'TES4'").c_str(), error)};
        if (!q.st) return false;
        while (sqlite3_step(q.st) == SQLITE_ROW)
            kinds.emplace_back(sqlite3_column_int(q.st, 0), reinterpret_cast<const char*>(sqlite3_column_text(q.st, 1)));
    }
    std::vector<std::unique_ptr<Stmt>> byRange(schema.tables().size());
    auto rangeStmt = [&](size_t t) -> Stmt* {
        if (!byRange[t]) {
            const TableDef& td = schema.tables()[t];
            auto st = std::make_unique<Stmt>();
            st->st = db.Prepare(("DELETE FROM " + Quote(td.PhysicalName()) + " WHERE " + td.KeyColumn() + " BETWEEN ?1 AND ?2").c_str(), error);
            if (!st->st) return nullptr;
            byRange[t] = std::move(st);
        }
        return byRange[t].get();
    };
    auto range = [&](Stmt* st, int no) {
        return st->Int(1, FormRowId(no, 0)).Int(2, FormRowId(no, kFormIdSpan - 1)).Run();
    };
    for (const auto& k : kinds) {
        for (size_t t = 0; t < schema.tables().size(); ++t) {
            const TableDef& td = schema.tables()[t];
            if (td.rt != k.second || td.IsHeader()) continue;
            Stmt* st = rangeStmt(t);
            if (!st || !range(st, k.first)) {
                if (st) *error = db.Message();
                return false;
            }
        }
    }
    {
        Stmt refs{db.Prepare("DELETE FROM t_form_refs WHERE form_id BETWEEN ?1 AND ?2", error)};
        if (!refs.st) return false;
        for (int no : nos)
            if (!range(&refs, no)) {
                *error = db.Message();
                return false;
            }
    }
    std::string sql;
    for (const auto& t : schema.tables())
        if (t.IsHeader()) sql += "DELETE FROM " + Quote(t.PhysicalName()) + " WHERE plugin_no" + inPlan + ";\n";
    sql += "DELETE FROM subrecord_overflow WHERE " + occ + ";\n";
    sql += "DELETE FROM subrecord_raw WHERE " + occ + ";\n";
    if (built.count("fts_names")) {
        sql += "INSERT INTO fts_names(fts_names, rowid, edid, name) SELECT 'delete', id, edid, name FROM form_names WHERE " + occ + ";\n";
        sql += "INSERT INTO fts_names_tri(fts_names_tri, rowid, edid, name) SELECT 'delete', id, edid, name FROM form_names WHERE " +
               occ + ";\n";
        sql += "DELETE FROM form_names WHERE " + occ + ";\n";
    }
    sql += "DELETE FROM forms WHERE plugin_no" + inPlan + ";\n";
    sql += "DELETE FROM strings WHERE plugin_no" + inPlan + ";\n";
    sql += "DELETE FROM rb_nodes WHERE plugin_no" + inPlan + ";\n";
    sql += "DELETE FROM rb_files WHERE plugin_no" + inPlan + ";\n";
    sql += "DELETE FROM rb_stats WHERE plugin_no" + inPlan + ";\n";
    sql += "DELETE FROM asset_refs WHERE plugin_no" + inPlan + ";\n";
    sql += "DELETE FROM invalid_refs WHERE plugin_no" + inPlan + ";\n";
    sql += "DELETE FROM itm_forms WHERE plugin_no" + inPlan + ";\n";
    sql += "DELETE FROM plugin_facts WHERE plugin_no" + inPlan + ";\n";
    return db.Exec(sql, error);
}

// invalid_refs after a sync: references to keys that appeared or disappeared
// (temp.sync_def) and the decoded plugins' references are looked at again;
// the derived columns of every row are recomputed (the table is small).
bool SyncInvalidRefs(Db& db, std::string* error) {
    return db.Exec(std::string(kFactRows) + R"SQL(
CREATE TEMP TABLE sync_def(form_key INTEGER PRIMARY KEY);
INSERT OR IGNORE INTO sync_def SELECT form_key FROM temp.sync_old WHERE form_key <> 0;
INSERT OR IGNORE INTO sync_def SELECT form_key FROM temp.sync_new WHERE form_key <> 0;
DELETE FROM invalid_refs WHERE ref_key IN (SELECT form_key FROM temp.sync_def);
INSERT INTO invalid_refs
SELECT h.form_key, h.plugin_no, r.ref_key, r.path_id, '', 0, 0 FROM temp.sync_def d
CROSS JOIN t_form_refs r ON r.ref_key = d.form_key
CROSS JOIN forms h ON h.id = r.form_id
WHERE NOT EXISTS (SELECT 1 FROM forms f WHERE f.form_key = r.ref_key);
INSERT INTO invalid_refs
SELECT h.form_key, h.plugin_no, r.ref_key, r.path_id, '', 0, 0 FROM forms h
CROSS JOIN t_form_refs r ON r.form_id = h.id
WHERE h.plugin_no IN (SELECT plugin_no FROM temp.sync_dec)
  AND r.ref_key NOT IN (SELECT form_key FROM temp.sync_def)
  AND NOT EXISTS (SELECT 1 FROM forms f WHERE f.form_key = r.ref_key);
UPDATE invalid_refs SET
  reason = CASE WHEN (SELECT o.load_order FROM plugins o WHERE o.plugin_no = invalid_refs.ref_key >> 24) IS NULL
                THEN 'missing_master' ELSE 'undefined' END,
  holder_referenced = EXISTS (SELECT 1 FROM t_form_refs x JOIN forms xf ON xf.id = x.form_id
                              WHERE x.ref_key = invalid_refs.form_key AND xf.form_key <> x.ref_key),
  holder_parent = EXISTS (SELECT 1 FROM forms h WHERE h.form_key = invalid_refs.form_key
                          AND h.plugin_no = invalid_refs.plugin_no AND h.parent_key IS NOT NULL);
DROP TABLE temp.sync_def;
WITH c AS (SELECT plugin_no, count(*) AS n, sum(holder_referenced) AS kept FROM invalid_refs GROUP BY plugin_no)
UPDATE plugin_facts SET invalid_refs = coalesce(c.kept, 0), invalid_refs_all = coalesce(c.n, 0)
FROM (SELECT p.plugin_no, c.n, c.kept FROM plugin_facts p LEFT JOIN c USING (plugin_no)) AS c
WHERE c.plugin_no = plugin_facts.plugin_no;
)SQL",
                   error);
}

// A digest of the plugin tables, to tell "nothing changed" from a sync that
// only moved or touched plugins.
std::string PluginTablesDigest(Db& db) {
    std::string out, e;
    for (const char* sql : {"SELECT * FROM plugins ORDER BY plugin_no", "SELECT * FROM plugin_masters ORDER BY plugin_no, idx",
                            "SELECT * FROM plugin_inputs ORDER BY plugin_no"}) {
        Stmt q{db.Prepare(sql, &e)};
        if (!q.st) return "?";
        while (sqlite3_step(q.st) == SQLITE_ROW) {
            for (int c = 0; c < sqlite3_column_count(q.st); ++c) {
                const unsigned char* t = sqlite3_column_text(q.st, c);
                out += t ? reinterpret_cast<const char*>(t) : "\x01";
                out += '\x02';
            }
            out += '\n';
        }
    }
    return Fingerprint(out) + std::to_string(out.size());
}

}  // namespace

int SyncDb(const SyncOptions& opt, std::string* error, SyncResult* result) {
    const Logger say(opt.quiet);
    SyncResult localResult;
    SyncResult& res = result ? *result : localResult;
    res = SyncResult();
    if (GetFileAttributesW(opt.db.c_str()) == INVALID_FILE_ATTRIBUTES) {
        *error = "no database at " + Utf8(opt.db);
        return 1;
    }

    // ---- What the database was built from ----
    BuildOptions bo;  // for the fresh build when sync can't do it, and for resolving the load order
    std::set<std::string> built;  // skqe_modules
    std::string why;              // non-empty: build fresh instead
    std::string language, dataDir, source, inputsHash, pluginsList, mo2Instance, mo2Profile, dataSource;
    PatternCatalog catalog;
    Schema schema;
    {
        Db db;
        if (!db.Open(opt.db, error)) return 1;
        if (!HasObject(db, "table", "plugins") || !HasObject(db, "table", "skqe_meta")) {
            *error = Utf8(opt.db) + " is not a build-db database";
            return 1;
        }
        {
            Stmt q{db.Prepare("SELECT name FROM skqe_modules", error)};
            if (!q.st) return 1;
            while (sqlite3_step(q.st) == SQLITE_ROW) built.insert(reinterpret_cast<const char*>(sqlite3_column_text(q.st, 0)));
        }
        if (!MetaValue(db, "corpus_root").empty()) {  // skqe corpus build --full: no load order to sync to
            *error = Utf8(opt.db) + " is a corpus database (skqe corpus build --full): build it again instead";
            return 1;
        }
        language = MetaValue(db, "language");
        if (language.empty()) language = "english";
        dataDir = MetaValue(db, "data_dir");
        source = MetaValue(db, "load_order_source");
        pluginsList = MetaValue(db, "plugins_list");
        mo2Instance = MetaValue(db, "mo2_instance");
        mo2Profile = MetaValue(db, "mo2_profile");
        dataSource = MetaValue(db, "data_source");
        inputsHash = MetaValue(db, "inputs_hash");
        // An early database (build-db --early) belongs to the build still writing it.
        const std::string state = MetaValue(db, "build_state");
        if (state == "early" || state == "superseded") {
            *error = Utf8(opt.db) + " is still being built (an early database); sync it when that build-db finishes";
            return 1;
        }
        if (state == "failed") why = "its build did not finish";
        const std::string version = MetaValue(db, "schema_version");
        if (version != std::to_string(kSchemaVersion))
            why = "the database has schema " + (version.empty() ? std::string("?") : version) + ", this skqe writes " +
                  std::to_string(kSchemaVersion);
        if (why.empty() && version == "19" && MetaValue(db, "child_tables") != "without_rowid")  // 19 once had layout variants
            why = "the database has an older schema 19 table layout (child_tables = " + MetaValue(db, "child_tables") + ")";
        const int64_t dml = QueryInt(db, "SELECT dml_version FROM skqe_version");
        if (why.empty() && dml != kDmlVersion)
            why = "the database has dml " + std::to_string(dml) + ", this skqe writes " + std::to_string(kDmlVersion);
        // The indexes sync's deletes and lookups go through. The physical tables' primary keys serve the id ranges.
        if (why.empty()) {
            for (const char* ix : {"forms_key", "forms_plugin", "form_refs_ref"})
                if (!HasObject(db, "index", ix)) why = std::string("index ") + ix + " is not built";
            if (built.count("fts_names") && !HasObject(db, "index", "form_names_key")) why = "index form_names_key is not built";
        }
    }
    // Inputs: given ones, else what the build recorded.
    bo.out = opt.db;
    bo.data = opt.data.empty() ? Widen(dataDir) : opt.data;
    bo.patterns = opt.patterns;
    bo.language = language;
    bo.threads = opt.threads;
    bo.quiet = opt.quiet;
    if (!opt.plugins.empty()) {
        bo.plugins = opt.plugins;
    } else if (!opt.loadOrderFile.empty()) {
        bo.loadOrderFile = opt.loadOrderFile;
    } else if (source == "--plugins") {
        if (pluginsList.empty()) {  // a database from before the list was recorded
            *error = "the database was built from --plugins: give --plugins or --load-order";
            return 2;
        }
        for (size_t p = 0; p <= pluginsList.size();) {
            const size_t c = std::min(pluginsList.find(',', p), pluginsList.size());
            if (c > p) bo.plugins.push_back(pluginsList.substr(p, c - p));
            p = c + 1;
        }
    } else if (source != "every plugin in data_dir") {
        bo.loadOrderFile = Widen(source);
    }
    if (bo.data.empty()) {
        *error = "the database records no Data folder: give --data";
        return 2;
    }
    // A database built from an MO2 setup (build-db --mo2): its plugins are the profile's virtual Data, not the Data folder's
    // alone. The load order stays what was recorded (the profile's plugins.txt) unless --load-order or --plugins gave another.
    if (!mo2Instance.empty()) {
        const DWORD attr = GetFileAttributesW(Widen(mo2Instance).c_str());
        if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
            *error = "the database was built from the MO2 instance " + mo2Instance + " (profile " + mo2Profile +
                     "), which no longer exists; restore it or rebuild the database";
            return 2;
        }
        std::wstring ignoredTxt;
        std::string mo2Err;
        if (!Mo2VirtualPlugins(bo.data, Widen(mo2Instance), Widen(mo2Profile), &bo.present, &ignoredTxt, &mo2Err)) {
            *error = "the database was built from the MO2 instance " + mo2Instance + " (profile " + mo2Profile + "): " + mo2Err;
            return 2;
        }
        bo.mo2Instance = Widen(mo2Instance);
        bo.mo2Profile = Widen(mo2Profile);
        bo.dataSource = dataSource;
    }
    if (built.count("rebuild")) {
        bo.modules.push_back("rebuild");
    } else {
        for (const auto& m : Schema::Modules())
            if (built.count(m.first)) bo.modules.push_back(m.first);
    }
    for (const auto& e : kExtras) {
        if (!e.byDefault && built.count(e.name)) bo.modules.push_back(e.name);
        if (e.byDefault && !built.count(e.name)) bo.skip.push_back(e.name);
    }
    const std::wstring data = WithSlash(bo.data);
    if (why.empty() && Lower(Utf8(data)) != Lower(Utf8(WithSlash(Widen(dataDir)))))
        why = "the Data folder differs from the one the database was built from (" + dataDir + ")";

    std::string hashNow;
    if (!LoadCatalog(opt.patterns, &catalog, error, &hashNow)) return 2;
    {
        std::string ut;
        if (!ReadReference(opt.patterns, &ut, error)) return 2;
        hashNow += " ut " + Fingerprint(ut);
    }
    if (why.empty() && inputsHash != InputsHash(hashNow))
        why = "the catalog or reference tables differ from the ones the database was built from";
    schema.Build(catalog, UsableName);

    Db db;  // the database being synced (closed before a fresh build replaces the file)
    auto buildFresh = [&](const std::string& reason) -> int {
        db.Close();
        res.action = "rebuilt";
        res.reason = reason;
        if (opt.noRebuild) {
            res.action = "refused";
            *error = "sync can't update this database (" + reason + "); run without --no-rebuild to build it fresh";
            return 1;
        }
        if (opt.dryRun) {
            res.action = "would rebuild";
            say("would build fresh: %s", reason.c_str());
            return 0;
        }
        say("building fresh: %s", reason.c_str());
        BuildOptions fresh = bo;
        int rc = BuildDb(fresh, error);
        res.seconds = say.Seconds();
        return rc;
    };
    if (!why.empty()) return buildFresh(why);

    // ---- The load order now ----
    std::vector<PluginInfo> all;  // fresh-build order, numbered 0..
    std::unordered_map<std::string, int> freshNo;
    size_t loaded = 0;
    int engineIdx = -1;
    if (!ResolvePlugins(bo, data, say, &all, &freshNo, &loaded, &engineIdx, error)) return 1;

    if (!db.Open(opt.db, error)) return 1;
    // The database as it is.
    std::unordered_map<std::string, OldPlugin> old;  // lower name ->
    int maxNo = -1, oldEngine = -1;
    {
        Stmt q{db.Prepare("SELECT p.plugin_no, p.name, p.load_order, p.is_light, p.file_exists, p.size, p.crc32, p.form_count, "
                          "p.load_error, i.file_time, i.strings_stamp, i.plugin_no IS NOT NULL "
                          "FROM plugins p LEFT JOIN plugin_inputs i USING (plugin_no)",
                          error)};
        if (!q.st) return 1;
        while (sqlite3_step(q.st) == SQLITE_ROW) {
            OldPlugin o;
            o.no = sqlite3_column_int(q.st, 0);
            o.name = reinterpret_cast<const char*>(sqlite3_column_text(q.st, 1));
            if (sqlite3_column_type(q.st, 2) != SQLITE_NULL) o.loadOrder = sqlite3_column_int(q.st, 2);
            o.loaded = o.loadOrder != INT_MIN && o.loadOrder >= 0;
            o.light = sqlite3_column_int(q.st, 3) != 0;
            o.exists = sqlite3_column_int(q.st, 4) != 0;
            o.size = sqlite3_column_int64(q.st, 5);
            o.hasCrc = sqlite3_column_type(q.st, 6) != SQLITE_NULL;
            o.crc = sqlite3_column_int64(q.st, 6);
            o.hasCount = sqlite3_column_type(q.st, 7) != SQLITE_NULL;
            o.formCount = sqlite3_column_int64(q.st, 7);
            o.hasError = sqlite3_column_type(q.st, 8) != SQLITE_NULL;
            if (o.hasError) o.loadError = reinterpret_cast<const char*>(sqlite3_column_text(q.st, 8));
            o.fileTime = sqlite3_column_int64(q.st, 9);
            if (sqlite3_column_text(q.st, 10)) o.stringsStamp = reinterpret_cast<const char*>(sqlite3_column_text(q.st, 10));
            o.hasInputs = sqlite3_column_int(q.st, 11) != 0;
            maxNo = std::max(maxNo, o.no);
            if (o.name == kEngineName) oldEngine = o.no;
            old[Lower(o.name)] = std::move(o);
        }
    }
    if ((oldEngine >= 0) != (engineIdx >= 0)) return buildFresh("Skyrim.esm came into or left the load order");

    // ---- Numbers: a plugin keeps its number; a new one gets the next ----
    std::vector<int> noOf(all.size());  // index in `all` -> plugin_no
    int next = maxNo + 1;
    for (size_t i = 0; i < all.size(); ++i) {
        auto it = old.find(Lower(all[i].name));
        noOf[i] = it != old.end() ? it->second.no : next++;
    }
    std::vector<PluginInfo> byNo(static_cast<size_t>(next));
    std::unordered_map<std::string, int> noByName;
    for (size_t i = 0; i < all.size(); ++i) {
        PluginInfo p = all[i];
        p.no = noOf[i];
        noByName[Lower(p.name)] = p.no;
        byNo[static_cast<size_t>(p.no)] = std::move(p);
    }
    auto oldOf = [&](const PluginInfo& p) -> const OldPlugin* {
        auto it = old.find(Lower(p.name));
        return it == old.end() ? nullptr : &it->second;
    };

    // ---- What changed ----
    std::set<int> decode;  // plugin_no to decode (again)
    std::vector<std::string> added, changed, touched, removed, flipped, dependents, moved;
    std::vector<size_t> crcCheck;  // indexes into `all`: same size, other write time
    for (size_t i = 0; i < loaded; ++i) {
        const PluginInfo& p = all[i];
        const OldPlugin* o = oldOf(p);
        if (!o || !o->loaded) {
            decode.insert(noOf[i]);
            added.push_back(p.name);
            continue;
        }
        const bool sameFile = o->exists == p.exists && o->hasInputs == p.exists && (!p.exists || (o->size == p.size && o->stringsStamp == p.stringsStamp));
        if (!sameFile) {
            decode.insert(noOf[i]);
            changed.push_back(p.name);
        } else if (p.exists && o->fileTime != p.fileTime) {
            if (o->hasError || !o->hasCrc) {
                decode.insert(noOf[i]);
                changed.push_back(p.name);
            } else {
                crcCheck.push_back(i);
            }
        }
    }
    if (!crcCheck.empty()) {  // a write time alone (a tool touched it): the same bytes need no decode
        std::vector<int64_t> crcs(crcCheck.size());
        std::atomic<size_t> nextJob{0};
        std::vector<std::thread> pool;
        const int threads = std::max(1, std::min<int>(static_cast<int>(crcCheck.size()), static_cast<int>(std::thread::hardware_concurrency())));
        for (int t = 0; t < threads; ++t)
            pool.emplace_back([&] {
                for (size_t j; (j = nextJob++) < crcCheck.size();) crcs[j] = FileCrc(all[crcCheck[j]].path);
            });
        for (auto& t : pool) t.join();
        for (size_t j = 0; j < crcCheck.size(); ++j) {
            const PluginInfo& p = all[crcCheck[j]];
            if (crcs[j] >= 0 && crcs[j] == oldOf(p)->crc) {
                touched.push_back(p.name);
            } else {
                decode.insert(noOf[crcCheck[j]]);
                changed.push_back(p.name);
            }
        }
    }
    // A plugin whose light flag changed re-keys its forms in every plugin that lists it as a master.
    std::set<std::string> flippedLower;
    for (const auto& p : all) {
        const OldPlugin* o = oldOf(p);
        if (o && p.name != kEngineName && o->light != p.light) {
            flippedLower.insert(Lower(p.name));
            flipped.push_back(p.name);
        }
    }
    if (!flippedLower.empty()) {
        for (size_t i = 0; i < loaded; ++i) {
            if (decode.count(noOf[i])) continue;
            for (const auto& m : all[i].masters)
                if (flippedLower.count(Lower(m))) {
                    decode.insert(noOf[i]);
                    dependents.push_back(all[i].name);
                    break;
                }
        }
    }
    std::set<int> del;  // plugin_no whose rows go
    std::set<std::string> loadedNow;
    for (size_t i = 0; i < loaded; ++i) loadedNow.insert(Lower(all[i].name));
    for (const auto& kv : old) {
        const OldPlugin& o = kv.second;
        if (!o.loaded) continue;  // placeholders and the engine have no decoded rows
        if (!loadedNow.count(kv.first)) {
            del.insert(o.no);
            removed.push_back(o.name);
        }
    }
    for (int no : decode)
        if (oldOf(byNo[static_cast<size_t>(no)]) && oldOf(byNo[static_cast<size_t>(no)])->loaded) del.insert(no);
    // Moved: loaded before and now, out of their old relative order (not in the longest run that kept it). Their
    // forms' winners can change; everyone else's can't.
    std::vector<int> movedNos;
    {
        std::vector<int> seq;
        std::vector<size_t> idx;
        for (size_t i = 0; i < loaded; ++i) {
            const OldPlugin* o = oldOf(all[i]);
            if (!o || !o->loaded) continue;
            seq.push_back(o->loadOrder);
            idx.push_back(i);
        }
        std::vector<char> keep(seq.size(), 0);
        for (size_t k : LongestIncreasing(seq)) keep[k] = 1;
        for (size_t k = 0; k < seq.size(); ++k)
            if (!keep[k]) {
                moved.push_back(all[idx[k]].name);
                if (!decode.count(noOf[idx[k]])) movedNos.push_back(noOf[idx[k]]);
            }
    }
    res.added = static_cast<int>(added.size());
    res.changed = static_cast<int>(changed.size() + dependents.size());
    res.removed = static_cast<int>(removed.size());
    res.moved = static_cast<int>(moved.size());
    res.touched = static_cast<int>(touched.size());
    auto list = [&](const char* what, const std::vector<std::string>& names) {
        if (!names.empty()) say("%s: %zu (%s)", what, names.size(), JoinNames(names).c_str());
    };
    list("added", added);
    list("changed", changed);
    list("light flag changed", flipped);
    list("dependents of those (re-keyed)", dependents);
    list("removed", removed);
    list("moved in the load order", moved);
    list("touched (same bytes)", touched);

    // ---- Too big to win? Rows cost about the same to remove as to write; a fresh build writes them all. ----
    int64_t totalBytes = 0, workBytes = 0;
    for (size_t i = 0; i < loaded; ++i) totalBytes += all[i].size;
    for (int no : decode) workBytes += byNo[static_cast<size_t>(no)].size;
    for (const auto& kv : old)
        if (kv.second.loaded && del.count(kv.second.no)) workBytes += kv.second.size;
    const double share = totalBytes > 0 ? static_cast<double>(workBytes) / static_cast<double>(totalBytes) : 1.0;
    res.share = share;
    const double limit = opt.maxShare >= 0 ? opt.maxShare : 0.35;  // measured: removing 25% sync 45 s, a fresh build 77 s
    say("plan: decode %zu, remove %zu, %zu moved; %.1f%% of the load order's bytes", decode.size(), removed.size(),
        movedNos.size(), share * 100);
    if (share > limit) {
        char buf[160];
        snprintf(buf, sizeof(buf), "the change touches %.0f%% of the load order's bytes (sync wins below %.0f%%)", share * 100, limit * 100);
        return buildFresh(buf);
    }
    if (opt.dryRun) {
        res.action = "plan";
        return 0;
    }

    // ---- One transaction: a failure leaves the database as it was ----
    const std::string before = PluginTablesDigest(db);
    if (!db.Exec("PRAGMA cache_size=-1048576; PRAGMA temp_store=MEMORY; PRAGMA synchronous=NORMAL; BEGIN IMMEDIATE;", error)) {
        *error = "cannot write " + Utf8(opt.db) + " (in use?): " + *error;
        return 1;
    }
    auto fail = [&](int rc = 1) {
        std::string ignored;
        db.Exec("ROLLBACK", &ignored);
        return rc;
    };
    if (!db.Exec("CREATE TEMP TABLE sync_del(plugin_no INTEGER PRIMARY KEY);"
                 "CREATE TEMP TABLE sync_dec(plugin_no INTEGER PRIMARY KEY);"
                 "CREATE TEMP TABLE sync_itm(plugin_no INTEGER PRIMARY KEY);"
                 "CREATE TEMP TABLE sync_old(form_key INTEGER, plugin_no INTEGER, type TEXT);"
                 "CREATE TEMP TABLE sync_new(form_key INTEGER, plugin_no INTEGER, type TEXT);"
                 "CREATE TEMP TABLE sync_failed(plugin_no INTEGER PRIMARY KEY);"
                 "CREATE TEMP TABLE sync_junk(form_key INTEGER, plugin_no INTEGER, type TEXT);"
                 "CREATE TEMP TABLE sync_keys(form_key INTEGER PRIMARY KEY);"
                 "CREATE TEMP TABLE sync_paths(path_id INTEGER PRIMARY KEY);",
                 error))
        return fail();
    {
        Stmt a{db.Prepare("INSERT INTO temp.sync_del VALUES(?)", error)};
        Stmt b{db.Prepare("INSERT INTO temp.sync_dec VALUES(?)", error)};
        if (!a.st || !b.st) return fail();
        for (int no : del) a.Int(1, no).Run();
        for (int no : decode) b.Int(1, no).Run();
    }
    // ITM compares a plugin with its masters: the decoded plugins and the plugins whose masters changed.
    const bool itm = built.count("itm") != 0;
    if (itm) {
        Stmt a{db.Prepare("INSERT OR IGNORE INTO temp.sync_itm VALUES(?)", error)};
        if (!a.st) return fail();
        std::set<std::string> touchedLower;
        for (int no : decode) touchedLower.insert(Lower(byNo[static_cast<size_t>(no)].name));
        for (const auto& n : removed) touchedLower.insert(Lower(n));
        for (size_t i = 0; i < loaded; ++i) {
            bool hit = decode.count(noOf[i]) != 0;
            for (const auto& m : all[i].masters) hit = hit || touchedLower.count(Lower(m));
            if (hit) a.Int(1, noOf[i]).Run();
        }
    }
    say("removing the old rows");
    // The paths the removed references used: unused ones go at the end, as a fresh build never has them.
    if (!db.Exec("INSERT OR IGNORE INTO temp.sync_paths SELECT DISTINCT r.path_id FROM forms f "
                 "CROSS JOIN t_form_refs r ON r.form_id = f.id WHERE f.plugin_no IN (SELECT plugin_no FROM temp.sync_del);",
                 error) ||
        !DeletePluginRows(db, schema, built, "sync_del", "sync_old", error))
        return fail();
    say("removed %lld occurrences", static_cast<long long>(QueryInt(db, "SELECT count(*) FROM temp.sync_old")));

    // ---- The plugin tables, numbers kept ----
    {
        if (!db.Exec("DELETE FROM plugins; DELETE FROM plugin_masters; DELETE FROM plugin_inputs;", error)) return fail();
        std::vector<const PluginInfo*> rows;
        for (const auto& p : all) rows.push_back(&byNo[static_cast<size_t>(noByName.at(Lower(p.name)))]);
        if (!InsertPluginRows(db, rows, noByName, say, error)) return fail();
        // What the kept plugins' decode found, as it was.
        Stmt up{db.Prepare("UPDATE plugins SET crc32=?, form_count=?, load_error=? WHERE plugin_no=?", error)};
        if (!up.st) return fail();
        for (size_t i = 0; i < all.size(); ++i) {
            const bool keptRows = (i < loaded || static_cast<int>(i) == engineIdx) && !decode.count(noOf[i]);
            if (!keptRows) continue;
            const OldPlugin* o = oldOf(all[i]);
            if (!o) continue;
            if (o->hasCrc) up.Int(1, o->crc);
            else up.Null(1);
            if (o->hasCount) up.Int(2, o->formCount);
            else up.Null(2);
            if (o->hasError) up.Text(3, o->loadError);
            else up.Null(3);
            up.Int(4, o->no).Run();
        }
    }
    const std::string after = PluginTablesDigest(db);
    if (decode.empty() && del.empty() && movedNos.empty() && before == after) {
        fail(0);
        res.action = "up to date";
        res.seconds = say.Seconds();
        say("up to date: nothing changed");
        return 0;
    }

    // ---- Decode the added and changed plugins ----
    std::set<std::string> modules;
    for (const auto& m : Schema::Modules())
        if (built.count(m.first) || built.count("rebuild")) modules.insert(m.first);
    const bool rebuildData = built.count("rebuild") != 0;
    auto sinkOwner = std::make_unique<RowSink>();  // reset before a fresh build, so its statements are finalized
    RowSink& sink = *sinkOwner;
    if (!sink.Prepare(db, schema, error) || !sink.LoadPaths(db, error) || !sink.LoadLayouts(db, error)) return fail();
    DecodeRun run;
    if (!DecodeAndWrite(db, sink, byNo, noByName, std::vector<int>(decode.begin(), decode.end()), language, catalog, schema,
                        modules, rebuildData, opt.threads, say, &run, error))
        return fail();
    if (!run.failed.empty()) {  // a plugin that failed part-way may have rows: they go, as in a build
        Stmt a{db.Prepare("INSERT INTO temp.sync_failed VALUES(?)", error)};
        if (!a.st) return fail();
        for (int no : run.failed) a.Int(1, no).Run();
        if (!DeletePluginRows(db, schema, built, "sync_failed", "sync_junk", error)) return fail();
    }
    if (!ResolveCoed(db, sink, run.failed, error)) return fail();
    say("wrote %lld forms, %lld field rows, %lld references from %zu plugins", static_cast<long long>(run.forms),
        static_cast<long long>(sink.rows), static_cast<long long>(sink.refs), run.done);
    if (HasObject(db, "table", "t_tes4") && QueryInt(db, "SELECT count(*) FROM pragma_table_info('t_tes4') WHERE name = 'form_version'") > 0) {
        Stmt up{db.Prepare("UPDATE t_tes4 SET form_version = ? WHERE plugin_no = ?", error)};
        if (!up.st) return fail();
        for (int no : run.decoded)
            if (byNo[static_cast<size_t>(no)].hasFormVersion) up.Int(1, byNo[static_cast<size_t>(no)].formVersion).Int(2, no).Run();
    }

    // ---- Winners: keys whose occurrences changed, and every key of a moved plugin ----
    {
        if (!db.Exec("INSERT INTO temp.sync_new SELECT form_key, plugin_no, type FROM forms WHERE plugin_no IN "
                     "(SELECT plugin_no FROM temp.sync_dec);"
                     "INSERT INTO temp.sync_new SELECT 0, plugin_no, 'TES4' FROM temp.sync_dec;"
                     "INSERT OR IGNORE INTO temp.sync_keys SELECT form_key FROM temp.sync_old WHERE form_key <> 0;"
                     "INSERT OR IGNORE INTO temp.sync_keys SELECT form_key FROM temp.sync_new WHERE form_key <> 0;",
                     error))
            return fail();
        Stmt mv{db.Prepare("INSERT OR IGNORE INTO temp.sync_keys SELECT form_key FROM forms WHERE plugin_no = ?", error)};
        if (!mv.st) return fail();
        for (int no : movedNos) mv.Int(1, no).Run();
        if (!db.Exec("UPDATE forms SET is_winner = 0 WHERE form_key IN (SELECT form_key FROM temp.sync_keys) AND is_winner;"
                     "UPDATE forms SET is_winner = 1 WHERE id IN ("
                     "  SELECT rid FROM ("
                     "    SELECT f.id AS rid,"
                     "           ROW_NUMBER() OVER (PARTITION BY f.form_key ORDER BY p.load_order DESC, f.id DESC) AS rn"
                     "    FROM temp.sync_keys k JOIN forms f ON f.form_key = k.form_key JOIN plugins p ON p.plugin_no = f.plugin_no"
                     "    WHERE p.load_order IS NOT NULL)"
                     "  WHERE rn = 1);",
                     error))
            return fail();
        say("winners of %lld forms", static_cast<long long>(QueryInt(db, "SELECT count(*) FROM temp.sync_keys")));
    }

    // ---- COED +4 of unchanged plugins: decided by their owner's type, which this change may have changed ----
    std::string coedChange;
    {
        std::unordered_map<int, int> oldLo;  // plugin_no -> old load_order (INT_MIN = NULL)
        for (const auto& kv : old) oldLo[kv.second.no] = kv.second.loadOrder;
        std::vector<int64_t> owners;
        {
            // CROSS JOIN: from the touched keys into t_form_refs(ref_key), never a scan of t_form_refs.
            Stmt q{db.Prepare("SELECT DISTINCT r.ref_key FROM temp.sync_keys k CROSS JOIN t_form_refs r ON r.ref_key = k.form_key "
                              "JOIN forms h ON h.id = r.form_id "
                              "WHERE r.path_id IN (SELECT path_id FROM ref_paths WHERE path = 'COED.owner') "
                              "AND h.plugin_no NOT IN (SELECT plugin_no FROM temp.sync_dec)",
                              error)};
            if (!q.st) return fail();
            while (sqlite3_step(q.st) == SQLITE_ROW) owners.push_back(sqlite3_column_int64(q.st, 0));
        }
        Stmt now{db.Prepare("SELECT f.plugin_no, f.type, p.load_order FROM forms f LEFT JOIN plugins p USING (plugin_no) "
                            "WHERE f.form_key = ?",
                            error)};
        Stmt was{db.Prepare("SELECT plugin_no, type FROM temp.sync_old WHERE form_key = ?", error)};
        if (!now.st || !was.st) return fail();
        auto winner = [](std::vector<std::tuple<int, int, std::string>>& v) {  // (load_order, plugin_no, type): the last
            std::sort(v.begin(), v.end());
            if (v.empty()) return std::string();
            for (size_t i = v.size() - 1; i > 0 && std::get<0>(v[i - 1]) == std::get<0>(v.back()) &&
                                          std::get<1>(v[i - 1]) == std::get<1>(v.back());
                 --i)
                if (std::get<2>(v[i - 1]) != std::get<2>(v.back())) return std::string("\x01");  // ambiguous
            return std::get<2>(v.back());
        };
        for (int64_t k : owners) {
            std::vector<std::tuple<int, int, std::string>> b, a;
            now.Int(1, k);
            while (sqlite3_step(now.st) == SQLITE_ROW) {
                const int no = sqlite3_column_int(now.st, 0);
                const std::string type = reinterpret_cast<const char*>(sqlite3_column_text(now.st, 1));
                const int lo = sqlite3_column_type(now.st, 2) == SQLITE_NULL ? INT_MIN : sqlite3_column_int(now.st, 2);
                a.emplace_back(lo, no, type);
                if (!decode.count(no)) b.emplace_back(oldLo.count(no) ? oldLo[no] : INT_MIN, no, type);
            }
            sqlite3_reset(now.st);
            was.Int(1, k);
            while (sqlite3_step(was.st) == SQLITE_ROW) {
                const int no = sqlite3_column_int(was.st, 0);
                b.emplace_back(oldLo.count(no) ? oldLo[no] : INT_MIN, no, reinterpret_cast<const char*>(sqlite3_column_text(was.st, 1)));
            }
            sqlite3_reset(was.st);
            const std::string wb = winner(b), wa = winner(a);
            if (wb != wa || wa == "\x01") {
                coedChange = "a COED owner's record type changed (" + (wb.empty() ? std::string("none") : wb) + " -> " +
                             (wa.empty() ? std::string("none") : wa) + "), which unchanged plugins' references depend on";
                break;
            }
        }
    }
    say("COED owners checked");
    if (!coedChange.empty()) {  // statements finalized first, so the connection closes and the file can be replaced
        fail();
        sinkOwner.reset();
        return buildFresh(coedChange);
    }

    // ---- Extras, only where they can change ----
    {
        ExtraContext ctx{db, schema, catalog, opt.threads};
        ctx.partial = true;
        for (const auto& e : kExtras) {
            if (!built.count(e.name)) continue;
            const std::string n = e.name;
            bool ok = true;
            if (n == "asset_refs") ok = BuildAssetRefs(ctx, error);
            else if (n == "fts_names") ok = BuildFtsNames(ctx, error);
            else if (n == "eslable") ok = BuildEslable(ctx, error);
            else if (n == "deleted") ok = BuildDeleted(ctx, error);
            else if (n == "missing_masters") ok = BuildMissingMasters(ctx, error);  // every plugin: masters may have come or gone
            else if (n == "invalid_refs") ok = SyncInvalidRefs(db, error);
            else if (n == "itm") ok = db.Exec("UPDATE plugin_facts SET itm = NULL WHERE plugin_no IN (SELECT plugin_no FROM temp.sync_itm);"
                                              "DELETE FROM itm_forms WHERE plugin_no IN (SELECT plugin_no FROM temp.sync_itm);",
                                              error) &&
                                      BuildItm(ctx, error);
            else continue;  // indexes: SQLite kept them up to date
            if (!ok) return fail();
            say("%s", e.name);
        }
    }

    // ---- Dictionaries: entries nothing uses any more go (a fresh build never has them) ----
    {
        std::set<std::string> assetPaths;  // "TYPE FIELD": a build with asset_refs keeps these, used or not
        if (built.count("asset_refs"))
            for (const auto& t : schema.tables())
                for (const auto& col : t.columns) {
                    std::string field;
                    const char* root = nullptr;
                    bool vmad = false;
                    if (AssetColumn(t, col, &field, &root, &vmad)) assetPaths.insert(t.rt + " " + field);
                }
        std::vector<std::pair<int64_t, std::string>> candidates;
        {
            Stmt q{db.Prepare("SELECT s.path_id, r.type || ' ' || r.path FROM temp.sync_paths s JOIN ref_paths r USING (path_id)", error)};
            if (!q.st) return fail();
            while (sqlite3_step(q.st) == SQLITE_ROW) {
                const int64_t id = sqlite3_column_int64(q.st, 0);
                if (static_cast<size_t>(id) < sink.usedPaths.size() && sink.usedPaths[static_cast<size_t>(id)]) continue;
                candidates.emplace_back(id, reinterpret_cast<const char*>(sqlite3_column_text(q.st, 1)));
            }
        }
        // t_form_refs has no path_id index. Most candidates are common paths: a sample of the table settles them;
        // one scan settles the rest.
        std::set<int64_t> open;
        for (const auto& c : candidates)
            if (!assetPaths.count(c.second)) open.insert(c.first);
        int dropped = 0;
        if (!open.empty()) {
            if (!db.Exec("CREATE TEMP TABLE sync_open(path_id INTEGER PRIMARY KEY);", error)) return fail();
            {
                Stmt ins{db.Prepare("INSERT INTO temp.sync_open VALUES(?)", error)};
                if (!ins.st) return fail();
                for (int64_t id : open) ins.Int(1, id).Run();
            }
            for (const char* sql :
                 {"DELETE FROM temp.sync_open WHERE path_id IN (SELECT path_id FROM (SELECT path_id FROM t_form_refs LIMIT 300000));",
                  "DELETE FROM temp.sync_open WHERE path_id IN (SELECT path_id FROM t_form_refs WHERE path_id IN "
                  "(SELECT path_id FROM temp.sync_open));"}) {
                if (QueryInt(db, "SELECT count(*) FROM temp.sync_open", 0) == 0) break;
                if (!db.Exec(sql, error)) return fail();
            }
            dropped = static_cast<int>(QueryInt(db, "SELECT count(*) FROM temp.sync_open", 0));
            if (!db.Exec("DELETE FROM ref_paths WHERE path_id IN (SELECT path_id FROM temp.sync_open); DROP TABLE temp.sync_open;", error))
                return fail();
        }
        if (rebuildData && !del.empty() &&
            !db.Exec("DELETE FROM rb_layouts WHERE layout_id NOT IN (SELECT layout_id FROM rb_nodes WHERE layout_id IS NOT NULL);",
                     error))
            return fail();
        say("field paths: %zu to check, %d unused dropped", candidates.size(), dropped);
    }

    // ---- Settings and versions ----
    {
        Stmt meta{db.Prepare("INSERT OR REPLACE INTO skqe_meta VALUES(?,?)", error)};
        if (!meta.st) return fail();
        meta.Text(1, "load_order_source")
            .Text(2, !bo.plugins.empty() ? "--plugins" : !bo.loadOrderFile.empty() ? Utf8(bo.loadOrderFile) : "every plugin in data_dir")
            .Run();
        if (!bo.plugins.empty()) meta.Text(1, "plugins_list").Text(2, JoinList(bo.plugins)).Run();
        else if (!db.Exec("DELETE FROM skqe_meta WHERE key = 'plugins_list';", error)) return fail();
        meta.Text(1, "plugins_failed").Text(2, std::to_string(QueryInt(db, "SELECT count(*) FROM plugins WHERE load_error IS NOT NULL", 0))).Run();
        std::string ignored;
        Stmt v{db.Prepare("UPDATE skqe_version SET last_edited_by = ?, last_edited_at = ?", &ignored)};
        if (v.st) v.Text(1, std::string("skqe ") + SKQE_VERSION + " db sync").Text(2, NowIso()).Run();
    }
    say("committing");
    if (!db.Exec("DROP TABLE temp.sync_del; DROP TABLE temp.sync_dec; DROP TABLE temp.sync_itm; DROP TABLE temp.sync_old;"
                 "DROP TABLE temp.sync_new; DROP TABLE temp.sync_failed; DROP TABLE temp.sync_junk; DROP TABLE temp.sync_keys;"
                 "DROP TABLE temp.sync_paths; COMMIT;",
                 error))
        return fail();
    if (opt.analyze && !db.Exec("ANALYZE;", error)) return 1;
    res.action = "synced";
    res.failed = static_cast<int>(run.failed.size());
    res.seconds = say.Seconds();
    say("synced: %s", Utf8(opt.db).c_str());
    return 0;
}
