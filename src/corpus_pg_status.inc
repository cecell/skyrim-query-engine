// The data versions of schema skyrim (skyrim.data_version), the freshness flags (plugin.is_current, extraction.is_current)
// and the per-table verification lines (skyrim.table_status): what `skqe corpus pg-schema`, `status` and `declare-current`
// do for SCHEMA_UPGRADE.md steps 7, 8, 10 and 11. Included by src/corpus_pg.cpp inside its anonymous namespace (it uses
// Pg, PgResult, Param and CopyRows from there).
//
// The invariant: a plugin's (an extraction's) is_current is true exactly when it was written by the version
// data_version names as current for its component. Writers set it in the transaction that writes the rows; pg-schema
// moves it when it records another version (the only place a version changes); nothing else touches it.

// The versions this build writes.
struct DataVersions {
    std::string decoder, assets, strings;  // "decoder N; catalog <hex>", "assets N", "strings N"
    int decoderN = 0, assetsN = 0, stringsN = 0;
};

bool BuildDataVersions(const std::wstring& patterns, int decoderForTest, int assetForTest, DataVersions* v, std::string* error) {
    std::string patternsText;
    v->decoder = CorpusExtractorVersion(patterns, decoderForTest, &patternsText, error);
    if (v->decoder.empty()) return false;
    v->decoderN = decoderForTest > 0 ? decoderForTest : kCorpusDecoderVersion;
    v->assets = CorpusAssetExtractorVersion(assetForTest);
    v->assetsN = assetForTest > 0 ? assetForTest : kAssetDecoderVersion;
    v->strings = "strings " + std::to_string(kCorpusStringsVersion);
    v->stringsN = kCorpusStringsVersion;
    return true;
}

// Which units feed a table, and the component whose version decides its rows.
struct TableFeed {
    std::string component;                // decoder, assets, strings, core, vector, docs
    bool plugins = false;                 // fed by plugins (plugin.is_current)
    std::vector<std::string> extractors;  // fed by these extractors' extraction rows (extraction.is_current)
};

TableFeed FeedOf(const std::string& t) {
    TableFeed f;
    static const std::set<std::string> kPluginTables = {"plugin",    "plugin_master", "plugin_problem", "plugin_strings", "form",
                                                        "form_ref",  "asset_ref",     "text_use",       "stat_mnam",      "vmad_scripts"};
    static const std::map<std::string, const char*> kAssetTables = {
        {"asset_dds", "asset-dds"},         {"asset_nif", "asset-nif"},     {"asset_nif_texture", "asset-nif"}, {"nif_ref", "asset-nif"},
        {"asset_hkx", "asset-hkx"},         {"asset_hkx_name", "asset-hkx"}, {"hkx_ref", "asset-hkx"},          {"asset_audio", "asset-audio"},
        {"asset_lip", "asset-lip"},         {"asset_tri", "asset-tri"},     {"asset_tri_morph", "asset-tri"},   {"asset_tga", "asset-tga"},
        {"asset_pex", "asset-pex"},         {"pex_form_ref", "asset-pex"},  {"pex_lookup", "asset-pex"},        {"bsa", "bsa-list"},
        {"bsa_file", "bsa-list"}};
    if (kPluginTables.count(t) || t.rfind("t_", 0) == 0) {
        f.component = "decoder";
        f.plugins = true;
    } else if (auto a = kAssetTables.find(t); a != kAssetTables.end()) {
        f.component = "assets";
        f.extractors.push_back(a->second);
    } else if (t == "asset_fact") {
        f.component = "assets";  // (no extractor writes it yet)
    } else if (t == "string_entry") {
        f.component = "strings";
        f.extractors.push_back(kStringsExtractor);
    } else if (t == "text_embedding" || t == "embedding_model") {
        f.component = "vector";
    } else if (t == "docs") {
        f.component = "docs";
    } else {
        f.component = "core";
    }
    return f;
}

// Stale units: plugins and extraction rows (by extractor name) with is_current false.
struct StaleCounts {
    int64_t plugins = 0;
    std::map<std::string, int64_t> byExtractor;
    int64_t Of(const TableFeed& f) const {
        int64_t n = f.plugins ? plugins : 0;
        for (const auto& e : f.extractors) {
            auto it = byExtractor.find(e);
            if (it != byExtractor.end()) n += it->second;
        }
        return n;
    }
};

