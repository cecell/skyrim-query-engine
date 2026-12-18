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

bool BuildDataVersions(const std::wstring& patterns, int decoderForTest, int assetForTest, int stringsForTest, DataVersions* v,
                       std::string* error) {
    std::string patternsText;
    v->decoder = CorpusExtractorVersion(patterns, decoderForTest, &patternsText, error);
    if (v->decoder.empty()) return false;
    v->decoderN = decoderForTest > 0 ? decoderForTest : kCorpusDecoderVersion;
    v->assets = CorpusAssetExtractorVersion(assetForTest);
    v->assetsN = assetForTest > 0 ? assetForTest : kAssetDecoderVersion;
    v->stringsN = stringsForTest > 0 ? stringsForTest : kCorpusStringsVersion;
    v->strings = "strings " + std::to_string(v->stringsN);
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

// Orphans: contents no file of the corpus holds any more, so no run can read or decode them again. A content is held when
// a public.arch_out file has it (skyrim.file_content) or a BSA that such a file has lists it (skyrim.bsa_file); a string
// file is also held while a held plugin reads its texts from it (plugin_strings). A plugin is an orphan when its content is.
std::string HeldSql(const std::string& col) {
    return "(EXISTS (SELECT 1 FROM skyrim.file_content fc WHERE fc.content_id = " + col +
           ") OR EXISTS (SELECT 1 FROM skyrim.bsa_file bf JOIN skyrim.file_content bc ON bc.content_id = bf.bsa_id WHERE bf.content_id = " + col +
           "))";
}
// The orphan condition for the content in `col` (true = orphan).
std::string OrphanSql(const std::string& col) {
    return "(NOT " + HeldSql(col) + " AND NOT EXISTS (SELECT 1 FROM skyrim.plugin_strings ps JOIN skyrim.plugin p USING (plugin_id) WHERE "
           "ps.content_id = " + col + " AND " + HeldSql("p.content_id") + "))";
}
bool CountOrphans(Pg& db, int64_t* plugins, int64_t* contents, std::string* error) {
    PgResult r;
    if (!db.Query("SELECT (SELECT count(*) FROM skyrim.plugin p WHERE NOT " + HeldSql("p.content_id") +
                      "), (SELECT count(*) FROM skyrim.content c WHERE " + OrphanSql("c.content_id") + ")",
                  {}, &r, error))
        return false;
    *plugins = r.Int(0, 0);
    *contents = r.Int(0, 1);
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

// The N and the catalog of "decoder N; catalog <hex>" (N = 0 when it is not one).
void DecoderParts(const std::string& v, int* n, std::string* catalog) {
    *n = 0;
    catalog->clear();
    if (v.rfind("decoder ", 0) != 0) return;
    *n = atoi(v.c_str() + 8);
    const size_t at = v.find("; catalog ");
    if (at != std::string::npos) *catalog = v.substr(at + 10);
}
int NumberAfter(const std::string& v, const char* prefix) {
    const size_t n = strlen(prefix);
    return v.compare(0, n, prefix) == 0 ? atoi(v.c_str() + n) : 0;
}

// Records this build's data versions. The invariant it keeps: is_current = written by the version data_version names.
// A component with no row yet (a database coming from core 7) is recorded, and the rows already at that version become
// current (they all hold the column default, false). For a component whose recorded version differs, in one transaction:
//   decoder: plugins of another decoder version -> is_current false;
//   assets:  the new version's extractor rows; the extraction rows of an older version K of an extractor whose rows the
//            new version N keeps (since <= K < N, CorpusAssetExtractors) are re-pointed to version N, their flag kept;
//            every asset extraction of another version -> false;
//   strings: skqe-strings extractions of another version -> false;
// so a row marked stale by hand stays stale (only a writer makes a row current). Then the table_status lines of tables
// with stale feeders go from 'current' to 'upgrading'.
// Without `force` a version moves only forward: a lower N, or a decoder of another catalog, is refused (nothing recorded),
// so a pg-schema of a development build, or with another --patterns / SKQE_DATA, cannot mark the database stale.
bool RegisterVersions(Pg& db, const DataVersions& v, bool force, std::string* message, std::string* error) {
    PgResult r;
    if (!db.Exec("BEGIN", error)) return false;
    auto fail = [&]() {
        std::string ignored;
        db.Exec("ROLLBACK", &ignored);
        return false;
    };
    // One registration at a time (another pg-schema waits here); a writer's FOR SHARE on its version row makes the
    // upsert below wait for its transaction (lock_timeout ends the wait).
    if (!db.Exec("LOCK TABLE skyrim.data_version IN SHARE ROW EXCLUSIVE MODE", error) ||
        !db.Query("SELECT component, version FROM skyrim.data_version", {}, &r, error))
        return fail();
    std::map<std::string, std::string> have;
    for (int i = 0; i < r.Rows(); ++i) have[r.Text(i, 0)] = r.Text(i, 1);
    // Forward only, unless forced.
    {
        std::vector<std::string> back;
        if (have.count("decoder") && have["decoder"] != v.decoder) {
            int hn = 0;
            std::string hc, mc;
            int mn = 0;
            DecoderParts(have["decoder"], &hn, &hc);
            DecoderParts(v.decoder, &mn, &mc);
            if (mn < hn || hc != mc) back.push_back("plugin decoder '" + have["decoder"] + "' -> '" + v.decoder + "'" + (hc != mc ? " (another catalog)" : " (lower)"));
        }
        if (have.count("assets") && have["assets"] != v.assets && CorpusAssetVersionNumber(v.assets) < CorpusAssetVersionNumber(have["assets"]))
            back.push_back("asset extractor '" + have["assets"] + "' -> '" + v.assets + "' (lower)");
        if (have.count("strings") && have["strings"] != v.strings && NumberAfter(v.strings, "strings ") < NumberAfter(have["strings"], "strings "))
            back.push_back("string file reader '" + have["strings"] + "' -> '" + v.strings + "' (lower)");
        if (!back.empty() && !force) {
            *error = "the data versions were not recorded (nothing changed):";
            for (const auto& b : back) *error += "\n  " + b;
            *error += "\nThat would make the rows of the recorded version stale. Run pg-schema with the build that writes the data, or "
                      "pass --set-data-versions to record this build's versions on purpose.";
            return fail();
        }
    }
    // A change waits, before it marks anything, for every writer that holds its version row FOR SHARE (lock_timeout bounds
    // the wait, then pg-schema names them): the stale marks below are new statements, so they see what those writers
    // committed; writers that start meanwhile wait for this transaction and then find the new version and stop.
    if (have.size() < 3 || have["decoder"] != v.decoder || have["assets"] != v.assets || have["strings"] != v.strings) {
        if (!db.Query("SELECT component FROM skyrim.data_version ORDER BY component FOR UPDATE", {}, nullptr, error)) return fail();
    }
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
        const bool first = !have.count("decoder");
        changed = true;
        if (!db.Query("UPDATE skyrim.plugin SET is_current = false WHERE is_current AND decoder_version IS DISTINCT FROM $1", {v.decoder}, nullptr,
                      error) ||
            (first && !db.Query("UPDATE skyrim.plugin SET is_current = true WHERE NOT is_current AND decoder_version = $1", {v.decoder}, nullptr,
                                error)) ||
            !record("decoder", v.decoder, v.decoderN, std::string()))
            return fail();
        PgResult n;
        if (!db.Query("SELECT count(*) FILTER (WHERE NOT is_current), count(*) FROM skyrim.plugin", {}, &n, error)) return fail();
        said.push_back("plugin decoder " + from("decoder") + " -> '" + v.decoder + "': " + n.Text(0, 0) + " of " + n.Text(0, 1) +
                       " plugins not current (to decode again)");
    }
    // The asset extractor.
    if (!have.count("assets") || have["assets"] != v.assets) {
        const bool first = !have.count("assets");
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
            // describe are the content's, already described by the one moved). The flag moves with it; on the first
            // registration every row still holds the default, and the kept ones are what version N writes: current.
            PgResult moved;
            if (!db.Query(std::string("WITH pick AS (SELECT DISTINCT ON (x.content_id) x.content_id, x.extractor_id FROM skyrim.extraction x WHERE "
                                      "x.extractor_id = ANY($1::smallint[]) AND NOT EXISTS (SELECT 1 FROM skyrim.extraction y WHERE y.content_id = "
                                      "x.content_id AND y.extractor_id = $2) ORDER BY x.content_id, x.extractor_id DESC) "
                                      "UPDATE skyrim.extraction x SET extractor_id = $2") +
                              (first ? ", is_current = true" : "") +
                              " FROM pick WHERE x.content_id = pick.content_id AND x.extractor_id = pick.extractor_id",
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
        if (!db.Query("UPDATE skyrim.extraction SET is_current = false WHERE is_current AND extractor_id = ANY($2::smallint[]) AND NOT "
                      "extractor_id = ANY($1::smallint[])",
                      {curArr, allArr}, nullptr, error) ||
            (first && !db.Query("UPDATE skyrim.extraction SET is_current = true WHERE NOT is_current AND extractor_id = ANY($1::smallint[])",
                                {curArr}, nullptr, error)) ||
            !record("assets", v.assets, v.assetsN, note))
            return fail();
        PgResult n;
        if (!db.Query("SELECT count(*) FILTER (WHERE NOT x.is_current), count(*) FROM skyrim.extraction x WHERE x.extractor_id = ANY($1::smallint[])",
                      {allArr}, &n, error))
            return fail();
        said.push_back("asset extractor " + from("assets") + " -> '" + v.assets + "': " + std::to_string(carried) +
                       " extractions kept (their rows are what " + v.assets + " writes), " + n.Text(0, 0) + " of " + n.Text(0, 1) +
                       " not current (to read again)");
    }
    // The string file reader.
    if (!have.count("strings") || have["strings"] != v.strings) {
        const bool first = !have.count("strings");
        changed = true;
        if (!db.Query("UPDATE skyrim.extraction x SET is_current = false FROM skyrim.extractor e WHERE e.extractor_id = x.extractor_id "
                      "AND e.name = $2 AND x.is_current AND e.version <> $1",
                      {v.strings, kStringsExtractor}, nullptr, error) ||
            (first && !db.Query("UPDATE skyrim.extraction x SET is_current = true FROM skyrim.extractor e WHERE e.extractor_id = x.extractor_id "
                                "AND e.name = $2 AND NOT x.is_current AND e.version = $1",
                                {v.strings, kStringsExtractor}, nullptr, error)) ||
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
    int64_t orphanPlugins = 0, orphanContents = 0;
    if (!CountOrphans(db, &orphanPlugins, &orphanContents, &error)) return fail(error);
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
    res.orphanPlugins = orphanPlugins;
    res.orphanContents = orphanContents;
    Value ov = Value::Map();
    ov.Set("plugins", Value::Int(orphanPlugins));
    ov.Set("contents", Value::Int(orphanContents));
    v.Set("orphans", ov);
    res.text += "orphans (no file of the corpus holds them; skqe corpus prune-orphans removes them): " + std::to_string(orphanPlugins) +
                " plugins, " + std::to_string(orphanContents) + " contents\n";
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

CorpusStatusResult CorpusPgPreflight(const std::string& conninfo) {
    CorpusStatusResult res;
    auto fail = [&](const std::string& e) {
        res.exitCode = 1;
        res.error = e;
        return res;
    };
    Pg db;
    std::string error;
    if (!db.Connect(conninfo, &error)) return fail(error);
    if (!db.Exec("BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY", &error)) return fail(error);
    PgResult r;
    int stops = 0, warns = 0;
    std::string& t = res.text;
    auto line = [&](const char* level, const std::string& what) {
        if (std::string(level) == "STOP") ++stops;
        if (std::string(level) == "WARN") ++warns;
        t += std::string(level) + "  " + what + "\n";
    };
    if (!db.Query("SELECT current_user, current_database(), pg_size_pretty(pg_database_size(current_database())), "
                  "to_regclass('skyrim.schema_version') IS NOT NULL",
                  {}, &r, &error))
        return fail(error);
    const std::string me = r.Text(0, 0);
    line("info", "connected as " + me + " to database " + r.Text(0, 1) + " (" + r.Text(0, 2) +
                     "): check the free disk on the server (df -h); a full re-decode needs up to the plugin tables' size again until VACUUM");
    if (r.Text(0, 3) != "t") {
        line("info", "schema skyrim is not there: pg-schema creates it");
    } else {
        int core = 0;
        if (!db.Query("SELECT version FROM skyrim.schema_version WHERE component = 'core'", {}, &r, &error)) return fail(error);
        core = r.Rows() ? static_cast<int>(r.Int(0, 0)) : 0;
        int want = 0;
        CorpusPgSchemaText(&want);
        line(core > want ? "STOP" : "info", "schema skyrim is core version " + std::to_string(core) + ", this skqe's is " + std::to_string(want) +
                                               (core > want ? " (newer: pg-schema refuses it)" : ""));
        // What the 7 -> 8 upgrade creates: there already on an older schema = made by hand; CREATE ... IF NOT EXISTS keeps it as it is.
        if (core < want) {
            for (const char* o : {"data_version", "table_status", "db_version", "stat_mnam", "vmad_scripts", "nif_ref", "hkx_ref", "pex_form_ref",
                                  "pex_lookup", "removed", "file_content_gone"}) {
                if (!db.Query(std::string("SELECT to_regclass('skyrim.") + o + "') IS NOT NULL", {}, &r, &error)) return fail(error);
                if (r.Text(0, 0) == "t")
                    line("WARN", std::string("skyrim.") + o + " is there already (made by hand?): the upgrade keeps it as it is; compare it with "
                                                               "schema.sql before the upgrade");
            }
            if (!db.Query("SELECT table_name || '.' || column_name FROM information_schema.columns WHERE table_schema = 'skyrim' AND "
                          "((table_name IN ('plugin', 'extraction') AND column_name = 'is_current') OR (table_name = 'extractor' AND column_name = 'note') "
                          "OR (table_name = 'file_content' AND column_name = 'arch_id'))",
                          {}, &r, &error))
                return fail(error);
            for (int i = 0; i < r.Rows(); ++i) line("WARN", "column skyrim." + r.Text(i, 0) + " is there already (made by hand?)");
            if (!db.Query("SELECT (SELECT count(*) FROM pg_proc p JOIN pg_namespace n ON n.oid = p.pronamespace AND n.nspname = 'skyrim' WHERE "
                          "p.proname = 'file_content_gone_log'), (SELECT count(*) FROM pg_trigger WHERE tgname = 'file_content_gone_log')",
                          {}, &r, &error))
                return fail(error);
            if (r.Int(0, 0)) line("WARN", "function skyrim.file_content_gone_log is there already: the upgrade replaces it");
            if (r.Int(0, 1)) line("WARN", "trigger file_content_gone_log is there already: the upgrade replaces it");
        }
        // pg-schema's own rule: every table, view and sequence of schema skyrim belongs to the schema's owner (else it refuses).
        // Giving one to the owner (ALTER ... OWNER TO) takes its rights from the role that had it: grant them back (the vector
        // job's role on text_embedding / embedding_model, the role that writes docs).
        if (!db.Query("SELECT c.relname, CASE c.relkind WHEN 'v' THEN 'view' WHEN 'S' THEN 'sequence' ELSE 'table' END, pg_get_userbyid(c.relowner), "
                      "pg_get_userbyid(n.nspowner) FROM pg_class c JOIN pg_namespace n ON n.oid = c.relnamespace AND n.nspname = 'skyrim' WHERE "
                      "c.relkind IN ('r', 'p', 'v', 'S') AND c.relowner <> n.nspowner ORDER BY 1",
                      {}, &r, &error))
            return fail(error);
        for (int i = 0; i < r.Rows() && i < 20; ++i)
            line("STOP", "skyrim." + r.Text(i, 0) + " (" + r.Text(i, 1) + ") belongs to " + r.Text(i, 2) + ", not the schema's owner " + r.Text(i, 3) +
                             ": pg-schema refuses; ALTER ... OWNER TO " + r.Text(i, 3) + " and grant the old owner what it writes");
        if (r.Rows() > 20) line("STOP", std::to_string(r.Rows() - 20) + " more objects of schema skyrim belong to other roles");
        // skyrim.docs: its definition and owner (the upgrade comments it only when it has no comment, which needs ownership).
        if (!db.Query("SELECT pg_get_userbyid(c.relowner), coalesce(obj_description(c.oid, 'pg_class'), ''), (SELECT string_agg(a.attname || ' ' || "
                      "format_type(a.atttypid, a.atttypmod) || CASE WHEN a.attnotnull THEN ' not null' ELSE '' END, ', ' ORDER BY a.attnum) FROM "
                      "pg_attribute a WHERE a.attrelid = c.oid AND a.attnum > 0 AND NOT a.attisdropped) FROM pg_class c JOIN pg_namespace n ON "
                      "n.oid = c.relnamespace AND n.nspname = 'skyrim' WHERE c.relname = 'docs'",
                      {}, &r, &error))
            return fail(error);
        if (r.Rows()) {
            const std::string owner = r.Text(0, 0), comment = r.Text(0, 1), cols = r.Text(0, 2);
            const std::string wantCols = "task text not null, path text not null, description text not null, updated_at timestamp with time zone not null";
            line(cols == wantCols ? "info" : "WARN", "skyrim.docs: " + cols + (cols == wantCols ? " (as schema.sql)" : " (schema.sql has: " + wantCols + ")"));
            if (owner != me && comment.empty())
                line("STOP", "skyrim.docs belongs to " + owner + " and has no comment: the upgrade's COMMENT ON TABLE needs its owner (run pg-schema as " +
                                 owner + ", or comment it first)");
            else
                line("info", "skyrim.docs belongs to " + owner + (comment.empty() ? "" : ", has its comment"));
        }
        // The extractor versions the extraction rows name: the carry trusts the version strings.
        if (!db.Query("SELECT e.name, e.version, count(*) FROM skyrim.extraction x JOIN skyrim.extractor e USING (extractor_id) GROUP BY 1, 2 "
                      "ORDER BY 1, 2",
                      {}, &r, &error))
            return fail(error);
        std::set<std::string> assetVersions;
        for (int i = 0; i < r.Rows(); ++i) {
            line("info", "extraction rows of " + r.Text(i, 0) + " '" + r.Text(i, 1) + "': " + r.Text(i, 2));
            if (r.Text(i, 0).rfind("asset-", 0) == 0 || r.Text(i, 0) == "bsa-list") assetVersions.insert(r.Text(i, 1));
        }
        std::map<int, std::set<std::string>> byNumber;
        for (const auto& v : assetVersions) byNumber[CorpusAssetVersionNumber(v)].insert(v);
        for (const auto& [n, vs] : byNumber)
            if (vs.size() > 1) {
                std::string list;
                for (const auto& v : vs) list += (list.empty() ? "'" : ", '") + v + "'";
                line("WARN", "several asset extractor versions parse as " + std::to_string(n) + " (" + list +
                                 "): the carry treats them alike; a test or override build may have written some");
            }
    }
    // The role: pg-schema runs only as the owner of schema skyrim (it refuses otherwise); a superuser is never the right one
    // (what it would create, the SECURITY DEFINER trigger function among them, must belong to the schema's owner).
    if (!db.Query("SELECT r.rolsuper, (SELECT pg_get_userbyid(nspowner) FROM pg_namespace WHERE nspname = 'skyrim') FROM pg_roles r WHERE r.rolname = "
                  "current_user",
                  {}, &r, &error))
        return fail(error);
    if (r.Rows() && r.Text(0, 0) == "t") line("STOP", me + " is a superuser: run pg-schema as the owner of schema skyrim (role skyrim)");
    if (r.Rows() && !r.Null(0, 1) && r.Text(0, 1) != me)
        line("STOP", "schema skyrim belongs to " + r.Text(0, 1) + ", not " + me + ": pg-schema refuses to run as another role");
    // nas-corpus's side: arch_out.fk_arch (file_content.arch_id comes from it), and its log of deleted archives.
    if (!db.Query("SELECT EXISTS (SELECT 1 FROM information_schema.columns WHERE table_schema = 'public' AND table_name = 'arch_out' AND column_name = "
                  "'fk_arch'), to_regclass('public.archive_deleted') IS NOT NULL, CASE WHEN to_regclass('public.archive_deleted') IS NULL THEN false "
                  "ELSE has_table_privilege('public.archive_deleted', 'SELECT') END",
                  {}, &r, &error))
        return fail(error);
    if (r.Text(0, 0) != "t") line("STOP", "public.arch_out has no column fk_arch (file_content.arch_id is filled from it)");
    if (r.Text(0, 1) != "t") line("info", "public.archive_deleted is not there: prune-orphans leaves the source fields of skyrim.removed empty");
    else if (r.Text(0, 2) != "t") line("WARN", me + " may not SELECT public.archive_deleted: prune-orphans would fail (GRANT SELECT)");
    else line("info", "public.archive_deleted is readable");
    // Writers of skqe still connected (stop them: SCHEMA_UPGRADE.md step 6), whatever their age.
    if (!db.Query("SELECT a.pid::text, a.application_name, coalesce(a.state, ''), coalesce(a.xact_start::text, '-') FROM pg_stat_activity a WHERE "
                  "a.datname = current_database() AND a.pid <> pg_backend_pid() AND a.application_name LIKE 'skqe%' ORDER BY 1",
                  {}, &r, &error))
        return fail(error);
    for (int i = 0; i < r.Rows(); ++i)
        line("STOP", "a skqe session is connected: pid " + r.Text(i, 0) + " (" + r.Text(i, 1) + ", " + r.Text(i, 2) + ", transaction since " +
                         r.Text(i, 3) + ")");
    // Long-open transactions and sessions holding locks in schema skyrim: the upgrade's ALTERs would wait for them.
    // (Autovacuum workers yield to the ALTERs: shown as information.)
    if (!db.Query("SELECT a.pid::text, coalesce(a.usename, ''), coalesce(a.application_name, ''), coalesce(a.state, ''), a.xact_start::text, "
                  "left(regexp_replace(coalesce(a.query, ''), '\\s+', ' ', 'g'), 120), coalesce(a.backend_type, '') FROM pg_stat_activity a WHERE "
                  "a.datname = current_database() AND a.pid <> pg_backend_pid() AND a.xact_start < now() - interval '1 minute' ORDER BY a.xact_start",
                  {}, &r, &error))
        return fail(error);
    for (int i = 0; i < r.Rows(); ++i)
        line(r.Text(i, 6) == "client backend" ? "STOP" : "info", "transaction open since " + r.Text(i, 4) + ": pid " + r.Text(i, 0) + " (" +
                                                                    r.Text(i, 6) + ", " + r.Text(i, 1) + ", " + r.Text(i, 2) + ", " + r.Text(i, 3) +
                                                                    "): " + r.Text(i, 5));
    if (!db.Query("SELECT l.pid::text, string_agg(DISTINCT c.relname || ' ' || l.mode, ', ') FROM pg_locks l JOIN pg_class c ON c.oid = "
                  "l.relation JOIN pg_namespace n ON n.oid = c.relnamespace AND n.nspname = 'skyrim' WHERE l.granted AND l.pid <> "
                  "pg_backend_pid() GROUP BY 1 ORDER BY 1",
                  {}, &r, &error))
        return fail(error);
    for (int i = 0; i < r.Rows(); ++i) line("WARN", "pid " + r.Text(i, 0) + " holds locks in schema skyrim: " + r.Text(i, 1));
    std::string ignored;
    db.Exec("COMMIT", &ignored);
    t += stops ? std::to_string(stops) + " thing(s) to deal with before the upgrade (STOP), " + std::to_string(warns) + " to look at (WARN)\n"
               : "nothing stops the upgrade" + (warns ? " (" + std::to_string(warns) + " to look at: WARN)" : std::string()) + "\n";
    res.exitCode = stops ? 1 : 0;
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
    if (!BuildDataVersions(opt.patterns, opt.decoderVersionForTest, opt.assetVersionForTest, opt.stringsVersionForTest, &mine, &error))
        return fail(error);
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
    // Orphans (no file of the corpus holds them, so no run can make them current or check them) block every declaration
    // until they are removed (the user's rule: orphaned rows are removed, and logged in skyrim.removed).
    int64_t orphanPlugins = 0, orphanContents = 0;
    if (!CountOrphans(db, &orphanPlugins, &orphanContents, &error)) return fail(error);
    if (orphanPlugins || orphanContents)
        return fail("refused: " + std::to_string(orphanPlugins) + " plugins and " + std::to_string(orphanContents) +
                    " contents are orphans (their files are gone from public.arch_out; nothing changed): run skqe corpus prune-orphans "
                    "(a dry run that counts them), then skqe corpus prune-orphans --apply --reason <why>");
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
    int64_t unchecked = 0;
    for (const auto& t : chosen) {
        const TableFeed f = FeedOf(t);
        if (!f.plugins && f.extractors.empty()) ++unchecked;
    }
    res.message = std::to_string(res.declared) + " tables declared current (release " + release + "; " + mine.decoder + "; " + mine.assets +
                  "; " + mine.strings + (opt.exactCounts ? "; exact row counts)" : "; row counts are the planner's estimates)");
    if (unchecked) res.message += "\n" + std::to_string(unchecked) + " of them have no feeders (dictionaries, bookkeeping): declared for their structure only";
    return res;
}

namespace {

// What nas-corpus's log says about the archive a content's lost links were in (the newest entry), else NULLs.
std::vector<Param> SourceOf(Pg& db, int64_t id, bool archiveLog, std::string* error, bool* ok) {
    std::vector<Param> src(6, Param::Null());
    *ok = true;
    if (!archiveLog) return src;
    PgResult d;
    if (!db.Query("SELECT coalesce(d.path || '/', '') || coalesce(d.file_name, ''), d.mod_id, d.file_id, d.version, d.deleted_at, d.reason "
                  "FROM skyrim.file_content_gone g JOIN public.archive_deleted d ON d.arch_id = g.arch_id WHERE g.content_id = $1 "
                  "ORDER BY d.deleted_at DESC, d.id DESC LIMIT 1",
                  {Param::Int(id)}, &d, error)) {
        *ok = false;
        return src;
    }
    if (d.Rows())
        for (int c = 0; c < 6; ++c) src[static_cast<size_t>(c)] = d.Null(0, c) ? Param::Null() : Param(d.Text(0, c));
    return src;
}

// Removes one orphan content inside the caller's transaction (its locks held, its orphan state checked): its plugins with
// every row, its own rows, the texts only they used; logs it in skyrim.removed. False with *error on a database error;
// *kept true when a held plugin still reads it as a string file (nothing removed).
bool RemoveContent(Pg& db, int64_t id, const std::string& reason, const std::string& whatExtra, const std::vector<Param>& src, int64_t* plugins,
                   int64_t* rowsOut, int64_t* textsOut, bool* kept, std::string* error) {
    *kept = false;
    PgResult r;
    // A held plugin reading it as a string file (text_use or plugin_strings): kept, whatever OrphanSql said.
    if (!db.Query("SELECT (SELECT count(*) FROM skyrim.text_use u JOIN skyrim.plugin p USING (plugin_id) WHERE u.strings_content_id = $1 AND " +
                      HeldSql("p.content_id") + ") + (SELECT count(*) FROM skyrim.plugin_strings ps JOIN skyrim.plugin p USING (plugin_id) WHERE "
                      "ps.content_id = $1 AND " + HeldSql("p.content_id") + ")",
                  {Param::Int(id)}, &r, error))
        return false;
    if (r.Int(0, 0) > 0) {
        *kept = true;
        return true;
    }
    if (!db.Query("SELECT sha256, kind, size_bytes FROM skyrim.content WHERE content_id = $1", {Param::Int(id)}, &r, error)) return false;
    if (r.Rows() == 0) {
        *kept = true;
        return true;
    }
    const std::string sha = r.Text(0, 0), kind = r.Text(0, 1);
    const Param size = r.Null(0, 2) ? Param::Null() : Param(r.Text(0, 2));
    int64_t rows = 0;
    auto del = [&](const std::string& sql) -> bool {
        PgResult d;
        if (!db.Query(sql, {Param::Int(id)}, &d, error)) return false;
        rows += d.Affected();
        return true;
    };
    // What it was: its plugin names, the paths it had in BSAs, the files it was (the links that went).
    PgResult w;
    if (!db.Query("SELECT (SELECT string_agg(n.name, ', ' ORDER BY n.name) FROM skyrim.plugin p JOIN skyrim.plugin_name n USING (name_id) "
                  "WHERE p.content_id = $1), (SELECT string_agg(x.path, '; ' ORDER BY x.path) FROM (SELECT DISTINCT pa.path FROM "
                  "skyrim.bsa_file bf JOIN skyrim.path pa USING (path_id) WHERE bf.content_id = $1 LIMIT 20) x), "
                  "(SELECT string_agg(x.f, '; ' ORDER BY x.f) FROM (SELECT DISTINCT coalesce(g.option || '/', '') || coalesce(pa.path, '(not game "
                  "data)') || ' (arch_out ' || g.arch_out_id || ')' AS f FROM skyrim.file_content_gone g LEFT JOIN skyrim.path pa ON pa.path_id = "
                  "g.data_path_id WHERE g.content_id = $1 LIMIT 20) x)",
                  {Param::Int(id)}, &w, error))
        return false;
    std::string what;
    if (!w.Null(0, 0)) what = "plugin " + w.Text(0, 0);
    if (!w.Null(0, 1)) what += (what.empty() ? "" : "; ") + std::string("in a BSA as ") + w.Text(0, 1);
    if (!w.Null(0, 2)) what += (what.empty() ? "" : "; ") + std::string("files ") + w.Text(0, 2);
    if (!whatExtra.empty()) what += (what.empty() ? "" : "; ") + whatExtra;
    if (!db.Exec("DELETE FROM skqe_prune_text", error)) return false;
    // Its plugins, with every row they have (the per-type rows by the tables they recorded, else every t_ table).
    PgResult ps;
    if (!db.Query("SELECT plugin_id, rec_tables FROM skyrim.plugin WHERE content_id = $1 ORDER BY plugin_id", {Param::Int(id)}, &ps, error))
        return false;
    for (int i = 0; i < ps.Rows(); ++i) {
        const int64_t pid = ps.Int(i, 0);
        std::vector<std::string> tables;
        if (!ps.Null(i, 1)) {
            std::string a = ps.Text(i, 1), cur;
            for (char ch : a.substr(1, a.size() >= 2 ? a.size() - 2 : 0)) {
                if (ch == ',') {
                    tables.push_back(cur);
                    cur.clear();
                } else if (ch != '"') {
                    cur += ch;
                }
            }
            if (!cur.empty()) tables.push_back(cur);
        } else {
            PgResult all;
            if (!db.Query("SELECT c.relname FROM pg_class c JOIN pg_namespace n ON n.oid = c.relnamespace AND n.nspname = 'skyrim' WHERE "
                          "c.relname LIKE 't\\_%' AND c.relkind IN ('r', 'p') AND NOT c.relispartition",
                          {}, &all, error))
                return false;
            for (int k = 0; k < all.Rows(); ++k) tables.push_back(all.Text(k, 0));
        }
        PgResult d;
        if (!db.Query("INSERT INTO skqe_prune_text SELECT DISTINCT text_id FROM skyrim.text_use WHERE plugin_id = $1", {Param::Int(pid)}, nullptr,
                      error))
            return false;
        for (const auto& t : tables) {
            if (t.empty() || t.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") != std::string::npos) continue;
            if (!db.Query("DELETE FROM skyrim." + RecQ(t) + " WHERE plugin_id = $1", {Param::Int(pid)}, &d, error)) return false;
            rows += d.Affected();
        }
        for (const char* t : {"form", "form_ref", "asset_ref", "text_use", "stat_mnam", "vmad_scripts", "plugin_master", "plugin_problem",
                              "plugin_strings", "plugin"}) {
            if (!db.Query(std::string("DELETE FROM skyrim.") + t + " WHERE plugin_id = $1", {Param::Int(pid)}, &d, error)) return false;
            rows += d.Affected();
        }
        ++*plugins;
    }
    // As a string file: the links of orphan plugins only (a held one keeps its rows: checked above), and their texts.
    const std::string orphanPlugins = "plugin_id IN (SELECT p.plugin_id FROM skyrim.plugin p WHERE NOT " + HeldSql("p.content_id") + ")";
    if (!db.Query("INSERT INTO skqe_prune_text SELECT DISTINCT text_id FROM skyrim.text_use WHERE strings_content_id = $1 AND " + orphanPlugins,
                  {Param::Int(id)}, nullptr, error) ||
        !db.Query("INSERT INTO skqe_prune_text SELECT text_id FROM skyrim.string_entry WHERE content_id = $1", {Param::Int(id)}, nullptr, error) ||
        !del("DELETE FROM skyrim.text_use WHERE strings_content_id = $1 AND " + orphanPlugins) ||
        !del("DELETE FROM skyrim.plugin_strings WHERE content_id = $1 AND " + orphanPlugins))
        return false;
    for (const char* sql :
         {"DELETE FROM skyrim.string_entry WHERE content_id = $1", "DELETE FROM skyrim.string_table WHERE content_id = $1",
          "DELETE FROM skyrim.nif_ref WHERE content_id = $1", "DELETE FROM skyrim.asset_nif_texture WHERE content_id = $1",
          "DELETE FROM skyrim.hkx_ref WHERE content_id = $1", "DELETE FROM skyrim.asset_hkx_name WHERE content_id = $1",
          "DELETE FROM skyrim.asset_tri_morph WHERE content_id = $1", "DELETE FROM skyrim.pex_form_ref WHERE content_id = $1",
          "DELETE FROM skyrim.pex_lookup WHERE content_id = $1", "DELETE FROM skyrim.asset_dds WHERE content_id = $1",
          "DELETE FROM skyrim.asset_nif WHERE content_id = $1", "DELETE FROM skyrim.asset_hkx WHERE content_id = $1",
          "DELETE FROM skyrim.asset_audio WHERE content_id = $1", "DELETE FROM skyrim.asset_lip WHERE content_id = $1",
          "DELETE FROM skyrim.asset_tri WHERE content_id = $1", "DELETE FROM skyrim.asset_tga WHERE content_id = $1",
          "DELETE FROM skyrim.asset_pex WHERE content_id = $1", "DELETE FROM skyrim.asset_fact WHERE content_id = $1",
          "DELETE FROM skyrim.extraction WHERE content_id = $1", "DELETE FROM skyrim.bsa_file WHERE bsa_id = $1",
          "DELETE FROM skyrim.bsa WHERE content_id = $1", "DELETE FROM skyrim.bsa_file WHERE content_id = $1"})
        if (!del(sql)) return false;
    // The texts only these rows referred to (a text another plugin or string file uses stays; text_embedding rows go with
    // their text through its foreign key, and only those).
    PgResult tx;
    if (!db.Query("DELETE FROM skyrim.text t USING (SELECT DISTINCT text_id FROM skqe_prune_text) d WHERE t.text_id = d.text_id AND NOT EXISTS "
                  "(SELECT 1 FROM skyrim.text_use u WHERE u.text_id = t.text_id) AND NOT EXISTS (SELECT 1 FROM skyrim.string_entry e WHERE "
                  "e.text_id = t.text_id)",
                  {}, &tx, error) ||
        !del("DELETE FROM skyrim.content WHERE content_id = $1"))
        return false;
    std::vector<Param> ins = {Param::Int(id), sha, kind, size, what.empty() ? Param::Null() : Param(PgText(what)), Param::Int(rows),
                              Param::Int(tx.Affected()), reason};
    ins.insert(ins.end(), src.begin(), src.end());
    if (!db.Query("INSERT INTO skyrim.removed (content_id, sha256, kind, size_bytes, what, rows_removed, texts_removed, reason, source_archive, "
                  "source_mod_id, source_file_id, source_version, source_deleted_at, source_reason) VALUES ($1, decode(substr($2, 3), 'hex'), $3, "
                  "$4, $5, $6, $7, $8, $9, $10, $11, $12, $13, $14)",
                  ins, nullptr, error))
        return false;
    *rowsOut += rows;
    *textsOut += tx.Affected();
    return true;
}

}  // namespace

CorpusPruneResult CorpusPgPruneOrphans(const CorpusPruneOptions& opt) {
    CorpusPruneResult res;
    Pg db;
    std::string error;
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
    const bool apply = opt.apply && !opt.dryRun;  // --dry-run always wins
    if (!db.Connect(opt.conninfo, &error)) return fail(error);
    PgResult r;
    if (!db.Query("SELECT to_regclass('skyrim.removed') IS NOT NULL AND to_regclass('skyrim.file_content_gone') IS NOT NULL, "
                  "to_regclass('public.archive_deleted') IS NOT NULL, EXISTS (SELECT 1 FROM information_schema.columns WHERE table_schema = "
                  "'public' AND table_name = 'arch_out' AND column_name = 'added_at'), (SELECT coalesce(max(id), 0) FROM public.arch_out), "
                  "EXISTS (SELECT 1 FROM information_schema.columns WHERE table_schema = 'public' AND table_name = 'arch_out' AND column_name = 'out')",
                  {}, &r, &error))
        return fail(error);
    if (r.Text(0, 0) != "t") return fail("schema skyrim has no table removed / file_content_gone (core 8 or older): run skqe corpus pg-schema");
    const bool archiveLog = r.Text(0, 1) == "t", hasAdded = r.Text(0, 2) == "t";
    int64_t seenArchOut = r.Int(0, 3);
    const bool hasOut = r.Text(0, 4) == "t";
    const std::string grace = std::to_string(opt.graceSeconds < 0 ? 0 : opt.graceSeconds);
    // --feed-paths: one or more LIKE patterns, comma separated; a folder matching any of them is fed.
    std::string feed;
    {
        std::string one;
        auto flush = [&]() {
            if (one.empty()) return;
            feed += std::string(feed.empty() ? "" : " OR ") + "pa.path LIKE '" + one + "'";
            one.clear();
        };
        for (char ch : opt.feedPaths) {
            if (ch == ',') flush();
            else one += ch == '\'' ? std::string("''") : std::string(1, ch);
        }
        flush();
        feed = "(" + (feed.empty() ? std::string("false") : feed) + ")";
    }
    // The arch_out rows skqe has not hashed as they are now: no link (maybe the same bytes under a new id: the size / CRC /
    // extension match), or a link whose size / CRC differ from the row's (nas-corpus updated it in place after a re-list).
    // Of the files the watcher feeds skqe (the plugin and asset kinds, under the share paths it watches, no "._" files), a row
    // is pending (the watcher's backlog) when it is new (added_at within the grace period: nas-corpus's insertion time; rows
    // older than that column read 2000-01-01, which alone says nothing) or linked but stale. A fed row that was never
    // extracted (out IS NULL) and is older than that is not the backlog (nas-corpus leaves files it could not extract so for
    // ever): it is counted and reported, and it still protects its possible matches (every row here is in the match set).
    // Rows inserted while this run goes on are added before each content.
    const std::string ext = "lower(substring(o.filename from '\\.([^.]*)$'))";
    const std::string staleLink = "EXISTS (SELECT 1 FROM skyrim.file_content fc WHERE fc.arch_out_id = o.id AND (fc.size_bytes <> o.size OR (o.crc IS "
                                  "NOT NULL AND fc.crc IS DISTINCT FROM o.crc)))";
    const std::string fed = ext + " = ANY('{esp,esm,esl,dds,nif,hkx,bsa,ba2,fuz,wav,xwm,lip,pex,psc,tri,tga,strings,dlstrings,ilstrings,btr,bto}'::text[]) "
                            "AND EXISTS (SELECT 1 FROM public.archives a JOIN public.paths pa ON pa.id = a.fk_out_path WHERE a.id = o.fk_arch AND "
                            + feed + ")";
    const std::string pending = std::string(hasAdded ? "o.added_at > now() - interval '" + grace + " seconds'" : "false") + " OR " + staleLink;
    const std::string unlinkedSelect = "SELECT o.id, o.size, o.crc, " + ext + " AS ext, (" + fed + ") AS fed, (" + pending + ") AS pending, " +
                                       (hasOut ? "o.out IS NULL" : "false") + " AS unextracted FROM public.arch_out o WHERE o.filename NOT LIKE '.\\_%' AND (NOT EXISTS (SELECT 1 FROM "
                                       "skyrim.file_content fc WHERE fc.arch_out_id = o.id) OR " + staleLink + ")";
    if (!db.Exec("CREATE TEMP TABLE IF NOT EXISTS skqe_prune_text (text_id bigint); DROP TABLE IF EXISTS skqe_unlinked; CREATE TEMP TABLE "
                 "skqe_unlinked AS " + unlinkedSelect + "; CREATE INDEX ON skqe_unlinked (size); CREATE INDEX ON skqe_unlinked (id); ANALYZE skqe_unlinked",
                 &error))
        return fail(error);
    if (!db.Query("SELECT count(*) FILTER (WHERE fed), count(*) FILTER (WHERE fed AND pending), count(*) FILTER (WHERE fed AND NOT pending AND "
                  "unextracted) FROM skqe_unlinked",
                  {}, &r, &error))
        return fail(error);
    const int64_t fedUnlinked = r.Int(0, 0);
    res.unlinkedRecent = hasAdded ? r.Int(0, 1) : fedUnlinked;
    res.unextracted = r.Int(0, 2);
    // The archives --feed-paths names: none means the pattern is wrong for this share (no file would count as fed, and the
    // backlog check would pass for nothing).
    if (!db.Query("SELECT count(*) FROM public.archives a JOIN public.paths pa ON pa.id = a.fk_out_path WHERE " + feed, {}, &r,
                  &error))
        return fail(error);
    res.fedArchives = r.Int(0, 0);
    // The evidence a content is gone (true = removable): its newest lost link older than the grace period, and no unlinked
    // arch_out row with the size of one of its lost links (and its CRC when both are known, its extension when known).
    auto goneSql = [&](const std::string& col) {
        return "(SELECT max(g.gone_at) < now() - interval '" + grace + " seconds' FROM skyrim.file_content_gone g WHERE g.content_id = " + col + ")";
    };
    // The match: an unlinked (or not yet re-hashed) arch_out row with the size of one of its lost links (and its CRC when
    // both are known, its extension when known), OR with the content's own size and a name its kind can have (any plugin
    // extension for a plugin: a re-release may rename .esp to .esm), so an orphan with no logged link is checked too.
    auto matchSql = [&](const std::string& col) {
        return "(EXISTS (SELECT 1 FROM skyrim.file_content_gone g LEFT JOIN skyrim.path pa ON pa.path_id = g.data_path_id JOIN skqe_unlinked u ON "
               "u.size = g.size_bytes AND (g.crc IS NULL OR u.crc IS NULL OR u.crc = g.crc) AND (pa.ext IS NULL OR pa.ext = '' OR u.ext = pa.ext) "
               "WHERE g.content_id = " + col + ") OR EXISTS (SELECT 1 FROM skyrim.content cc JOIN skqe_unlinked u ON u.size = cc.size_bytes WHERE "
               "cc.content_id = " + col + " AND CASE WHEN cc.kind = 'plugin' THEN u.ext IN ('esp', 'esm', 'esl') WHEN cc.kind = 'strings' THEN u.ext "
               "IN ('strings', 'dlstrings', 'ilstrings') WHEN cc.kind = 'nif' THEN u.ext IN ('nif', 'btr', 'bto') WHEN cc.kind IN ('dds', 'hkx', "
               "'bsa', 'ba2', 'fuz', 'wav', 'xwm', 'lip', 'pex', 'psc', 'tri', 'tga') THEN u.ext = cc.kind ELSE true END))";
    };
    // The orphans and their evidence. A file of an orphan BSA goes with its BSA (not on its own).
    if (!db.Query("SELECT c.content_id, c.kind, (SELECT count(*) FROM skyrim.plugin p WHERE p.content_id = c.content_id), " + goneSql("c.content_id") +
                      ", " + matchSql("c.content_id") + " FROM skyrim.content c WHERE " + OrphanSql("c.content_id") +
                      " AND NOT EXISTS (SELECT 1 FROM skyrim.bsa_file bf JOIN skyrim.content b ON b.content_id = bf.bsa_id WHERE bf.content_id = "
                      "c.content_id) ORDER BY c.content_id",
                  {}, &r, &error))
        return fail(error);
    std::vector<int64_t> removable;
    std::map<std::string, int64_t> byKind;
    int64_t plugins = 0;
    for (int i = 0; i < r.Rows(); ++i) {
        if (r.Text(i, 4) == "t") {
            ++res.matched;
            continue;
        }
        if (r.Null(i, 3)) {  // no logged link
            ++res.unlogged;
            if (!opt.includeUnlogged) continue;
        } else if (r.Text(i, 3) != "t") {
            ++res.tooRecent;
            continue;
        }
        removable.push_back(r.Int(i, 0));
        ++byKind[r.Text(i, 1)];
        plugins += r.Int(i, 2);
    }
    auto kinds = [&] {
        std::string k;
        for (const auto& [kind, n] : byKind) k += (k.empty() ? "" : ", ") + kind + " " + std::to_string(n);
        return k.empty() ? std::string("none") : k;
    };
    auto kept = [&] {
        return std::to_string(res.tooRecent) + " lost their file less than the grace period ago, " + std::to_string(res.matched) +
               " match an arch_out row with no link yet (probably the same file re-listed), " + std::to_string(res.unlogged) +
               " have no logged link" + (opt.includeUnlogged ? " (included)" : " (kept: --include-unlogged)");
    };
    const std::string backlog =
        hasAdded ? std::to_string(res.unlinkedRecent) + " arch_out rows of the files skqe is fed are pending (new within the grace period, not "
                                                        "extracted, or changed since skqe hashed them: the watcher's backlog; let it add them first, "
                                                        "or --include-unlinked)"
                 : "public.arch_out has no added_at column (an insertion time), so the watcher's backlog cannot be told from old unlinked rows (" +
                       std::to_string(fedUnlinked) + " unlinked rows of the files skqe is fed): --include-unlinked to run anyway";
    const bool backlogBlocks = !hasAdded || res.unlinkedRecent > 0;
    const std::string noFeed = "--feed-paths '" + opt.feedPaths + "' matches no archive's output folder (public.paths.path): the backlog check would "
                               "count nothing; give the pattern of the folders the watcher feeds skqe";
    const std::string feedLine = "; " + std::to_string(res.fedArchives) + " archives under --feed-paths, " + std::to_string(res.unextracted) +
                                 " fed files never extracted (not the backlog; still protect their matches)";
    if (!apply) {
        res.plugins = plugins;
        res.contents = static_cast<int64_t>(removable.size());
        res.message = "dry run (nothing changed): " + std::to_string(removable.size()) + " orphan contents to remove (" + kinds() + "; " +
                      std::to_string(plugins) + " plugins; files of removed BSAs go with them); not removed: " + kept() +
                      (backlogBlocks && !opt.includeUnlinked ? "; --apply would refuse: " + backlog : std::string()) +
                      (res.fedArchives == 0 ? "; --apply would refuse: " + noFeed : std::string()) + feedLine;
        return res;
    }
    if (res.fedArchives == 0) return fail("refused (nothing changed): " + noFeed);
    if (backlogBlocks && !opt.includeUnlinked) return fail("refused (nothing changed): " + backlog);
    const std::string reason = opt.reason.empty() ? std::string("orphan: its files are gone from public.arch_out") : PgText(opt.reason);
    for (const int64_t id : removable) {
        if (opt.maxContents > 0 && res.contents + res.members >= opt.maxContents) {
            ++res.leftOver;
            continue;
        }
        // arch_out rows inserted since the last look: into the unlinked set before this content is judged. Ids are allocated in
        // order but may commit out of order, so the last 10,000 ids before the newest seen are looked at again.
        if (!db.Query("SELECT coalesce(max(id), 0) FROM public.arch_out", {}, &r, &error)) return fail(error);
        if (r.Int(0, 0) >= seenArchOut) {
            if (!db.Exec("INSERT INTO skqe_unlinked " + unlinkedSelect + " AND o.id > " + std::to_string(seenArchOut - 10000) + " AND o.id <= " +
                             r.Text(0, 0) + " AND NOT EXISTS (SELECT 1 FROM skqe_unlinked x WHERE x.id = o.id)",
                         &error))
                return fail(error);
            seenArchOut = r.Int(0, 0);
        }
        if (!db.Exec("BEGIN", &error)) return fail(error);
        inTx = true;
        // The writers' locks: add-files' bucket of this content, then corpus add's content lock (the order neither waits in
        // the other way round), so no writer links or writes it meanwhile; then: still an orphan?
        if (!db.Query("SELECT pg_advisory_xact_lock($1::int4, (-1 - $2::bigint % 256)::int4), pg_advisory_xact_lock($1::int4, ($2::bigint % "
                      "2147483648)::int4)",
                      {Param::Int(kLockClass), Param::Int(id)}, nullptr, &error) ||
            !db.Query("SELECT " + OrphanSql("c.content_id") + ", c.kind IN ('bsa', 'ba2'), coalesce(" + goneSql("c.content_id") + ", " +
                          (opt.includeUnlogged ? "NOT EXISTS (SELECT 1 FROM skyrim.file_content_gone g WHERE g.content_id = c.content_id)" : "false") +
                          ") AND NOT " + matchSql("c.content_id") + " FROM skyrim.content c WHERE c.content_id = $1",
                      {Param::Int(id)}, &r, &error))
            return fail(error);
        // Still an orphan, and the evidence still holds (checked again here, under the locks).
        if (r.Rows() == 0 || r.Text(0, 0) != "t" || r.Text(0, 2) != "t") {
            ++res.skipped;
            if (!db.Exec("COMMIT", &error)) return fail(error);
            inTx = false;
            continue;
        }
        const bool archive = r.Text(0, 1) == "t";
        std::vector<std::pair<int64_t, std::string>> members;  // content, the extension it had in the BSA
        if (archive) {
            PgResult m;
            if (!db.Query("SELECT DISTINCT ON (bf.content_id) bf.content_id, pa.ext FROM skyrim.bsa_file bf JOIN skyrim.path pa USING (path_id) WHERE "
                          "bf.bsa_id = $1 AND bf.content_id IS NOT NULL ORDER BY bf.content_id, pa.ext",
                          {Param::Int(id)}, &m, &error))
                return fail(error);
            for (int i = 0; i < m.Rows(); ++i) members.push_back({m.Int(i, 0), m.Text(i, 1)});
        }
        bool ok = true, keptIt = false;
        const std::vector<Param> src = SourceOf(db, id, archiveLog, &error, &ok);
        if (!ok) return fail(error);
        if (!RemoveContent(db, id, reason, std::string(), src, &res.plugins, &res.rows, &res.texts, &keptIt, &error)) return fail(error);
        if (keptIt) {
            ++res.skipped;
            if (!db.Exec("ROLLBACK", &error)) return fail(error);
            inTx = false;
            continue;
        }
        ++res.contents;
        // The files of a removed BSA that nothing else holds now: removed with it (their locks taken if free, else left for
        // a later run).
        for (const auto& [m, mext] : members) {
            PgResult q;
            // Kept (not removed) when an unlinked arch_out row has its size and the extension it had in the BSA: the same bytes
            // may be shipped loose, not linked yet. (Files inside another, unlinked BSA are no arch_out rows: such a copy is not
            // seen; the file goes with this BSA and comes back when the other BSA is listed.)
            if (!db.Query("SELECT pg_try_advisory_xact_lock($1::int4, (-1 - $2::bigint % 256)::int4) AND pg_try_advisory_xact_lock($1::int4, "
                          "($2::bigint % 2147483648)::int4), " + OrphanSql("$2::bigint") +
                          ", EXISTS (SELECT 1 FROM skqe_unlinked u WHERE u.size = (SELECT size_bytes FROM skyrim.content WHERE content_id = $2) AND "
                          "(u.ext IS NULL OR $3 = '' OR u.ext = $3))",
                          {Param::Int(kLockClass), Param::Int(m), mext}, &q, &error))
                return fail(error);
            if (q.Text(0, 2) == "t") {
                ++res.matched;
                continue;
            }
            if (q.Text(0, 0) != "t" || q.Text(0, 1) != "t") continue;
            bool memberKept = false;
            if (!RemoveContent(db, m, reason, "a file of removed BSA content " + std::to_string(id), src, &res.plugins, &res.rows, &res.texts,
                               &memberKept, &error))
                return fail(error);
            if (!memberKept) ++res.members;
        }
        if (!db.Exec("COMMIT", &error)) return fail(error);
        inTx = false;
    }
    res.message = "removed " + std::to_string(res.contents) + " orphan contents (" + kinds() + ") with " + std::to_string(res.plugins) +
                  " plugins, and " + std::to_string(res.members) + " files of removed BSAs; " + std::to_string(res.rows) + " rows, " +
                  std::to_string(res.texts) + " texts nothing else used; logged in skyrim.removed" +
                  (res.skipped ? "; " + std::to_string(res.skipped) + " held again meanwhile and kept" : std::string()) +
                  (res.leftOver ? "; " + std::to_string(res.leftOver) + " left for the next run (--max)" : std::string()) + "; not removed: " + kept() +
                  ". Run again until it removes nothing.";
    return res;
}

namespace {
