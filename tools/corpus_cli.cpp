// skqe corpus build | cell | who | add | add-files | pg-schema | status | declare-current: the command line over src/corpus.h,
// src/corpus_pg.h and src/corpus_assets_pg.h.
#include "platform/platform.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "corpus.h"
#include "corpus_assets_pg.h"
#include "corpus_pg.h"
#include "side_files.h"
#include "data_files.h"
#include "pattern_engine.h"

using namespace skqe;

extern const char kHelpCorpus[];

namespace {

std::string U8(const std::wstring& w) {
    return platform::ToUtf8(w);
}

std::vector<std::string> SplitTypes(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    auto flush = [&] {
        while (!cur.empty() && cur.back() == ' ') cur.pop_back();
        size_t a = cur.find_first_not_of(' ');
        if (a != std::string::npos) {
            std::string t = cur.substr(a);
            for (char& c : t)
                if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
            if (t == "PLACED") {
                for (const char* p : kCorpusPlacedTypes) out.push_back(p);
            } else {
                out.push_back(t);
            }
        }
        cur.clear();
    };
    for (char c : s) {
        if (c == ',') flush();
        else cur += c;
    }
    flush();
    return out;
}

int Write(const std::string& text, const std::wstring& outPath, const std::wstring& db) {
    std::string why;
    if (!MayWriteReport(outPath, {db}, &why)) {
        fprintf(stderr, "corpus --out: refused: %s; nothing was written\n", why.c_str());
        return 2;
    }
    if (!outPath.empty()) {
        std::ofstream f(skqe::platform::ResolveCase(outPath), std::ios::binary);
        f << text;
        return f ? 0 : 1;
    }
    platform::SetBinaryStdout();
    fwrite(text.data(), 1, text.size(), stdout);
    return 0;
}

int CorpusUsage() {
    fprintf(stderr,
            "usage:\n"
            "  skqe corpus build --in <folder> --out <db> [--threads N] [--reference <Data folder>] [--quiet]\n"
            "  skqe corpus build --full --in <folder> --out <db> [--reference <Data folder>] [--threads N] [--sample N] [--quiet]\n"
            "  skqe corpus cell <cell> --db <db> [--type REFR,NAVM,..|placed] [--with-reference] [--summary] [--json|--csv] [--out file]\n"
            "  skqe corpus who <Owner:ID> --db <db> [--type T,..] [--with-reference] [--json|--csv] [--out file]\n"
            "  skqe corpus add <plugin file> [--arch-out <id>] [--share-root /volume1/Games] [--db <conninfo>]\n"
            "  skqe corpus add-files [--db <conninfo>] [--share-root /volume1/Games] [--threads N] [--kinds dds,nif,..] < list.tsv\n"
            "  skqe corpus pg-schema [--db <conninfo>] [--set-data-versions] [--lock-timeout <seconds>]\n"
            "  skqe corpus status [--db <conninfo>] [--json] [--preflight]\n"
            "  skqe corpus declare-current --release <skqe commit> [--tables t1,t2,..] [--exact-counts] [--db <conninfo>]\n"
            "  skqe corpus prune-orphans [--apply] [--dry-run] [--reason <text>] [--grace <days>] [--max N] [--include-unlinked]\n"
            "                            [--include-unlogged] [--feed-paths <LIKE>] [--db <conninfo>]\n"
            "  skqe help corpus      (full explanation)\n");
    return 2;
}

}  // namespace

