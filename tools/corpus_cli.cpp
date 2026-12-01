// skqe corpus build | cell | who: the command line over src/corpus.h.
#include <windows.h>
#include <fcntl.h>
#include <io.h>

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "corpus.h"
#include "data_files.h"
#include "pattern_engine.h"

using namespace skqe;

extern const char kHelpCorpus[];

namespace {

std::string U8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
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

int Write(const std::string& text, const std::wstring& outPath) {
    if (!outPath.empty()) {
        std::ofstream f(outPath, std::ios::binary);
        f << text;
        return f ? 0 : 1;
    }
    _setmode(_fileno(stdout), _O_BINARY);
    fwrite(text.data(), 1, text.size(), stdout);
    return 0;
}

int CorpusUsage() {
    fprintf(stderr,
            "usage:\n"
            "  skqe corpus build --in <folder> --out <db> [--threads N] [--reference <Data folder>] [--quiet]\n"
            "  skqe corpus cell <cell> --db <db> [--type REFR,NAVM,..|placed] [--with-reference] [--summary] [--json|--csv] [--out file]\n"
            "  skqe corpus who <Owner:ID> --db <db> [--type T,..] [--with-reference] [--json|--csv] [--out file]\n"
            "  skqe help corpus      (full explanation)\n");
    return 2;
}

}  // namespace

int CorpusCommand(int argc, wchar_t** argv) {
    if (argc < 3) return CorpusUsage();
    const std::string sub = U8(argv[2]);
    std::wstring in, out, db, reference, outPath, patterns;
    std::string target, types, format = "text";
    int threads = 0;
    bool quiet = false, summary = false, withReference = false;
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
        else if (a == "--threads") { if (!wnext(&tmp)) return CorpusUsage(); threads = _wtoi(tmp.c_str()); }
        else if (a == "--type") { if (!wnext(&tmp)) return CorpusUsage(); types = U8(tmp); }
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

    if (sub == "build") {
        if (in.empty() || out.empty()) return CorpusUsage();
        std::string text;
        if (patterns.empty()) {
            ReadDataFile(L"patterns.json", &text);
        } else {
            std::ifstream pf(patterns, std::ios::binary);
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
        CorpusResult r = sub == "cell" ? CorpusCell(q) : CorpusWho(q);
        if (!r.error.empty()) {
            fprintf(stderr, "corpus %s: %s\n", sub.c_str(), r.error.c_str());
            return 1;
        }
        return Write(sub == "cell" ? CorpusFormatCell(r, format, summary) : CorpusFormatWho(r, target, format), outPath);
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

skqe corpus cell <cell> --db <db> [--type T,..|placed] [--summary] [--json|--csv]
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

  --json, --csv, --out <file> as the other commands.
)HELP";