bool ReadStale(Pg& db, StaleCounts* s, std::string* error) {
    PgResult r;
    if (!db.Query("SELECT count(*) FROM skyrim.plugin WHERE NOT is_current", {}, &r, error)) return false;
    s->plugins = r.Int(0, 0);
    if (!db.Query("SELECT e.name, count(*) FROM skyrim.extraction x JOIN skyrim.extractor e USING (extractor_id) WHERE NOT x.is_current "
                  "GROUP BY e.name",
                  {}, &r, error))
        return false;
    s->byExtractor.clear();
    for (int i = 0; i < r.Rows(); ++i) s->byExtractor[r.Text(i, 0)] = r.Int(i, 1);
    return true;
}

// The tables of schema skyrim (no partitions, no views).
bool SkyrimTables(Pg& db, std::vector<std::string>* out, std::string* error) {
    PgResult r;
    if (!db.Query("SELECT c.relname FROM pg_class c JOIN pg_namespace n ON n.oid = c.relnamespace AND n.nspname = 'skyrim' "
                  "WHERE c.relkind IN ('r', 'p') AND NOT c.relispartition ORDER BY 1",
                  {}, &r, error))
        return false;
    out->clear();
    for (int i = 0; i < r.Rows(); ++i) out->push_back(r.Text(i, 0));
    return true;
}

// A table_status line ('unknown') for every table that has none.
bool FillTableStatus(Pg& db, int64_t* added, std::string* error) {
    std::vector<std::string> tables;
    if (!SkyrimTables(db, &tables, error)) return false;
    std::vector<std::string> comps;
    for (const auto& t : tables) comps.push_back(FeedOf(t).component);
    auto arr = [](const std::vector<std::string>& v) {
        std::string s = "{";
        for (size_t i = 0; i < v.size(); ++i) s += (i ? ",\"" : "\"") + v[i] + "\"";
        return s + "}";
    };
    PgResult r;
    if (!db.Query("INSERT INTO skyrim.table_status (table_name, component, state) SELECT t, c, 'unknown' FROM "
                  "unnest($1::text[], $2::text[]) AS x(t, c) ORDER BY 1 ON CONFLICT (table_name) DO NOTHING",
                  {arr(tables), arr(comps)}, &r, error))
        return false;
    *added = r.Affected();
    return true;
}

// 'current' lines of tables that have stale feeders go to 'upgrading' (SCHEMA_UPGRADE.md step 8).
bool MarkUpgrading(Pg& db, const StaleCounts& stale, int64_t* moved, std::string* error) {
    PgResult r;
    if (!db.Query("SELECT table_name FROM skyrim.table_status WHERE state = 'current' ORDER BY 1", {}, &r, error)) return false;
    std::string list = "{";
    for (int i = 0; i < r.Rows(); ++i) {
        const std::string t = r.Text(i, 0);
        if (stale.Of(FeedOf(t)) == 0) continue;
        list += (list.size() > 1 ? ",\"" : "\"") + t + "\"";
    }
    list += "}";
    if (!db.Query("UPDATE skyrim.table_status SET state = 'upgrading' WHERE table_name = ANY($1::text[]) AND state = 'current'", {list}, &r,
                  error))
        return false;
    *moved = r.Affected();
    return true;
}