int CorpusCommand(int argc, wchar_t** argv) {
    if (argc < 3) return CorpusUsage();
    const std::string sub = U8(argv[2]);
    std::wstring in, out, db, reference, outPath, patterns;
    std::string target, types, kinds, format = "text", release, tableList;
    bool exactCounts = false, preflight = false, setDataVersions = false, apply = false, dryRun = false, includeUnlinked = false,
         includeUnlogged = false;
    int64_t graceDays = 7, maxContents = 1000;
    std::string reason, feedPaths = "%/se/%,%/both/%";
    int lockTimeoutS = 5;
    std::string shareRoot = "/volume1/Games";
    bool hasArchOut = false;
    int64_t archOut = 0;
    int threads = 0, sample = 0;
    bool quiet = false, summary = false, withReference = false, full = false, explain = false;
    for (int i = 3; i < argc; ++i) {
        const std::string a = U8(argv[i]);
        auto wnext = [&](std::wstring* dst) {
            if (i + 1 >= argc) return false;
            *dst = argv[++i];
            return true;
        };
        std::wstring tmp;
        if (a == "--in") { if (!wnext(&in)) return CorpusUsage(); }
        else if (a == "--out") { if (!wnext(sub == "build" ? &out : &outPath)) return CorpusUsage(); }
        else if (a == "--db") { if (!wnext(&db)) return CorpusUsage(); }
        else if (a == "--reference") { if (!wnext(&reference)) return CorpusUsage(); }
        else if (a == "--patterns") { if (!wnext(&patterns)) return CorpusUsage(); }
        else if (a == "--threads") { if (!wnext(&tmp)) return CorpusUsage(); threads = skqe::platform::WToI(tmp.c_str()); }
        else if (a == "--type") { if (!wnext(&tmp)) return CorpusUsage(); types = U8(tmp); }
        else if (a == "--kinds") { if (!wnext(&tmp)) return CorpusUsage(); kinds = U8(tmp); }
        else if (a == "--sample") { if (!wnext(&tmp)) return CorpusUsage(); sample = skqe::platform::WToI(tmp.c_str()); }
        else if (a == "--share-root") { if (!wnext(&tmp)) return CorpusUsage(); shareRoot = U8(tmp); }
        else if (a == "--release") { if (!wnext(&tmp)) return CorpusUsage(); release = U8(tmp); }
        else if (a == "--tables") { if (!wnext(&tmp)) return CorpusUsage(); tableList = U8(tmp); }
        else if (a == "--exact-counts") exactCounts = true;
        else if (a == "--preflight") preflight = true;
        else if (a == "--set-data-versions") setDataVersions = true;
        else if (a == "--apply") apply = true;
        else if (a == "--dry-run") dryRun = true;
        else if (a == "--include-unlinked") includeUnlinked = true;
        else if (a == "--feed-paths") { if (!wnext(&tmp)) return CorpusUsage(); feedPaths = U8(tmp); }
        else if (a == "--include-unlogged") includeUnlogged = true;
        else if (a == "--grace" || a == "--max") {
            if (!wnext(&tmp)) return CorpusUsage();
            const std::string v = U8(tmp);
            char* end = nullptr;
            const long long n = strtoll(v.c_str(), &end, 10);
            if (v.empty() || *end || n < 0) return CorpusUsage();
            (a == "--grace" ? graceDays : maxContents) = n;
        }
        else if (a == "--reason") { if (!wnext(&tmp)) return CorpusUsage(); reason = U8(tmp); }
        else if (a == "--lock-timeout") {
            if (!wnext(&tmp)) return CorpusUsage();
            lockTimeoutS = skqe::platform::WToI(tmp.c_str());
            if (lockTimeoutS < 0) return CorpusUsage();
        }
        else if (a == "--arch-out") {
            if (!wnext(&tmp)) return CorpusUsage();
            const std::string v = U8(tmp);
            char* end = nullptr;
            archOut = strtoll(v.c_str(), &end, 10);
            if (v.empty() || *end || archOut <= 0) {
                fprintf(stderr, "--arch-out takes an arch_out id (a positive number), not %s\n", v.c_str());
                return 2;
            }
            hasArchOut = true;
        }
        else if (a == "--full") full = true;
        else if (a == "--explain") explain = true;
        else if (a == "--json") format = "json";
        else if (a == "--csv") format = "csv";
        else if (a == "--summary") summary = true;
        else if (a == "--with-reference") withReference = true;
        else if (a == "--quiet") quiet = true;
        else if (a.rfind("--", 0) == 0) {
            fprintf(stderr, "unknown option %s\n", a.c_str());
            return CorpusUsage();
        } else if (target.empty()) target = a;
        else return CorpusUsage();
    }

    if (sub == "add-files") {
        if (!target.empty()) return CorpusUsage();
        CorpusAddFilesOptions o;
        std::string err;
        if (!CorpusPgConninfo(U8(db), &o.conninfo, &err)) {
            fprintf(stderr, "corpus add-files: %s\n", err.c_str());
            return 1;
        }
        o.shareRoot = shareRoot;
        o.threads = threads;
        o.skqeBuild = std::string(SKQE_VERSION) + "+" + SKQE_GIT_COMMIT;
        std::string cur;
        for (char c : kinds + ",") {
            if (c != ',') {
                if (c != ' ') cur += static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
                continue;
            }
            if (!cur.empty()) o.kinds.insert(cur);
            cur.clear();
        }
        o.nextLine = [](std::string* line) {
            line->clear();
            int c;
            while ((c = fgetc(stdin)) != EOF && c != '\n') line->push_back(static_cast<char>(c));
            return c != EOF || !line->empty();
        };
        platform::SetBinaryStdout();
        o.out = [](const std::string& s) {
            printf("%s\n", s.c_str());
            fflush(stdout);
        };
        o.err = [](const std::string& s) {
            fprintf(stderr, "%s\n", s.c_str());
            fflush(stderr);
        };
        const CorpusAddFilesResult r = CorpusAddFiles(o);
        if (!r.error.empty()) fprintf(stderr, "corpus add-files: %s\n", r.error.c_str());
        return r.exitCode;
    }
    if (sub == "status" || sub == "declare-current" || sub == "prune-orphans") {
        if (!target.empty()) return CorpusUsage();
        std::string conninfo, err;
        if (!CorpusPgConninfo(U8(db), &conninfo, &err)) {
            fprintf(stderr, "corpus %s: %s\n", sub.c_str(), err.c_str());
            return 1;
        }
        if (sub == "prune-orphans") {
            CorpusPruneOptions po;
            po.conninfo = conninfo;
            po.apply = apply;
            po.dryRun = dryRun;
            po.reason = reason;
            po.graceSeconds = graceDays * 86400;
            po.maxContents = maxContents;
            po.includeUnlinked = includeUnlinked;
            po.includeUnlogged = includeUnlogged;
            po.feedPaths = feedPaths;
            const CorpusPruneResult r = CorpusPgPruneOrphans(po);
            if (r.exitCode) {
                fprintf(stderr, "corpus prune-orphans: %s\n", r.error.c_str());
                return r.exitCode;
            }
            printf("%s\n", r.message.c_str());
            return 0;
        }
        if (sub == "status" && preflight) {
            const CorpusStatusResult r = CorpusPgPreflight(conninfo);
            if (!r.error.empty()) {
                fprintf(stderr, "corpus status --preflight: %s\n", r.error.c_str());
                return 1;
            }
            platform::SetBinaryStdout();
            fwrite(r.text.data(), 1, r.text.size(), stdout);
            return r.exitCode;
        }
        if (sub == "status") {
            const CorpusStatusResult r = CorpusPgStatus(conninfo);
            if (r.exitCode) {
                fprintf(stderr, "corpus status: %s\n", r.error.c_str());
                return r.exitCode;
            }
            platform::SetBinaryStdout();
            if (format == "json") printf("%s\n", r.json.c_str());
            else fwrite(r.text.data(), 1, r.text.size(), stdout);
            return 0;
        }
        CorpusDeclareOptions o;
        o.conninfo = conninfo;
        o.release = release;
        o.exactCounts = exactCounts;
        o.patterns = patterns;
        std::string cur;
        for (char c : tableList + ",") {
            if (c == ',') {
                if (!cur.empty()) o.tables.push_back(cur);
                cur.clear();
            } else if (c != ' ') {
                cur += c;
            }
        }
        const CorpusDeclareResult r = CorpusPgDeclareCurrent(o);
        if (r.exitCode) {
            fprintf(stderr, "corpus declare-current: %s\n", r.error.c_str());
            return r.exitCode;
        }
        printf("%s\n", r.message.c_str());
        return 0;
    }
    if (sub == "add" || sub == "pg-schema") {
        if (sub == "add" && target.empty()) return CorpusUsage();
        if (sub == "pg-schema" && !target.empty()) return CorpusUsage();
        std::string conninfo, err;
        if (!CorpusPgConninfo(U8(db), &conninfo, &err)) {
            fprintf(stderr, "corpus %s: %s\n", sub.c_str(), err.c_str());
            return 1;
        }
        if (sub == "pg-schema") {
            CorpusPgSchemaOptions so;
            so.setDataVersions = setDataVersions;
            so.lockTimeoutMs = lockTimeoutS * 1000;
            const CorpusPgSchemaResult r = CorpusPgSchema(conninfo, patterns, so);
            if (r.exitCode) {
                fprintf(stderr, "corpus pg-schema: %s\n", r.error.c_str());
                return r.exitCode;
            }
            printf("%s\n", r.message.c_str());
            return 0;
        }
        CorpusAddOptions o;
        o.plugin = platform::FromUtf8(target);
        o.hasArchOut = hasArchOut;
        o.archOutId = archOut;
        o.shareRoot = shareRoot;
        o.conninfo = conninfo;
        o.patterns = patterns;
        o.skqeBuild = std::string(SKQE_VERSION) + "+" + SKQE_GIT_COMMIT;
        const CorpusAddResult r = CorpusAdd(o);
        for (const auto& w : r.warnings) fprintf(stderr, "corpus add: %s\n", w.c_str());
        if (r.exitCode) {
            fprintf(stderr, "corpus add: %s\n", r.error.c_str());
            return r.exitCode;
        }
        platform::SetBinaryStdout();
        printf("%s\n", r.json.c_str());
        return 0;
    }
    if (sub == "build" && full) {
        if (in.empty() || out.empty()) return CorpusUsage();
        CorpusDbOptions o;
        o.in = in;
        o.out = out;
        o.reference = reference;
        o.patterns = patterns;
        o.threads = threads;
        o.sample = sample;
        o.quiet = quiet;
        CorpusDbResult r = BuildCorpusDb(o);
        if (!r.error.empty()) {
            fprintf(stderr, "corpus build --full: %s\n", r.error.c_str());
            return 1;
        }
        printf("%s: %lld plugin copies + %lld reference plugins (%.2f GB read), %zu failed; %lld forms, %lld field rows,"
               " %lld references, %lld strings; %lld persistent refs by position (%lld mapped to a grid cell); %.2f GB,"
               " %.0f s\n",
               U8(out).c_str(), static_cast<long long>(r.plugins), static_cast<long long>(r.referencePlugins),
               r.inputBytes / 1e9, r.failed.size(), static_cast<long long>(r.forms), static_cast<long long>(r.fieldRows),
               static_cast<long long>(r.refs), static_cast<long long>(r.strings), static_cast<long long>(r.refCells),
               static_cast<long long>(r.refCellsMapped), r.dbBytes / 1e9, r.seconds);
        for (const auto& [path, why] : r.failed) printf("  failed: %s: %s\n", path.c_str(), why.c_str());
        return 0;
    }
    if (sub == "build") {
        if (in.empty() || out.empty()) return CorpusUsage();
        std::string text;
        if (patterns.empty()) {
            ReadDataFile(L"patterns.json", &text);
        } else {
            std::ifstream pf(skqe::platform::ResolveCase(patterns), std::ios::binary);
            std::stringstream ss;
            ss << pf.rdbuf();
            text = ss.str();
        }
        PatternCatalog cat;
        std::string err;
        if (!cat.Load(text, &err)) {
            fprintf(stderr, "patterns: %s\n", err.empty() ? "cannot read patterns.json" : err.c_str());
            return 2;
        }
        CorpusBuildOptions o;
        o.in = in;
        o.out = out;
        o.reference = reference;
        o.threads = threads;
        o.quiet = quiet;
        CorpusBuildResult r = CorpusBuild(o, cat);
        if (!r.error.empty()) {
            fprintf(stderr, "corpus build: %s\n", r.error.c_str());
            return 1;
        }
        printf("%s: %lld plugin copies (%lld unreadable) + %lld reference plugins, %lld records, %lld cells, %lld worlds,"
               " %lld persistent refs by position (%lld mapped to a grid cell), %.1f MB, %.0f s\n",
               U8(out).c_str(), static_cast<long long>(r.plugins), static_cast<long long>(r.damaged),
               static_cast<long long>(r.referencePlugins), static_cast<long long>(r.records),
               static_cast<long long>(r.cells), static_cast<long long>(r.worlds), static_cast<long long>(r.refPos),
               static_cast<long long>(r.refPosMapped), r.dbBytes / 1048576.0, r.seconds);
        return 0;
    }
    if (sub == "cell" || sub == "who") {
        if (target.empty() || db.empty()) return CorpusUsage();
        CorpusQuery q;
        q.db = db;
        q.target = target;
        q.types = SplitTypes(types);
        q.withReference = withReference;
        q.explain = explain;
        CorpusResult r = sub == "cell" ? CorpusCell(q) : CorpusWho(q);
        if (!r.error.empty()) {
            fprintf(stderr, "corpus %s: %s\n", sub.c_str(), r.error.c_str());
            return 1;
        }
        if (explain) fprintf(stderr, "query plan:\n%s\n", r.plan.empty() ? "(a full dump only)\n" : r.plan.c_str());
        return Write(sub == "cell" ? CorpusFormatCell(r, format, summary) : CorpusFormatWho(r, target, format), outPath, db);
    }
    return CorpusUsage();
}

