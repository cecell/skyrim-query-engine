// skqe corpus: see corpus.h.
#include "corpus.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <tuple>
#include <unordered_map>

#include "db_util.h"
#include "pattern_value.h"
#include "plugin.h"

#ifndef SKQE_VERSION
#define SKQE_VERSION "dev"
#endif

namespace skqe {

const char* const kCorpusPlacedTypes[10] = {"REFR", "ACHR", "PGRE", "PHZD", "PMIS",
                                            "PARW", "PBAR", "PBEA", "PCON", "PFLA"};

namespace {

namespace fs = std::filesystem;

constexpr uint32_t kDeleted = 0x20;
constexpr uint32_t kPersistent = 0x400;

std::string ToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring FromUtf8(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

// A file name as a plugin's master list stores it (Plugin::Open names a plugin so).
std::string To1252(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(1252, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(1252, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::string LowerAscii(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

std::string UpperAscii(std::string s) {
    for (char& c : s)
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return s;
}

bool IsPluginName(const std::wstring& name) {
    if (name.size() < 5) return false;
    std::wstring ext = name.substr(name.size() - 4);
    for (auto& c : ext) c = static_cast<wchar_t>(towlower(c));
    return ext == L".esp" || ext == L".esm" || ext == L".esl";
}

// The \\?\ form for an absolute drive path, so long paths open.
std::wstring LongPath(std::wstring p) {
    if (p.size() > 2 && p[1] == L':' && p.compare(0, 4, L"\\\\?\\") != 0) {
        for (auto& c : p)
            if (c == L'/') c = L'\\';
        return L"\\\\?\\" + p;
    }
    return p;
}

uint32_t Crc32(const uint8_t* p, size_t n) {
    static uint32_t table[256];
    static std::once_flag once;
    std::call_once(once, [] {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
    });
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) c = table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

// The whole file; false when it cannot be read.
bool ReadAll(const std::wstring& path, std::vector<uint8_t>* out, int64_t* mtime, std::string* error) {
    HANDLE h = CreateFileW(LongPath(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        *error = "cannot open the file";
        return false;
    }
    LARGE_INTEGER size{};
    FILETIME ft{};
    GetFileSizeEx(h, &size);
    GetFileTime(h, nullptr, nullptr, &ft);
    ULARGE_INTEGER t;
    t.LowPart = ft.dwLowDateTime;
    t.HighPart = ft.dwHighDateTime;
    *mtime = static_cast<int64_t>(t.QuadPart / 10000000ULL) - 11644473600LL;
    out->resize(static_cast<size_t>(size.QuadPart));
    size_t done = 0;
    while (done < out->size()) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(out->size() - done, 64u << 20));
        DWORD got = 0;
        if (!ReadFile(h, out->data() + done, chunk, &got, nullptr) || got == 0) {
            CloseHandle(h);
            *error = "cannot read the file";
            return false;
        }
        done += got;
    }
    CloseHandle(h);
    return true;
}

// ---- What one worker learns from one plugin (FormIDs as stored) ----

struct PRec {
    uint32_t form, flags, parent;
    char type[4];
};
struct PCell {
    uint32_t form, flags, world;
    std::string edid;
    bool hasGrid = false;
    int gx = 0, gy = 0;
    int interior = -1;  // DATA flag 0x1, -1 = no DATA
    bool persistent = false;  // the world's persistent cell
};
struct PWorld {
    uint32_t form;
    std::string edid;
};
struct PPos {
    uint32_t form, flags, world;
    char type[4];
    double x, y;
};

using Job = CorpusFile;

struct Batch {
    int64_t id = 0;
    const Job* job = nullptr;
    int64_t size = 0, mtime = 0;
    bool hasCrc = false;
    uint32_t crc = 0, flags = 0;
    double hedr = 0;
    std::string name, masters, error;
    std::vector<std::string> owners;  // masters, then the plugin itself (UTF-8)
    std::vector<PRec> recs;
    std::vector<PCell> cells;
    std::vector<PWorld> worlds;
    std::vector<PPos> pos;
};

bool IsPlaced(const std::string& t) {
    for (const char* p : kCorpusPlacedTypes)
        if (t == p) return true;
    return false;
}

double Num(const Value* v, bool* ok) {
    if (!v) return *ok = false, 0;
    if (v->kind() == Value::Kind::Int) return static_cast<double>(v->AsInt());
    if (v->kind() == Value::Kind::Float) return v->AsFloat();
    *ok = false;
    return 0;
}

const Value* First(const std::vector<Field>& fields, const char* sig) {
    for (const auto& f : fields)
        if (f.sig == sig) return &f.value;
    return nullptr;
}

void Index(const Job& job, const PatternCatalog& cat, Batch* b) {
    std::vector<uint8_t> bytes;
    std::string err;
    if (!ReadAll(job.path, &bytes, &b->mtime, &err)) {
        b->error = err;
        return;
    }
    b->size = static_cast<int64_t>(bytes.size());
    b->crc = Crc32(bytes.data(), bytes.size());
    b->hasCrc = true;
    std::wstring fileName = job.path.substr(job.path.find_last_of(L"\\/") + 1);
    auto plugin = Plugin::FromMemory(bytes.data(), bytes.size(), To1252(fileName), cat, &err);
    bytes.clear();
    bytes.shrink_to_fit();
    if (!plugin) {
        b->error = err.empty() ? "cannot read the plugin" : err;
        return;
    }
    b->flags = plugin->header().flags;
    b->hedr = plugin->info().version;
    b->owners = plugin->mastersUtf8();
    {
        Value m = Value::List();
        for (const auto& s : b->owners) m.Items().push_back(Value::Str(s));
        WriteJson(m, &b->masters);
    }
    b->owners.push_back(plugin->nameUtf8());

    const auto& recs = plugin->records();
    std::vector<int> depth(recs.size(), 0);
    for (const auto& n : plugin->nodes())
        if (!n.isGroup && n.recordIndex >= 0) depth[n.recordIndex] = n.depth;

    Plugin::SigFilter cellSigs = [](const std::string& s) { return s == "EDID" || s == "XCLC" || s == "DATA"; };
    Plugin::SigFilter edidSig = [](const std::string& s) { return s == "EDID"; };
    Plugin::SigFilter dataSig = [](const std::string& s) { return s == "DATA"; };

    std::unordered_map<uint32_t, uint32_t> persistentCells;  // stored CELL FormID -> its WRLD
    b->recs.reserve(recs.size());
    for (size_t i = 1; i < recs.size(); ++i) {
        const Record& r = recs[i];
        PRec pr{r.formId, r.flags, r.parent, {}};
        memcpy(pr.type, r.type.data(), 4);
        b->recs.push_back(pr);
        if (r.type == "CELL") {
            PCell c;
            c.form = r.formId;
            c.flags = r.flags;
            c.world = r.parent;
            // A CELL right in a world's children group (not in an exterior block) is its persistent cell.
            c.persistent = r.parent != 0 && depth[i] == 2;
            auto fields = plugin->Fields(r, nullptr, &cellSigs);
            if (const Value* e = First(fields, "EDID"); e && e->IsString()) c.edid = e->AsString();
            if (const Value* x = First(fields, "XCLC"); x && x->kind() == Value::Kind::Map) {
                bool ok = true;
                double gx = Num(x->Find("x"), &ok), gy = Num(x->Find("y"), &ok);
                if (ok) c.hasGrid = true, c.gx = static_cast<int>(gx), c.gy = static_cast<int>(gy);
            }
            if (const Value* d = First(fields, "DATA")) {
                const Value* v = d;
                if (v->kind() == Value::Kind::List && !v->Items().empty()) v = &v->Items()[0];
                if (v->kind() == Value::Kind::Map) v = v->Find("flags");
                bool ok = true;
                double f = Num(v, &ok);
                if (ok) c.interior = (static_cast<int64_t>(f) & 1) ? 1 : 0;
            }
            if (c.persistent) persistentCells[c.form] = c.world;
            b->cells.push_back(std::move(c));
        } else if (r.type == "WRLD") {
            PWorld w{r.formId, {}};
            auto fields = plugin->Fields(r, nullptr, &edidSig);
            if (const Value* e = First(fields, "EDID"); e && e->IsString()) w.edid = e->AsString();
            b->worlds.push_back(std::move(w));
        }
    }
    if (persistentCells.empty()) return;
    for (size_t i = 1; i < recs.size(); ++i) {
        const Record& r = recs[i];
        if (!r.parent || !IsPlaced(r.type)) continue;
        auto it = persistentCells.find(r.parent);
        if (it == persistentCells.end()) continue;
        auto fields = plugin->Fields(r, nullptr, &dataSig);
        const Value* d = First(fields, "DATA");
        if (!d || d->kind() != Value::Kind::Map) continue;
        bool ok = true;
        double x = Num(d->Find("pos_x"), &ok), y = Num(d->Find("pos_y"), &ok);
        if (!ok || !std::isfinite(x) || !std::isfinite(y)) continue;
        PPos p{r.formId, r.flags, it->second, {}, x, y};
        memcpy(p.type, r.type.data(), 4);
        b->pos.push_back(p);
    }
}

const char* kSchema = R"SQL(
PRAGMA page_size=8192;
CREATE TABLE meta(key TEXT PRIMARY KEY, value TEXT);
-- Every plugin name seen as a FormID owner (a master or a plugin itself), one row per name in any case.
CREATE TABLE owners(id INTEGER PRIMARY KEY, name TEXT NOT NULL);
-- Every plugin copy, keyed by its path. reference = 1: a plugin of the --reference game Data folder.
CREATE TABLE plugins(id INTEGER PRIMARY KEY, reference INTEGER NOT NULL, mod_id TEXT, rel_path TEXT NOT NULL,
  name TEXT NOT NULL, owner_id INTEGER, size INTEGER, mtime INTEGER, crc32 INTEGER, flags INTEGER, hedr REAL,
  masters TEXT, record_count INTEGER, error TEXT);
-- One row per record (the TES4 header left out). Owners are owners.id, resolved by the plugin's own masters.
-- is_new = the owner is the plugin itself. parent = the WRLD / CELL / DIAL it sits in.
CREATE TABLE records(plugin_id INTEGER NOT NULL, form_owner INTEGER NOT NULL, form_obj INTEGER NOT NULL,
  type TEXT NOT NULL, flags INTEGER NOT NULL, parent_owner INTEGER, parent_obj INTEGER, is_new INTEGER NOT NULL);
CREATE TABLE worlds(plugin_id INTEGER NOT NULL, owner INTEGER NOT NULL, obj INTEGER NOT NULL, edid TEXT);
-- persistent = the world's persistent cell (the CELL right in the world's children group).
CREATE TABLE cells(plugin_id INTEGER NOT NULL, owner INTEGER NOT NULL, obj INTEGER NOT NULL, edid TEXT,
  world_owner INTEGER, world_obj INTEGER, grid_x INTEGER, grid_y INTEGER, interior INTEGER, persistent INTEGER NOT NULL,
  flags INTEGER NOT NULL);
-- Placed refs in a world's persistent cell, with their position and the grid cell they stand in
-- (floor(x/4096), floor(y/4096) in that world; cell_* from cells' XCLC, NULL when no copy of the world has that cell).
CREATE TABLE ref_pos(plugin_id INTEGER NOT NULL, owner INTEGER NOT NULL, obj INTEGER NOT NULL, type TEXT NOT NULL,
  flags INTEGER NOT NULL, is_new INTEGER NOT NULL, world_owner INTEGER, world_obj INTEGER, x REAL, y REAL,
  grid_x INTEGER, grid_y INTEGER, cell_owner INTEGER, cell_obj INTEGER);
)SQL";

const char* kIndexes = R"SQL(
CREATE INDEX owners_name ON owners(name COLLATE NOCASE);
CREATE INDEX plugins_name ON plugins(name COLLATE NOCASE);
CREATE INDEX records_parent ON records(parent_owner, parent_obj, type);
CREATE INDEX records_form ON records(form_owner, form_obj);
CREATE INDEX cells_form ON cells(owner, obj);
CREATE INDEX cells_grid ON cells(world_owner, world_obj, grid_x, grid_y);
CREATE INDEX cells_edid ON cells(edid COLLATE NOCASE);
CREATE INDEX worlds_form ON worlds(owner, obj);
-- Which cell each grid position of a world is: one cell per (world, x, y), preferring a reference copy,
-- then a copy by the cell's own plugin, then the most copies.
CREATE TABLE grid_cells AS
WITH c AS (
  SELECT c.world_owner, c.world_obj, c.grid_x, c.grid_y, c.owner, c.obj,
         MAX(p.reference) AS ref, MAX(p.owner_id = c.owner) AS own, COUNT(*) AS n
  FROM cells c JOIN plugins p ON p.id = c.plugin_id
  WHERE c.persistent = 0 AND c.world_obj IS NOT NULL AND c.grid_x IS NOT NULL
  GROUP BY 1, 2, 3, 4, 5, 6),
r AS (SELECT *, ROW_NUMBER() OVER (PARTITION BY world_owner, world_obj, grid_x, grid_y
                                   ORDER BY ref DESC, own DESC, n DESC, owner, obj) AS k FROM c)
SELECT world_owner, world_obj, grid_x, grid_y, owner AS cell_owner, obj AS cell_obj FROM r WHERE k = 1;
CREATE UNIQUE INDEX grid_cells_key ON grid_cells(world_owner, world_obj, grid_x, grid_y);
UPDATE ref_pos SET cell_owner = g.cell_owner, cell_obj = g.cell_obj FROM grid_cells g
  WHERE g.world_owner = ref_pos.world_owner AND g.world_obj = ref_pos.world_obj
    AND g.grid_x = ref_pos.grid_x AND g.grid_y = ref_pos.grid_y;
CREATE INDEX ref_pos_cell ON ref_pos(cell_owner, cell_obj, type);
CREATE INDEX ref_pos_form ON ref_pos(owner, obj);
-- The same rows with owner names, for reading by hand or loading elsewhere.
CREATE VIEW records_named AS
  SELECT r.plugin_id, fo.name AS form_owner, r.form_obj, r.type, r.flags, po.name AS parent_owner, r.parent_obj, r.is_new
  FROM records r JOIN owners fo ON fo.id = r.form_owner LEFT JOIN owners po ON po.id = r.parent_owner;
CREATE VIEW cells_named AS
  SELECT c.plugin_id, o.name AS owner, c.obj, c.edid, wo.name AS world_owner, c.world_obj, c.grid_x, c.grid_y,
         c.interior, c.persistent, c.flags
  FROM cells c JOIN owners o ON o.id = c.owner LEFT JOIN owners wo ON wo.id = c.world_owner;
ANALYZE;
)SQL";

int64_t FileBytes(const std::wstring& p) {
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExW(LongPath(p).c_str(), GetFileExInfoStandard, &a)) return 0;
    return (static_cast<int64_t>(a.nFileSizeHigh) << 32) | a.nFileSizeLow;
}

}  // namespace

bool CorpusListFiles(const std::wstring& in, const std::wstring& reference, bool quiet, std::vector<CorpusFile>* out,
                     std::string* error) {
    out->clear();
    if (!reference.empty()) {
        std::wstring dataDir = reference;
        while (!dataDir.empty() && (dataDir.back() == L'\\' || dataDir.back() == L'/')) dataDir.pop_back();
        fs::path data(dataDir);
        std::vector<std::wstring> names = {L"Skyrim.esm", L"Update.esm", L"Dawnguard.esm", L"HearthFires.esm",
                                           L"Dragonborn.esm"};
        std::ifstream ccc(data.parent_path() / "Skyrim.ccc");
        for (std::string line; std::getline(ccc, line);) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (!line.empty()) names.push_back(FromUtf8(line));
        }
        for (const auto& n : names) {
            fs::path p = data / n;
            std::error_code ec;
            if (!fs::exists(p, ec)) {
                if (!quiet) fprintf(stderr, "reference: %s not found, skipped\n", ToUtf8(p.wstring()).c_str());
                continue;
            }
            out->push_back({p.wstring(), ToUtf8(n), "", true});
        }
    }
    if (in.empty()) {
        *error = "--in is needed";
        return false;
    }
    {
        std::error_code ec;
        fs::path root = fs::absolute(fs::path(in), ec);
        std::wstring rootStr = LongPath(root.wstring());
        while (!rootStr.empty() && (rootStr.back() == L'\\' || rootStr.back() == L'/')) rootStr.pop_back();
        if (!fs::is_directory(rootStr, ec)) {
            *error = "not a folder: " + ToUtf8(in);
            return false;
        }
        std::vector<Job> corpus;
        for (auto it = fs::recursive_directory_iterator(rootStr, fs::directory_options::skip_permission_denied, ec);
             !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            if (!it->is_regular_file(ec)) continue;
            std::wstring full = it->path().wstring();
            std::wstring fname = it->path().filename().wstring();
            if (!IsPluginName(fname)) continue;
            std::wstring rel = full.substr(rootStr.size() + 1);
            for (auto& c : rel)
                if (c == L'\\') c = L'/';
            Job j;
            j.path = full;
            j.relPath = ToUtf8(rel);
            size_t slash = rel.find(L'/');
            if (slash != std::wstring::npos) j.modId = ToUtf8(rel.substr(0, slash));
            corpus.push_back(std::move(j));
        }
        if (ec && !quiet) fprintf(stderr, "warning: listing %s: %s\n", ToUtf8(in).c_str(), ec.message().c_str());
        std::sort(corpus.begin(), corpus.end(), [](const Job& a, const Job& b) { return a.relPath < b.relPath; });
        for (auto& j : corpus) out->push_back(std::move(j));
    }
    return true;
}

CorpusBuildResult CorpusBuild(const CorpusBuildOptions& opt, const PatternCatalog& catalog) {
    CorpusBuildResult res;
    auto t0 = std::chrono::steady_clock::now();

    // The files: reference plugins first, then the corpus by path.
    std::vector<Job> jobs;
    if (!CorpusListFiles(opt.in, opt.reference, opt.quiet, &jobs, &res.error)) return res;
    if (!opt.quiet) fprintf(stderr, "%zu plugin files to index\n", jobs.size());

    // The database: built beside the target, renamed over it at the end.
    std::wstring partial = opt.out + L".partial";
    DeleteFileW(LongPath(partial).c_str());
    Db db;
    std::string err;
    if (!db.Open(partial, &err) ||
        !db.Exec("PRAGMA journal_mode=OFF; PRAGMA synchronous=OFF; PRAGMA temp_store=MEMORY; PRAGMA cache_size=-1000000;", &err) ||
        !db.Exec(kSchema, &err)) {
        res.error = err;
        return res;
    }

    int threads = opt.threads > 0 ? opt.threads : static_cast<int>(std::thread::hardware_concurrency());
    threads = std::max(1, std::min(threads, 16));
    BoundedQueue<std::unique_ptr<Batch>> queue;
    queue.SetProducers(threads);
    std::atomic<size_t> next{0};
    std::vector<std::thread> workers;
    for (int t = 0; t < threads; ++t) {
        workers.emplace_back([&] {
            for (size_t i; (i = next.fetch_add(1)) < jobs.size();) {
                auto b = std::make_unique<Batch>();
                b->id = static_cast<int64_t>(i) + 1;
                b->job = &jobs[i];
                std::wstring fn = jobs[i].path.substr(jobs[i].path.find_last_of(L"\\/") + 1);
                b->name = ToUtf8(fn);
                try {
                    Index(jobs[i], catalog, b.get());
                } catch (const std::exception& e) {
                    b->error = std::string("cannot index: ") + e.what();
                    b->recs.clear(), b->cells.clear(), b->worlds.clear(), b->pos.clear();
                }
                queue.Push(std::move(b));
            }
            queue.ProducerDone();
        });
    }

    // The one writer.
    std::unordered_map<std::string, int64_t> ownerIds;  // lower-case name -> id
    Stmt insOwner{db.Prepare("INSERT INTO owners(id, name) VALUES(?,?)", &err)};
    Stmt insPlugin{db.Prepare(
        "INSERT INTO plugins(id, reference, mod_id, rel_path, name, owner_id, size, mtime, crc32, flags, hedr, masters,"
        " record_count, error) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?)", &err)};
    Stmt insRec{db.Prepare("INSERT INTO records VALUES(?,?,?,?,?,?,?,?)", &err)};
    Stmt insCell{db.Prepare("INSERT INTO cells VALUES(?,?,?,?,?,?,?,?,?,?,?)", &err)};
    Stmt insWorld{db.Prepare("INSERT INTO worlds VALUES(?,?,?,?)", &err)};
    Stmt insPos{db.Prepare("INSERT INTO ref_pos VALUES(?,?,?,?,?,?,?,?,?,?,?,?,NULL,NULL)", &err)};
    std::string writeError = err;
    auto ownerId = [&](const std::string& name) -> int64_t {
        std::string key = LowerAscii(name);
        auto it = ownerIds.find(key);
        if (it != ownerIds.end()) return it->second;
        int64_t id = static_cast<int64_t>(ownerIds.size()) + 1;
        ownerIds.emplace(key, id);
        insOwner.Int(1, id).Text(2, name).Run();
        return id;
    };
    db.Exec("BEGIN", &err);
    size_t done = 0, sinceCommit = 0;
    auto lastReport = std::chrono::steady_clock::now();
    std::unique_ptr<Batch> b;
    while (queue.Pop(&b)) {
        ++done;
        if (!writeError.empty()) continue;  // drain
        const Job& j = *b->job;
        std::vector<int64_t> ids;
        for (const auto& o : b->owners) ids.push_back(ownerId(o));
        const size_t self = ids.empty() ? 0 : ids.size() - 1;
        auto owner = [&](uint32_t form) { return ids[std::min<size_t>(form >> 24, self)]; };
        auto isNew = [&](uint32_t form) { return (form >> 24) >= self; };
        insPlugin.Int(1, b->id).Int(2, j.reference ? 1 : 0);
        if (j.modId.empty()) insPlugin.Null(3); else insPlugin.Text(3, j.modId);
        insPlugin.Text(4, j.relPath).Text(5, b->name);
        if (ids.empty()) insPlugin.Null(6); else insPlugin.Int(6, ids.back());
        if (b->size) insPlugin.Int(7, b->size); else insPlugin.Null(7);
        if (b->mtime) insPlugin.Int(8, b->mtime); else insPlugin.Null(8);
        if (b->hasCrc) insPlugin.Int(9, b->crc); else insPlugin.Null(9);
        if (b->error.empty()) {
            insPlugin.Int(10, b->flags).Real(11, b->hedr).Text(12, b->masters).Int(13, static_cast<int64_t>(b->recs.size())).Null(14);
        } else {
            insPlugin.Null(10).Null(11).Null(12).Null(13).Text(14, b->error);
            ++res.damaged;
        }
        if (!insPlugin.Run()) writeError = db.Message();
        (j.reference ? res.referencePlugins : res.plugins)++;
        for (const auto& r : b->recs) {
            insRec.Int(1, b->id).Int(2, owner(r.form)).Int(3, r.form & 0xFFFFFF).Text(4, std::string(r.type, 4)).Int(5, r.flags);
            if (r.parent) insRec.Int(6, owner(r.parent)).Int(7, r.parent & 0xFFFFFF);
            else insRec.Null(6).Null(7);
            insRec.Int(8, isNew(r.form) ? 1 : 0);
            if (!insRec.Run()) writeError = db.Message();
        }
        res.records += static_cast<int64_t>(b->recs.size());
        for (const auto& c : b->cells) {
            insCell.Int(1, b->id).Int(2, owner(c.form)).Int(3, c.form & 0xFFFFFF);
            if (c.edid.empty()) insCell.Null(4); else insCell.Text(4, c.edid);
            if (c.world) insCell.Int(5, owner(c.world)).Int(6, c.world & 0xFFFFFF); else insCell.Null(5).Null(6);
            if (c.hasGrid) insCell.Int(7, c.gx).Int(8, c.gy); else insCell.Null(7).Null(8);
            if (c.interior < 0) insCell.Null(9); else insCell.Int(9, c.interior);
            insCell.Int(10, c.persistent ? 1 : 0).Int(11, c.flags);
            if (!insCell.Run()) writeError = db.Message();
        }
        res.cells += static_cast<int64_t>(b->cells.size());
        for (const auto& w : b->worlds) {
            insWorld.Int(1, b->id).Int(2, owner(w.form)).Int(3, w.form & 0xFFFFFF);
            if (w.edid.empty()) insWorld.Null(4); else insWorld.Text(4, w.edid);
            if (!insWorld.Run()) writeError = db.Message();
        }
        res.worlds += static_cast<int64_t>(b->worlds.size());
        for (const auto& p : b->pos) {
            insPos.Int(1, b->id).Int(2, owner(p.form)).Int(3, p.form & 0xFFFFFF).Text(4, std::string(p.type, 4))
                .Int(5, p.flags).Int(6, isNew(p.form) ? 1 : 0).Int(7, owner(p.world)).Int(8, p.world & 0xFFFFFF)
                .Real(9, p.x).Real(10, p.y)
                .Int(11, static_cast<int64_t>(std::floor(p.x / 4096.0)))
                .Int(12, static_cast<int64_t>(std::floor(p.y / 4096.0)));
            if (!insPos.Run()) writeError = db.Message();
        }
        res.refPos += static_cast<int64_t>(b->pos.size());
        if (++sinceCommit >= 500) {
            db.Exec("COMMIT; BEGIN", &err);
            sinceCommit = 0;
        }
        auto now = std::chrono::steady_clock::now();
        if (!opt.quiet && now - lastReport > std::chrono::seconds(10)) {
            lastReport = now;
            fprintf(stderr, "  %zu / %zu plugins, %lld records, %.0f s\n", done, jobs.size(),
                    static_cast<long long>(res.records), std::chrono::duration<double>(now - t0).count());
        }
    }
    for (auto& w : workers) w.join();
    if (writeError.empty() && !db.Exec("COMMIT", &err)) writeError = err;
    if (writeError.empty()) {
        if (!opt.quiet) fprintf(stderr, "indexing (%.0f s so far)\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
        Stmt meta{db.Prepare("INSERT INTO meta VALUES(?,?)", &err)};
        meta.Text(1, "schema").Text(2, "skqe-corpus 1").Run();
        meta.Text(1, "skqe_version").Text(2, SKQE_VERSION).Run();
        meta.Text(1, "in").Text(2, ToUtf8(opt.in)).Run();
        meta.Text(1, "reference").Text(2, ToUtf8(opt.reference)).Run();
        meta.Text(1, "built_at").Text(2, NowIso()).Run();
        if (!db.Exec(std::string("BEGIN;") + kIndexes + "COMMIT;", &err)) writeError = err;
    }
    if (writeError.empty()) {
        sqlite3_stmt* st = db.Prepare("SELECT COUNT(*) FROM ref_pos WHERE cell_obj IS NOT NULL", &err);
        if (st && sqlite3_step(st) == SQLITE_ROW) res.refPosMapped = sqlite3_column_int64(st, 0);
        sqlite3_finalize(st);
    }
    sqlite3_finalize(insOwner.st), insOwner.st = nullptr;
    sqlite3_finalize(insPlugin.st), insPlugin.st = nullptr;
    sqlite3_finalize(insRec.st), insRec.st = nullptr;
    sqlite3_finalize(insCell.st), insCell.st = nullptr;
    sqlite3_finalize(insWorld.st), insWorld.st = nullptr;
    sqlite3_finalize(insPos.st), insPos.st = nullptr;
    db.Close();
    if (!writeError.empty()) {
        res.error = writeError;
        return res;
    }
    if (!MoveFileExW(LongPath(partial).c_str(), LongPath(opt.out).c_str(), MOVEFILE_REPLACE_EXISTING)) {
        res.error = "cannot replace " + ToUtf8(opt.out);
        return res;
    }
    res.dbBytes = FileBytes(opt.out);
    res.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return res;
}

// ---- Queries ----

namespace {

struct QueryDb {
    sqlite3* db = nullptr;
    ~QueryDb() {
        if (db) sqlite3_close(db);
    }
    bool Open(const std::wstring& path, std::string* error) {
        std::string u = ToUtf8(path);
        if (sqlite3_open_v2(u.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
            *error = "cannot open " + u;
            return false;
        }
        sqlite3_stmt* st = nullptr;
        bool ok = sqlite3_prepare_v2(db, "SELECT value FROM meta WHERE key='schema'", -1, &st, nullptr) == SQLITE_OK &&
                  sqlite3_step(st) == SQLITE_ROW;
        sqlite3_finalize(st);
        if (!ok) {  // the full dump (skqe corpus build --full)
            st = nullptr;
            full = sqlite3_prepare_v2(db, "SELECT value FROM skqe_meta WHERE key='corpus_root'", -1, &st, nullptr) == SQLITE_OK &&
                   sqlite3_step(st) == SQLITE_ROW;
            sqlite3_finalize(st);
            ok = full;
        }
        if (!ok) *error = u + " is not a skqe corpus database (skqe corpus build makes one)";
        return ok;
    }
    bool full = false;  // a full dump (build-db's tables), not the header index
};

struct Q {
    sqlite3_stmt* st = nullptr;
    Q(sqlite3* db, const std::string& sql) { sqlite3_prepare_v2(db, sql.c_str(), -1, &st, nullptr); }
    ~Q() { sqlite3_finalize(st); }
    Q& Int(int i, int64_t v) { sqlite3_bind_int64(st, i, v); return *this; }
    Q& Text(int i, const std::string& v) { sqlite3_bind_text(st, i, v.c_str(), -1, SQLITE_TRANSIENT); return *this; }
    bool Step() { return st && sqlite3_step(st) == SQLITE_ROW; }
    int64_t I(int c) { return sqlite3_column_int64(st, c); }
    bool Null(int c) { return sqlite3_column_type(st, c) == SQLITE_NULL; }
    std::string S(int c) {
        const unsigned char* t = sqlite3_column_text(st, c);
        return t ? reinterpret_cast<const char*>(t) : "";
    }
};

std::string Key(const std::string& owner, int64_t obj) {
    char buf[16];
    snprintf(buf, sizeof(buf), ":%06llX", static_cast<unsigned long long>(obj));
    return owner + buf;
}

bool ParseHex(const std::string& s, uint32_t* out) {
    if (s.empty() || s.size() > 8) return false;
    uint32_t v = 0;
    for (char c : s) {
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return false;
        v = v << 4 | static_cast<uint32_t>(d);
    }
    *out = v;
    return true;
}

// "Owner.esm:XXXXXX" or an 8-digit FormID read by the vanilla order. 0 = not a form spec (maybe an EditorID), -1 = error.
int ParseFormArg(std::string s, std::string* owner, uint32_t* obj, std::string* error) {
    size_t colon = s.rfind(':');
    if (colon != std::string::npos) {
        std::string hex = s.substr(colon + 1);
        if (hex.size() > 2 && (hex[1] == 'x' || hex[1] == 'X') && hex[0] == '0') hex = hex.substr(2);
        if (!ParseHex(hex, obj) || colon == 0) {
            *error = "not a form: " + s + " (Plugin.esm:XXXXXX)";
            return -1;
        }
        *owner = s.substr(0, colon);
        *obj &= 0xFFFFFF;
        return 1;
    }
    std::string hex = s;
    if (hex.size() == 10 && hex[0] == '0' && (hex[1] == 'x' || hex[1] == 'X')) hex = hex.substr(2);
    uint32_t v;
    if (hex.size() == 8 && ParseHex(hex, &v)) {
        static const char* vanilla[] = {"Skyrim.esm", "Update.esm", "Dawnguard.esm", "HearthFires.esm", "Dragonborn.esm"};
        uint32_t hb = v >> 24;
        if (hb > 4) {
            *error = "FormID " + s + " has load order index " + std::to_string(hb) +
                     ", which is not a vanilla master: give it as Plugin.esp:" + hex.substr(2);
            return -1;
        }
        *owner = vanilla[hb];
        *obj = v & 0xFFFFFF;
        return 1;
    }
    return 0;
}

bool OwnerId(sqlite3* db, const std::string& name, int64_t* id, std::string* canonical) {
    Q q(db, "SELECT id, name FROM owners WHERE name = ?1 COLLATE NOCASE ORDER BY id LIMIT 1");
    q.Text(1, name);
    if (!q.Step()) return false;
    *id = q.I(0);
    *canonical = q.S(1);
    return true;
}

bool ValidType(const std::string& t) {
    if (t.size() != 4) return false;
    for (char c : t)
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) return false;
    return true;
}

std::string TypeList(const std::vector<std::string>& types) {
    std::string s;
    for (const auto& t : types) s += (s.empty() ? "'" : ",'") + t + "'";
    return s;
}

// Fills `info` for the cell (owner id, obj): EditorID, world and grid from its copies, a reference copy first.
void DescribeCell(sqlite3* db, int64_t owner, int64_t obj, const std::string& ownerName, CorpusCellInfo* info) {
    info->key = Key(ownerName, obj);
    Q q(db,
        "SELECT c.edid, wo.name, c.world_obj, c.grid_x, c.grid_y, c.interior, c.world_owner FROM cells c"
        " JOIN plugins p ON p.id = c.plugin_id LEFT JOIN owners wo ON wo.id = c.world_owner"
        " WHERE c.owner = ?1 AND c.obj = ?2"
        " ORDER BY p.reference DESC, p.owner_id = c.owner DESC, c.edid IS NULL, p.id LIMIT 1");
    q.Int(1, owner).Int(2, obj);
    if (!q.Step()) return;
    info->edid = q.S(0);
    if (!q.Null(2)) {
        info->world = Key(q.S(1), q.I(2));
        Q w(db, "SELECT w.edid FROM worlds w JOIN plugins p ON p.id = w.plugin_id WHERE w.owner = ?1 AND w.obj = ?2"
                " AND w.edid IS NOT NULL ORDER BY p.reference DESC, p.id LIMIT 1");
        w.Int(1, q.I(6)).Int(2, q.I(2));
        if (w.Step()) info->worldEdid = w.S(0);
    }
    if (!q.Null(3)) info->hasGrid = true, info->gridX = static_cast<int>(q.I(3)), info->gridY = static_cast<int>(q.I(4));
    info->interior = !q.Null(5) ? q.I(5) != 0 : q.Null(2);
}

// The target as (owner id, obj): a form spec, else a cell EditorID when `edidLookup`.
bool ResolveTarget(sqlite3* db, const std::string& target, bool edidLookup, int64_t* owner, uint32_t* obj,
                   std::string* ownerName, std::string* error) {
    std::string name;
    int k = ParseFormArg(target, &name, obj, error);
    if (k < 0) return false;
    if (k > 0) {
        if (!OwnerId(db, name, owner, ownerName)) {
            *error = "no plugin in the corpus has forms of " + name;
            return false;
        }
        return true;
    }
    if (!edidLookup) {
        *error = "not a form: " + target + " (Plugin.esm:XXXXXX or an 8-digit FormID)";
        return false;
    }
    Q q(db,
        "SELECT o.name, c.owner, c.obj, MAX(p.reference), COUNT(*) FROM cells c JOIN owners o ON o.id = c.owner"
        " JOIN plugins p ON p.id = c.plugin_id WHERE c.edid = ?1 COLLATE NOCASE GROUP BY c.owner, c.obj"
        " ORDER BY MAX(p.reference) DESC, COUNT(*) DESC");
    q.Text(1, target);
    std::vector<std::tuple<std::string, int64_t, int64_t, int64_t, int64_t>> found;
    while (q.Step()) found.emplace_back(q.S(0), q.I(1), q.I(2), q.I(3), q.I(4));
    if (found.empty()) {
        *error = "no cell with EditorID " + target + " in the corpus (give it as Plugin.esm:XXXXXX)";
        return false;
    }
    if (found.size() > 1) {
        *error = "EditorID " + target + " names " + std::to_string(found.size()) + " cells; pick one:";
        for (const auto& [o, oid, ob, ref, n] : found)
            *error += "\n  " + Key(o, ob) + (ref ? "  (reference)" : "") + "  in " + std::to_string(n) + " plugin copies";
        return false;
    }
    *ownerName = std::get<0>(found[0]);
    *owner = std::get<1>(found[0]);
    *obj = static_cast<uint32_t>(std::get<2>(found[0]));
    return true;
}

// ---- The full dump (skqe corpus build --full): build-db's forms table, owners by owner_names ----

// EXPLAIN QUERY PLAN of a prepared statement, one line per step, indented by depth.
std::string Plan(sqlite3* db, const std::string& sql, const std::function<void(Q&)>& bind) {
    Q q(db, "EXPLAIN QUERY PLAN " + sql);
    if (!q.st) return std::string("cannot explain: ") + sqlite3_errmsg(db) + "\n";
    bind(q);
    std::map<int64_t, int> depth;
    std::string out;
    while (q.Step()) {
        const int d = depth.count(q.I(1)) ? depth[q.I(1)] + 1 : 0;
        depth[q.I(0)] = d;
        out += std::string(2 * d, ' ') + q.S(3) + "\n";
    }
    return out;
}

// A type table's physical table and the column at an export path ("XCLC.x"), from the data dictionary.
bool DictColumn(sqlite3* db, const char* table, const char* path, std::string* phys, std::string* column) {
    Q q(db, "SELECT t.data_table, c.column_name FROM st_columns c JOIN st_tables t USING (table_name)"
            " WHERE c.table_name = ?1 AND c.path = ?2");
    q.Text(1, table).Text(2, path);
    if (!q.Step()) return false;
    *phys = q.S(0);
    *column = q.S(1);
    return true;
}

// The target as a form key: a form spec (owner by owner_names), else a CELL EditorID when `edidLookup`.
bool ResolveFull(sqlite3* db, const std::string& target, bool edidLookup, int64_t* key, std::string* error) {
    std::string name;
    uint32_t obj = 0;
    int k = ParseFormArg(target, &name, &obj, error);
    if (k < 0) return false;
    if (k > 0) {
        Q q(db, "SELECT name_no FROM owner_names WHERE name = ?1");
        q.Text(1, name);
        if (!q.Step()) {
            *error = "no plugin in the corpus has forms of " + name;
            return false;
        }
        *key = (q.I(0) << 24) | obj;
        return true;
    }
    if (!edidLookup) {
        *error = "not a form: " + target + " (Plugin.esm:XXXXXX or an 8-digit FormID)";
        return false;
    }
    Q q(db,
        "SELECT f.form_key, o.name, max(p.is_reference), count(*) FROM forms f JOIN plugins p ON p.plugin_no = f.plugin_no"
        " JOIN owner_names o ON o.name_no = f.form_key >> 24 WHERE f.edid = ?1 AND f.type = 'CELL'"
        " GROUP BY f.form_key ORDER BY max(p.is_reference) DESC, count(*) DESC");
    q.Text(1, target);
    std::vector<std::tuple<int64_t, std::string, int64_t, int64_t>> found;
    while (q.Step()) found.emplace_back(q.I(0), q.S(1), q.I(2), q.I(3));
    if (found.empty()) {
        *error = "no cell with EditorID " + target + " in the corpus (give it as Plugin.esm:XXXXXX)";
        return false;
    }
    if (found.size() > 1) {
        *error = "EditorID " + target + " names " + std::to_string(found.size()) + " cells; pick one:";
        for (const auto& [fk, o, ref, n] : found)
            *error += "\n  " + Key(o, fk & 0xFFFFFF) + (ref ? "  (reference)" : "") + "  in " + std::to_string(n) + " plugin copies";
        return false;
    }
    *key = std::get<0>(found[0]);
    return true;
}

std::string KeyName(sqlite3* db, int64_t key) {
    Q q(db, "SELECT name FROM owner_names WHERE name_no = ?1");
    q.Int(1, key >> 24);
    return Key(q.Step() ? q.S(0) : "?", key & 0xFFFFFF);
}

void DescribeCellFull(sqlite3* db, int64_t key, CorpusCellInfo* info) {
    info->key = KeyName(db, key);
    std::string phys, gx, gy;
    const bool grid = DictColumn(db, "cell", "XCLC.x", &phys, &gx) && DictColumn(db, "cell", "XCLC.y", &phys, &gy);
    Q q(db, "SELECT f.edid, f.parent_key" + std::string(grid ? ", c.\"" + gx + "\", c.\"" + gy + "\"" : ", NULL, NULL") +
                " FROM forms f JOIN plugins p ON p.plugin_no = f.plugin_no" +
                (grid ? " LEFT JOIN \"" + phys + "\" c ON c.id = f.id" : std::string()) +
                " WHERE f.form_key = ?1 AND f.type = 'CELL'"
                " ORDER BY p.is_reference DESC, p.owner_no = f.form_key >> 24 DESC, f.edid IS NULL, f.plugin_no LIMIT 1");
    q.Int(1, key);
    if (!q.Step()) return;
    info->edid = q.S(0);
    if (!q.Null(1)) {
        const int64_t world = q.I(1);
        info->world = KeyName(db, world);
        Q w(db, "SELECT f.edid FROM forms f JOIN plugins p ON p.plugin_no = f.plugin_no WHERE f.form_key = ?1"
                " AND f.type = 'WRLD' AND f.edid IS NOT NULL ORDER BY p.is_reference DESC, f.plugin_no LIMIT 1");
        w.Int(1, world);
        if (w.Step()) info->worldEdid = w.S(0);
    }
    if (!q.Null(2) && !q.Null(3)) info->hasGrid = true, info->gridX = static_cast<int>(q.I(2)), info->gridY = static_cast<int>(q.I(3));
    info->interior = q.Null(1);
}

std::string FullCellSql(const std::string& in) {
    return "WITH hits AS ("
           "  SELECT f.form_key, f.plugin_no, f.type, f.flags, 0 AS by_pos FROM forms f"
           "   WHERE f.parent_key = ?1 AND f.type IN (" + in + ")"
           "  UNION ALL"
           "  SELECT f.form_key, f.plugin_no, f.type, f.flags, 1 FROM ref_cells rc JOIN forms f ON f.id = rc.form_id"
           "   WHERE rc.cell_key = ?1 AND f.type IN (" + in + "))"
           " SELECT p.plugin_no, p.mod_id, p.name, p.rel_path, p.is_reference, o.name, h.form_key & 16777215, h.type,"
           " (h.form_key >> 24) = p.owner_no, h.flags, h.by_pos"
           " FROM hits h JOIN plugins p ON p.plugin_no = h.plugin_no JOIN owner_names o ON o.name_no = h.form_key >> 24"
           " WHERE ?2 OR p.is_reference = 0"
           " ORDER BY p.is_reference DESC, p.mod_id IS NULL, CAST(p.mod_id AS INTEGER), p.mod_id, p.rel_path, h.type, o.name, h.form_key";
}

CorpusResult CellFull(sqlite3* db, const CorpusQuery& query, const std::vector<std::string>& types) {
    CorpusResult r;
    int64_t key;
    if (!ResolveFull(db, query.target, true, &key, &r.error)) return r;
    DescribeCellFull(db, key, &r.cell);
    const std::string sql = FullCellSql(TypeList(types));
    auto bind = [&](Q& q) { q.Int(1, key).Int(2, query.withReference ? 1 : 0); };
    if (query.explain) r.plan = Plan(db, sql, bind);
    Q q(db, sql);
    if (!q.st) {
        r.error = sqlite3_errmsg(db);
        return r;
    }
    bind(q);
    while (q.Step()) {
        CorpusRow row;
        row.pluginId = q.I(0);
        row.modId = q.S(1);
        row.plugin = q.S(2);
        row.relPath = q.S(3);
        row.reference = q.I(4) != 0;
        row.form = Key(q.S(5), q.I(6));
        row.type = q.S(7);
        row.isNew = q.I(8) != 0;
        row.flags = static_cast<uint32_t>(q.I(9));
        row.byPosition = q.I(10) != 0;
        r.rows.push_back(std::move(row));
    }
    return r;
}

CorpusResult WhoFull(sqlite3* db, const CorpusQuery& query) {
    CorpusResult r;
    int64_t key;
    if (!ResolveFull(db, query.target, false, &key, &r.error)) return r;
    r.cell.key = KeyName(db, key);
    std::string sql =
        "SELECT p.plugin_no, p.mod_id, p.name, p.rel_path, p.is_reference, f.type, (f.form_key >> 24) = p.owner_no, f.flags,"
        " po.name, f.parent_key & 16777215,"
        " (SELECT g.edid FROM forms g WHERE g.form_key = f.parent_key AND g.edid IS NOT NULL LIMIT 1)"
        " FROM forms f JOIN plugins p ON p.plugin_no = f.plugin_no LEFT JOIN owner_names po ON po.name_no = f.parent_key >> 24"
        " WHERE f.form_key = ?1 AND (?2 OR p.is_reference = 0)";
    if (!query.types.empty()) sql += " AND f.type IN (" + TypeList(query.types) + ")";
    sql += " ORDER BY p.is_reference DESC, p.mod_id IS NULL, CAST(p.mod_id AS INTEGER), p.mod_id, p.rel_path";
    auto bind = [&](Q& q) { q.Int(1, key).Int(2, query.withReference ? 1 : 0); };
    if (query.explain) r.plan = Plan(db, sql, bind);
    Q q(db, sql);
    if (!q.st) {
        r.error = sqlite3_errmsg(db);
        return r;
    }
    bind(q);
    while (q.Step()) {
        CorpusRow row;
        row.pluginId = q.I(0);
        row.modId = q.S(1);
        row.plugin = q.S(2);
        row.relPath = q.S(3);
        row.reference = q.I(4) != 0;
        row.form = r.cell.key;
        row.type = q.S(5);
        row.isNew = q.I(6) != 0;
        row.flags = static_cast<uint32_t>(q.I(7));
        if (!q.Null(9)) row.parent = Key(q.S(8), q.I(9));
        row.parentEdid = q.S(10);
        r.rows.push_back(std::move(row));
    }
    return r;
}

}  // namespace

CorpusResult CorpusCell(const CorpusQuery& query) {
    CorpusResult r;
    QueryDb qdb;
    if (!qdb.Open(query.db, &r.error)) return r;
    std::vector<std::string> types = query.types;
    if (types.empty()) types = {"REFR"};
    for (const auto& t : types)
        if (!ValidType(t)) {
            r.error = "not a record type: " + t;
            return r;
        }
    if (qdb.full) return CellFull(qdb.db, query, types);
    int64_t owner;
    uint32_t obj;
    std::string ownerName;
    if (!ResolveTarget(qdb.db, query.target, true, &owner, &obj, &ownerName, &r.error)) return r;
    DescribeCell(qdb.db, owner, obj, ownerName, &r.cell);
    const std::string in = TypeList(types);
    Q q(qdb.db,
        "WITH hits AS ("
        "  SELECT plugin_id, form_owner AS owner, form_obj AS obj, type, flags, is_new, 0 AS by_pos FROM records"
        "   WHERE parent_owner = ?1 AND parent_obj = ?2 AND type IN (" + in + ")"
        "  UNION ALL"
        "  SELECT plugin_id, owner, obj, type, flags, is_new, 1 FROM ref_pos"
        "   WHERE cell_owner = ?1 AND cell_obj = ?2 AND type IN (" + in + "))"
        " SELECT p.id, p.mod_id, p.name, p.rel_path, p.reference, o.name, h.obj, h.type, h.is_new, h.flags, h.by_pos"
        " FROM hits h JOIN plugins p ON p.id = h.plugin_id JOIN owners o ON o.id = h.owner"
        " WHERE ?3 OR p.reference = 0"
        " ORDER BY p.reference DESC, p.mod_id IS NULL, CAST(p.mod_id AS INTEGER), p.mod_id, p.rel_path, h.type, o.name, h.obj");
    if (!q.st) {
        r.error = sqlite3_errmsg(qdb.db);
        return r;
    }
    q.Int(1, owner).Int(2, obj).Int(3, query.withReference ? 1 : 0);
    while (q.Step()) {
        CorpusRow row;
        row.pluginId = q.I(0);
        row.modId = q.S(1);
        row.plugin = q.S(2);
        row.relPath = q.S(3);
        row.reference = q.I(4) != 0;
        row.form = Key(q.S(5), q.I(6));
        row.type = q.S(7);
        row.isNew = q.I(8) != 0;
        row.flags = static_cast<uint32_t>(q.I(9));
        row.byPosition = q.I(10) != 0;
        r.rows.push_back(std::move(row));
    }
    return r;
}

CorpusResult CorpusWho(const CorpusQuery& query) {
    CorpusResult r;
    QueryDb qdb;
    if (!qdb.Open(query.db, &r.error)) return r;
    for (const auto& t : query.types)
        if (!ValidType(t)) {
            r.error = "not a record type: " + t;
            return r;
        }
    if (qdb.full) return WhoFull(qdb.db, query);
    int64_t owner;
    uint32_t obj;
    std::string ownerName;
    if (!ResolveTarget(qdb.db, query.target, false, &owner, &obj, &ownerName, &r.error)) return r;
    r.cell.key = Key(ownerName, obj);
    std::string sql =
        "SELECT p.id, p.mod_id, p.name, p.rel_path, p.reference, r.type, r.is_new, r.flags, po.name, r.parent_obj,"
        " r.parent_owner,"
        " (SELECT c.edid FROM cells c WHERE c.owner = r.parent_owner AND c.obj = r.parent_obj AND c.edid IS NOT NULL LIMIT 1),"
        " (SELECT w.edid FROM worlds w WHERE w.owner = r.parent_owner AND w.obj = r.parent_obj AND w.edid IS NOT NULL LIMIT 1)"
        " FROM records r JOIN plugins p ON p.id = r.plugin_id LEFT JOIN owners po ON po.id = r.parent_owner"
        " WHERE r.form_owner = ?1 AND r.form_obj = ?2 AND (?3 OR p.reference = 0)";
    if (!query.types.empty()) sql += " AND r.type IN (" + TypeList(query.types) + ")";
    sql += " ORDER BY p.reference DESC, p.mod_id IS NULL, CAST(p.mod_id AS INTEGER), p.mod_id, p.rel_path";
    Q q(qdb.db, sql);
    if (!q.st) {
        r.error = sqlite3_errmsg(qdb.db);
        return r;
    }
    q.Int(1, owner).Int(2, obj).Int(3, query.withReference ? 1 : 0);
    while (q.Step()) {
        CorpusRow row;
        row.pluginId = q.I(0);
        row.modId = q.S(1);
        row.plugin = q.S(2);
        row.relPath = q.S(3);
        row.reference = q.I(4) != 0;
        row.form = r.cell.key;
        row.type = q.S(5);
        row.isNew = q.I(6) != 0;
        row.flags = static_cast<uint32_t>(q.I(7));
        if (!q.Null(9)) row.parent = Key(q.S(8), q.I(9));
        row.parentEdid = !q.S(11).empty() ? q.S(11) : q.S(12);
        r.rows.push_back(std::move(row));
    }
    return r;
}

// ---- Output ----

namespace {

std::string CsvField(const std::string& s) {
    if (s.find_first_of(",\"\r\n") == std::string::npos) return s;
    std::string o = "\"";
    for (char c : s) o += c == '"' ? std::string("\"\"") : std::string(1, c);
    return o + "\"";
}

std::string Table(const std::vector<std::vector<std::string>>& rows) {
    std::vector<size_t> w;
    for (const auto& r : rows)
        for (size_t i = 0; i < r.size(); ++i) {
            if (w.size() <= i) w.push_back(0);
            w[i] = std::max(w[i], r[i].size());
        }
    std::string out;
    for (const auto& r : rows) {
        std::string line;
        for (size_t i = 0; i < r.size(); ++i) {
            line += r[i];
            if (i + 1 < r.size()) line += std::string(w[i] - r[i].size() + 2, ' ');
        }
        while (!line.empty() && line.back() == ' ') line.pop_back();
        out += line + "\n";
    }
    return out;
}

std::string Csv(const std::vector<std::vector<std::string>>& rows) {
    std::string out;
    for (const auto& r : rows) {
        for (size_t i = 0; i < r.size(); ++i) out += (i ? "," : "") + CsvField(r[i]);
        out += "\r\n";
    }
    return out;
}

std::string PersistentText(const CorpusRow& r) {
    if (r.byPosition) return "yes (by position)";
    return r.flags & kPersistent ? "yes" : "";
}

Value CellJson(const CorpusCellInfo& c) {
    Value v = Value::Map();
    v.Set("form", Value::Str(c.key));
    v.Set("edid", c.edid.empty() ? Value() : Value::Str(c.edid));
    v.Set("interior", Value::Bool(c.interior));
    v.Set("world", c.world.empty() ? Value() : Value::Str(c.world));
    v.Set("world_edid", c.worldEdid.empty() ? Value() : Value::Str(c.worldEdid));
    if (c.hasGrid && !c.interior) {
        v.Set("grid_x", Value::Int(c.gridX));
        v.Set("grid_y", Value::Int(c.gridY));
    }
    return v;
}

std::string CellTitle(const CorpusCellInfo& c) {
    std::string s = "cell " + c.key;
    if (!c.edid.empty()) s += " " + c.edid;
    if (c.interior) s += " (interior)";
    else if (!c.world.empty()) {
        s += " in " + (c.worldEdid.empty() ? c.world : c.worldEdid + " (" + c.world + ")");
        if (c.hasGrid) s += " at " + std::to_string(c.gridX) + "," + std::to_string(c.gridY);
    }
    return s;
}

struct SummaryRow {
    const CorpusRow* first = nullptr;
    int64_t total = 0, added = 0, overrides = 0, deleted = 0, persistent = 0, byPosition = 0;
    std::map<std::string, int64_t> types;
};

}  // namespace

std::string CorpusFormatCell(const CorpusResult& r, const std::string& format, bool summary) {
    std::set<int64_t> pluginIds;
    std::set<std::string> mods;
    for (const auto& row : r.rows) {
        pluginIds.insert(row.pluginId);
        if (!row.reference) mods.insert(row.modId);
    }
    if (summary) {
        std::vector<SummaryRow> sums;
        std::map<int64_t, size_t> at;
        for (const auto& row : r.rows) {
            auto [it, fresh] = at.emplace(row.pluginId, sums.size());
            if (fresh) sums.push_back({&row});
            SummaryRow& s = sums[it->second];
            ++s.total;
            (row.isNew ? s.added : s.overrides)++;
            if (row.flags & kDeleted) ++s.deleted;
            if (row.byPosition || (row.flags & kPersistent)) ++s.persistent;
            if (row.byPosition) ++s.byPosition;
            ++s.types[row.type];
        }
        auto typesText = [](const SummaryRow& s) {
            std::string t;
            for (const auto& [k, n] : s.types) t += (t.empty() ? "" : " ") + k + ":" + std::to_string(n);
            return t;
        };
        if (format == "json") {
            Value out = Value::Map();
            out.Set("cell", CellJson(r.cell));
            Value list = Value::List();
            for (const auto& s : sums) {
                Value v = Value::Map();
                v.Set("mod_id", s.first->modId.empty() ? Value() : Value::Str(s.first->modId));
                v.Set("plugin", Value::Str(s.first->plugin));
                v.Set("rel_path", Value::Str(s.first->relPath));
                if (s.first->reference) v.Set("reference", Value::Bool(true));
                v.Set("records", Value::Int(s.total));
                v.Set("new", Value::Int(s.added));
                v.Set("override", Value::Int(s.overrides));
                v.Set("deleted", Value::Int(s.deleted));
                v.Set("persistent", Value::Int(s.persistent));
                v.Set("by_position", Value::Int(s.byPosition));
                Value t = Value::Map();
                for (const auto& [k, n] : s.types) t.Set(k, Value::Int(n));
                v.Set("types", t);
                list.Items().push_back(std::move(v));
            }
            out.Set("plugins", list);
            std::string s;
            WriteJson(out, &s);
            return s + "\n";
        }
        std::vector<std::vector<std::string>> rows;
        rows.push_back({"mod_id", "plugin", "records", "new", "override", "deleted", "persistent", "by_position", "types", "rel_path"});
        for (const auto& s : sums)
            rows.push_back({s.first->reference ? "(reference)" : s.first->modId, s.first->plugin, std::to_string(s.total),
                            std::to_string(s.added), std::to_string(s.overrides), std::to_string(s.deleted),
                            std::to_string(s.persistent), std::to_string(s.byPosition), typesText(s), s.first->relPath});
        if (format == "csv") return Csv(rows);
        return CellTitle(r.cell) + "\n" + std::to_string(sums.size()) + " plugin copies in " + std::to_string(mods.size()) +
               " mods, " + std::to_string(r.rows.size()) + " records\n" + (sums.empty() ? "" : "\n" + Table(rows));
    }
    if (format == "json") {
        Value out = Value::Map();
        out.Set("cell", CellJson(r.cell));
        Value list = Value::List();
        for (const auto& row : r.rows) {
            Value v = Value::Map();
            v.Set("mod_id", row.modId.empty() ? Value() : Value::Str(row.modId));
            v.Set("plugin", Value::Str(row.plugin));
            v.Set("rel_path", Value::Str(row.relPath));
            if (row.reference) v.Set("reference", Value::Bool(true));
            v.Set("form", Value::Str(row.form));
            v.Set("type", Value::Str(row.type));
            v.Set("change", Value::Str(row.isNew ? "new" : "override"));
            v.Set("deleted", Value::Bool((row.flags & kDeleted) != 0));
            v.Set("persistent", Value::Bool(row.byPosition || (row.flags & kPersistent)));
            v.Set("by_position", Value::Bool(row.byPosition));
            list.Items().push_back(std::move(v));
        }
        out.Set("rows", list);
        std::string s;
        WriteJson(out, &s);
        return s + "\n";
    }
    std::vector<std::vector<std::string>> rows;
    rows.push_back({"mod_id", "plugin", "form", "type", "change", "deleted", "persistent", "rel_path"});
    for (const auto& row : r.rows)
        rows.push_back({row.reference ? "(reference)" : row.modId, row.plugin, row.form, row.type,
                        row.isNew ? "new" : "override", row.flags & kDeleted ? "deleted" : "", PersistentText(row),
                        row.relPath});
    if (format == "csv") return Csv(rows);
    return CellTitle(r.cell) + "\n" + std::to_string(r.rows.size()) + " records in " + std::to_string(pluginIds.size()) +
           " plugin copies of " + std::to_string(mods.size()) + " mods\n" + (r.rows.empty() ? "" : "\n" + Table(rows));
}

std::string CorpusFormatWho(const CorpusResult& r, const std::string& target, const std::string& format) {
    (void)target;
    if (format == "json") {
        Value list = Value::List();
        for (const auto& row : r.rows) {
            Value v = Value::Map();
            v.Set("mod_id", row.modId.empty() ? Value() : Value::Str(row.modId));
            v.Set("plugin", Value::Str(row.plugin));
            v.Set("rel_path", Value::Str(row.relPath));
            if (row.reference) v.Set("reference", Value::Bool(true));
            v.Set("form", Value::Str(row.form));
            v.Set("type", Value::Str(row.type));
            v.Set("change", Value::Str(row.isNew ? "new" : "override"));
            v.Set("deleted", Value::Bool((row.flags & kDeleted) != 0));
            v.Set("in", row.parent.empty() ? Value() : Value::Str(row.parent));
            v.Set("in_edid", row.parentEdid.empty() ? Value() : Value::Str(row.parentEdid));
            list.Items().push_back(std::move(v));
        }
        Value out = Value::Map();
        out.Set("form", Value::Str(r.cell.key));
        out.Set("rows", list);
        std::string s;
        WriteJson(out, &s);
        return s + "\n";
    }
    std::vector<std::vector<std::string>> rows;
    rows.push_back({"mod_id", "plugin", "type", "change", "deleted", "in", "rel_path"});
    std::set<int64_t> ids;
    std::set<std::string> mods;
    for (const auto& row : r.rows) {
        ids.insert(row.pluginId);
        if (!row.reference) mods.insert(row.modId);
        std::string in = row.parent.empty() ? "" : row.parentEdid.empty() ? row.parent : row.parent + " " + row.parentEdid;
        rows.push_back({row.reference ? "(reference)" : row.modId, row.plugin, row.type, row.isNew ? "new" : "override",
                        row.flags & kDeleted ? "deleted" : "", in, row.relPath});
    }
    if (format == "csv") return Csv(rows);
    return r.cell.key + ": " + std::to_string(ids.size()) + " plugin copies of " + std::to_string(mods.size()) + " mods\n" +
           (r.rows.empty() ? "" : "\n" + Table(rows));
}

}  // namespace skqe