// Records this build's data versions. For a component whose recorded version differs (or that has none: a database
// coming from core 7), in one transaction:
//   decoder: plugin.is_current = (decoder_version is the new one);
//   assets:  the new version's extractor rows; the extraction rows of an older version K of an extractor whose rows the
//            new version N keeps (since <= K < N, CorpusAssetExtractors) are re-pointed to version N, is_current; every
//            other asset extraction: is_current = (its extractor is at version N);
//   strings: extraction.is_current of skqe-strings = (its version is the new one);
// then the table_status lines of tables with stale feeders go from 'current' to 'upgrading'.
bool RegisterVersions(Pg& db, const DataVersions& v, std::string* message, std::string* error) {
    PgResult r;
    if (!db.Exec("BEGIN", error)) return false;
    auto fail = [&]() {
        std::string ignored;
        db.Exec("ROLLBACK", &ignored);
        return false;
    };
    // One registration at a time (another pg-schema waits here).
    if (!db.Exec("LOCK TABLE skyrim.data_version IN SHARE ROW EXCLUSIVE MODE", error) ||
        !db.Query("SELECT component, version FROM skyrim.data_version", {}, &r, error))
        return fail();
    std::map<std::string, std::string> have;
    for (int i = 0; i < r.Rows(); ++i) have[r.Text(i, 0)] = r.Text(i, 1);
    std::vector<std::string> said;
    bool changed = false;
    auto record = [&](const char* component, const std::string& version, int number, const std::string& note) {
        return db.Query("INSERT INTO skyrim.data_version (component, version, number, note) VALUES ($1, $2, $3, $4) ON CONFLICT "
                        "(component) DO UPDATE SET version = EXCLUDED.version, number = EXCLUDED.number, note = EXCLUDED.note, "
                        "applied_at = now()",
                        {component, version, Param::Int(number), note.empty() ? Param::Null() : Param(note)}, nullptr, error);
    };
    auto from = [&](const char* component) {
        auto it = have.find(component);
        return it == have.end() ? std::string("none") : "'" + it->second + "'";
    };
    // The plugin decoder.
    if (!have.count("decoder") || have["decoder"] != v.decoder) {
        changed = true;
        PgResult a, b;
        if (!db.Query("UPDATE skyrim.plugin SET is_current = false WHERE is_current AND decoder_version IS DISTINCT FROM $1", {v.decoder}, &a,
                      error) ||
            !db.Query("UPDATE skyrim.plugin SET is_current = true WHERE NOT is_current AND decoder_version = $1", {v.decoder}, &b, error) ||
            !record("decoder", v.decoder, v.decoderN, std::string()))
            return fail();
        PgResult n;
        if (!db.Query("SELECT count(*) FILTER (WHERE NOT is_current), count(*) FROM skyrim.plugin", {}, &n, error)) return fail();
        said.push_back("plugin decoder " + from("decoder") + " -> '" + v.decoder + "': " + n.Text(0, 0) + " of " + n.Text(0, 1) +
                       " plugins not current (to decode again)");
    }
    // The asset extractor.
    if (!have.count("assets") || have["assets"] != v.assets) {
        changed = true;
        const std::string note = CorpusAssetReadersNote();
        int64_t carried = 0;
        std::vector<int64_t> currentIds, allIds;
        for (const auto& e : CorpusAssetExtractors()) {
            if (!db.Query(std::string("INSERT INTO skyrim.extractor (name, version, applies_to, writes, description, note) VALUES ($1, $2, '") +
                              e.appliesTo + "', '" + e.writes + "', 'recorded by skqe corpus pg-schema', $3) ON CONFLICT (name, version) DO NOTHING",
                          {e.name, v.assets, note}, nullptr, error) ||
                !db.Query("SELECT extractor_id, version FROM skyrim.extractor WHERE name = $1 ORDER BY extractor_id", {e.name}, &r, error))
                return fail();
            int64_t cur = 0;
            std::vector<int64_t> keep;
            for (int i = 0; i < r.Rows(); ++i) {
                const int64_t id = r.Int(i, 0);
                allIds.push_back(id);
                if (r.Text(i, 1) == v.assets) {
                    cur = id;
                    continue;
                }
                const int k = CorpusAssetVersionNumber(r.Text(i, 1));
                if (k > 0 && e.since <= k && k < v.assetsN) keep.push_back(id);
            }
            if (!cur) {
                *error = "the extractor row of " + std::string(e.name) + " " + v.assets + " is not there";
                return fail();
            }
            currentIds.push_back(cur);
            if (keep.empty()) continue;
            std::string keepArr = "{";
            for (size_t i = 0; i < keep.size(); ++i) keepArr += (i ? "," : "") + std::to_string(keep[i]);
            keepArr += "}";
            // One row per content moves (the newest kept version); further kept rows of the same content go (the rows they
            // describe are the content's, already described by the one moved).
            PgResult moved;
            if (!db.Query("WITH pick AS (SELECT DISTINCT ON (x.content_id) x.content_id, x.extractor_id FROM skyrim.extraction x WHERE "
                          "x.extractor_id = ANY($1::smallint[]) AND NOT EXISTS (SELECT 1 FROM skyrim.extraction y WHERE y.content_id = "
                          "x.content_id AND y.extractor_id = $2) ORDER BY x.content_id, x.extractor_id DESC) "
                          "UPDATE skyrim.extraction x SET extractor_id = $2, is_current = true FROM pick WHERE x.content_id = pick.content_id "
                          "AND x.extractor_id = pick.extractor_id",
                          {keepArr, Param::Int(cur)}, &moved, error) ||
                !db.Query("DELETE FROM skyrim.extraction x WHERE x.extractor_id = ANY($1::smallint[]) AND EXISTS (SELECT 1 FROM "
                          "skyrim.extraction y WHERE y.content_id = x.content_id AND y.extractor_id = $2)",
                          {keepArr, Param::Int(cur)}, nullptr, error))
                return fail();
            carried += moved.Affected();
        }
        std::string curArr = "{", allArr = "{";
        for (size_t i = 0; i < currentIds.size(); ++i) curArr += (i ? "," : "") + std::to_string(currentIds[i]);
        for (size_t i = 0; i < allIds.size(); ++i) allArr += (i ? "," : "") + std::to_string(allIds[i]);
        curArr += "}";
        allArr += "}";
        if (!db.Query("UPDATE skyrim.extraction SET is_current = (extractor_id = ANY($1::smallint[])) WHERE extractor_id = ANY($2::smallint[]) "
                      "AND is_current IS DISTINCT FROM (extractor_id = ANY($1::smallint[]))",
                      {curArr, allArr}, nullptr, error) ||
            !record("assets", v.assets, v.assetsN, note))
            return fail();
        PgResult n;
        if (!db.Query("SELECT count(*) FILTER (WHERE NOT x.is_current), count(*) FROM skyrim.extraction x WHERE x.extractor_id = ANY($1::smallint[])",
                      {allArr}, &n, error))
            return fail();
        said.push_back("asset extractor " + from("assets") + " -> '" + v.assets + "': " + std::to_string(carried) +
                       " extractions kept as current (their rows are what " + v.assets + " writes), " + n.Text(0, 0) + " of " + n.Text(0, 1) +
                       " not current (to read again)");
    }
    // The string file reader.
    if (!have.count("strings") || have["strings"] != v.strings) {
        changed = true;
        if (!db.Query("UPDATE skyrim.extraction x SET is_current = (e.version = $1) FROM skyrim.extractor e WHERE e.extractor_id = x.extractor_id "
                      "AND e.name = $2 AND x.is_current IS DISTINCT FROM (e.version = $1)",
                      {v.strings, kStringsExtractor}, nullptr, error) ||
            !record("strings", v.strings, v.stringsN, std::string()))
            return fail();
        PgResult n;
        if (!db.Query("SELECT count(*) FILTER (WHERE NOT x.is_current), count(*) FROM skyrim.extraction x JOIN skyrim.extractor e USING "
                      "(extractor_id) WHERE e.name = $1",
                      {kStringsExtractor}, &n, error))
            return fail();
        said.push_back("string file reader " + from("strings") + " -> '" + v.strings + "': " + n.Text(0, 0) + " of " + n.Text(0, 1) +
                       " string files not current");
    }
    int64_t moved = 0;
    if (changed) {
        StaleCounts stale;
        if (!ReadStale(db, &stale, error) || !MarkUpgrading(db, stale, &moved, error)) return fail();
    }
    if (!db.Exec("COMMIT", error)) return fail();
    if (!changed) {
        *message = "data versions up to date (" + v.decoder + "; " + v.assets + "; " + v.strings + ")";
        return true;
    }
    *message = "data versions recorded:";
    for (const auto& l : said) *message += "\n  " + l;
    if (moved) *message += "\n  " + std::to_string(moved) + " table_status lines 'current' -> 'upgrading'";
    return true;
}