const char kHelpCorpus[] = R"HELP(skqe corpus build | cell | who     index a mod collection, ask who touches a cell or a form

A corpus is a folder of many plugins with no load order: a mod collection
with one subfolder per mod (by Nexus mod ID, say), where the same plugin name
can come in many copies. build-db models one load order and holds one plugin
per name; a corpus index holds every copy, keyed by its path, and only the
record headers (plus the few fields the cell queries need), so 50,000
plugins fit.

skqe corpus build --in <folder> --out <db> [--threads N] [--reference <Data>] [--quiet]
  Indexes every .esp/.esm/.esl under --in (read only, any depth). mod_id is
  the first folder under --in. A plugin that cannot be read gets a row with
  its error and the build goes on. Uses all cores (at most 16) and one writer;
  the database is built beside --out and replaces it at the end.
  --reference <Data folder>: also index that game's Bethesda masters
    (Skyrim.esm, Update.esm, Dawnguard.esm, HearthFires.esm, Dragonborn.esm)
    and the Creation Club plugins Skyrim.ccc (next to SkyrimSE.exe) lists, as
    reference rows. They place the vanilla grid cells, so persistent refs
    can be mapped to them (below). Queries leave reference rows out unless
    --with-reference.

  Tables (owners are owners.id; *_named views show the names):
    plugins(id, reference, mod_id, rel_path, name, owner_id, size, mtime,
            crc32, flags, hedr, masters (JSON), record_count, error)
    records(plugin_id, form_owner, form_obj, type, flags, parent_owner,
            parent_obj, is_new)        every record, is_new = owned by itself
    cells(plugin_id, owner, obj, edid, world_owner, world_obj, grid_x, grid_y,
          interior, persistent, flags)
    worlds(plugin_id, owner, obj, edid)
    ref_pos(plugin_id, owner, obj, type, flags, is_new, world_owner, world_obj,
            x, y, grid_x, grid_y, cell_owner, cell_obj)
    grid_cells(world_owner, world_obj, grid_x, grid_y, cell_owner, cell_obj)

  Persistent refs: in an exterior world, persistent refs sit in the world's
  persistent CELL, not the grid cell they stand in. Each placed ref there is
  kept with its position and mapped to grid (floor(x/4096), floor(y/4096))
  of its world, then to that grid's CELL by XCLC (a reference copy first).

skqe corpus build --full --in <folder> --out <db> [--reference <Data>] [--threads N] [--sample N]
  The complete dump: every field of every record of every copy, decoded by
  build-db's engine into build-db's tables (forms, the per-type and child
  tables with every optional module, form_refs, strings, subrecord_raw /
  _overflow, form_names and its full-text indexes, asset_refs, st_tables /
  st_columns), with what a corpus needs instead of a load order:
    plugins: every copy its own row (mod_id, rel_path, is_reference,
      owner_no); names repeat; load_order NULL
    owner_names(name_no, name): form owners by name. form_key = name_no *
      16777216 + object ID (24 bits: whether an owner is light depends on a
      load order), so every copy that edits Skyrim.esm:0165A8 shares one key
    plugin_master_names(plugin_no, idx, name_no): each copy's masters
    persistent_cells, grid_cells, ref_cells: persistent refs mapped to their
      grid cell by position, as above
  No winners (is_winner 0) and none of the load-order extras (eslable,
  missing_masters, invalid_refs, itm, deleted); db sync refuses it.
  --sample N: only N copies, spread evenly over the corpus (to estimate the
  size and time of a full run). cell and who below read either database.

skqe corpus cell <cell> --db <db> [--type T,..|placed] [--summary] [--json|--csv] [--explain]
  Every plugin copy that adds or edits records of those types in that cell,
  including the world's persistent refs that stand in it ("by position").
  <cell>: Skyrim.esm:01A26F, an 8-digit FormID read by the vanilla order
  (00 Skyrim, 01 Update, 02 Dawnguard, 03 HearthFires, 04 Dragonborn; any
  other index needs Plugin:ID), or a cell EditorID.
  --type: REFR by default. placed = REFR, ACHR, PGRE, PHZD, PMIS, PARW, PBAR,
    PBEA, PCON, PFLA. Any record type works (NAVM, LAND, ...).
  Rows: mod_id, plugin, form, type, new/override, deleted, persistent
  ("yes (by position)" for refs mapped by position), rel_path.
  --summary: one row per plugin copy with counts.
  --with-reference: include the reference plugins' rows.