// The component version a table is verified at: the data version number for decoder / assets / strings, else the
// schema_version of its component (NULL when there is none).
bool ComponentVersions(Pg& db, std::map<std::string, int64_t>* out, std::string* error) {
    PgResult r;
    if (!db.Query("SELECT component, version FROM skyrim.schema_version UNION ALL SELECT component, number FROM skyrim.data_version", {}, &r,
                  error))
        return false;
    for (int i = 0; i < r.Rows(); ++i) (*out)[r.Text(i, 0)] = r.Int(i, 1);
    return true;
}

}  // namespace

CorpusStatusResult CorpusPgStatus(const std::string& conninfo) {
    CorpusStatusResult res;
    auto fail = [&](const std::string& e) {
        res.exitCode = 1;
        res.error = e;
        return res;
    };
    Pg db;
    std::string error;
    if (!db.Connect(conninfo, &error)) return fail(error);
    PgResult r;
    // One snapshot for every count.
    if (!db.Exec("BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY", &error)) return fail(error);
    if (!db.Query("SELECT to_regclass('skyrim.table_status') IS NOT NULL AND to_regclass('skyrim.db_version') IS NOT NULL", {}, &r, &error))
        return fail(error);
    if (r.Text(0, 0) != "t") return fail("schema skyrim has no table_status / db_version (core version 7 or older): run skqe corpus pg-schema");
    if (!db.Query("SELECT schema::text, core, plugin_decoder, asset_extractor, strings_reader, schema_changed_at FROM skyrim.db_version", {}, &r,
                  &error))
        return fail(error);
    Value v = Value::Map();
    Value ver = Value::Map();
    const char* names[] = {"schema", "core", "plugin_decoder", "asset_extractor", "strings_reader", "schema_changed_at"};
    for (int c = 0; c < 6; ++c) {
        if (r.Null(0, c)) ver.Set(names[c], Value());
        else if (c == 0) {
            Value j;
            std::string ignored;
            ver.Set(names[c], ParseJson(r.Text(0, c), &j, &ignored) ? j : Value::Str(r.Text(0, c)));
        } else if (c == 1) ver.Set(names[c], Value::Int(r.Int(0, c)));
        else ver.Set(names[c], Value::Str(r.Text(0, c)));
    }
    res.text = "versions: schema " + (r.Null(0, 0) ? std::string("-") : r.Text(0, 0)) + "; plugin decoder " +
               (r.Null(0, 2) ? std::string("(not recorded)") : r.Text(0, 2)) + "; asset extractor " +
               (r.Null(0, 3) ? std::string("(not recorded)") : r.Text(0, 3)) + "; string files " +
               (r.Null(0, 4) ? std::string("(not recorded)") : r.Text(0, 4)) + "; schema changed " +
               (r.Null(0, 5) ? std::string("-") : r.Text(0, 5)) + "\n";
    v.Set("versions", ver);
    StaleCounts stale;
    if (!ReadStale(db, &stale, &error)) return fail(error);
    if (!db.Query("SELECT count(*) FROM skyrim.plugin", {}, &r, &error)) return fail(error);
    const int64_t plugins = r.Int(0, 0);
    Value feeders = Value::Map();
    Value pv = Value::Map();
    pv.Set("not_current", Value::Int(stale.plugins));
    pv.Set("total", Value::Int(plugins));
    feeders.Set("plugins", pv);
    res.text += "plugins not current: " + std::to_string(stale.plugins) + " of " + std::to_string(plugins) + "\n";
    if (!db.Query("SELECT e.name, count(*) FILTER (WHERE NOT x.is_current), count(*) FROM skyrim.extraction x JOIN skyrim.extractor e USING "
                  "(extractor_id) GROUP BY e.name ORDER BY e.name",
                  {}, &r, &error))
        return fail(error);
    Value ex = Value::Map();
    for (int i = 0; i < r.Rows(); ++i) {
        Value e = Value::Map();
        e.Set("not_current", Value::Int(r.Int(i, 1)));
        e.Set("total", Value::Int(r.Int(i, 2)));
        ex.Set(r.Text(i, 0), e);
        res.text += "extraction " + r.Text(i, 0) + " not current: " + r.Text(i, 1) + " of " + r.Text(i, 2) + "\n";
    }
    feeders.Set("extractions", ex);
    v.Set("feeders", feeders);
    res.staleTotal = stale.plugins;
    for (const auto& [name, n] : stale.byExtractor) res.staleTotal += n;
    std::vector<std::string> tables;
    if (!SkyrimTables(db, &tables, &error)) return fail(error);
    std::map<std::string, std::vector<std::string>> line;  // table -> component, version, release, at, rows, state
    if (!db.Query("SELECT table_name, coalesce(component, ''), coalesce(component_version::text, ''), coalesce(verified_release, ''), "
                  "coalesce(verified_at::text, ''), coalesce(row_count::text, ''), coalesce(state, 'unknown') FROM skyrim.table_status",
                  {}, &r, &error))
        return fail(error);
    for (int i = 0; i < r.Rows(); ++i) line[r.Text(i, 0)] = {r.Text(i, 1), r.Text(i, 2), r.Text(i, 3), r.Text(i, 4), r.Text(i, 5), r.Text(i, 6)};
    std::map<std::string, std::map<std::string, int64_t>> byComponent;  // component -> state -> tables
    Value tv = Value::List();
    std::string notCurrent;
    for (const auto& t : tables) {
        const TableFeed f = FeedOf(t);
        auto it = line.find(t);
        const std::string state = it == line.end() ? "(no line)" : it->second[5];
        const int64_t n = stale.Of(f);
        ++byComponent[f.component][state];
        Value e = Value::Map();
        e.Set("table", Value::Str(t));
        e.Set("component", Value::Str(f.component));
        e.Set("state", Value::Str(state));
        e.Set("stale_feeders", Value::Int(n));
        if (it != line.end()) {
            e.Set("component_version", it->second[1].empty() ? Value() : Value::Int(strtoll(it->second[1].c_str(), nullptr, 10)));
            e.Set("verified_release", it->second[2].empty() ? Value() : Value::Str(it->second[2]));
            e.Set("verified_at", it->second[3].empty() ? Value() : Value::Str(it->second[3]));
            e.Set("row_count", it->second[4].empty() ? Value() : Value::Int(strtoll(it->second[4].c_str(), nullptr, 10)));
        }
        tv.Items().push_back(std::move(e));
        if (state != "current" && t.rfind("t_", 0) != 0)
            notCurrent += "  " + t + " (" + f.component + "): " + state + ", " + std::to_string(n) + " stale feeders\n";
    }
    v.Set("tables", tv);
    res.text += "tables by component and state:\n";
    for (const auto& [c, states] : byComponent) {
        res.text += "  " + c + ":";
        for (const auto& [st, n] : states) res.text += " " + st + " " + std::to_string(n);
        res.text += "\n";
    }
    if (!notCurrent.empty()) res.text += "tables not 'current' (the per-type t_ tables are counted above):\n" + notCurrent;
    res.text += res.staleTotal == 0 ? "stale feeders: none (declare-current can run)\n"
                                    : "stale feeders: " + std::to_string(res.staleTotal) + " (declare-current refuses the tables they feed)\n";
    v.Set("stale_total", Value::Int(res.staleTotal));
    std::string ignored;
    db.Exec("COMMIT", &ignored);
    WriteJson(v, &res.json);
    return res;
}