skqe corpus who <Owner:ID> --db <db> [--type T,..] [--json|--csv]
  Every plugin copy that adds or edits that form, with the cell or world it
  sits in.

  --json, --csv, --out <file> as the other commands. --explain (a full dump)
  also prints the main query's EXPLAIN QUERY PLAN.

PostgreSQL (the NAS corpus database, schema skyrim; builds with SKQE_PG only):

skqe corpus pg-schema [--db <conninfo>] [--set-data-versions] [--lock-timeout <seconds>]
  Creates schema skyrim from the schema.sql built into skqe
  (corpus_pg_schema.sql), or upgrades it in place, or says it is up to date;
  then creates skqe's per-type tables (t_<type>..., from the catalog: about
  690) or adds what a newer catalog has (component rec), and fills the data
  dictionary (st_tables, st_columns). Needs pg_trgm (created in public when
  the role may). Never changes a newer schema, never rewrites a table.
  Then records the data versions this build writes in skyrim.data_version
  (plugin decoder "decoder N; catalog <hash>", asset extractor "assets N",
  string files "strings N"; skyrim.db_version shows them in one row). When
  one changed, the rows of another version get is_current = false
  (plugin.is_current, extraction.is_current; asset extractions whose rows the
  new version keeps are carried over as current) and the table_status lines
  of the tables they feed go from 'current' to 'upgrading'; a table without
  a table_status line gets one ('unknown'). It never marks a table current.
  A version only moves forward: a lower one, or a plugin decoder of another
  catalog (a development build, --patterns, SKQE_DATA), is refused and
  nothing is recorded, unless --set-data-versions. A row marked stale stays
  stale until a writer rewrites it.
  --lock-timeout (default 5 s, 0 = wait): no statement waits longer for a
  lock; then the step rolls back whole, the sessions holding locks in schema
  skyrim are named, and pg-schema exits 1 (run it again when they are gone).
  Safe to stop and run again. The 5 -> 6 upgrade holds locks on
  skyrim.plugin and skyrim.content while it reads text_use once (corpus add
  waits): stop the workers and the watcher first. The canonical procedure:
  shared-skyrim-assets\docs\corpus-pg\SCHEMA_UPGRADE.md.

skqe corpus status [--db <conninfo>] [--json] [--preflight]
  Read only (SCHEMA_UPGRADE.md steps 8 and 10): the versions
  (skyrim.db_version), how many plugins and extraction rows (per extractor)
  are not current, and per table its table_status state and stale feeders
  (the plugins with is_current false for the plugin tables, the extraction
  rows with is_current false of the extractors that write an asset table).
  Orphans: plugins / contents no file of the corpus holds any more (no
  file_content row, not in a BSA that has one, not a string file a held
  plugin reads): no run can read them again; prune-orphans removes them.
  --json: one object with every table.
  --preflight: before an upgrade (exit 1 when something must be dealt with
  first): the core version, objects of the next upgrade already there,
  skyrim.docs's definition and owner, the extractor versions the extraction
  rows name, transactions open for more than a minute, sessions holding
  locks in schema skyrim, the database's size.

skqe corpus declare-current --release <skqe commit> [--tables t1,t2,..] [--exact-counts] [--db <conninfo>]
  SCHEMA_UPGRADE.md step 11. Refuses (exit 1, nothing changed) unless this
  build's data versions are the database's and every chosen table (all of
  schema skyrim by default) has zero stale feeders. Then, in one
  transaction, each table_status line gets the component's current version,
  verified_release, verified_at, row_count and state 'current'. row_count is
  the planner's estimate (pg_class.reltuples; run VACUUM ANALYZE first for a
  fresh one) unless --exact-counts (count(*) of every table: slow on the
  record tables). It also refuses while there are orphans (run
  prune-orphans first). Tables with no feeders (dictionaries, bookkeeping)
  are declared for their structure only.