CorpusDeclareResult CorpusPgDeclareCurrent(const CorpusDeclareOptions& opt) {
    CorpusDeclareResult res;
    std::string error;
    Pg db;
    bool inTx = false;
    auto fail = [&](const std::string& e) {
        if (inTx) {
            std::string ignored;
            db.Exec("ROLLBACK", &ignored);
        }
        res.exitCode = 1;
        res.error = e;
        return res;
    };
    std::string release = opt.release;
    if (release.empty() || release.find_first_of("\t\r\n") != std::string::npos)
        return fail("--release <skqe commit> is required (the build that verified the tables)");
    DataVersions mine;
    if (!BuildDataVersions(opt.patterns, opt.decoderVersionForTest, opt.assetVersionForTest, &mine, &error)) return fail(error);
    if (!db.Connect(opt.conninfo, &error)) return fail(error);
    // One snapshot, and no pg-schema meanwhile (it takes this lock to record versions).
    if (!db.Exec("BEGIN ISOLATION LEVEL REPEATABLE READ", &error)) return fail(error);
    inTx = true;
    PgResult r;
    if (!db.Exec("LOCK TABLE skyrim.data_version IN SHARE MODE", &error) ||
        !db.Query("SELECT component, version FROM skyrim.data_version", {}, &r, &error))
        return fail(error);
    std::map<std::string, std::string> have;
    for (int i = 0; i < r.Rows(); ++i) have[r.Text(i, 0)] = r.Text(i, 1);
    for (const auto& [c, mineV] : std::vector<std::pair<std::string, std::string>>{
             {"decoder", mine.decoder}, {"assets", mine.assets}, {"strings", mine.strings}}) {
        if (!have.count(c) || have[c] != mineV)
            return fail("the database's current " + c + " version is " + (have.count(c) ? "'" + have[c] + "'" : std::string("not recorded")) +
                        ", this skqe's is '" + mineV + "': run skqe corpus pg-schema with the build that wrote the data");
    }
    std::vector<std::string> all, chosen;
    if (!SkyrimTables(db, &all, &error)) return fail(error);
    const std::set<std::string> exist(all.begin(), all.end());
    if (opt.tables.empty()) chosen = all;
    for (const auto& t : opt.tables) {
        if (!exist.count(t)) return fail("no table skyrim." + t);
        chosen.push_back(t);
    }
    StaleCounts stale;
    if (!ReadStale(db, &stale, &error)) return fail(error);
    std::string refused;
    int64_t refusedN = 0;
    for (const auto& t : chosen) {
        const int64_t n = stale.Of(FeedOf(t));
        if (n == 0) continue;
        if (++refusedN <= 20) refused += "\n  " + t + ": " + std::to_string(n) + " stale feeders";
    }
    if (refusedN)
        return fail("refused: " + std::to_string(refusedN) + " tables still have feeders that are not current (nothing changed)" + refused +
                    (refusedN > 20 ? "\n  ..." : "") + "\n(skqe corpus status lists them; re-decode / re-read them first)");
    std::map<std::string, int64_t> versions;
    if (!ComponentVersions(db, &versions, &error)) return fail(error);
    CopyRows rows;
    for (const auto& t : chosen) {
        const std::string comp = FeedOf(t).component;
        int64_t count = -1;
        if (opt.exactCounts) {
            if (!db.Query("SELECT count(*) FROM skyrim.\"" + t + "\"", {}, &r, &error)) return fail(error);
            count = r.Int(0, 0);
        } else {
            // The planner's estimate (as of the last ANALYZE): the table and its partitions; -1 = never analyzed.
            if (!db.Query("SELECT CASE WHEN bool_or(c.reltuples < 0) THEN NULL ELSE sum(c.reltuples)::bigint END FROM pg_class c "
                          "JOIN pg_namespace n ON n.oid = c.relnamespace AND n.nspname = 'skyrim' WHERE c.relname = $1 OR c.oid IN "
                          "(SELECT i.inhrelid FROM pg_inherits i JOIN pg_class p ON p.oid = i.inhparent JOIN pg_namespace pn ON "
                          "pn.oid = p.relnamespace AND pn.nspname = 'skyrim' WHERE p.relname = $1)",
                          {t}, &r, &error))
                return fail(error);
            count = r.Rows() && !r.Null(0, 0) ? r.Int(0, 0) : -1;
        }
        rows.Text(t).Text(comp);
        auto v = versions.find(comp);
        if (v == versions.end()) rows.Null();
        else rows.Int(v->second);
        rows.Text(release);
        if (count < 0) rows.Null();
        else rows.Int(count);
        rows.End();
    }
    if (!db.Exec("CREATE TEMP TABLE IF NOT EXISTS skqe_declare (table_name text, component text, component_version integer, "
                 "verified_release text, row_count bigint); TRUNCATE skqe_declare;",
                 &error) ||
        !db.Copy("COPY skqe_declare FROM STDIN", rows.data(), &error) ||
        !db.Query("INSERT INTO skyrim.table_status AS s (table_name, component, component_version, verified_release, verified_at, row_count, "
                  "state) SELECT table_name, component, component_version, verified_release, now(), row_count, 'current' FROM skqe_declare "
                  "ORDER BY 1 ON CONFLICT (table_name) DO UPDATE SET component = EXCLUDED.component, component_version = "
                  "EXCLUDED.component_version, verified_release = EXCLUDED.verified_release, verified_at = EXCLUDED.verified_at, "
                  "row_count = EXCLUDED.row_count, state = 'current'",
                  {}, &r, &error) ||
        !db.Exec("COMMIT", &error))
        return fail(error);
    inTx = false;
    res.declared = r.Affected();
    res.message = std::to_string(res.declared) + " tables declared current (release " + release + "; " + mine.decoder + "; " + mine.assets +
                  "; " + mine.strings + (opt.exactCounts ? "; exact row counts)" : "; row counts are the planner's estimates)");
    return res;
}

namespace {