skqe corpus prune-orphans [--apply] [--dry-run] [--reason <text>] [--grace <days>] [--max N]
                          [--include-unlinked] [--include-unlogged] [--feed-paths <LIKE>] [--db <conninfo>]
  Without --apply, or with --dry-run (which always wins), it only counts the
  orphans: plugins and contents no file of the corpus holds any more (their
  public.arch_out rows are gone). Only what has evidence of being gone is
  removed: a link that went (logged in file_content_gone) more than --grace
  days ago (default 7), and no arch_out row without a link of the same size
  and CRC (and extension; nas-corpus re-lists the same bytes under new ids,
  the watcher links them later); both are checked again in each content's
  transaction. --apply refuses while plugin / asset files of the archives
  the watcher feeds skqe (--feed-paths, a LIKE pattern on the output
  folder's public.paths.path; several, comma separated, match any; default
  %/se/%,%/both/%: SE and both-game archives) have no link and are newer
  than the grace period by public.arch_out.added_at (the watcher's
  backlog); without that column the backlog is unknown and --apply refuses
  too; --include-unlinked runs anyway. Orphans with no logged link at all
  (every orphan from before core 9) are kept unless --include-unlogged,
  which removes them with no evidence (the grace period and the match do
  not apply to them). At most --max contents per run (default 1000, 0 = no
  limit). With --apply it removes each, one
  transaction per content under the writers' locks, checked again first:
  its plugins and every row they have (form, form_ref, asset_ref, text_use,
  stat_mnam, vmad_scripts, the per-type tables, masters, problems, string
  links), its extraction rows, asset facts, BSA listing, string file rows,
  and the texts nothing else refers to (their text_embedding rows go with
  them; a text another plugin or string file uses stays). Each removal is
  logged in skyrim.removed (sha256, kind, plugin names / paths it had in
  BSAs, rows and texts removed, --reason, removed_at, and the archive's
  entry in nas-corpus's public.archive_deleted). A removed BSA's files that
  nothing else holds go with it. Run until it removes nothing. Stop the
  writers and the embedding job first (SCHEMA_UPGRADE.md step 10).

skqe corpus add-files [--db <conninfo>] [--share-root /volume1/Games] [--threads N] [--kinds dds,nif,..] < list.tsv
  Stores the non-plugin files of the corpus, many per call. stdin: one line
  per file, "<arch_out_id><TAB><path on the share>" (a relative path is read
  under --share-root). Skips plugins (corpus add's job), macOS "._" files,
  and with --kinds every file whose extension is not of those kinds (dds nif
  hkx bsa ba2 fuz wav xwm lip pex psc tri tga strings other). For each file:
  SHA-256 and CRC-32 in one read; skyrim.content (kind from the bytes, else
  the extension) and skyrim.file_content (the Data-relative path: 'Data/' and
  the installer folders before it removed, those go in option; no path for
  fomod and docs files); unless the content's extraction is at the current
  version (skyrim.extractor.version "assets N", the database's
  data_version 'assets'; the readers' library commits are in
  extractor.note) and current (extraction.is_current), its facts by
  build-assets' readers into asset_dds, asset_nif (and its texture paths,
  nif_ref: the files a mesh names), asset_hkx (and names, hkx_ref: the
  project / character / behaviour / rig / ragdoll / animation / sequence
  names), asset_audio, asset_lip, asset_tri (and morphs), asset_tga,
  asset_pex (pex_form_ref: GetFormFromFile and the like, pex_lookup:
  EditorID and mod name lookups). A BSA is listed once per content:
  skyrim.bsa and every file in it in skyrim.bsa_file, each with its own
  content and facts (a BA2: bsa.status 'unsupported'). A file stored with the
  same size, mtime and CRC as its arch_out row, the same path and current
  facts is not read again, so a rerun of the same list redoes nothing. A
  BSA listed at the current version whose files' facts are not all current
  is opened again and only those files are read (their facts written, the
  listing kept). With --kinds nif,hkx,pex exactly the files (loose or in a
  BSA) of those kinds whose facts are not current are read again; a BSA
  comes in only for them. Refuses to run when the database's current asset
  extractor (pg-schema records it) is not this build's.
  --threads: reader threads (default: the logical cores less two, at most 16).
  Prints one JSON line per 1,000 files (progress, hashed, new_contents,
  bytes_read, by_kind, errors, ...) and a summary line. A file that cannot be
  read gives an error line "<arch_out_id><TAB><reason>" on stderr and nothing
  is stored for it, so a rerun tries it again; damage in the bytes is stored
  (extraction.status 'unreadable' / 'partial'). Exit 0 when every line was
  processed or deliberately skipped, 1 otherwise.

skqe corpus add <plugin file> [--arch-out <id>] [--share-root /volume1/Games] [--db <conninfo>]
  Stores one plugin: its content (SHA-256) in skyrim.content, its
  public.arch_out row (--arch-out, else found by its path under
  --share-root) as skyrim.file_content (linked again when the bytes at that
  arch_out id changed), and, unless the same decoder version and data files
  (skyrim.extractor.version "decoder N; catalog <hash>") already decoded
  these bytes under this file name (and plugin.is_current is true),
  everything the corpus engine
  reads from it in one transaction: plugin, plugin_master, plugin_problem,
  form, form_ref, asset_ref, stat_mnam and vmad_scripts (STAT.MNAM and the
  VMAD script names, one plain name per row), the per-type tables, text and
  text_use (and
  the dictionaries plugin_name, path, ref_field); a localized plugin's string
  files are contents of their own (string_table, string_entry). The plugin
  row gets is_current = true in that same transaction. Refuses to run when
  the database's current decoder or string reader (pg-schema records them)
  is not this build's.
  Idempotent: a second run changes nothing. A macOS "._" file is skipped
  ("skipped":"macos_resource_fork", nothing written). Prints one line of JSON:
  content_id, plugin_id, arch_out_id (null when no row was found: the
  content and plugin are still stored), decoded (false = already there),
  decode_status, counts per table, ms, peak_mb.
  A large plugin's per-type rows spill to temporary files (up to a few GB for
  the largest): in $SKQE_TMP, else $TMPDIR, else /tmp.
  --db: a libpq connection string or URI; else $SKQE_PG; else libpq's
  defaults (PGHOST, PGDATABASE, ...). Passwords only in the pgpass file:
  a connection string holding one is refused.
)HELP";
