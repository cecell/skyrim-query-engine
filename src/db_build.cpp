#include "db_build.h"
#include "data_files.h"
#include "settings.h"
#include "side_files.h"

#include "platform/platform.h"
#include "platform/sqlite_open.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <tuple>
#include <unordered_map>

#include "pattern_value.h"
#include "db_schema.h"
#include "asset_build.h"
#include "asset_readers.h"
#include "corpus.h"
#include "corpus_decode.h"
#include "db_util.h"
#include "itm.h"
#include "plugin.h"
#include "sqlite3.h"

namespace skqe {
namespace {
constexpr int kBuildBusyMs = 10000;  // how long a build waits out another connection's lock on the file it writes

constexpr int kSchemaVersion = 20;  // 20: asset_refs gains form_id, idx, kind, raw, name, alt (one plain file name per row, indexed by name);
                                    // DEBR / LENS / WRLD file names reach it
                                    // 19: forms.id (kFormIdBase + plugin_no * 2^24 + record index); type and child tables are
                                    // views over the physical t_<name> tables keyed by forms.id (see db_schema.h);
                                    // form_refs is a view over t_form_refs; no <table>_key indexes; st_tables.data_table
                                    // 18: plugin_inputs (what db sync compares); skqe_meta.inputs_hash
                                    // 17: audit 314: qust_alca alias any, proj _unnamed_bits, stat direction material by form version
                                    // 16: 16: uint64 columns: kind uint64, 20-digit text with leading zeros (sorts and compares as numbers)
                                    // 15: 15: _unnamed_bits columns of packed integers, uint64 columns as TEXT
                                    // 14: 14: st_columns.disp_transform; packed members, place-chosen fields (AVIF.CNAM child_node,
                                    // QUST.FNAM flags_objective / flags_loc_alias), SPGD.DATA extra_slots ... as columns
                                    // 13: field types corrected (columns retyped, padding as bytes, repeating fields as
                                    // child tables, new value and flag lists)
                                    // 12: tables / columns of the catalogue's new FormID fields (scol_onam, scpt_scro, flor.knam ...)
                                    // 11: NPC_ tables keep the 4th character (npc_, npc__snam); skqe_version; st_record_types
                                    // (the rb_* tables of --with rebuild are optional and need no new number)
constexpr int kDmlVersion = 12;  // 12: asset_refs rows are one per occurrence (no merging inside a record), with the .xwm substitute of a .wav
                                // 11: PERK.EPFD with EPFT absent or 0 is raw bytes. 10: NAVM.NVNM vertices as {x, y, z} floats, cover triangles and grid cell entries as numbers (navmesh module)
                                // 9: COED +4 of an NPC_ owner is an xref (form_refs, COED.global_variable_or_rank);
                                // -1 and 0 are none (no row)
                                // 8: 8: audit 314: signed enums, ALCA none, value lists
                                // 7: 7: uint64 cells 20 digits with leading zeros
                                // 6: 6: a 1-byte bool other than 0 / 1 as its number
                                // 5: 5: packed bits no member names and bool32 values other than 0 / 1 shown; uint64 as text
                                // 4: 4: packed members, fields chosen by their place, bool32 / uint64, texture hashes by form
                                // version, VMAD names
                                // 3: field types and signedness corrected; value and flag list names
                                // 2: PACK.CNAM with no ANAM before it is a FormID (a form key and an xref row)
}  // namespace

int DbSchemaVersion() { return kSchemaVersion; }
int DbDmlVersion() { return kDmlVersion; }

namespace {

#ifndef SKQE_VERSION
#define SKQE_VERSION "dev"
#endif
constexpr size_t kBatchRows = 50000;
constexpr int64_t kKeyShift = 1 << 24;

uint32_t U32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24); }
uint16_t U16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }

std::string Lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}

std::wstring Widen(const std::string& s) {
    return platform::FromUtf8(s);
}

std::string Utf8(const std::wstring& w) {
    return platform::ToUtf8(w);
}

// An absolute form of a folder given on the command line (a relative MO2 instance stays valid for a later sync).
std::wstring FullPathOf(const std::wstring& p) {
    return platform::FullPath(p);
}

std::string JoinList(const std::vector<std::string>& v) {
    std::string out;
    for (const auto& s : v) out += (out.empty() ? "" : ",") + s;
    return out;
}

std::wstring WithSlash(std::wstring d) {
    if (!d.empty() && d.back() != L'\\' && d.back() != L'/') d += platform::kSep;
    return d;
}

bool IsPluginName(const std::string& name) {
    std::string l = Lower(name);
    return l.size() > 4 && (l.compare(l.size() - 4, 4, ".esm") == 0 || l.compare(l.size() - 4, 4, ".esp") == 0 ||
                            l.compare(l.size() - 4, 4, ".esl") == 0);
}

bool HasExt(const std::string& name, const char* ext) {
    std::string l = Lower(name);
    return l.size() > 4 && l.compare(l.size() - 4, 4, ext) == 0;
}

uint32_t Crc32(const uint8_t* p, size_t n) {
    static uint32_t table[8][256];
    static std::once_flag once;
    std::call_once(once, [] {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[0][i] = c;
        }
        for (uint32_t i = 0; i < 256; ++i)
            for (int t = 1; t < 8; ++t) table[t][i] = (table[t - 1][i] >> 8) ^ table[0][table[t - 1][i] & 0xFF];
    });
    uint32_t c = 0xFFFFFFFFu;
    while (n >= 8) {  // slicing by 8
        uint32_t a = c ^ U32(p), b = U32(p + 4);
        c = table[7][a & 0xFF] ^ table[6][(a >> 8) & 0xFF] ^ table[5][(a >> 16) & 0xFF] ^ table[4][a >> 24] ^
            table[3][b & 0xFF] ^ table[2][(b >> 8) & 0xFF] ^ table[1][(b >> 16) & 0xFF] ^ table[0][b >> 24];
        p += 8;
        n -= 8;
    }
    while (n--) c = table[0][(c ^ *p++) & 0xFF] ^ (c >> 8);
    return ~c;
}

// ---- Plugin headers (phase 1: cheap, decides keys and load-order slots) ----

struct PluginInfo {
    int no = 0;
    std::string name;
    bool inLoadOrder = false;
    int loadOrder = -1, modIndex = -1;
    bool exists = false, light = false, master = false, localized = false;
    uint32_t flags = 0;
    uint16_t formVersion = 0;  // the TES4 record header's form version (44 = saved by an SE tool)
    bool hasFormVersion = false;  // the header's first 24 bytes were read
    float hedrVersion = 0;
    uint32_t numRecords = 0, nextObjectId = 0;
    std::string author, description;
    std::vector<std::string> masters;
    std::wstring path;
    int64_t size = 0, mtime = 0;
    int64_t fileTime = 0;      // last write time as a FILETIME (100 ns), for db sync
    std::string stringsStamp;  // localized: what its strings files are (StringsStamp), for db sync
    // Corpus mode (db_build_corpus.inc): form owners by name, not by plugin_no. ownerNo = owner_names.name_no of this
    // plugin's own name, masterOwnerNos = of its masters (header order); -1 = a load-order build.
    int ownerNo = -1;
    std::vector<int> masterOwnerNos;
};

bool ReadHeader(PluginInfo* p) {
    platform::InputFile in;
    if (!in.Open(p->path, nullptr)) return false;
    p->exists = true;  // on disk; whether its header reads is the return value
    PluginFileStamp stamp;
    ReadPluginFileStamp(p->path, &stamp);  // the file itself (also what build-assets records for the pair check)
    p->size = stamp.size;
    p->mtime = stamp.mtime;  // unix seconds
    p->fileTime = stamp.fileTime;
    // Whole reads: a read may return less than asked (it never does for a local file on Windows).
    auto readAll = [&](uint8_t* dst, size_t n) {
        size_t done = 0, got = 0;
        while (done < n && in.Read(dst + done, n - done, &got) && got > 0) done += got;
        return done == n;
    };
    uint8_t hdr[24];
    bool ok = readAll(hdr, 24) && memcmp(hdr, "TES4", 4) == 0;
    if (ok) {
        p->formVersion = U16(hdr + 20);
        p->hasFormVersion = true;
    }
    std::vector<uint8_t> body;
    // The header's size comes from the file: no larger than the file itself,
    // and far below 64 MB (big override lists make it a few hundred KB).
    ok = ok && U32(hdr + 4) <= std::min<int64_t>(p->size - 24, int64_t{64} << 20);
    if (ok) {
        body.resize(U32(hdr + 4));
        ok = body.empty() || readAll(body.data(), body.size());
    }
    in.Close();
    if (!ok) return false;
    p->flags = U32(hdr + 8);
    p->master = (p->flags & 1) || HasExt(p->name, ".esm") || HasExt(p->name, ".esl");
    p->light = (p->flags & 0x200) || HasExt(p->name, ".esl");
    p->localized = (p->flags & 0x80) != 0;
    size_t bigSize = 0;  // from XXXX: the real size of the next subrecord (a large ONAM), whose own size field is 0
    for (size_t q = 0; q + 6 <= body.size();) {
        size_t n = bigSize ? bigSize : U16(body.data() + q + 4);
        bigSize = 0;
        const uint8_t* d = body.data() + q + 6;
        if (q + 6 + n > body.size()) break;
        auto text = [&] { return TextToUtf8(d, strnlen(reinterpret_cast<const char*>(d), n)); };
        if (memcmp(body.data() + q, "XXXX", 4) == 0 && n == 4) {
            bigSize = U32(d);
        } else if (memcmp(body.data() + q, "HEDR", 4) == 0 && n >= 12) {
            memcpy(&p->hedrVersion, d, 4);
            p->numRecords = U32(d + 4);
            p->nextObjectId = U32(d + 8);
        } else if (memcmp(body.data() + q, "CNAM", 4) == 0) {
            p->author = text();
        } else if (memcmp(body.data() + q, "SNAM", 4) == 0) {
            p->description = text();
        } else if (memcmp(body.data() + q, "MAST", 4) == 0) {
            p->masters.push_back(text());
        }
        q += 6 + n;
    }
    return true;
}

// What a localized plugin's text is read from (FindStringFile's places, in its
// order): each place's size and write time, or "-" when absent. A strings file
// can change while its plugin does not; db sync compares this.
std::string StringsStamp(const PluginInfo& p, const std::string& language) {
    if (!p.localized || p.path.empty()) return std::string();
    const std::wstring dir = p.path.substr(0, p.path.find_last_of(L"\\/") + 1);
    const std::wstring base = Widen(p.name.substr(0, p.name.find_last_of('.')));
    const std::wstring lang = Widen(Lower(language));
    std::vector<std::wstring> places;
    for (const wchar_t* ext : {L"strings", L"dlstrings", L"ilstrings"})
        places.push_back(dir + L"Strings\\" + base + L"_" + lang + L"." + ext);
    places.push_back(dir + base + L".bsa");
    places.push_back(dir + L"Skyrim - Interface.bsa");
    std::string stamp;
    for (const auto& place : places) {
        platform::FileInfo fa;
        if (!stamp.empty()) stamp += ' ';
        if (!platform::Stat(place, &fa) || fa.isDir) {
            stamp += '-';
            continue;
        }
        const int64_t size = static_cast<int64_t>(fa.size);
        const int64_t ft = fa.writeTime;
        stamp += std::to_string(size) + ':' + std::to_string(ft);
    }
    return stamp;
}

// Progress lines on stderr with the time since start: say("decoding %d", n).
class Logger {
public:
    explicit Logger(bool quiet, std::vector<std::string>* sink = nullptr) : quiet_(quiet), sink_(sink), t0_(std::chrono::steady_clock::now()) {}
    void operator()(const char* fmt, ...) const {
        if (quiet_ && !sink_) return;
        double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0_).count();
        char head[32];
        snprintf(head, sizeof(head), "[%6.2fs] ", s);
        va_list ap;
        va_start(ap, fmt);
        va_list ap2;
        va_copy(ap2, ap);
        const int n = vsnprintf(nullptr, 0, fmt, ap);
        va_end(ap);
        std::string body(static_cast<size_t>(n > 0 ? n : 0), '\0');
        if (n > 0) vsnprintf(body.data(), body.size() + 1, fmt, ap2);
        va_end(ap2);
        if (!quiet_) fprintf(stderr, "%s%s\n", head, body.c_str());
        if (sink_) {
            static std::mutex lock;
            std::lock_guard<std::mutex> g(lock);
            sink_->push_back(head + body);
        }
    }
    double Seconds() const { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0_).count(); }
    bool quiet() const { return quiet_; }

private:
    bool quiet_;
    std::vector<std::string>* sink_;
    std::chrono::steady_clock::time_point t0_;
};

// The lines of a text file (a trailing space, CR and LF dropped; a UTF-8 BOM skipped). False when it can't be opened.
bool ReadLines(const std::wstring& path, std::vector<std::string>* lines) {
    FILE* fp = platform::OpenFile(path, "rb");
    if (!fp) return false;
    char buf[1024];
    while (fgets(buf, sizeof(buf), fp)) {
        std::string s(buf);
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
        if (s.size() >= 3 && static_cast<uint8_t>(s[0]) == 0xEF) s.erase(0, 3);  // BOM
        lines->push_back(s);
    }
    fclose(fp);
    return true;
}

// The load order: names only, in order. `present`, when given, replaces the
// listing of the Data folder (build-assets: an MO2 virtual Data).
std::vector<std::string> ResolveLoadOrder(const BuildOptions& opt, const std::wstring& data, std::string* error,
                                          const std::vector<std::string>* present = nullptr,
                                          std::vector<std::string>* missing = nullptr) {
    if (!opt.plugins.empty()) return opt.plugins;

    std::vector<std::string> inData;  // every plugin file in the Data folder
    if (present) {
        for (const auto& n : *present)
            if (IsPluginName(n)) inData.push_back(n);
    } else {
        std::vector<platform::DirEntry> entries;
        if (!platform::ListMatching(data + L"*", &entries)) {
            *error = "cannot list the Data folder";
            return {};
        }
        for (const auto& fd : entries)
            if (!fd.isDir && IsPluginName(Utf8(fd.name))) inData.push_back(Utf8(fd.name));
    }
    std::unordered_map<std::string, std::string> byLower;  // lower -> name as on disk
    for (const auto& n : inData) byLower[Lower(n)] = n;

    std::vector<std::string> order;
    std::unordered_map<std::string, bool> seen;
    auto add = [&](const std::string& name) {
        auto it = byLower.find(Lower(name));
        if (it == byLower.end()) {
            if (missing && !name.empty()) missing->push_back(name);  // listed (base master, Skyrim.ccc, starred line), no file
            return;
        }
        if (seen[it->first]) return;
        seen[it->first] = true;
        order.push_back(it->second);
    };
    // The game loads these first, without being listed: the base masters,
    // then Creation Club content in Skyrim.ccc order.
    for (const char* n : {"Skyrim.esm", "Update.esm", "Dawnguard.esm", "HearthFires.esm", "Dragonborn.esm"}) add(n);
    std::vector<std::string> ccc;
    ReadLines(data + L"..\\Skyrim.ccc", &ccc);
    for (const auto& n : ccc) add(n);

    if (!opt.loadOrderFile.empty()) {
        std::vector<std::string> active;
        if (!ReadPluginsTxt(opt.loadOrderFile, &active, error)) return {};
        for (const auto& n : active) add(n);
    } else {
        std::vector<std::string> rest = inData;
        std::sort(rest.begin(), rest.end(), [](const std::string& a, const std::string& b) { return Lower(a) < Lower(b); });
        for (const auto& n : rest) add(n);
    }
    return order;
}

// Forms the game engine defines itself (no plugin has them), owned by
// Skyrim.esm: references to them, PlayerRef above all, would dangle without
// rows. From an xEdit dump of SkyrimSE.exe (plugin_sql_bundle.zip,
// dml/skyrimse_exe_records.sql).
struct EngineForm {
    uint32_t objectId;
    const char* type;
    const char* edid;
};
const EngineForm kEngineForms[] = {
    {0x000014, "PLYR", "PlayerRef"},
    {0x00001A, "EYES", "eyeReanimate"},
    {0x00001C, "BPTD", "PlayerBodyPartData"},
    {0x000028, "TXST", "NullTextureSet"},
    {0x000063, "GLOB", "PlayCredits"},
    {0x000164, "IMAD", "ImageSpaceConcussion"},
    {0x000166, "IMAD", "ExplosionInFace"},
    {0x000276, "IPDS", "DefaultImpactDataSet"},
    {0x0003F5, "AVIF", "AVVoicePoints"},
    {0x0005E0, "AVIF", "AVWaterBreathing"},
    {0x0005E1, "AVIF", "AVWaterWalking"},
    {0x0005E6, "AVIF", "AVWardPower"},
    {0x0005EA, "AVIF", "AVWardDeflection"},
    {0x0005EE, "AVIF", "AVVariable04"},
    {0x0005EF, "AVIF", "AVVariable05"},
    {0x0005FC, "AVIF", "AVWeaponSpeedMult"},
    {0x00060B, "AVIF", "AVSmithingMod"},
    {0x00062F, "AVIF", "AVTwoHandedPowerMod"},
    {0x00063C, "AVIF", "AVDestructionPowerMod"},
    {0x000644, "AVIF", "AVStaminaRateMult"},
    {0x000647, "AVIF", "AVGrabActorOffset"},
    {0x000648, "AVIF", "AVGrabbed"},
    {0x000649, "AVIF", "AVDEPRECATED05"},
};
constexpr char kEngineName[] = "SkyrimSE.exe";

// ---- Rows flowing from the decode workers to the writer ----

struct FormRow {
    int64_t id;   // forms.id: FormRowId(plugin_no, record index)
    int64_t key;
    uint32_t storedId, flags;
    uint16_t formVersion;
    char type[4];
    int64_t parent;  // -1 = none
    std::string edid;
    bool winner = false;  // forms.is_winner, when the build knows the winners in memory (WinnerSet)
};

// The winner of each form key, computed in memory from the record headers: its copy in the plugin with the
// highest load order (the engine's forms lowest), ties by the later record of the same plugin. The early
// database and the full build both take is_winner from it, so no UPDATE over forms is needed.
struct WinnerSet {
    struct Winner {
        int64_t key;
        int no;
        uint32_t index;  // the record's position in its plugin (1-based, 0 = a header); the engine's forms 0..n-1
    };
    std::vector<Winner> winners;  // by key
    size_t copies = 0;            // every form occurrence seen, engine forms included
    bool IsWinner(int64_t key, int no, uint32_t index) const {
        auto it = std::lower_bound(winners.begin(), winners.end(), key, [](const Winner& w, int64_t k) { return w.key < k; });
        return it != winners.end() && it->key == key && it->no == no && it->index == index;
    }
};

struct StringRow {
    int kind;
    uint32_t id;
    std::string text;
};

// Table ids besides the schema's (which are >= 0).
constexpr int kOverflowTable = -1, kRawTable = -2, kRefsTable = -3;
// Rows for rebuilding a plugin from the database (--with rebuild).
constexpr int kRbNodeTable = -4, kRbFileTable = -5, kRbStatTable = -6;
// A COED whose +4 is not "none" (0 or -1) (forms.id, plugin_no, owner key, +4 read as a key, record type, +4 as
// stored, the xref row's n): an xref row once the owner turns out to be an NPC_ (ResolveCoed).
constexpr int kCoedTable = -7;

struct TableRow {
    int table;
    std::vector<Cell> cells;  // every column, keys first
};

struct Batch {
    int pluginNo = 0;
    std::vector<FormRow> forms;
    std::vector<StringRow> strings;
    std::vector<TableRow> rows;
    std::vector<uint32_t> inflateFailed;  // record indexes of compressed records whose data does not inflate (corpus add)
    bool last = false;  // the plugin is done: facts below are set
    uint32_t crc = 0;
    int64_t formCount = 0;
    std::string error;
};

using BatchQueue = BoundedQueue<Batch>;

// A decoded value as the cell of a column of that kind.
Cell ToCell(const Value& v, const ColumnDef& col) {
    switch (v.kind()) {
        case Value::Kind::Null: return Cell();
        case Value::Kind::Bool: return Cell::Int(v.AsBool());
        case Value::Kind::Int: return Cell::Int(v.AsInt());
        case Value::Kind::Float: return std::isfinite(v.AsFloat()) ? Cell::Real(v.AsFloat()) : Cell();
        case Value::Kind::String:
            if (col.kind == "bytes") return Cell::Blob(v.AsString());
            if (col.kind == "uint64" && v.AsString().size() < 20) {  // 20 digits: text order is number order
                return Cell::Text(std::string(20 - v.AsString().size(), '0') + v.AsString());
            }
            return Cell::Text(v.AsString());
        default: break;
    }
    std::string json;  // a list or object: JSON text
    WriteJson(v, &json);
    return Cell::Text(std::move(json));
}

const Value* Walk(const Value* v, const std::vector<PathStep>& steps) {
    for (const auto& s : steps) {
        if (s.index) {
            if (v->kind() != Value::Kind::List || s.pos >= v->Items().size()) return nullptr;
            v = &v->Items()[s.pos];
        } else {
            if (v->kind() != Value::Kind::Map) return nullptr;
            v = v->Find(s.key);
            if (!v) return nullptr;
        }
    }
    return v;
}

// Fills `cells[first..]` with the columns of one subrecord value.
void FillColumns(const Value& value, const std::vector<ColumnDef>& cols, size_t firstCol, size_t count,
                 std::vector<Cell>* cells, size_t firstCell) {
    for (size_t k = 0; k < count; ++k) {
        const ColumnDef& c = cols[firstCol + k];
        if (c.kind == "marker") {
            (*cells)[firstCell + k] = Cell::Int(1);
            continue;
        }
        if (const Value* v = Walk(&value, c.steps)) (*cells)[firstCell + k] = ToCell(*v, c);
    }
}

// One plugin: every record -> a form row and its type / child table rows;
// its strings tables -> string rows.
// `modules`: the optional modules to decode too. `core` false = only those
// modules (skqe db add): no forms rows, type table rows, header or strings.
// `rebuild`: also write what the plugin file can't be rebuilt without.
void DecodePlugin(const PluginInfo& info, const std::vector<PluginInfo>& all,
                  const std::unordered_map<std::string, int>& noByName, const std::string& language,
                  const PatternCatalog& catalog, const Schema& schema, const std::set<std::string>& modules,
                  bool core, bool rebuild, BatchQueue* queue, const WinnerSet* winners = nullptr) {
    Batch batch;
    batch.pluginNo = info.no;
    std::string err;
    auto plugin = Plugin::Open(info.path, catalog, &err, language);
    if (!plugin) {
        batch.last = true;
        batch.error = err;
        queue->Push(std::move(batch));
        return;
    }
    if (static_cast<int64_t>(plugin->records().size()) > kFormIdSpan) {  // forms.id leaves 24 bits for the record's index
        batch.last = true;
        batch.error = "too many records for a forms.id (" + std::to_string(plugin->records().size()) + ")";
        queue->Push(std::move(batch));
        return;
    }
    // Stored FormID -> key: the high byte picks a master (or this plugin).
    std::vector<int64_t> ownerBase;
    std::vector<uint32_t> objMask;
    if (info.ownerNo >= 0) {  // corpus mode: owners by name; no load order, so every object ID keeps 24 bits
        if (plugin->masters().size() != info.masterOwnerNos.size()) {
            batch.last = true;
            batch.error = "its master list does not read the same twice";
            queue->Push(std::move(batch));
            return;
        }
        for (int n : info.masterOwnerNos) {
            ownerBase.push_back(n * kKeyShift);
            objMask.push_back(0xFFFFFF);
        }
        ownerBase.push_back(info.ownerNo * kKeyShift);
        objMask.push_back(0xFFFFFF);
    }
    for (const auto& m : plugin->masters()) {
        if (info.ownerNo >= 0) break;
        auto found = noByName.find(Lower(m));
        if (found == noByName.end()) {  // this plugin's load error; an exception here would end the whole build
            batch.last = true;
            batch.error = "master " + m + " has no number in this database";
            queue->Push(std::move(batch));
            return;
        }
        int no = found->second;
        ownerBase.push_back(no * kKeyShift);
        objMask.push_back(all[no].light ? 0xFFF : 0xFFFFFF);
    }
    if (info.ownerNo < 0) {
        ownerBase.push_back(info.no * kKeyShift);
        objMask.push_back(info.light ? 0xFFF : 0xFFFFFF);
    }
    const size_t self = ownerBase.size() - 1;
    auto keyOf = [&](uint32_t stored) {
        size_t i = std::min<size_t>(stored >> 24, self);
        return ownerBase[i] + (stored & objMask[i]);
    };
    // A form key back to the number stored in this plugin, as a rebuild does it.
    const FormIdCanon canon = [&](uint32_t stored) {
        const int64_t key = keyOf(stored);
        const int64_t owner = key >> 24;
        for (size_t i = 0; i < self; ++i) {
            if (ownerBase[i] != owner * kKeyShift) continue;
            return ((static_cast<uint32_t>(i) << 24) | static_cast<uint32_t>(key & 0xFFFFFF)) == stored;
        }
        return owner == info.no && ((static_cast<uint32_t>(self) << 24) | static_cast<uint32_t>(key & 0xFFFFFF)) == stored;
    };
    // Per plugin: how many of each kind of residual, and bytes (rb_stats).
    std::map<std::string, std::pair<int64_t, int64_t>> rbStats;
    auto stat = [&](const char* kind, int64_t bytes) {
        auto& e = rbStats[kind];
        ++e.first;
        e.second += bytes;
    };

    std::string rt;      // the record being decoded
    int64_t curId = 0;   // and its forms.id
    bool refsOn = true;  // off for the TES4 header
    // A copy's references are numbered n = refBase, refBase + 1, ... in the order they are emitted (the key of the
    // clustered form_refs). db add of a module (core = false) adds to copies that already have theirs: its numbers start
    // at a base of its own (2^24 per module slot), so they cannot meet the core's or another module run's.
    int64_t refBase = 0, refN = 0;
    if (!core) {
        int64_t slot = 0;
        for (const auto& m : Schema::Modules()) {
            ++slot;
            if (modules.count(m.first)) {
                refBase = slot << 24;
                break;
            }
        }
    }
    // Every FormID becomes a key, and a form_refs row (the xref).
    const Plugin::FormIdMap formIds = [&](uint32_t stored, const std::string& path) {
        const int64_t ref = keyOf(stored);
        if (refsOn) {
            batch.rows.push_back(
                {kRefsTable, {Cell::Int(curId), Cell::Int(refN++), Cell::Int(ref), Cell::Text(rt), Cell::Text(path)}});
        }
        return Value::Int(ref);
    };
    const Plugin::SigFilter wanted = [&](const std::string& fs) {
        if (rebuild) return true;
        const SubrecordDef* d = schema.Find(rt, fs);
        if (!d || d->module.empty()) return core;
        return modules.count(d->module) != 0;
    };
    auto flush = [&] {
        if (batch.forms.size() + batch.rows.size() < kBatchRows) return;
        Batch next;
        next.pluginNo = info.no;
        std::swap(next, batch);
        queue->Push(std::move(next));
    };

    std::vector<int64_t> recNodeSeq;  // record index -> node sequence
    if (rebuild) {
        recNodeSeq.resize(plugin->records().size());
        for (size_t n = 0; n < plugin->nodes().size(); ++n)
            if (!plugin->nodes()[n].isGroup) recNodeSeq[plugin->nodes()[n].recordIndex] = static_cast<int64_t>(n);
    }
    std::vector<uint8_t> scratch;
    std::vector<const SubrecordDef*> seen;
    std::unordered_map<int, int64_t> childIdx;
    const auto& tables = schema.tables();
    const auto& recs = plugin->records();

    // Each field's element count, for rb_nodes: child rows per occurrence.
    std::vector<size_t> lastElements;
    std::map<int, int64_t> curChildRows;  // child table -> rows this record added
    auto r_flags = [](uint32_t flags) { return (flags & 0x40000) != 0; };

    // A record's fields -> its type table row, child rows, and rows for what
    // does not fit (overflow, raw).
    RecordLayout layout;
    // `id`: the record's forms.id (the TES4 header: its plugin_no, which keys the header tables).
    auto decodeFields = [&](const Record& r, int64_t key, int64_t id) {
        rt = r.type;
        curId = id;
        refN = refBase;
        if (rebuild) layout = RecordLayout{};
        std::vector<Field> fields =
            plugin->Fields(r, &formIds, &wanted, rebuild ? &layout : nullptr, rebuild ? &canon : nullptr);
        int tt = core ? schema.TypeTable(rt) : -1;
        TableRow main;
        if (tt >= 0) {
            main.table = tt;
            main.cells.resize(1 + tables[tt].columns.size());
            main.cells[0] = Cell::Int(id);
        }
        seen.clear();
        childIdx.clear();
        if (rebuild) {
            lastElements.assign(fields.size(), 0);
            curChildRows.clear();
        }
        for (size_t k = 0; k < fields.size(); ++k) {
            const Field& f = fields[k];
            const SubrecordDef* def = schema.Find(rt, f.sig);
            if (!def || !f.decoded) {
                batch.rows.push_back({kRawTable,
                                      {Cell::Int(key), Cell::Int(info.no), Cell::Text(rt), Cell::Text(f.sig),
                                       Cell::Int(static_cast<int64_t>(k)), Cell::Blob(f.value.AsString().substr(1)),
                                       Cell::Text(def ? "did not decode" : "no pattern")}});
                continue;
            }
            const TableDef& t = tables[def->table];
            if (def->child) {
                const bool list = def->elementRows && f.value.kind() == Value::Kind::List;
                const size_t n = list ? f.value.Items().size() : 1;
                if (rebuild) {
                    lastElements[k] = n;
                    curChildRows[def->table] += static_cast<int64_t>(n);
                }
                for (size_t e = 0; e < n; ++e) {
                    TableRow child;
                    child.table = def->table;
                    child.cells.resize(2 + t.columns.size());
                    child.cells[0] = Cell::Int(id);
                    child.cells[1] = Cell::Int(childIdx[def->table]++);
                    FillColumns(list ? f.value.Items()[e] : f.value, t.columns, 0, t.columns.size(), &child.cells, 2);
                    batch.rows.push_back(std::move(child));
                }
            } else if (std::find(seen.begin(), seen.end(), def) != seen.end()) {
                std::string json;
                WriteJson(f.value, &json);
                batch.rows.push_back({kOverflowTable,
                                      {Cell::Int(key), Cell::Int(info.no), Cell::Text(rt), Cell::Text(f.sig),
                                       Cell::Text(std::move(json))}});
            } else {
                seen.push_back(def);
                FillColumns(f.value, t.columns, def->firstColumn, def->columnCount, &main.cells, 1 + def->firstColumn);
            }
        }
        if (tt >= 0) batch.rows.push_back(std::move(main));
        // COED +4 is a Global's FormID when the owner is an NPC_, else a rank: kept for ResolveCoed, which knows
        // every plugin's forms. The column keeps the number as stored. 0 and -1 are "none", never a FormID.
        // Its row: (forms.id, plugin_no, owner key, +4 as a key, record type, +4 as stored, the xref's n).
        if (refsOn && core) {
            for (const Field& f : fields) {
                if (f.sig != "COED" || !f.decoded || f.value.kind() != Value::Kind::Map) continue;
                const Value* owner = f.value.Find("owner");
                const Value* second = f.value.Find("global_variable_or_rank");
                int64_t ownerKey, v;
                if (!owner || !second || !owner->ToInt(&ownerKey) || !second->ToInt(&v)) continue;
                const uint32_t raw = static_cast<uint32_t>(v);
                if (ownerKey % kKeyShift == 0 || CoedSecondIsNone(raw)) continue;
                batch.rows.push_back({kCoedTable,
                                      {Cell::Int(id), Cell::Int(info.no), Cell::Int(ownerKey), Cell::Int(keyOf(raw)), Cell::Text(rt),
                                       Cell::Int(raw), Cell::Int(refN++)}});
            }
        }
    };

    // One node of the file for rb_nodes: every group, and every record with
    // what its fields' values don't say.
    // A form occurring more than once in a plugin (rare): which of its type's rows belong to which.
    std::map<std::pair<int64_t, std::string>, int64_t> dupCount, dupOccur;
    std::map<std::pair<int64_t, std::string>, std::map<int, int64_t>> dupRows;
    std::set<std::pair<int64_t, std::string>> dupKeys;
    if (rebuild) {
        for (size_t i = 1; i < plugin->records().size(); ++i)
            if (++dupOccur[{keyOf(plugin->records()[i].formId), plugin->records()[i].type}] == 2)
                dupKeys.insert({keyOf(plugin->records()[i].formId), plugin->records()[i].type});
    }
    auto addNode = [&](int64_t seq, const FileNode& n, int64_t key) {
        const uint8_t* h = plugin->bytes() + n.offset;
        TableRow row;
        row.table = kRbNodeTable;
        row.cells.resize(17);
        row.cells[0] = Cell::Int(info.no);
        row.cells[1] = Cell::Int(seq);
        row.cells[2] = Cell::Int(n.depth);
        row.cells[3] = Cell::Int(n.isGroup ? 0 : 1);
        row.cells[4] = Cell::Text(std::string(reinterpret_cast<const char*>(h), 4));
        // group: label, type. record: flags, form id.
        row.cells[5] = Cell::Int(U32(h + 8));
        row.cells[6] = Cell::Int(U32(h + 12));
        row.cells[7] = Cell::Int(U32(h + 16));
        row.cells[8] = Cell::Int(U32(h + 20));
        if (n.isGroup) {
            batch.rows.push_back(std::move(row));
            stat("group", 24);
            return;
        }
        std::string sigs;
        std::string extras;
        auto varint = [](std::string* out, uint64_t v) {
            while (v >= 0x80) {
                out->push_back(static_cast<char>(0x80 | (v & 0x7F)));
                v >>= 7;
            }
            out->push_back(static_cast<char>(v));
        };
        auto put = [&](uint64_t fieldIdx, uint8_t kind, uint64_t ordinal, const std::string& data) {
            varint(&extras, fieldIdx);
            varint(&extras, ordinal);
            extras.push_back(static_cast<char>(kind));
            varint(&extras, data.size());
            extras += data;
        };
        int64_t fieldBytes = 0;
        for (size_t f = 0; f < layout.fields.size(); ++f) {
            const FieldLayout& fl = layout.fields[f];
            if (!sigs.empty()) sigs += ' ';
            for (unsigned char c : fl.sig) {
                char buf[8];
                if (c <= 0x20 || c >= 0x7F || c == '\\') {
                    snprintf(buf, sizeof(buf), "\\x%02X", c);
                    sigs += buf;
                } else {
                    sigs += static_cast<char>(c);
                }
            }
            fieldBytes += fl.cap.size;
            for (const auto& e : fl.cap.events) {
                put(f, static_cast<uint8_t>(e.kind), e.ordinal, e.data);
                const char* names[] = {"", "leaf_raw", "lstring_id", "text_utf8", "text_no_nul", "gap", "opt_null", "window_pad", "negative_zero", "peek_float"};
                stat(names[static_cast<int>(e.kind)], static_cast<int64_t>(e.data.size()));
            }
            if (!fl.cap.tail.empty()) {
                put(f, 20, 0, fl.cap.tail);
                stat("field_tail", static_cast<int64_t>(fl.cap.tail.size()));
            }
            if (fl.cap.hasSize) {
                std::string v;
                varint(&v, fl.cap.size);
                put(f, 21, 0, v);
                stat("field_size", 0);
            }
            const bool canonicalXxxx = fl.viaXxxx && fl.cap.size > 0xFFFF && fl.sizeField == 0 && fl.xxxxData.empty();
            if (fl.viaXxxx && !canonicalXxxx) {
                std::string v(1, static_cast<char>(fl.sizeField & 0xFF));
                v.push_back(static_cast<char>(fl.sizeField >> 8));
                v += fl.xxxxData;
                put(f, 22, 0, v);
                stat("xxxx_odd", 0);
            }
        }
        // How many list rows each occurrence holds, where a field that
        // repeats also holds a list per occurrence.
        {
            const std::vector<FieldLayout>& fl = layout.fields;
            for (size_t f = 0; f < fl.size(); ++f) {
                const SubrecordDef* def = schema.Find(rt, fl[f].sig);
                if (!def || !def->elementRows) continue;
                bool repeated = false;
                for (size_t g = 0; g < fl.size(); ++g)
                    if (g != f && fl[g].sig == fl[f].sig) repeated = true;
                if (!repeated) continue;
                // The decoded list length is in the Field; kept in lastElementCounts.
                std::string v;
                varint(&v, static_cast<uint64_t>(lastElements[f]));
                put(f, 23, 0, v);
            }
        }
        row.cells[9] = Cell::Text(sigs);
        row.cells[10] = Cell::Int(key);
        row.cells[11] = Cell::Int(dupCount[{key, rt}]++);
        if (dupKeys.count({key, rt})) {
            auto& sofar = dupRows[{key, rt}];
            for (const auto& c : curChildRows) {
                std::string v;
                varint(&v, static_cast<uint64_t>(sofar[c.first]));
                varint(&v, static_cast<uint64_t>(c.second));
                put(0, 24, static_cast<uint64_t>(c.first), v);
                sofar[c.first] += c.second;
            }
        }
        row.cells[12] = Cell::Int(static_cast<int64_t>(layout.fields.size()));
        if (r_flags(U32(h + 8))) {
            const uint32_t size = U32(h + 4);
            if (size >= 6) row.cells[13] = Cell::Int(h[24 + 4] | (h[24 + 5] << 8));
        }
        if (!extras.empty()) {
            stat("records_with_residuals", static_cast<int64_t>(extras.size()));
            row.cells[14] = Cell::Bytes(std::move(extras));
        }
        if (!layout.tail.empty()) {
            stat("record_tail", static_cast<int64_t>(layout.tail.size()));
            row.cells[15] = Cell::Bytes(layout.tail);
        }
        if (layout.inflateFailed) {
            stat("record_inflate_failed", U32(h + 4));
            row.cells[16] = Cell::Bytes(std::string(reinterpret_cast<const char*>(h + 24), U32(h + 4)));
        }
        stat("record", fieldBytes);
        batch.rows.push_back(std::move(row));
    };

    // The TES4 header: one tes4 row per plugin (form_key 0), with its masters
    // and overridden-forms list (ONAM) in tes4_mast / tes4_onam. It is not a
    // form, so no forms row and no xref rows.
    if (core) {
        refsOn = false;
        decodeFields(recs.front(), 0, info.no);
        refsOn = true;
        if (rebuild) addNode(0, plugin->nodes().front(), 0);
    }

    for (size_t i = 1; i < recs.size(); ++i) {
        const Record& r = recs[i];
        // A stray TES4 record past index 0 (malformed plugin) keeps its forms row (below) but no field rows: the
        // header tables are keyed by plugin_no, so its rows would hold its forms.id, which db sync's cleanup
        // (header tables deleted by plugin_no) never removes and a re-decode would hit as a PRIMARY KEY conflict.
        const bool strayHeader = r.type == "TES4";
        if (!core) {  // module subrecords only
            if (strayHeader) continue;
            if (r.flags & 0x20) continue;  // deleted: no fields
            decodeFields(r, keyOf(r.formId), FormRowId(info.no, static_cast<int64_t>(i)));
            flush();
            continue;
        }
        FormRow row;
        row.id = FormRowId(info.no, static_cast<int64_t>(i));
        row.key = keyOf(r.formId);
        row.storedId = r.formId;
        row.flags = r.flags;
        row.formVersion = r.formVersion;
        memcpy(row.type, r.type.data(), 4);
        row.parent = r.parent ? keyOf(r.parent) : -1;
        row.winner = winners && winners->IsWinner(row.key, info.no, static_cast<uint32_t>(i));
        const uint8_t* body;
        size_t size;
        if (plugin->Body(r, &scratch, &body, &size)) {
            // EDID, when present, is the first subrecord.
            if (size >= 6 && memcmp(body, "EDID", 4) == 0) {
                size_t n = std::min<size_t>(U16(body + 4), size - 6);
                row.edid = TextToUtf8(body + 6, strnlen(reinterpret_cast<const char*>(body + 6), n));
            }
        } else {
            batch.inflateFailed.push_back(static_cast<uint32_t>(i));
        }
        const int64_t key = row.key, id = row.id;
        batch.forms.push_back(std::move(row));
        if (!strayHeader) decodeFields(r, key, id);
        if (rebuild) addNode(recNodeSeq[i], plugin->nodes()[recNodeSeq[i]], key);
        flush();
    }
    if (core && rebuild) {
        const auto& nodes = plugin->nodes();
        for (size_t n = 0; n < nodes.size(); ++n)
            if (nodes[n].isGroup) addNode(static_cast<int64_t>(n), nodes[n], 0);
        const size_t off = plugin->trailingOffset();
        const std::string trailing(reinterpret_cast<const char*>(plugin->bytes() + off), plugin->size() - off);
        TableRow f;
        f.table = kRbFileTable;
        f.cells = {Cell::Int(info.no), trailing.empty() ? Cell() : Cell::Bytes(trailing)};
        batch.rows.push_back(std::move(f));
        for (const auto& s : rbStats) {
            TableRow t;
            t.table = kRbStatTable;
            t.cells = {Cell::Int(info.no), Cell::Text(s.first), Cell::Int(s.second.first), Cell::Int(s.second.second)};
            batch.rows.push_back(std::move(t));
        }
    }
    for (int c = 0; core && c < 3; ++c) {
        for (const auto& s : plugin->strings().table(c)) {
            batch.strings.push_back({c, s.first, s.second});
            if (batch.strings.size() >= kBatchRows) {
                Batch next;
                next.pluginNo = info.no;
                std::swap(next, batch);
                queue->Push(std::move(next));
            }
        }
    }
    batch.last = true;
    batch.formCount = static_cast<int64_t>(recs.size()) - 1;
    batch.crc = Crc32(plugin->bytes(), plugin->size());
    queue->Push(std::move(batch));
}

// ---- SQLite ----

const char kSchema[] = R"SQL(
CREATE TABLE skqe_meta(
  key   TEXT PRIMARY KEY,
  value TEXT
) WITHOUT ROWID;

CREATE TABLE skqe_modules(
  name     TEXT PRIMARY KEY,
  built_at TEXT NOT NULL,
  settings TEXT
) WITHOUT ROWID;

-- Every plugin in the load order, plus masters they need that are not in it
-- (load_order NULL). plugin_no is the plugin's stable number in this DB.
CREATE TABLE plugins(
  plugin_no      INTEGER PRIMARY KEY,
  name           TEXT NOT NULL UNIQUE COLLATE NOCASE,
  load_order     INTEGER,
  mod_index      INTEGER,
  is_light       INTEGER NOT NULL,
  is_master      INTEGER NOT NULL,
  is_localized   INTEGER NOT NULL,
  header_flags   INTEGER,
  hedr_version   REAL,
  num_records    INTEGER,
  next_object_id INTEGER,
  author         TEXT,
  description    TEXT,
  file_exists    INTEGER NOT NULL,
  path           TEXT,
  size           INTEGER,
  mtime          INTEGER,
  crc32          INTEGER,
  form_count     INTEGER,
  load_error     TEXT
);

-- What db sync compares to tell whether a plugin of the load order changed:
-- the file's write time in 100 ns units (plugins.mtime is in seconds) and,
-- for a localized plugin, where its strings files are and what they are.
CREATE TABLE plugin_inputs(
  plugin_no     INTEGER PRIMARY KEY REFERENCES plugins,
  file_time     INTEGER NOT NULL,
  strings_stamp TEXT
);

CREATE TABLE plugin_masters(
  plugin_no INTEGER NOT NULL REFERENCES plugins,
  idx       INTEGER NOT NULL,
  master_no INTEGER NOT NULL REFERENCES plugins,
  PRIMARY KEY(plugin_no, idx)
) WITHOUT ROWID;

-- One row per occurrence of a form: the plugin that owns it and every plugin
-- that overrides it. form_key = owner plugin_no * 16777216 + object ID.
-- id = 2^40 + plugin_no * 2^24 + the record's index in its plugin (the type and
-- child tables' physical t_<name> tables and t_form_refs refer to it).
CREATE TABLE forms(
  id            INTEGER PRIMARY KEY,
  form_key      INTEGER NOT NULL,
  plugin_no     INTEGER NOT NULL REFERENCES plugins,
  type          TEXT NOT NULL,
  edid          TEXT COLLATE NOCASE,
  flags         INTEGER NOT NULL,
  form_version  INTEGER,
  parent_key    INTEGER,
  stored_formid INTEGER NOT NULL,
  is_winner     INTEGER NOT NULL DEFAULT 0
);

CREATE TABLE strings(
  plugin_no INTEGER NOT NULL REFERENCES plugins,
  kind      TEXT NOT NULL,
  id        INTEGER NOT NULL,
  text      TEXT NOT NULL,
  PRIMARY KEY(plugin_no, kind, id)
) WITHOUT ROWID;

-- A subrecord the catalog says occurs once per record, occurring again: the
-- extra occurrences (the first is in the type table), as JSON.
CREATE TABLE subrecord_overflow(
  form_key  INTEGER NOT NULL,
  plugin_no INTEGER NOT NULL,
  type      TEXT NOT NULL,
  sig       TEXT NOT NULL,
  value     TEXT
);

-- Subrecords with no pattern, or whose bytes did not fit it: the raw bytes.
-- Extra rebuild (--with rebuild): what the other tables can't rebuild a plugin
-- file from, one row per group or record in file order. depth: groups around it.
-- kind 1 = record (a = flags, b = FormID as stored); kind 0 = group (a = label, b = type).
-- c, d: the header's two words at +16 and +20, as stored.
CREATE TABLE rb_nodes(
  plugin_no   INTEGER NOT NULL REFERENCES plugins,
  seq         INTEGER NOT NULL,
  depth       INTEGER NOT NULL,
  kind        INTEGER NOT NULL,
  sig         TEXT NOT NULL,
  a           INTEGER NOT NULL,
  b           INTEGER NOT NULL,
  c           INTEGER NOT NULL,
  d           INTEGER NOT NULL,
  layout_id   INTEGER,          -- rb_layouts: the record's field signatures in file order
  form_key    INTEGER,          -- 0 for TES4
  dup_no      INTEGER,          -- nth record of this form in the plugin (0 for nearly all)
  field_count INTEGER,
  deflate_hdr INTEGER,          -- compressed records: the zlib stream's first two bytes
  extras      BLOB,             -- each field's residuals: what its decoded values can't say
  tail        BLOB,             -- bytes after the last whole field (rare)
  raw_body    BLOB              -- a compressed record whose stream will not inflate, as stored
);

CREATE TABLE rb_layouts(
  layout_id INTEGER PRIMARY KEY,
  type      TEXT NOT NULL,
  sigs      TEXT NOT NULL,      -- field signatures in file order, one space between
  UNIQUE(type, sigs)
);

CREATE TABLE rb_files(
  plugin_no INTEGER PRIMARY KEY,
  trailing  BLOB                -- bytes after the last group or record
);

CREATE TABLE rb_stats(
  plugin_no INTEGER NOT NULL,
  kind      TEXT NOT NULL,      -- each kind of thing rb_nodes keeps
  count     INTEGER NOT NULL,
  bytes     INTEGER NOT NULL
);

CREATE TABLE subrecord_raw(
  form_key  INTEGER NOT NULL,
  plugin_no INTEGER NOT NULL,
  type      TEXT NOT NULL,
  sig       TEXT NOT NULL,
  idx       INTEGER NOT NULL,
  bytes     BLOB NOT NULL,
  reason    TEXT NOT NULL
);

-- The xref: one row per FormID inside a record, "this occurrence of
-- form_key references ref_key", wherever the FormID sits (columns, child
-- tables, JSON). path_id says which field (ref_paths).
CREATE TABLE ref_paths(
  path_id INTEGER PRIMARY KEY,
  type    TEXT NOT NULL,
  path    TEXT NOT NULL,
  UNIQUE(type, path)
);

-- form_refs is a view over t_form_refs (FormRefsDdl).

-- The data dictionary: every table and column of this database.
CREATE TABLE st_tables(
  table_name  TEXT PRIMARY KEY,
  kind        TEXT NOT NULL,
  record_type TEXT,
  subrecord   TEXT,
  module      TEXT,
  description TEXT,
  data_table  TEXT   -- the table that holds the rows: table_name, or t_<table_name> when table_name is a view
) WITHOUT ROWID;

CREATE TABLE st_columns(
  table_name  TEXT NOT NULL REFERENCES st_tables,
  column_name TEXT NOT NULL,
  position    INTEGER NOT NULL,
  sql_type    TEXT,
  kind        TEXT,
  subrecord   TEXT,
  path        TEXT,
  refers_to   TEXT,
  description TEXT,
  notes       TEXT,
  flag_kind   TEXT,  -- the ut_flag_kinds entry naming this column's bits
  enum_kind   TEXT,  -- the ut_enum_kinds entry naming this column's values
  disp_transform TEXT,  -- how the Creation Kit shows the stored number: steps left to right ("x255", "/24",
                        -- "+46", "1/x" = reciprocal), then "if:<field>=v,v" = only when that field of the same
                        -- structure holds one of those values (skqe export --display applies them)
  PRIMARY KEY(table_name, column_name)
) WITHOUT ROWID;

-- The columns that hold one asset file name each (see FillAssetColumns).
CREATE TABLE st_asset_columns(
  id       INTEGER PRIMARY KEY,
  column_name TEXT NOT NULL UNIQUE,  -- 'table.column_name' of the physical table, e.g. 't_armo.model'
  type     TEXT NOT NULL CHECK (type IN ('texture','mesh','animation','sound','voice','script','other'))
);

-- Extra fts_names (on by default): every form occurrence's editor ID and
-- name, with two full-text indexes over them: fts_names (words, prefixes)
-- and fts_names_tri (substrings of 3+ characters).
CREATE TABLE form_names(
  id        INTEGER PRIMARY KEY,
  form_key  INTEGER NOT NULL,
  plugin_no INTEGER NOT NULL,
  edid      TEXT,
  name      TEXT
);
CREATE VIRTUAL TABLE fts_names USING fts5(edid, name, content='form_names', content_rowid='id',
  tokenize='unicode61 remove_diacritics 2');
CREATE VIRTUAL TABLE fts_names_tri USING fts5(edid, name, content='form_names', content_rowid='id',
  tokenize='trigram remove_diacritics 1');

-- Fact extras (each on by default): one row per plugin in the load order. A
-- column stays NULL when the extra that fills it was not built.
CREATE TABLE plugin_facts(
  plugin_no        INTEGER PRIMARY KEY REFERENCES plugins,
  master_forms     INTEGER,  -- eslable: forms this plugin is the master of (what counts against the ESL flag)
  eslable          TEXT,     -- eslable: Already, True, Save in CK, False or Corrupted
  esl_needs_1130   INTEGER,  -- eslable: 1 when flagging it light needs game version 1.6.1130+ (IDs below 0x800)
  deleted_refs     INTEGER,  -- deleted: deleted placed objects (REFR, ACHR, P***), navmeshes not included
  deleted_navm     INTEGER,  -- deleted: deleted navmeshes
  missing_masters  INTEGER,  -- missing_masters: masters that are not in the load order
  invalid_refs     INTEGER,  -- invalid_refs: references to missing forms, held by forms something references
  invalid_refs_all INTEGER,  -- invalid_refs: every reference to a missing form
  itm              INTEGER   -- itm (off by default): ITM records; NULL when not known (a master is missing)
);

-- Extra asset_refs: every file a form names (models, textures, sounds,
-- scripts), normalized like assets.db paths (lower case, backslashes,
-- relative to Data), so the two join on path. field -> ref_paths.
-- A file can have several rows for one form, none of them an error: two fields that name the same file (ARMA MOD2 and MOD3: different
-- path_id), and a script named in both of a VMAD's lists (its scripts and its fragments: INFO, QUST, SCEN, PACK, PERK; the same
-- path_id, idx and path; t_vmad_scripts.source tells them apart). Count DISTINCT (form_id, path) for "which files".
CREATE TABLE asset_refs(
  form_key  INTEGER NOT NULL,
  plugin_no INTEGER NOT NULL REFERENCES plugins,
  path      TEXT NOT NULL,
  path_id   INTEGER NOT NULL REFERENCES ref_paths,
  form_id   INTEGER,                  -- forms.id of the occurrence (NULL for the TES4 header)
  idx       INTEGER NOT NULL DEFAULT 0,  -- position inside the field: list row, VMAD script, MNAM level; 0 for a single value
  kind      TEXT,                     -- nif | texture | animation | sound | script | other
  raw       TEXT,                     -- the value as stored in the plugin
  name      TEXT,                     -- the plain file name (lower case, no folder): searchable as it is
  alt       INTEGER NOT NULL DEFAULT 0  -- 0 = the declared path, 1 = a file the game plays instead (.xwm for a .wav)
);

-- Extra itm (off by default): overrides identical to their masters' version.
CREATE TABLE itm_forms(
  form_key  INTEGER NOT NULL,
  plugin_no INTEGER NOT NULL REFERENCES plugins,
  type      TEXT NOT NULL
);

-- Extra invalid_refs: every reference to a form no plugin defines.
CREATE TABLE invalid_refs(
  form_key          INTEGER NOT NULL,
  plugin_no         INTEGER NOT NULL REFERENCES plugins,
  ref_key           INTEGER NOT NULL,
  path_id           INTEGER NOT NULL REFERENCES ref_paths,
  reason            TEXT NOT NULL,     -- missing_master (its plugin is not loaded) or undefined
  holder_referenced INTEGER NOT NULL,  -- another form references the form holding it
  holder_parent     INTEGER NOT NULL   -- the form holding it sits in a CELL, WRLD or DIAL
);
)SQL";

const char* kExtraTables[][3] = {
    {"form_names", "fts_names", "Every form occurrence's editor ID and name (FULL): the text fts_names and fts_names_tri index."},
    {"fts_names", "fts_names",
     "Full-text index (words, prefixes) over form_names: SELECT n.* FROM fts_names JOIN form_names n ON n.id = "
     "fts_names.rowid WHERE fts_names MATCH 'iron sword'."},
    {"itm_forms", "itm", "ITM records: overrides identical to the version in their masters (off by default)."},
    {"asset_refs", "asset_refs",
     "Every file a form occurrence names, one row per name: path normalized like assets.db (lower case, backslashes, from "
     "Data: meshes\\..., textures\\..., sound\\..., scripts\\<name>.pex), name = its file name alone (indexed: no LIKE "
     "needed), raw = the text as stored, kind, idx = position inside the field, form_id = forms.id; path_id -> ref_paths "
     "(the field). Sound fields name .wav; the game plays the .xwm of the same name when there is no .wav: that file has "
     "its own row with alt = 1."},
    {"plugin_facts", "eslable,deleted,missing_masters,invalid_refs,itm",
     "Facts per plugin: ESLable, master form count, deleted references, missing masters, invalid references."},
    {"invalid_refs", "invalid_refs",
     "References to forms no plugin defines. Most are leftovers in forms nothing uses: holder_referenced = 1 "
     "keeps the ones in forms another form references."},
    {"fts_names_tri", "fts_names",
     "Substring index over form_names: ... JOIN form_names n ON n.id = fts_names_tri.rowid WHERE fts_names_tri "
     "MATCH 'onswo' (3+ characters)."},
};

std::string Quote(const std::string& name);

// What an extra's builder works with.
struct ExtraContext {
    Db& db;
    const Schema& schema;
    const PatternCatalog& catalog;
    int threads;
    // db sync: only the plugins in temp.sync_dec (decoded again) and their
    // occurrences in temp.sync_new (form_key, plugin_no, type); their old rows
    // are already gone.
    bool partial = false;
    // build-db: the early database (UTF-8 path) holds form_names and fts_names_tri as this build would make them
    // (same forms, same names); empty when it may not be reused. fts_names copies them instead of recomputing.
    std::string earlyDb;
    bool earlyAttached = false;  // CopyEarlyNames attached it as 'early'; detach after the transaction ends
};

const char kSyncDec[] = " AND plugin_no IN (SELECT plugin_no FROM temp.sync_dec)";

// "SELECT form_key, plugin_no, <column>" over the rows of one type or child table where `cond` (written on t.) holds;
// reads the physical table joined to forms by id. `partial` (db sync): only the rows of the plugins in temp.sync_dec,
// driven from forms. The TES4 header tables have no forms row: form_key 0.
std::string FieldRowsSql(const TableDef& t, const std::string& column, const std::string& cond, bool partial,
                         bool withIds = false) {
    const std::string phys = Quote(t.PhysicalName());
    const std::string cols = "t." + Quote(column);
    // withIds: two more columns, the occurrence's forms.id (NULL for the TES4 header) and the child row's idx (0 for a type table).
    const std::string ids = !withIds ? "" : t.IsHeader() ? ", NULL, 0" : t.fs.empty() ? ", f.id, 0" : ", f.id, t.idx";
    if (t.IsHeader())
        return "SELECT 0, t.plugin_no, " + cols + ids + " FROM " + phys + " t WHERE " + cond +
               (partial ? " AND t.plugin_no IN (SELECT plugin_no FROM temp.sync_dec)" : "");
    if (partial)
        return "SELECT f.form_key, f.plugin_no, " + cols + ids + " FROM forms f CROSS JOIN " + phys + " t ON t." + t.KeyColumn() +
               " = f.id WHERE " + cond + " AND f.plugin_no IN (SELECT plugin_no FROM temp.sync_dec) AND f.type = '" + t.rt + "'";
    return "SELECT f.form_key, f.plugin_no, " + cols + ids + " FROM " + phys + " t CROSS JOIN forms f ON f.id = t." + t.KeyColumn() +
           " WHERE " + cond;
}

// form_names (same ids) and the substring index come from the early database: copied as stored, no join over
// the type tables and no second index build. False (and nothing changed) when the copy could not be done.
bool CopyEarlyNames(ExtraContext& c) {
    Db& db = c.db;
    std::string ignored;
    std::string path;
    for (char ch : c.earlyDb) path += ch == '\'' ? std::string("''") : std::string(1, ch);
    // The early file stays attached until the build's transaction is over (DETACH fails while this transaction
    // has read it); BuildDb detaches it right after COMMIT (c.earlyAttached). No savepoint: under journal_mode=OFF
    // a rollback is not reliable, so a failed copy is repaired by the caller's from-scratch path instead
    // (DELETE FROM form_names here, and its 'rebuild' of both indexes).
    if (!db.Exec("ATTACH DATABASE '" + path + "' AS early;", &ignored)) return false;
    c.earlyAttached = true;
    // The early database comes from a third read of the files and can lack a plugin the full pass decoded: reuse
    // its names only when it holds exactly as many forms.
    int64_t early = -1, full = -2;
    for (int i = 0; i < 2; ++i) {
        Stmt q{db.Prepare(i == 0 ? "SELECT count(*) FROM early.forms" : "SELECT count(*) FROM main.forms", &ignored)};
        if (!q.st || sqlite3_step(q.st) != SQLITE_ROW) return false;
        (i == 0 ? early : full) = sqlite3_column_int64(q.st, 0);
    }
    if (early != full) return false;
    const bool ok = db.Exec("INSERT INTO form_names(id, form_key, plugin_no, edid, name) "
                            "SELECT id, form_key, plugin_no, edid, name FROM early.form_names ORDER BY id;"
                            "INSERT OR REPLACE INTO fts_names_tri_data SELECT * FROM early.fts_names_tri_data;"
                            "INSERT OR REPLACE INTO fts_names_tri_idx SELECT * FROM early.fts_names_tri_idx;"
                            "INSERT OR REPLACE INTO fts_names_tri_docsize SELECT * FROM early.fts_names_tri_docsize;"
                            "INSERT OR REPLACE INTO fts_names_tri_config SELECT * FROM early.fts_names_tri_config;",
                            &ignored);
    if (!ok) db.Exec("DELETE FROM form_names;", &ignored);  // partial copy: the caller rebuilds everything
    return ok;
}

// Fills form_names and both indexes from forms and the type tables' FULL.
bool BuildFtsNames(ExtraContext& c, std::string* error) {
    Db& db = c.db;
    const Schema& schema = c.schema;
    if (!c.partial && !c.earlyDb.empty() && CopyEarlyNames(c)) {
        return db.Exec("CREATE INDEX IF NOT EXISTS form_names_key ON form_names(form_key, plugin_no);\n"
                       "INSERT INTO fts_names(fts_names) VALUES('rebuild');\n",
                       error);
    }
    std::string names;
    for (const auto& t : schema.tables()) {
        if (!t.fs.empty()) continue;
        for (const auto& col : t.columns)
            if (col.path == "FULL")
                names += (names.empty() ? "" : " UNION ALL ") +
                         FieldRowsSql(t, col.name, "t." + Quote(col.name) + " NOT LIKE '[LSTRING:%'",  // unresolved (no strings file): not text to search
                                      c.partial);
    }
    std::string sql =
        "CREATE TEMP TABLE full_names(form_key INTEGER, plugin_no INTEGER, name TEXT, PRIMARY KEY(form_key, plugin_no)) "
        "WITHOUT ROWID;\n";
    if (!names.empty()) sql += "INSERT OR IGNORE INTO full_names " + names + ";\n";
    if (c.partial) {  // the new rows and their index entries; sync removed the old ones
        sql += "CREATE TEMP TABLE fn_max AS SELECT coalesce(max(id), 0) AS m FROM form_names;\n"
               "INSERT INTO form_names(form_key, plugin_no, edid, name) "
               "SELECT f.form_key, f.plugin_no, f.edid, n.name FROM forms f "
               "LEFT JOIN full_names n ON n.form_key = f.form_key AND n.plugin_no = f.plugin_no "
               "WHERE (f.edid IS NOT NULL OR n.name IS NOT NULL) AND f.plugin_no IN (SELECT plugin_no FROM temp.sync_dec) "
               "ORDER BY f.form_key, f.plugin_no, f.id;\n"
               "DROP TABLE full_names;\n"
               "INSERT INTO fts_names(rowid, edid, name) SELECT id, edid, name FROM form_names WHERE id > (SELECT m FROM fn_max);\n"
               "INSERT INTO fts_names_tri(rowid, edid, name) SELECT id, edid, name FROM form_names WHERE id > (SELECT m FROM fn_max);\n"
               "DROP TABLE fn_max;\n";
        return db.Exec(sql, error);
    }
    sql += "DELETE FROM form_names;\n"
           "INSERT INTO form_names(form_key, plugin_no, edid, name) "
           "SELECT f.form_key, f.plugin_no, f.edid, n.name FROM forms f "
           "LEFT JOIN full_names n ON n.form_key = f.form_key AND n.plugin_no = f.plugin_no "
           "WHERE f.edid IS NOT NULL OR n.name IS NOT NULL ORDER BY f.form_key, f.plugin_no, f.id;\n"
           "DROP TABLE full_names;\n"
           "CREATE INDEX IF NOT EXISTS form_names_key ON form_names(form_key, plugin_no);\n"  // a form's name (skqe dbq)
           "INSERT INTO fts_names(fts_names) VALUES('rebuild');\n"
           "INSERT INTO fts_names_tri(fts_names_tri) VALUES('rebuild');\n";
    return db.Exec(sql, error);
}

// The fact extras' rows: every plugin in the load order.
const char kFactRows[] = "INSERT OR IGNORE INTO plugin_facts(plugin_no) SELECT plugin_no FROM plugins WHERE load_order >= 0;";

// ESLable, as the shell extension decides it: a plugin can be flagged light
// when the forms it is the master of fit the light range. HEDR 1.71+ plugins
// may use object IDs 0x000..0xFFF; older ones 0x800..0xFFF, but resaving in
// the newer CK gives them a 1.71 header ("Save in CK"). Plugins that would
// need compacting count as False.
bool BuildEslable(ExtraContext& c, std::string* error) {
    const std::string only = c.partial ? kSyncDec : "";
    return c.db.Exec(std::string(kFactRows) + R"SQL(
WITH own AS (
  SELECT plugin_no, count(*) AS n, min(form_key & 16777215) AS lo, max(form_key & 16777215) AS hi
  FROM forms WHERE form_key >> 24 = plugin_no)SQL" + only + R"SQL( GROUP BY plugin_no),
c AS (
  SELECT p.plugin_no, coalesce(o.n, 0) AS n, p.is_light, p.load_error,
         coalesce(p.hedr_version >= 1.705, 0) AS new_range,
         coalesce(o.hi <= 4095, 1) AS in000,
         coalesce(o.hi <= 4095 AND o.lo >= 2048, 1) AS in800
  FROM plugins p LEFT JOIN own o USING (plugin_no) WHERE p.load_order >= 0)SQL" + (c.partial ? std::string(" AND p.plugin_no IN (SELECT plugin_no FROM temp.sync_dec)") : std::string()) + R"SQL(),
s AS (
  SELECT plugin_no, n, new_range, in800,
         CASE WHEN is_light THEN 'Already'
              WHEN load_error IS NOT NULL THEN 'Corrupted'
              WHEN new_range THEN CASE WHEN n <= 4096 AND in000 THEN 'True' ELSE 'False' END
              WHEN n <= 2048 AND in800 THEN 'True'
              WHEN n <= 4096 AND in000 THEN 'Save in CK'
              ELSE 'False' END AS status
  FROM c)
UPDATE plugin_facts SET master_forms = s.n, eslable = s.status,
  esl_needs_1130 = (s.status = 'True' AND s.new_range AND NOT s.in800) OR s.status = 'Save in CK'
FROM s WHERE s.plugin_no = plugin_facts.plugin_no;
)SQL",
                   error);
}

// Deleted records: the placed-object types xEdit's "Undelete and Disable
// References" handles, and navmeshes apart (as the shell extension counts).
bool BuildDeleted(ExtraContext& c, std::string* error) {
    const std::string only = c.partial ? kSyncDec : "";
    return c.db.Exec(std::string(kFactRows) + R"SQL(
WITH d AS (
  SELECT plugin_no,
         sum(type IN ('ACHR','PARW','PBAR','PBEA','PCON','PFLA','PGRE','PHZD','PMIS','REFR')) AS refs,
         sum(type = 'NAVM') AS navm
  FROM forms WHERE flags & 0x20)SQL" + only + R"SQL( GROUP BY plugin_no)
UPDATE plugin_facts SET deleted_refs = coalesce(d.refs, 0), deleted_navm = coalesce(d.navm, 0)
FROM (SELECT p.plugin_no, d.refs, d.navm FROM plugin_facts p LEFT JOIN d USING (plugin_no)
      WHERE 1)SQL" + (c.partial ? std::string(" AND p.plugin_no IN (SELECT plugin_no FROM temp.sync_dec)") : std::string()) + R"SQL() AS d
WHERE d.plugin_no = plugin_facts.plugin_no;
)SQL",
                   error);
}

bool BuildMissingMasters(ExtraContext& c, std::string* error) {
    return c.db.Exec(std::string(kFactRows) + R"SQL(
UPDATE plugin_facts SET missing_masters =
  (SELECT count(*) FROM plugin_masters m JOIN plugins x ON x.plugin_no = m.master_no
   WHERE m.plugin_no = plugin_facts.plugin_no AND x.load_order IS NULL);
)SQL",
                   error);
}

// References to forms no plugin defines. Most sit in forms their author
// abandoned, which nothing uses: the filtered count keeps only those held by
// a form another form references (removes 95%+ of the noise, LESSONS_LEARNED).
bool BuildInvalidRefs(ExtraContext& c, std::string* error) {
    return c.db.Exec(std::string(kFactRows) + R"SQL(
-- Keyed temp tables, so this is fast whichever indexes were built. t_form_refs is scanned once without a join; only
-- the few references to undefined forms (and the references to their holders) are joined to forms.
CREATE TEMP TABLE defined(form_key INTEGER PRIMARY KEY);
INSERT OR IGNORE INTO defined SELECT form_key FROM forms;
CREATE TEMP TABLE bad AS SELECT form_id, ref_key, path_id FROM t_form_refs WHERE ref_key NOT IN temp.defined;
CREATE TEMP TABLE holders(form_key INTEGER PRIMARY KEY);
INSERT OR IGNORE INTO holders SELECT f.form_key FROM temp.bad b JOIN forms f ON f.id = b.form_id;
CREATE TEMP TABLE referenced(form_key INTEGER PRIMARY KEY);
INSERT OR IGNORE INTO referenced SELECT r.ref_key FROM t_form_refs r JOIN forms f ON f.id = r.form_id
WHERE r.ref_key IN temp.holders AND r.ref_key <> f.form_key;
DELETE FROM invalid_refs;
INSERT INTO invalid_refs
SELECT f.form_key, f.plugin_no, b.ref_key, b.path_id,
       CASE WHEN o.load_order IS NULL THEN 'missing_master' ELSE 'undefined' END,
       f.form_key IN temp.referenced,
       EXISTS (SELECT 1 FROM forms h WHERE h.form_key = f.form_key AND h.plugin_no = f.plugin_no AND h.parent_key IS NOT NULL)
FROM temp.bad b
JOIN forms f ON f.id = b.form_id
LEFT JOIN plugins o ON o.plugin_no = b.ref_key >> 24;
DROP TABLE temp.defined;
DROP TABLE temp.bad;
DROP TABLE temp.holders;
DROP TABLE temp.referenced;
WITH c AS (SELECT plugin_no, count(*) AS n, sum(holder_referenced) AS kept FROM invalid_refs GROUP BY plugin_no)
UPDATE plugin_facts SET invalid_refs = coalesce(c.kept, 0), invalid_refs_all = coalesce(c.n, 0)
FROM (SELECT p.plugin_no, c.n, c.kept FROM plugin_facts p LEFT JOIN c USING (plugin_no)) AS c
WHERE c.plugin_no = plugin_facts.plugin_no;
)SQL",
                   error);
}

// ITM records: overrides identical to the version in their masters, compared
// the way xEdit's Quick Auto Clean does (the plugin with its masters only, its
// ignored fields and sorted arrays) but without its known false positives (an
// added INFO PNAM or a DIAL subtype fix is a change: LESSONS_LEARNED). Reads
// every plugin and its masters, so it refuses plugins changed since the build.
bool BuildItm(ExtraContext& c, std::string* error) {
    struct Job {
        PluginInfo info;
        std::vector<std::pair<int, bool>> masters;  // plugin_no, is_light
        ItmResult result;
    };
    std::vector<Job> jobs;
    {
        const std::string sql = std::string("SELECT plugin_no, name, path, size, mtime, is_light FROM plugins "
                                            "WHERE load_order >= 0 AND path IS NOT NULL AND load_error IS NULL") +
                                (c.partial ? " AND plugin_no IN (SELECT plugin_no FROM temp.sync_itm)" : "") +
                                " ORDER BY size DESC";
        Stmt q{c.db.Prepare(sql.c_str(), error)};
        Stmt m{c.db.Prepare("SELECT x.plugin_no, x.is_light FROM plugin_masters pm JOIN plugins x "
                            "ON x.plugin_no = pm.master_no WHERE pm.plugin_no = ? ORDER BY pm.idx",
                            error)};
        if (!q.st || !m.st) return false;
        while (sqlite3_step(q.st) == SQLITE_ROW) {
            Job j;
            j.info.no = sqlite3_column_int(q.st, 0);
            j.info.name = reinterpret_cast<const char*>(sqlite3_column_text(q.st, 1));
            j.info.path = Widen(reinterpret_cast<const char*>(sqlite3_column_text(q.st, 2)));
            j.info.light = sqlite3_column_int(q.st, 5) != 0;
            PluginInfo now = j.info;
            ReadHeader(&now);
            if (now.size != sqlite3_column_int64(q.st, 3) || now.mtime != sqlite3_column_int64(q.st, 4)) {
                *error = j.info.name + " changed since the build; rebuild the database";
                return false;
            }
            m.Int(1, j.info.no);
            while (sqlite3_step(m.st) == SQLITE_ROW)
                j.masters.emplace_back(sqlite3_column_int(m.st, 0), sqlite3_column_int(m.st, 1) != 0);
            sqlite3_reset(m.st);
            jobs.push_back(std::move(j));
        }
    }
    int threads = c.threads > 0 ? c.threads : std::max(1, static_cast<int>(std::thread::hardware_concurrency()) - 1);
    threads = std::min<int>(threads, static_cast<int>(jobs.size()));
    std::atomic<size_t> next{0};
    std::vector<std::thread> pool;
    for (int t = 0; t < threads; ++t) {
        pool.emplace_back([&] {
            platform::LowerThreadPriority();
            for (size_t i; (i = next++) < jobs.size();) jobs[i].result = FindItms(jobs[i].info.path, c.catalog);
        });
    }
    for (auto& t : pool) t.join();

    // Stored FormIDs to form keys, as the decoder computes them.
    Stmt ins{c.db.Prepare("INSERT INTO itm_forms VALUES(?,?,?)", error)};
    Stmt fact{c.db.Prepare("UPDATE plugin_facts SET itm = ? WHERE plugin_no = ?", error)};
    if (!ins.st || !fact.st || !c.db.Exec(std::string(kFactRows) + (c.partial ? "" : "DELETE FROM itm_forms;"), error))
        return false;
    for (const auto& j : jobs) {
        if (!j.result.ok || !j.result.missingMasters.empty()) continue;  // itm stays NULL: not known
        for (const auto& r : j.result.itms) {
            size_t idx = r.formId >> 24;
            bool light = idx < j.masters.size() ? j.masters[idx].second : j.info.light;
            int64_t owner = idx < j.masters.size() ? j.masters[idx].first : j.info.no;
            ins.Int(1, owner * 16777216 + (r.formId & (light ? 0xFFFu : 0xFFFFFFu))).Int(2, j.info.no).Text(3, r.type).Run();
        }
        fact.Int(1, static_cast<int64_t>(j.result.itms.size())).Int(2, j.info.no).Run();
    }
    return true;
}

// The folder a plugin field's file path is relative to, or nullptr when the
// field holds no path. Measured on a full install: each field's values
// resolve to existing files with this root. Left out on purpose: BPTD's
// "base meshes\..." names (the CK's source files) and TES4.MAST (masters).
// `extended`: the fields schema 20 added (DEBR's model, LENS, WRLD XNAM / NNAM, RGDL). The corpus builder reads the plain
// form, which stays as it was.
const char* AssetRoot(const std::string& rt, const std::string& field, bool extended = false) {
    static const std::set<std::string> kMeshes = {"MODL", "MOD2", "MOD3", "MOD4", "MOD5", "DMDL"};
    static const std::set<std::string> kTextures = {"ICON", "ICO2", "MICO", "MIC2"};
    static const std::map<std::string, const char*> kTyped = {
        {"TXST.TX00", "textures\\"}, {"TXST.TX01", "textures\\"}, {"TXST.TX02", "textures\\"},
        {"TXST.TX03", "textures\\"}, {"TXST.TX04", "textures\\"}, {"TXST.TX05", "textures\\"},
        {"TXST.TX06", "textures\\"}, {"TXST.TX07", "textures\\"}, {"EFSH.NAM7", "textures\\"},
        {"EFSH.NAM8", "textures\\"}, {"EFSH.NAM9", "textures\\"}, {"CLMT.FNAM", "textures\\"},
        {"CLMT.GNAM", "textures\\"}, {"CELL.XWEM", "textures\\"}, {"WRLD.XWEM", "textures\\"},
        {"WRLD.TNAM", "textures\\"}, {"WRLD.UNAM", "textures\\"}, {"WATR.NAM2", "textures\\"},
        {"WATR.NAM3", "textures\\"}, {"WATR.NAM4", "textures\\"}, {"WATR.NAM5", "textures\\"},
        {"WATR.NNAM", "textures\\"}, {"WTHR.ANAM", "textures\\"}, {"WTHR.BNAM", "textures\\"},
        {"WTHR.CNAM", "textures\\"}, {"WTHR.DNAM", "textures\\"}, {"RACE.TINT", "textures\\"},
        {"RACE.ANAM", "meshes\\"},   {"HDPT.NAM1", "meshes\\"},   {"PROJ.NAM1", "meshes\\"},
        {"IDLE.DNAM", "meshes\\"},   {"STAT.MNAM", "meshes\\"},   {"DEBR.DATA[1]", "meshes\\"},
        {"FURN.XMRK", "meshes\\"},   {"SNDR.ANAM", "sound\\"},    {"SOUN.FNAM", "sound\\"},
        {"MUST.ANAM", "music\\"},    {"MUST.BNAM", "music\\"},
    };
    static const std::map<std::string, const char*> kTypedV20 = {
        {"DEBR.DATA.model", "meshes\\"}, {"LENS.FNAM", "textures\\"}, {"WRLD.XNAM", "textures\\"},
        {"WRLD.NNAM", "textures\\"},     {"RGDL.ANAM", "meshes\\"},
    };
    if (extended) {
        auto v = kTypedV20.find(rt + "." + field);
        if (v != kTypedV20.end()) return v->second;
    }
    if (kMeshes.count(field)) return "meshes\\";
    if (kTextures.count(field)) return "textures\\";
    if (rt == "WTHR" && field.size() == 4 && field.compare(1, 3, "0TX") == 0) return "textures\\";  // cloud layers
    auto it = kTyped.find(rt + "." + field);
    return it == kTyped.end() ? nullptr : it->second;
}

// Script names in a decoded VMAD (scripts list or fragments). A script entry
// is [name, status, property count, properties]; a fragments block names its
// script file first, and each fragment entry ends [..., script, function].
void ScriptNames(const Value& v, bool fragmentsRoot, std::vector<std::string>* out) {
    if (v.kind() != Value::Kind::List) return;
    const auto& it = v.Items();
    static const std::set<std::string> kStatus = {"Added locally", "Inherited and edited locally", "Inherited from parent",
                                                 "Inherited and deleted locally"};
    if (it.size() >= 4 && it[0].kind() == Value::Kind::String && it[1].kind() == Value::Kind::String &&
        kStatus.count(it[1].AsString()) && it[3].kind() == Value::Kind::List) {
        out->push_back(it[0].AsString());
        return;  // its properties hold no script names
    }
    if (fragmentsRoot) {
        for (const auto& x : it)
            if (x.kind() == Value::Kind::String) {
                if (!x.AsString().empty()) out->push_back(x.AsString());
                break;
            }
        for (const auto& x : it) {  // fragment lists: [..., script, function]
            if (x.kind() != Value::Kind::List) continue;
            for (const auto& e : x.Items()) {
                if (e.kind() != Value::Kind::List) continue;
                std::vector<const std::string*> strs;
                for (const auto& s : e.Items())
                    if (s.kind() == Value::Kind::String) strs.push_back(&s.AsString());
                if (strs.size() >= 2 && !strs[strs.size() - 2]->empty()) out->push_back(*strs[strs.size() - 2]);
            }
        }
    }
    for (const auto& x : it) ScriptNames(x, false, out);
}

void Strings(const Value& v, std::vector<std::string>* out) {
    if (v.kind() == Value::Kind::String) out->push_back(v.AsString());
    else if (v.kind() == Value::Kind::List)
        for (const auto& x : v.Items()) Strings(x, out);
}

// Whether a column holds file paths (asset_refs): its ref_paths path
// (`field`: the subrecord, or VMAD for script names) and the folder its paths
// are relative to.
bool AssetColumn(const TableDef& t, const ColumnDef& col, std::string* field, const char** root, bool* vmad,
                 bool extended = false) {
    *field = col.path.substr(0, col.path.find_first_of(".["));
    if (col.path == "DATA[1]") *field = col.path;  // (the old key of DEBR's model, which never matched its column path)
    if (extended && t.rt == "DEBR" && col.path == "DATA.model") *field = col.path;  // DEBR: the model inside DATA
    *vmad = *field == "VMAD" && (col.path == "VMAD[3]" || col.path == "VMAD[4]");
    *root = *vmad ? "scripts\\" : AssetRoot(t.rt, *field, extended);
    if (!*root || (col.kind != "text" && col.kind != "json" && col.kind != "any")) return false;
    if (*vmad) *field = "VMAD";
    return true;
}

// The kind of file a name is, by its extension (the field's root when it has none).
const char* AssetKindOf(const std::string& path, const char* root) {
    const assets::PathParts parts = assets::SplitPath(path);
    const std::string& e = parts.ext;
    if (e == "nif" || e == "btr" || e == "bto") return "nif";
    if (e == "dds" || e == "tga") return "texture";
    if (e == "hkx" || e == "kf") return "animation";
    if (e == "wav" || e == "xwm" || e == "fuz" || e == "lip") return "sound";
    if (e == "pex") return "script";
    if (!e.empty()) return "other";
    const std::string r = root;
    if (r == "meshes\\") return "nif";
    if (r == "textures\\") return "texture";
    if (r == "sound\\" || r == "music\\") return "sound";
    if (r == "scripts\\") return "script";
    return "other";
}

// The type st_asset_columns gives a plain asset column: what its values are. By the folder the field's names sit under (the
// same knowledge asset_refs reads them with: AssetKindOf of the root; a mesh folder is "mesh"), except the fields whose
// values are another kind of file than their folder says.
const char* AssetColumnType(const std::string& rt, const std::string& field, const char* root) {
    static const std::map<std::string, const char*> kByField = {
        {"IDLE.DNAM", "animation"},  // a behaviour graph .hkx (under the meshes folder)
        {"HDPT.NAM1", "other"},      // .tri morph files
        {"RACE.MODL", "other"},      // mixed: body .egt, behaviour project .hkx, head and body models
    };
    auto it = kByField.find(rt + "." + field);
    if (it != kByField.end()) return it->second;
    const char* kind = AssetKindOf("", root);
    return !strcmp(kind, "nif") ? "mesh" : kind;
}

// st_asset_columns: every plain column that holds one asset file name: the plain columns asset_refs reads (text columns of the
// schema, found with the same test BuildAssetRefs uses, so the two cannot differ) and the two plain tables that carry the names
// the type tables hold only as JSON, STAT.MNAM (t_stat_mnam.mnam) and the VMAD script names (t_vmad_scripts.name).
bool FillAssetColumns(Db& db, const Schema& schema, std::string* error) {
    Stmt ins{db.Prepare("INSERT INTO st_asset_columns(column_name, type) VALUES(?,?)", error)};
    if (!ins.st) return false;
    for (const auto& t : schema.tables())
        for (const auto& col : t.columns) {
            std::string field;
            const char* root = nullptr;
            bool vmad = false;
            if (!AssetColumn(t, col, &field, &root, &vmad, true) || vmad || col.kind != "text") continue;
            if (!ins.Text(1, t.PhysicalName() + "." + col.name).Text(2, AssetColumnType(t.rt, field, root)).Run()) {
                *error = std::string("st_asset_columns: ") + db.Message();
                return false;
            }
        }
    // The plain tables of the two fields a type table holds as JSON (FillAssetNameTables).
    if (!ins.Text(1, "t_stat_mnam.mnam").Text(2, "mesh").Run() || !ins.Text(1, "t_vmad_scripts.name").Text(2, "script").Run()) {
        *error = std::string("st_asset_columns: ") + db.Message();
        return false;
    }
    return true;
}

std::string AssetLower(std::string s) {
    for (char& c : s) c = c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
    return s;
}

// The file name alone of a normalized path.
std::string AssetBaseName(const std::string& path) {
    const size_t slash = path.rfind('\\');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

// One name a cell holds: idx = where it sits (see asset_refs.idx), raw = as the plugin stores it, path = normalized.
struct AssetName {
    int64_t idx;
    std::string raw, path;
};

// A child table's idx is rowIdx * kChildIdxStride + the position inside the row's JSON list, so two names never share an idx
// unless a single cell holds more than 65,536 names.
constexpr int64_t kChildIdxStride = 65536;

// The names of one cell of an asset column (the text of the cell, `rowIdx` = the child row's idx, 0 in a type table), in
// order: what asset_refs and the plain tables of STAT.MNAM and the VMAD script names (FillAssetNameTables) are both made
// from, so their rows cannot differ. A name that does not normalize keeps a row (what the plugin says, lower case) unless it
// is blank.
void CellAssetNames(const char* text, const TableDef& t, const ColumnDef& col, const char* root, bool vmad, int64_t rowIdx,
                    std::vector<AssetName>* out) {
    out->clear();
    std::vector<std::string> names;
    const bool listed = vmad || col.kind != "text";  // names inside JSON: idx is the position in the list
    Value v;
    std::string ignored;
    if (listed) {
        if (text[0] != '[' || !ParseJson(text, &v, &ignored)) return;
        if (vmad) ScriptNames(v, col.path == "VMAD[4]", &names);
        else Strings(v, &names);
    } else {
        names.push_back(text);
    }
    for (size_t k = 0; k < names.size(); ++k) {
        const std::string& n = names[k];
        std::string p = assets::NormalizeAssetPath(n, root);
        if (p.empty() || p == root) {
            // Nothing to normalize to: a row anyway (what the plugin says, lower case) unless the value is blank.
            std::string lowered = AssetLower(n);
            for (char& ch : lowered) ch = ch == '/' ? '\\' : ch;
            if (lowered.find_first_not_of(" \t\r\n\\") == std::string::npos) continue;
            p = lowered;
        } else if (vmad) {
            p += ".pex";
        }
        out->push_back({listed ? (t.fs.empty() ? 0 : rowIdx * kChildIdxStride) + static_cast<int64_t>(k) : rowIdx, n, p});
    }
}

// asset_refs from the path fields of the type and child tables and from
// VMAD script names (Scripts\<name>.pex). One row per name an occurrence holds (no merging: idx says where it sits), and
// for a sound named as .wav a second row, alt = 1, for the .xwm the game plays when there is no .wav.
bool BuildAssetRefs(ExtraContext& c, std::string* error) {
    if (!c.partial && !c.db.Exec("DELETE FROM asset_refs;", error)) return false;
    Stmt ins{c.db.Prepare("INSERT INTO asset_refs(form_key, plugin_no, path, path_id, form_id, idx, kind, raw, name, alt) "
                          "VALUES(?,?,?,?,?,?,?,?,?,?)", error)};
    Stmt addPath{c.db.Prepare("INSERT OR IGNORE INTO ref_paths(type, path) VALUES(?,?)", error)};
    Stmt getPath{c.db.Prepare("SELECT path_id FROM ref_paths WHERE type = ? AND path = ?", error)};
    if (!ins.st || !addPath.st || !getPath.st) return false;
    std::vector<AssetName> names;
    for (const auto& t : c.schema.tables()) {
        for (const auto& col : t.columns) {
            std::string field;
            const char* root = nullptr;
            bool vmad = false;
            if (!AssetColumn(t, col, &field, &root, &vmad, true)) continue;
            if (!addPath.Text(1, t.rt).Text(2, field).Run()) {
                *error = std::string("ref_paths: ") + c.db.Message();
                return false;
            }
            getPath.Text(1, t.rt).Text(2, field);
            int64_t pathId = sqlite3_step(getPath.st) == SQLITE_ROW ? sqlite3_column_int64(getPath.st, 0) : 0;
            sqlite3_reset(getPath.st);
            const std::string sql = FieldRowsSql(t, col.name, "t." + Quote(col.name) + " IS NOT NULL", c.partial, true);
            Stmt q{c.db.Prepare(sql.c_str(), error)};
            if (!q.st) return false;
            while (sqlite3_step(q.st) == SQLITE_ROW) {
                const char* text = reinterpret_cast<const char*>(sqlite3_column_text(q.st, 2));
                if (!text) continue;
                CellAssetNames(text, t, col, root, vmad, sqlite3_column_int64(q.st, 4), &names);
                const bool hasForm = sqlite3_column_type(q.st, 3) != SQLITE_NULL;
                const int64_t formId = sqlite3_column_int64(q.st, 3);
                for (const AssetName& an : names) {
                    const char* kind = AssetKindOf(an.path, root);
                    auto put = [&](const std::string& path, int alt) {
                        ins.Int(1, sqlite3_column_int64(q.st, 0)).Int(2, sqlite3_column_int64(q.st, 1)).Text(3, path).Int(4, pathId);
                        if (hasForm) ins.Int(5, formId);
                        else ins.Null(5);
                        if (ins.Int(6, an.idx).Text(7, kind).Text(8, an.raw).Text(9, AssetBaseName(path)).Int(10, alt).Run()) return true;
                        *error = std::string("asset_refs: ") + c.db.Message();
                        return false;
                    };
                    if (!put(an.path, 0)) return false;
                    if (!strcmp(kind, "sound") && an.path.size() > 4 && an.path.compare(an.path.size() - 4, 4, ".wav") == 0 &&
                        !put(an.path.substr(0, an.path.size() - 4) + ".xwm", 1))
                        return false;
                }
            }
        }
    }
    return true;
}

// The plain tables of the two asset fields a type table can only hold as JSON: one row per file name, searchable with an
// indexed equality and no JSON function. t_stat_mnam(form_id, idx, mnam): the LOD mesh of each level of a STAT (idx = the
// level; an empty level has no row), the child-table layout of t_lens_fnam. t_vmad_scripts(form_id, source, idx, name): the
// script names of every record type's VMAD (source = 't_acti.vmad_scripts' or 't_qust.vmad_fragments': the physical column
// the names are in; idx = the position in it), one table for all types because a script is looked up by its name alone.
// The values are the names as the plugin stores them; the JSON columns stay. Filled after the rows are written (build-db, db
// sync for the decoded plugins, the corpus builder), whatever extras are built.
bool FillAssetNameTables(Db& db, const Schema& schema, bool partial, std::string* error) {
    Stmt mnam{db.Prepare("INSERT INTO t_stat_mnam(form_id, idx, mnam) VALUES(?,?,?)", error)};
    Stmt vmadIns{db.Prepare("INSERT INTO t_vmad_scripts(form_id, source, idx, name) VALUES(?,?,?,?)", error)};
    if (!mnam.st || !vmadIns.st) return false;
    std::vector<AssetName> names;
    for (const auto& t : schema.tables()) {
        if (t.IsHeader()) continue;  // no forms row (and no VMAD, no MNAM)
        for (const auto& col : t.columns) {
            std::string field;
            const char* root = nullptr;
            bool vmad = false;
            if (!AssetColumn(t, col, &field, &root, &vmad, true) || col.kind == "text") continue;
            const bool isMnam = t.rt == "STAT" && t.fs.empty() && field == "MNAM";
            if (!vmad && !isMnam) continue;
            const std::string sql = FieldRowsSql(t, col.name, "t." + Quote(col.name) + " IS NOT NULL", partial, true);
            Stmt q{db.Prepare(sql.c_str(), error)};
            if (!q.st) return false;
            const std::string source = t.PhysicalName() + "." + col.name;
            while (sqlite3_step(q.st) == SQLITE_ROW) {
                const char* text = reinterpret_cast<const char*>(sqlite3_column_text(q.st, 2));
                if (!text || sqlite3_column_type(q.st, 3) == SQLITE_NULL) continue;
                const int64_t formId = sqlite3_column_int64(q.st, 3);
                CellAssetNames(text, t, col, root, vmad, sqlite3_column_int64(q.st, 4), &names);
                for (const AssetName& an : names) {
                    const bool ok = isMnam ? mnam.Int(1, formId).Int(2, an.idx).Text(3, an.raw).Run()
                                           : vmadIns.Int(1, formId).Text(2, source).Int(3, an.idx).Text(4, an.raw).Run();
                    if (!ok) {
                        *error = std::string(isMnam ? "t_stat_mnam: " : "t_vmad_scripts: ") + db.Message();
                        return false;
                    }
                }
            }
        }
    }
    return true;
}

// The data dictionary rows (st_tables, st_columns) of stat_mnam and vmad_scripts, written like the child tables of the schema.
bool WriteAssetNameDictionary(Stmt& insT, Stmt& insC) {
    struct Col {
        const char *name, *sqlType, *kind, *subrecord, *path, *refers, *desc;
    };
    struct Tab {
        const char *name, *record, *subrecord, *description;
        std::vector<Col> cols;
    };
    static const Col kKey = {"form_key", "INTEGER", "key", nullptr, nullptr, "forms.form_key", "the form (owner plugin_no * 16777216 + object ID)"};
    static const Col kPlugin = {"plugin_no", "INTEGER", "key", nullptr, nullptr, "plugins.plugin_no", "the plugin this occurrence is recorded in"};
    static const Tab kTabs[] = {
        {"stat_mnam", "STAT", "MNAM",
         "STAT.MNAM, the LOD mesh of each level of a static, one plain file name per row (the child-table form of the JSON column "
         "stat.mnam, which stays): WHERE mnam = 'meshes\\x\\x_lod0.nif' uses the index, no JSON function and no LIKE. A level with no mesh "
         "has no row.",
         {kKey, kPlugin,
          {"idx", "INTEGER", "key", nullptr, nullptr, nullptr, "the LOD level: 0 is the first level; a level with no mesh has no row"},
          {"mnam", "TEXT", "text", "MNAM", "MNAM[]", nullptr,
           "the mesh of that level, one file name as the plugin stores it (case and slashes as written); indexed, compared without regard to case"}}},
        {"vmad_scripts", nullptr, "VMAD",
         "The Papyrus scripts every record type's VMAD names, one plain script name per row, for all record types in one table "
         "(the child-table form of the JSON columns <type>.vmad_scripts and <type>.vmad_fragments, which stay): "
         "WHERE name = 'defaultActivateSelf' is one indexed lookup. source says which column the name is in: 't_acti.vmad_scripts' "
         "is a script attached to the record, 't_qust.vmad_fragments' a fragment script (a quest, info, scene or perk fragment file, "
         "or the script a fragment calls).",
         {kKey, kPlugin,
          {"source", "TEXT", "text", "VMAD", nullptr, nullptr,
           "the physical column the name is in: t_<type>.vmad_scripts (an attached script) or t_<type>.vmad_fragments (a fragment script); the same names as st_columns"},
          {"idx", "INTEGER", "key", nullptr, nullptr, nullptr, "position in that column's list (the order the plugin gives)"},
          {"name", "TEXT", "text", "VMAD", nullptr, nullptr,
           "the script name as the plugin stores it, without .pex and without a folder; indexed, compared without regard to case: WHERE name = 'x' needs nothing else"}}},
    };
    for (const Tab& t : kTabs) {
        insT.Text(1, t.name).Text(2, "child");
        if (t.record) insT.Text(3, t.record);
        else insT.Null(3);
        insT.Text(4, t.subrecord).Null(5).Text(6, t.description).Text(7, std::string("t_") + t.name);
        if (!insT.Run()) return false;
        int pos = 0;
        for (const Col& c : t.cols) {
            insC.Text(1, t.name).Text(2, c.name).Int(3, pos++).Text(4, c.sqlType).Text(5, c.kind);
            if (c.subrecord) insC.Text(6, c.subrecord);
            else insC.Null(6);
            if (c.path) insC.Text(7, c.path);
            else insC.Null(7);
            if (c.refers) insC.Text(8, c.refers);
            else insC.Null(8);
            insC.Text(9, c.desc).Null(10).Null(11);
            if (!insC.Run()) return false;
        }
    }
    return true;
}

// Extras: built after the core tables (from the database; itm also reads the
// plugins), so they can be skipped at build time and added later with db add.
// Built in this order.
// Index groups whose tables come from the schema: the base object (NAME) of every placed object.
const std::set<std::string> kPlacedTypes = {"ACHR", "REFR", "PARW", "PBAR", "PBEA", "PCON", "PFLA", "PGRE", "PHZD", "PMIS"};

std::string RefBaseIndexes(const Schema& schema, bool drop) {
    std::string sql;
    for (const auto& t : schema.tables()) {
        if (!t.fs.empty() || !kPlacedTypes.count(t.rt)) continue;
        for (const auto& col : t.columns) {
            if (col.path != "NAME" || col.kind != "formid") continue;
            sql += drop ? "DROP INDEX IF EXISTS " + Quote(t.name + "_base") + ";\n"
                        : "CREATE INDEX IF NOT EXISTS " + Quote(t.name + "_base") + " ON " + Quote(t.PhysicalName()) + "(" +
                              Quote(col.name) + ");\n";
        }
    }
    return sql;
}

// Extras: built after the core tables (from the database; itm also reads the
// plugins), so they can be skipped at build time, added later with db add and
// removed with db drop. Built in this order, indexes first so the others can
// use them. An extra is either SQL (sql / dropSql) or code (build / drop).
// Off-by-default indexes are predesigned: build them for the queries that
// need them, drop them when done.
struct Extra {
    const char* name;
    const char* description;
    bool byDefault;
    const char* sql;      // builds it, when build is null
    const char* dropSql;  // removes it, when drop is null
    bool (*build)(ExtraContext& c, std::string* error);
    bool (*drop)(ExtraContext& c, std::string* error);
};
const Extra kExtras[] = {
    {"idx_forms_key", "index forms(form_key, plugin_no): a form's occurrences", true,
     "CREATE INDEX IF NOT EXISTS forms_key ON forms(form_key, plugin_no);", "DROP INDEX IF EXISTS forms_key;"},
    {"idx_forms_plugin", "index forms(plugin_no, type): a plugin's forms", true,
     "CREATE INDEX IF NOT EXISTS forms_plugin ON forms(plugin_no, type);", "DROP INDEX IF EXISTS forms_plugin;"},
    {"idx_forms_type", "index forms(type)", true, "CREATE INDEX IF NOT EXISTS forms_type ON forms(type);",
     "DROP INDEX IF EXISTS forms_type;"},
    // Partial: 86% of forms (placed objects mostly) have no editor ID; edid = ? and edid IN (..) still use it.
    {"idx_forms_edid", "partial index forms(edid) of the forms that have one: look up editor IDs", true,
     "CREATE INDEX IF NOT EXISTS forms_edid ON forms(edid) WHERE edid IS NOT NULL;", "DROP INDEX IF EXISTS forms_edid;"},
    {"idx_forms_parent", "index forms(parent_key): what sits in a CELL / WRLD / DIAL", true,
     "CREATE INDEX IF NOT EXISTS forms_parent ON forms(parent_key) WHERE parent_key IS NOT NULL;",
     "DROP INDEX IF EXISTS forms_parent;"},
    // forms_persistent (plugin_no WHERE flags & 0x400) is gone in schema 19: no reader used it (persistent filters
    // go by type and winner; idx_persistent_type serves the per-type case). The drop SQL still removes it.
    {"idx_forms_flags", "partial index of deleted forms per plugin", true,
     "CREATE INDEX IF NOT EXISTS forms_deleted ON forms(plugin_no) WHERE flags & 0x20;",
     "DROP INDEX IF EXISTS forms_deleted; DROP INDEX IF EXISTS forms_persistent;"},
    {"idx_plugin_masters", "index plugin_masters(master_no): a plugin's dependents", true,
     "CREATE INDEX IF NOT EXISTS plugin_masters_master ON plugin_masters(master_no);",
     "DROP INDEX IF EXISTS plugin_masters_master;"},
    {"idx_leftovers", "index subrecord_overflow and subrecord_raw by occurrence", true,
     "CREATE INDEX IF NOT EXISTS subrecord_overflow_key ON subrecord_overflow(form_key, plugin_no);"
     "CREATE INDEX IF NOT EXISTS subrecord_raw_key ON subrecord_raw(form_key, plugin_no);",
     "DROP INDEX IF EXISTS subrecord_overflow_key; DROP INDEX IF EXISTS subrecord_raw_key;"},
    {"idx_refs_to", "index t_form_refs(ref_key): what references a form", true,
     "CREATE INDEX IF NOT EXISTS form_refs_ref ON t_form_refs(ref_key);", "DROP INDEX IF EXISTS form_refs_ref;"},
    // Predesigned (off by default): xEdit filters that need them (XEDIT_FILTERS.md).
    {"idx_persistent_type", "partial index forms(type) of persistent forms: 'only persistent' filters by type",
     false, "CREATE INDEX IF NOT EXISTS forms_persistent_type ON forms(type, plugin_no) WHERE flags & 0x400;",
     "DROP INDEX IF EXISTS forms_persistent_type;"},
    {"idx_ref_base", "index each placed-object table by its base object (NAME): filter references by base", false,
     nullptr, nullptr,
     [](ExtraContext& c, std::string* e) { return c.db.Exec(RefBaseIndexes(c.schema, false), e); },
     [](ExtraContext& c, std::string* e) { return c.db.Exec(RefBaseIndexes(c.schema, true), e); }},
    {"asset_refs", "every file a form names (models, textures, sounds, scripts), joinable with assets.db paths", true,
     nullptr, "DELETE FROM asset_refs;", BuildAssetRefs},
    {"idx_asset_refs", "index asset_refs(path), (name) and (form_id): which forms use a file, the files of a form", true,
     "CREATE INDEX IF NOT EXISTS asset_refs_path ON asset_refs(path);"
     "CREATE INDEX IF NOT EXISTS asset_refs_name ON asset_refs(name);"
     "CREATE INDEX IF NOT EXISTS asset_refs_form ON asset_refs(form_id);",
     "DROP INDEX IF EXISTS asset_refs_path; DROP INDEX IF EXISTS asset_refs_name; DROP INDEX IF EXISTS asset_refs_form;"},
    {"fts_names", "full-text search over editor IDs and names: fts_names (words), fts_names_tri (substrings)", true,
     nullptr,
     "DELETE FROM form_names; INSERT INTO fts_names(fts_names) VALUES('rebuild');"
     "INSERT INTO fts_names_tri(fts_names_tri) VALUES('rebuild');",
     BuildFtsNames},
    {"eslable", "per plugin: master form count and whether it can be flagged light", true, nullptr,
     "UPDATE plugin_facts SET master_forms = NULL, eslable = NULL, esl_needs_1130 = NULL;", BuildEslable},
    {"deleted", "per plugin: deleted placed objects and deleted navmeshes", true, nullptr,
     "UPDATE plugin_facts SET deleted_refs = NULL, deleted_navm = NULL;", BuildDeleted},
    {"missing_masters", "per plugin: masters that are not in the load order", true, nullptr,
     "UPDATE plugin_facts SET missing_masters = NULL;", BuildMissingMasters},
    {"invalid_refs", "references to forms no plugin defines, with the noise filter", true, nullptr,
     "DELETE FROM invalid_refs; UPDATE plugin_facts SET invalid_refs = NULL, invalid_refs_all = NULL;",
     BuildInvalidRefs},
    {"itm", "ITM records (identical to master); reads every plugin and its masters, so off by default", false,
     nullptr, "DELETE FROM itm_forms; UPDATE plugin_facts SET itm = NULL;", BuildItm},
};

bool IsExtra(const std::string& name) {
    for (const auto& e : kExtras)
        if (name == e.name) return true;
    return false;
}

// Builds the extras asked for, in kExtras order.
bool BuildExtras(ExtraContext& c, const std::set<std::string>& extras, const std::function<void(const char*)>& done,
                 std::string* error) {
    for (const auto& e : kExtras) {
        if (!extras.count(e.name)) continue;
        if (!(e.build ? e.build(c, error) : c.db.Exec(e.sql, error))) return false;
        done(e.name);
    }
    return true;
}

// Lookup tables carried forward from the old database (data/ut_reference.sql).
const char* kReferenceTables[][2] = {
    {"ut_ctda_functions", "Condition (CTDA) functions: index, name and the format of each parameter."},
    {"ut_data_types", "Data types of the old database's field dictionary."},
    {"ut_disp_transforms", "Display transforms (float rounding, radians to degrees, ...)."},
    {"ut_enum_kinds", "Named enumerations; st_columns.enum_kind binds a column to one."},
    {"ut_enum_values", "The values of each enumeration (position = stored code)."},
    {"ut_flag_kinds", "Named flag sets; st_columns.flag_kind binds a column to one. {rt}_head name the record header flags (view record_flags_v); other sets are {rt}_{fs}, enumerations {rt}_{fs}_{field}."},
    {"ut_flag_values", "The bits of each flag set: bit number and label."},
    {"ut_stored_formats", "Stored formats of the old database's field dictionary."},
    {"ut_value_links", "Names found for values no other link names: record type, subrecord, the value's path inside it, and the list. build-db binds a column to it only when nothing else named it."},
    {"ut_field_links", "Which field of which record type (\"*\" = any) uses which enumeration or flag set: the old database's links plus curated ones; build-db binds st_columns by these first."},
};

const char* kCoreTables[][2] = {
    {"plugins", "Every plugin in the load order, plus masters it lacks (load_order NULL) and SkyrimSE.exe (load_order -1, the engine's own forms). load_error: why a plugin could not be read (it then has no rows)."},
    {"plugin_masters", "Each plugin's masters, in order."},
    {"plugin_inputs", "Per plugin of the load order, what skqe db sync compares to see whether it changed: the file's write time (100 ns) and its strings files' sizes and times (localized plugins)."},
    {"forms", "One row per occurrence of a form: the plugin that owns it and every plugin that overrides it. id = 2^40 + plugin_no * 2^24 + the record's index in its plugin: what the physical type and child tables (t_<table>) and t_form_refs refer to."},
    {"strings", "Every localized string of every plugin."},
    {"subrecord_overflow", "Extra occurrences of subrecords the catalog says occur once per record."},
    {"subrecord_raw", "Subrecords with no pattern, or whose bytes did not fit it."},
    {"rb_nodes", "Rebuild data (--with rebuild): every group and record of each plugin in file order, the header words, and residuals the decoded columns can't hold."},
    {"rb_layouts", "Rebuild data: each distinct record type and field signature sequence."},
    {"rb_files", "Rebuild data: bytes after a plugin's last group or record."},
    {"rb_stats", "Rebuild data: per plugin, counts of each kind of residual."},
    {"form_refs", "View: the xref, one row per FormID inside a record (this occurrence of form_key references ref_key). Rows are in t_form_refs (form_id = forms.id, n, ref_key, path_id); index on ref_key: what references a form."},
    {"ref_paths", "The field a form_refs row comes from: record type and path in the subrecord (\"SNAM.Faction\", \"KWDA\")."},
    {"skqe_meta", "Build settings and versions."},
    {"skqe_modules", "What is built: core and the optional modules."},
    {"skqe_version", "One row: built_by / built_at, last_edited_by / last_edited_at (the build or the last skqe db add), ddl_version (= schema_version: the layout) and dml_version (how rows are filled)."},
    {"st_record_types", "View: every record type signature that has tables, one per row (column signature)."},
    {"st_tables", "The data dictionary: tables."},
    {"st_columns", "The data dictionary: columns."},
    {"st_asset_columns", "The data dictionary: every plain column that holds exactly one asset file name (column_name = 'table.column_name' of the physical table, type = texture, mesh, animation, sound, voice, script or other). The names STAT.MNAM and the VMAD script lists hold as JSON are in the plain tables stat_mnam (t_stat_mnam.mnam, type mesh) and vmad_scripts (t_vmad_scripts.name, type script), one file name per row, indexed; the JSON columns are not listed. asset_refs's own columns (path, name, raw) hold names of every kind and are not listed."},
};

// skqe_version: who built the database and who changed it last, and the two
// versions a reader checks: ddl_version (tables, columns, views: the same as
// skqe_meta.schema_version) and dml_version (how rows are filled: decoding,
// binding, derived tables; bumped when the same layout gets different rows).
const char kVersionTable[] = R"SQL(
CREATE TABLE skqe_version(
  built_by       TEXT NOT NULL,     -- "skqe 0.97 build-db"
  built_at       TEXT NOT NULL,
  last_edited_by TEXT NOT NULL,     -- the build, or the last skqe db add
  last_edited_at TEXT NOT NULL,
  ddl_version    INTEGER NOT NULL,
  dml_version    INTEGER NOT NULL
);
CREATE VIEW st_record_types AS
SELECT DISTINCT record_type AS signature FROM st_tables WHERE record_type IS NOT NULL ORDER BY signature;
)SQL";

// st_columns.notes of every uint64 column.
const char kUint64Note[] =
    "uint64 as 20-digit decimal text with leading zeros (SQLite has no unsigned 64-bit integer): ORDER BY, MIN, MAX "
    "and comparisons with a 20-digit text work as numbers, e.g. data = printf('%020d', 0), data > printf('%020d', 1000) "
    "or data > '00000000000000001000'. Never compare it with a bare number (data = 0 matches nothing: text is not a number "
    "in SQLite). ltrim(data, '0') shows it without the zeros (empty for 0). Inside a JSON column a uint64 is plain decimal text.";

// st_columns.notes of every BLOB column.
const char kBlobNote[] = "raw bytes; SELECT hex(col) for hex text";

std::string Quote(const std::string& name) { return "\"" + name + "\""; }

// Whether a name works unquoted as a column (keywords like "order" do not).
bool UsableName(const std::string& name) {
    static sqlite3* mem = [] {
        sqlite3* d = nullptr;
        sqlite3_open(":memory:", &d);
        return d;
    }();
    std::string sql = "SELECT " + name + " FROM (SELECT 1 AS " + Quote(name) + ")";
    sqlite3_stmt* st = nullptr;
    bool ok = sqlite3_prepare_v2(mem, sql.c_str(), -1, &st, nullptr) == SQLITE_OK;
    sqlite3_finalize(st);
    return ok;
}

// The physical table of a type or child table (the natural name is a view): a type table is keyed by forms.id (id), a
// child table by (form_id, idx) WITHOUT ROWID; the TES4 header tables (no forms row) by plugin_no.
std::string TableDdl(const TableDef& t) {
    std::string sql = "CREATE TABLE " + Quote(t.PhysicalName()) + "(\n  ";
    const bool child = !t.fs.empty();
    if (!child) {
        sql += std::string(t.KeyColumn()) + " INTEGER PRIMARY KEY";
    } else {
        sql += std::string(t.KeyColumn()) + " INTEGER NOT NULL,\n  idx INTEGER NOT NULL";
    }
    for (const auto& c : t.columns) sql += ",\n  " + Quote(c.name) + (c.sqlType.empty() ? "" : " " + c.sqlType);
    if (!child) return sql + "\n);\n";
    return sql + ",\n  PRIMARY KEY(" + t.KeyColumn() + ", idx)\n) WITHOUT ROWID;\n";
}

// t_form_refs: one row per FormID inside a record, clustered: primary key (form_id, n), n = the reference's number
// within its copy.
std::string FormRefsDdl() {
    return "CREATE TABLE t_form_refs(\n  form_id INTEGER NOT NULL,\n  n       INTEGER NOT NULL,\n  ref_key INTEGER NOT NULL,\n"
           "  path_id INTEGER NOT NULL REFERENCES ref_paths,\n  PRIMARY KEY(form_id, n)\n) WITHOUT ROWID;\n";
}

// The plain tables of the asset names a type table holds only as JSON: STAT.MNAM (one row per LOD level) and the VMAD script
// names of every record type (FillAssetNameTables). Child-table layout (form_id = forms.id, WITHOUT ROWID, the natural name
// a view), one plain file name per row, indexed; NOCASE because file names and Papyrus script names are case-insensitive, so
// `WHERE name = 'defaultActivateSelf'` finds every spelling through the index.
std::string AssetNameTablesDdl() {
    return "CREATE TABLE t_stat_mnam(\n  form_id INTEGER NOT NULL,\n  idx     INTEGER NOT NULL,\n  mnam    TEXT NOT NULL COLLATE NOCASE,\n"
           "  PRIMARY KEY(form_id, idx)\n) WITHOUT ROWID;\n"
           "CREATE INDEX stat_mnam_mnam ON t_stat_mnam(mnam);\n"
           "CREATE TABLE t_vmad_scripts(\n  form_id INTEGER NOT NULL,\n  source  TEXT NOT NULL,\n  idx     INTEGER NOT NULL,\n"
           "  name    TEXT NOT NULL COLLATE NOCASE,\n  PRIMARY KEY(form_id, source, idx)\n) WITHOUT ROWID;\n"
           "CREATE INDEX vmad_scripts_name ON t_vmad_scripts(name);\n";
}

// Every physical data table: the type and child tables and t_form_refs.
bool CreateDataTables(Db& db, const Schema& schema, std::string* error) {
    if (!db.Exec(FormRefsDdl(), error) || !db.Exec(AssetNameTablesDdl(), error)) return false;
    for (const auto& td : schema.tables())
        if (!db.Exec(TableDdl(td), error)) return false;
    return true;
}

// The columns a compatibility view shows: form_key, plugin_no, [idx,] the data columns (schema 18's order).
std::string ViewColumns(const TableDef& t, bool tes4FormVersion) {
    std::string sql = t.IsHeader() ? "0 AS form_key, t.plugin_no" : "f.form_key, f.plugin_no";
    if (!t.fs.empty()) sql += ", t.idx";
    for (const auto& c : t.columns) sql += ", t." + Quote(c.name);
    if (tes4FormVersion && t.name == "tes4") sql += ", t.form_version";
    return sql;
}

// FROM clause of a view over a physical table, joined to forms by id (the header tables have no forms row).
std::string ViewFrom(const TableDef& t) {
    std::string sql = " FROM " + Quote(t.PhysicalName()) + " t";
    if (!t.IsHeader()) sql += " JOIN forms f ON f.id = t." + std::string(t.KeyColumn());
    return sql;
}

// The compatibility views: every type and child table under its natural name with schema 18's columns, and form_refs.
// `tes4FormVersion`: t_tes4 has its extra column form_version.
std::string CompatViews(const Schema& schema, bool tes4FormVersion) {
    std::string sql;
    for (const auto& t : schema.tables())
        sql += "CREATE VIEW " + Quote(t.name) + " AS SELECT " + ViewColumns(t, tes4FormVersion) + ViewFrom(t) + ";\n";
    sql += "CREATE VIEW form_refs AS SELECT f.form_key, f.plugin_no, r.ref_key, r.path_id "
           "FROM t_form_refs r JOIN forms f ON f.id = r.form_id;\n";
    sql += "CREATE VIEW stat_mnam AS SELECT f.form_key, f.plugin_no, t.idx, t.mnam FROM t_stat_mnam t JOIN forms f ON f.id = t.form_id;\n";
    sql += "CREATE VIEW vmad_scripts AS SELECT f.form_key, f.plugin_no, t.source, t.idx, t.name "
           "FROM t_vmad_scripts t JOIN forms f ON f.id = t.form_id;\n";
    return sql;
}

// Names the columns, so a table that got a column after its pattern columns
// (t_tes4.form_version) still takes rows (db sync).
std::string InsertSql(const TableDef& t) {
    std::string sql = "INSERT INTO " + Quote(t.PhysicalName()) + "(" + t.KeyColumn();
    if (!t.fs.empty()) sql += ", idx";
    for (const auto& c : t.columns) sql += ", " + Quote(c.name);
    sql += ") VALUES(";
    for (size_t i = 0; i < (t.fs.empty() ? 1 : 2) + t.columns.size(); ++i) sql += i ? ",?" : "?";
    return sql + ")";
}

// forms row: positional, in the table's column order.
bool InsertForm(Stmt& st, int64_t id, int64_t key, int plugin, const char* type4, const std::string& edid, uint32_t flags,
                int64_t formVersion /* -1: NULL */, int64_t parent /* -1: NULL */, uint32_t stored, bool winner) {
    st.Int(1, id).Int(2, key).Int(3, plugin).Text(4, std::string(type4, 4));
    if (edid.empty()) st.Null(5);
    else st.Text(5, edid);
    st.Int(6, flags);
    if (formVersion < 0) st.Null(7);
    else st.Int(7, formVersion);
    if (parent < 0) st.Null(8);
    else st.Int(8, parent);
    st.Int(9, stored).Int(10, winner ? 1 : 0);
    return st.Run();
}

// The rows of one plugin in the physical type and child tables and t_form_refs, removed by their id range (the header
// tables by plugin_no). A plugin that failed part-way (build-db).
std::string DeleteDataRows(const Schema& schema, int no) {
    const int64_t lo = FormRowId(no, 0), hi = FormRowId(no, kFormIdSpan - 1);
    std::string sql = "DELETE FROM t_form_refs WHERE form_id BETWEEN " + std::to_string(lo) + " AND " + std::to_string(hi) + ";";
    for (const auto& t : schema.tables()) {
        sql += "DELETE FROM " + Quote(t.PhysicalName()) + " WHERE ";
        sql += t.IsHeader() ? "plugin_no = " + std::to_string(no)
                            : std::string(t.KeyColumn()) + " BETWEEN " + std::to_string(lo) + " AND " + std::to_string(hi);
        sql += ";";
    }
    return sql;
}


// The winner of each form: its occurrence in the plugin loaded last.
const char kWinners[] = R"SQL(
UPDATE forms SET is_winner = 1 WHERE id IN (
  SELECT rid FROM (
    SELECT f.id AS rid,
           ROW_NUMBER() OVER (PARTITION BY f.form_key ORDER BY p.load_order DESC, f.id DESC) AS rn
    FROM forms f JOIN plugins p USING (plugin_no)
    WHERE p.load_order IS NOT NULL)
  WHERE rn = 1);
)SQL";

const char kViews[] = R"SQL(
-- Readable keys: "Skyrim.esm:012EB7" and the in-game (load-order) FormID.
CREATE VIEW forms_v AS
SELECT f.form_key,
       o.name || ':' || printf('%06X', f.form_key & 16777215) AS form,
       printf('%08X', CASE WHEN o.is_light
                           THEN 4261412864 + (o.mod_index << 12) + (f.form_key & 4095)
                           ELSE (o.mod_index << 24) + (f.form_key & 16777215) END) AS load_order_formid,
       r.name AS recorded_in,
       f.type, f.edid, f.flags,
       f.flags & 32 <> 0 AS is_deleted,
       f.plugin_no <> o.plugin_no AND r.load_order >= 0 AS is_override,
       f.is_winner, f.parent_key, f.form_version, f.plugin_no,
       o.plugin_no AS owner_no, f.id
FROM forms f
JOIN plugins o ON o.plugin_no = f.form_key >> 24
JOIN plugins r ON r.plugin_no = f.plugin_no;

CREATE VIEW winning_forms AS SELECT * FROM forms_v WHERE is_winner;

-- The xref, readable: who references what, from which field.
CREATE VIEW form_refs_v AS
SELECT s.name || ':' || printf('%06X', f.form_key & 16777215) AS form,
       c.name AS recorded_in,
       p.type, p.path,
       t.name || ':' || printf('%06X', r.ref_key & 16777215) AS ref,
       f.form_key, f.plugin_no, r.ref_key, r.form_id
FROM t_form_refs r
JOIN forms f ON f.id = r.form_id
JOIN ref_paths p USING (path_id)
JOIN plugins s ON s.plugin_no = f.form_key >> 24
JOIN plugins t ON t.plugin_no = r.ref_key >> 24
JOIN plugins c ON c.plugin_no = f.plugin_no;

-- References made by the winning copy of each form: the load order's result.
CREATE VIEW winning_refs AS
SELECT v.* FROM form_refs_v v
JOIN forms f ON f.id = v.form_id
WHERE f.is_winner;

-- References to forms that exist in no plugin of this database.
CREATE VIEW dangling_refs AS
SELECT v.* FROM form_refs_v v
WHERE NOT EXISTS (SELECT 1 FROM forms f WHERE f.form_key = v.ref_key);

-- Masters a plugin in the load order needs that are not in it.
CREATE VIEW missing_masters AS
SELECT p.plugin_no, p.name AS plugin, x.plugin_no AS master_no, x.name AS master, x.file_exists
FROM plugin_masters m
JOIN plugins p ON p.plugin_no = m.plugin_no
JOIN plugins x ON x.plugin_no = m.master_no
WHERE p.load_order >= 0 AND x.load_order IS NULL;

-- Record header flag names per record type (ut_flag_kinds {rt}_head),
-- and every set flag of every form occurrence by name.
CREATE VIEW record_flags_v AS
SELECT t.record_type, v.bit, v.label
FROM ut_flag_kinds k
JOIN ut_flag_values v ON v.fk_kind = k.id
JOIN st_tables t ON t.kind = 'type' AND lower(t.record_type) = substr(k.kind_name, 1, 4)
WHERE k.kind_name GLOB '????_head';
CREATE VIEW form_flag_names_v AS
SELECT f.form_key, f.plugin_no, f.type, r.bit, r.label, f.id AS form_id
FROM forms f JOIN record_flags_v r ON r.record_type = f.type
WHERE f.flags & (1 << r.bit);

-- The shell extension's columns per plugin, by name. dirty: deleted placed
-- objects or ITM records (NULL until both extras that decide it are built).
CREATE VIEW plugin_facts_v AS
SELECT p.load_order, p.name AS plugin, p.is_light, p.is_master, p.hedr_version, p.num_records,
       f.master_forms, f.eslable, f.esl_needs_1130, f.deleted_refs, f.deleted_navm, f.itm,
       CASE WHEN f.deleted_refs > 0 OR f.itm > 0 THEN 1
            WHEN f.deleted_refs = 0 AND f.itm = 0 THEN 0 END AS dirty,
       f.missing_masters, f.invalid_refs, f.invalid_refs_all
FROM plugin_facts f JOIN plugins p USING (plugin_no);
)SQL";

// Inserts the table rows decode workers produce: type / child / module
// tables, overflow, raw, and xref rows (interning their paths). Shared by
// build-db and db add.
struct RowSink {
    std::vector<Stmt> insTable;
    Stmt insOverflow, insRaw, insRef, insPath, insRbNode, insRbLayout, insRbFile, insRbStat;
    std::unordered_map<std::string, int64_t> rbLayoutIds;  // "TYPE|sigs" -> layout_id
    int64_t nextLayoutId = 1;
    std::unordered_map<std::string, int64_t> pathIds;  // "TYPE PATH" -> path_id
    int64_t nextPathId = 1;
    int64_t rows = 0, refs = 0;
    std::vector<std::vector<Cell>> coed;  // kCoedTable rows, for ResolveCoed

    bool Prepare(Db& db, const Schema& schema, std::string* error) {
        insTable.resize(schema.tables().size());
        for (size_t t = 0; t < schema.tables().size(); ++t) {
            const TableDef& td = schema.tables()[t];
            insTable[t].st = db.Prepare(InsertSql(td).c_str(), error);
            if (!insTable[t].st) return false;
        }
        insOverflow.st = db.Prepare("INSERT INTO subrecord_overflow VALUES(?,?,?,?,?)", error);
        insRaw.st = db.Prepare("INSERT INTO subrecord_raw VALUES(?,?,?,?,?,?,?)", error);
        insRef.st = db.Prepare("INSERT INTO t_form_refs VALUES(?,?,?,?)", error);
        insPath.st = db.Prepare("INSERT INTO ref_paths VALUES(?,?,?)", error);
        insRbNode.st = db.Prepare("INSERT INTO rb_nodes VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)", error);
        insRbLayout.st = db.Prepare("INSERT INTO rb_layouts VALUES(?,?,?)", error);
        insRbFile.st = db.Prepare("INSERT OR REPLACE INTO rb_files VALUES(?,?)", error);
        insRbStat.st = db.Prepare("INSERT INTO rb_stats VALUES(?,?,?,?)", error);
        return insOverflow.st && insRaw.st && insRef.st && insPath.st && insRbNode.st && insRbLayout.st && insRbFile.st &&
               insRbStat.st;
    }

    // Continues the path ids of an existing database (db add).
    bool LoadPaths(Db& db, std::string* error) {
        Stmt q{db.Prepare("SELECT path_id, type, path FROM ref_paths", error)};
        if (!q.st) return false;
        while (sqlite3_step(q.st) == SQLITE_ROW) {
            std::string key = reinterpret_cast<const char*>(sqlite3_column_text(q.st, 1));
            key += ' ';
            key += reinterpret_cast<const char*>(sqlite3_column_text(q.st, 2));
            pathIds[key] = sqlite3_column_int64(q.st, 0);
            nextPathId = std::max<int64_t>(nextPathId, sqlite3_column_int64(q.st, 0) + 1);
        }
        return true;
    }

    // Continues the layout ids of an existing database (db sync).
    bool LoadLayouts(Db& db, std::string* error) {
        Stmt q{db.Prepare("SELECT layout_id, type, sigs FROM rb_layouts", error)};
        if (!q.st) return false;
        while (sqlite3_step(q.st) == SQLITE_ROW) {
            std::string key = reinterpret_cast<const char*>(sqlite3_column_text(q.st, 1));
            key += '|';
            key += reinterpret_cast<const char*>(sqlite3_column_text(q.st, 2));
            rbLayoutIds[key] = sqlite3_column_int64(q.st, 0);
            nextLayoutId = std::max<int64_t>(nextLayoutId, sqlite3_column_int64(q.st, 0) + 1);
        }
        return true;
    }

    std::vector<uint8_t> usedPaths;  // [path_id] = 1: handed out by this sink (db sync keeps those)

    // One t_form_refs row: the copy (forms.id), the reference's number within it, what it references, the field.
    bool InsertRef(int64_t formId, int64_t n, int64_t refKey, int64_t pathId) {
        insRef.Int(1, formId);
        insRef.Int(2, n).Int(3, refKey).Int(4, pathId);
        return insRef.Run();
    }

    int64_t PathId(const std::string& type, const std::string& path) {
        std::string key = type + ' ' + path;
        auto it = pathIds.find(key);
        if (it == pathIds.end()) {
            int64_t id = nextPathId++;
            it = pathIds.emplace(std::move(key), id).first;
            insPath.Int(1, id).Text(2, type).Text(3, path).Run();
        }
        if (static_cast<size_t>(it->second) >= usedPaths.size()) usedPaths.resize(static_cast<size_t>(it->second) + 1);
        usedPaths[static_cast<size_t>(it->second)] = 1;
        return it->second;
    }

    void Write(Db& db, const std::vector<TableRow>& batchRows, std::string* firstError) {
        for (const auto& r : batchRows) {
            if (r.table == kRefsTable) {  // forms.id, n, ref_key, type, path
                if (!InsertRef(r.cells[0].i, r.cells[1].i, r.cells[2].i, PathId(r.cells[3].s, r.cells[4].s)) && firstError->empty())
                    *firstError = db.Message();
                ++refs;
                continue;
            }
            if (r.table == kCoedTable) {
                coed.push_back(r.cells);
                continue;
            }
            if (r.table == kRbNodeTable) {
                std::vector<Cell> cells = r.cells;
                if (cells[3].i == 1) {  // a record: its signature sequence as an id
                    const std::string key = cells[4].s + "|" + cells[9].s;
                    auto it = rbLayoutIds.find(key);
                    if (it == rbLayoutIds.end()) {
                        int64_t id = nextLayoutId++;
                        it = rbLayoutIds.emplace(key, id).first;
                        insRbLayout.Int(1, id).Text(2, cells[4].s).Text(3, cells[9].s).Run();
                    }
                    cells[9] = Cell::Int(it->second);
                }
                if (!BindRun(insRbNode.st, cells) && firstError->empty()) *firstError = db.Message();
                ++rows;
                continue;
            }
            if (r.table == kRbFileTable || r.table == kRbStatTable) {
                if (!BindRun(r.table == kRbFileTable ? insRbFile.st : insRbStat.st, r.cells) && firstError->empty())
                    *firstError = db.Message();
                continue;
            }
            sqlite3_stmt* st = r.table == kOverflowTable ? insOverflow.st
                             : r.table == kRawTable      ? insRaw.st
                                                         : insTable[r.table].st;
            if (!BindRun(st, r.cells) && firstError->empty()) *firstError = db.Message();
            ++rows;
        }
    }
};

// COED +4 (CoedSecondKind): an xref row, path COED.global_variable_or_rank, for each COED whose owner is an NPC_
// in the database. When copies of the owner differ in type, the last in load order (the winner) decides. An owner the
// database doesn't hold leaves +4 a number; 0 and -1 never get here (none). Plugins in `failed` are skipped (their
// rows are gone).
bool ResolveCoed(Db& db, RowSink& sink, const std::vector<int>& failed, std::string* error) {
    if (sink.coed.empty()) return true;
    if (!db.Exec("CREATE TEMP TABLE coed_owner(owner_key INTEGER PRIMARY KEY);", error)) return false;
    {
        Stmt ins{db.Prepare("INSERT OR IGNORE INTO coed_owner VALUES(?)", error)};
        if (!ins.st) return false;
        for (const auto& c : sink.coed) ins.Int(1, c[2].i).Run();
    }
    std::unordered_map<int64_t, std::string> types;
    {
        Stmt q{db.Prepare("SELECT f.form_key, f.type FROM forms f JOIN coed_owner o ON o.owner_key = f.form_key "
                          "LEFT JOIN plugins p ON p.plugin_no = f.plugin_no ORDER BY p.load_order, f.plugin_no", error)};
        if (!q.st) return false;
        while (sqlite3_step(q.st) == SQLITE_ROW)
            types[sqlite3_column_int64(q.st, 0)] = reinterpret_cast<const char*>(sqlite3_column_text(q.st, 1));
    }
    for (const auto& c : sink.coed) {
        if (std::find(failed.begin(), failed.end(), static_cast<int>(c[1].i)) != failed.end()) continue;
        auto it = types.find(c[2].i);
        const uint32_t owner = static_cast<uint32_t>(c[2].i & 0xFFFFFF) | 1;  // non-zero: an owner is there
        const uint32_t second = static_cast<uint32_t>(c[5].i);
        if (CoedSecondKind(owner, it == types.end() ? std::string() : it->second, second) != CoedSecond::Global) continue;
        if (!sink.InsertRef(c[0].i, c[6].i, c[3].i, sink.PathId(c[4].s, kCoedGlobalOrRankPath))) {
            *error = db.Message();
            return false;
        }
        ++sink.refs;
    }
    sink.coed.clear();
    return db.Exec("DROP TABLE coed_owner;", error);
}

// FNV-1a 64 of a text as 16 hex digits: a fingerprint of a build input.
std::string Fingerprint(const std::string& text) {
    uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : text) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    char buf[20];
    snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(h));
    return buf;
}

// skqe_meta.inputs_hash: what decides every row besides the plugins: the
// layout, how rows are filled, the catalog and the reference tables
// (`texts`: their fingerprints, as LoadCatalog and ReadReference append them).
std::string InputsHash(const std::string& texts) {
    return "schema " + std::to_string(kSchemaVersion) + " dml " + std::to_string(kDmlVersion) + " " + texts;
}

// The lookup tables carried forward from the old database (ut_*: CTDA
// functions, enum and flag kinds with their values, data types, stored
// formats, display transforms), ut_reference.sql next to the catalog.
bool ReadReference(const std::wstring& patterns, std::string* text, std::string* error) {
    // Next to an explicitly given catalog first, then where data files are
    // looked for (src/data_files.h).
    if (!patterns.empty()) {
        const std::wstring path = patterns.substr(0, patterns.find_last_of(L"\\/") + 1) + L"ut_reference.sql";
        if (FILE* fp = platform::OpenFile(path, "rb")) {
            char buf[65536];
            for (size_t n; (n = fread(buf, 1, sizeof(buf), fp)) > 0;) text->append(buf, n);
            fclose(fp);
        }
    }
    if (text->empty() && !ReadDataFile(L"ut_reference.sql", text)) {
        *error = "cannot find ut_reference.sql (in SKQE_DATA, next to the exe, or built in)";
        return false;
    }
    return true;
}

bool LoadReference(Db& db, const std::wstring& patterns, std::string* error, std::string* hash = nullptr) {
    std::string text;
    if (!ReadReference(patterns, &text, error)) return false;
    if (hash) *hash += " ut " + Fingerprint(text);
    return db.Exec(text, error);
}

// Binds data-dictionary columns to the lookup tables by name, the old
// database's rule: <table>_<column>, optionally with _flags / _type.
// Record flags ({rt}_head) name forms.flags bits per type.
const char kBindReference[] = R"SQL(
-- 1. The field links (ut_field_links): record type ("*" = any) or the
--    record type's own entry, subrecord and field; also when the field is
--    the whole subrecord, sits in a nested struct, or in a list
--    ("ACEP[].flags", "DATA[0].flags_2").
UPDATE st_columns SET (enum_kind, flag_kind) = (
  SELECT l.enum_kind, l.flag_kind FROM ut_field_links l
  JOIN st_tables t ON t.record_type = l.record_type OR l.record_type = '*'
  WHERE t.table_name = st_columns.table_name AND l.subrecord = st_columns.subrecord
    AND (st_columns.path = l.subrecord || '.' || l.leaf OR st_columns.path = l.subrecord OR st_columns.path = l.leaf
         OR st_columns.path GLOB l.subrecord || '.*.' || l.leaf
         OR st_columns.path GLOB l.subrecord || '[[]*[]].' || l.leaf)
  ORDER BY l.record_type = '*'
  LIMIT 1)
WHERE EXISTS (
  SELECT 1 FROM ut_field_links l
  JOIN st_tables t ON t.record_type = l.record_type OR l.record_type = '*'
  WHERE t.table_name = st_columns.table_name AND l.subrecord = st_columns.subrecord
    AND (st_columns.path = l.subrecord || '.' || l.leaf OR st_columns.path = l.subrecord OR st_columns.path = l.leaf
         OR st_columns.path GLOB l.subrecord || '.*.' || l.leaf
         OR st_columns.path GLOB l.subrecord || '[[]*[]].' || l.leaf));
-- 2. Columns with no link, by the naming rule: {rt}_{fs} (or {rt}_{fs}_{field})
--    for flag sets, {rt}_{fs}_{field} for enumerations; rt and fs are all
--    4 characters of the signature, lower case ("npc__acbs").
UPDATE st_columns SET flag_kind = (
  SELECT k.kind_name FROM ut_flag_kinds k JOIN st_tables t ON t.table_name = st_columns.table_name
  WHERE k.kind_name = lower(t.record_type) || '_' || lower(st_columns.subrecord) || '_' ||
                      substr(st_columns.path, instr(st_columns.path, '.') + 1)
     OR (k.kind_name = lower(t.record_type) || '_' || lower(st_columns.subrecord)  -- the subrecord's flags field
         AND (st_columns.path = st_columns.subrecord OR st_columns.path = st_columns.subrecord || '.flags'))
  ORDER BY length(k.kind_name) DESC LIMIT 1)
WHERE kind IN ('int', 'flags') AND enum_kind IS NULL AND flag_kind IS NULL AND subrecord IS NOT NULL;
UPDATE st_columns SET enum_kind = (
  SELECT k.kind_name FROM ut_enum_kinds k JOIN st_tables t ON t.table_name = st_columns.table_name
  WHERE k.kind_name = lower(t.record_type) || '_' || lower(st_columns.subrecord) || '_' ||
                      substr(st_columns.path, instr(st_columns.path, '.') + 1))
WHERE kind IN ('int', 'text') AND enum_kind IS NULL AND flag_kind IS NULL AND subrecord IS NOT NULL;
-- 3. Names found later (ut_value_links), for columns nothing above named. field is the value's path inside the
--    subrecord ([n] for a list's index; '' when the subrecord is the value).
UPDATE st_columns SET (enum_kind, flag_kind) = (
  SELECT l.enum_kind, l.flag_kind FROM ut_value_links l
  JOIN st_tables t ON t.record_type = l.record_type
  WHERE t.table_name = st_columns.table_name AND l.subrecord = st_columns.subrecord
    AND st_columns.path = l.subrecord || CASE WHEN l.field = '' THEN '' WHEN substr(l.field, 1, 1) = '[' THEN '' ELSE '.' END
                          || replace(l.field, '[n]', '[]')
  LIMIT 1)
WHERE enum_kind IS NULL AND flag_kind IS NULL AND EXISTS (
  SELECT 1 FROM ut_value_links l
  JOIN st_tables t ON t.record_type = l.record_type
  WHERE t.table_name = st_columns.table_name AND l.subrecord = st_columns.subrecord
    AND st_columns.path = l.subrecord || CASE WHEN l.field = '' THEN '' WHEN substr(l.field, 1, 1) = '[' THEN '' ELSE '.' END
                          || replace(l.field, '[n]', '[]'));
-- forms.flags: the record header flags of every type (any__head; each type's own set is {rt}_head)
UPDATE st_columns SET flag_kind = 'any__head'
WHERE table_name = 'forms' AND column_name = 'flags';
)SQL";

bool LoadCatalog(const std::wstring& path, PatternCatalog* catalog, std::string* error, std::string* hash = nullptr) {
    // An explicit path, else where data files are looked for (src/data_files.h).
    std::string text;
    if (path.empty()) {
        if (!ReadDataFile(L"patterns.json", &text)) {
            *error = "patterns: cannot find patterns.json (in SKQE_DATA, next to the exe, or built in)";
            return false;
        }
    } else {
        if (FILE* fp = platform::OpenFile(path, "rb")) {
            char buf[65536];
            for (size_t n; (n = fread(buf, 1, sizeof(buf), fp)) > 0;) text.append(buf, n);
            fclose(fp);
        }
    }
    std::string perr;
    if (hash) *hash += "catalog " + Fingerprint(text);
    if (text.empty() || !catalog->Load(text, &perr)) {
        *error = "patterns: " + (perr.empty() ? "cannot read " + Utf8(path) : perr);
        return false;
    }
    return true;
}


// ---- Build steps shared by build-db and db sync ----

// Phase 1: the load order and every plugin's header. `all` holds the plugins
// of the load order (masters first) numbered 0.. in that order, then masters
// the load order lacks (and their own masters), then the engine's pseudo
// plugin when Skyrim.esm is loaded (`engineNo`, else -1). False when the load
// order is empty.
bool ResolvePlugins(const BuildOptions& opt, const std::wstring& data, const Logger& say, std::vector<PluginInfo>* allOut,
                    std::unordered_map<std::string, int>* noByNameOut, size_t* loadedOut, int* engineNoOut,
                    std::string* error) {
    // With a virtual Data (MO2), its plugin list replaces the Data folder's,
    // and each plugin is read from its own file.
    std::vector<std::string> presentNames;
    std::unordered_map<std::string, std::wstring> presentPath;  // lower name -> file
    for (const auto& p : opt.present) {
        presentNames.push_back(p.first);
        presentPath[Lower(p.first)] = p.second;
    }
    std::vector<std::string> order = ResolveLoadOrder(opt, data, error, opt.present.empty() ? nullptr : &presentNames);
    if (order.empty()) {
        if (error->empty()) *error = "the load order is empty";
        return false;
    }
    std::vector<PluginInfo>& all = *allOut;
    std::unordered_map<std::string, int>& noByName = *noByNameOut;
    all.clear();
    noByName.clear();
    auto addPlugin = [&](const std::string& name, bool inLoadOrder) {
        PluginInfo p;
        p.no = static_cast<int>(all.size());
        p.name = name;
        p.inLoadOrder = inLoadOrder;
        auto it = presentPath.find(Lower(name));
        p.path = it != presentPath.end() ? it->second : data + Widen(name);
        ReadHeader(&p);
        noByName[Lower(name)] = p.no;
        all.push_back(std::move(p));
    };
    for (const auto& n : order) {
        if (noByName.count(Lower(n))) continue;
        addPlugin(n, true);
        // A plugin whose header does not read stays in the load order and is
        // reported (plugins.load_error) when its decode fails.
        if (!all.back().exists)
            say("warning: %s is listed but not in the %s", n.c_str(), opt.present.empty() ? "Data folder" : "virtual Data (disabled or missing mod?)");
    }
    // The game loads masters (ESM flag) before everything else.
    std::stable_partition(all.begin(), all.end(), [](const PluginInfo& p) { return p.master; });
    int full = 0, light = 0;
    for (size_t i = 0; i < all.size(); ++i) {
        all[i].no = static_cast<int>(i);
        all[i].loadOrder = static_cast<int>(i);
        all[i].modIndex = all[i].light ? light++ : full++;
        all[i].stringsStamp = StringsStamp(all[i], opt.language);
        noByName[Lower(all[i].name)] = all[i].no;
    }
    // Past the game's limits the DB is still useful; only in-game FormIDs
    // (forms_v.load_order_formid) stop meaning anything for the extra plugins.
    if (full > 254 || light > 4096)
        say("warning: more plugins than the game loads (%d full, max 254; %d light, max 4096)", full, light);
    const size_t loaded = all.size();
    // Masters the load order lacks still get a number, and so do their own masters (a master on disk but not active
    // can have masters of its own that are not active either; plugin_masters names them all).
    for (size_t i = 0; i < all.size(); ++i) {
        // A copy: adding a plugin may move `all`, and with it the master list being read.
        const std::vector<std::string> masters = all[i].masters;
        std::string lacking;
        for (const auto& m : masters) {
            if (noByName.count(Lower(m)) && all[static_cast<size_t>(noByName[Lower(m)])].inLoadOrder) continue;
            lacking += (lacking.empty() ? "" : ", ") + m;
            if (!noByName.count(Lower(m))) addPlugin(m, false);
        }
        if (!lacking.empty() && i < loaded) say("warning: %s: master(s) not in the load order: %s", all[i].name.c_str(), lacking.c_str());
    }
    say("load order: %zu plugins (%d full, %d light), %zu missing masters", loaded, full, light, all.size() - loaded);
    // The engine's own forms: a pseudo plugin loaded before Skyrim.esm, so a
    // plugin that does define one of them wins.
    int engineNo = -1;
    auto skyrim = noByName.find("skyrim.esm");
    if (skyrim != noByName.end() && all[skyrim->second].inLoadOrder) {
        PluginInfo e;
        e.no = engineNo = static_cast<int>(all.size());
        e.name = kEngineName;
        e.inLoadOrder = true;
        e.loadOrder = -1;
        e.master = true;
        e.description = "forms defined by the game engine";
        noByName[Lower(e.name)] = e.no;
        all.push_back(std::move(e));
    }
    *loadedOut = loaded;
    *engineNoOut = engineNo;
    return true;
}

// plugins, plugin_masters and plugin_inputs rows of `plugins` (crc32,
// form_count and load_error are set after decoding).
bool InsertPluginRows(Db& db, const std::vector<const PluginInfo*>& plugins,
                      const std::unordered_map<std::string, int>& noByName, const Logger& say, std::string* error) {
    Stmt insPlugin{db.Prepare("INSERT INTO plugins VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,NULL,NULL,NULL)", error)};
    Stmt insMaster{db.Prepare("INSERT INTO plugin_masters VALUES(?,?,?)", error)};
    Stmt insInputs{db.Prepare("INSERT INTO plugin_inputs VALUES(?,?,?)", error)};
    if (!insPlugin.st || !insMaster.st || !insInputs.st) return false;
    for (const PluginInfo* pp : plugins) {
        const PluginInfo& p = *pp;
        insPlugin.Int(1, p.no).Text(2, p.name);
        if (p.inLoadOrder) insPlugin.Int(3, p.loadOrder);
        else insPlugin.Null(3);
        if (p.modIndex >= 0) insPlugin.Int(4, p.modIndex);
        else insPlugin.Null(4);
        insPlugin.Int(5, p.light).Int(6, p.master).Int(7, p.localized);
        if (p.exists) {
            insPlugin.Int(8, p.flags).Real(9, p.hedrVersion).Int(10, p.numRecords).Int(11, p.nextObjectId)
                .Text(12, p.author);
        } else {
            for (int c = 8; c <= 12; ++c) insPlugin.Null(c);
        }
        if (p.exists || !p.description.empty()) insPlugin.Text(13, p.description);
        else insPlugin.Null(13);
        insPlugin.Int(14, p.exists);
        if (p.path.empty()) insPlugin.Null(15);
        else insPlugin.Text(15, Utf8(p.path));
        if (p.exists) insPlugin.Int(16, p.size).Int(17, p.mtime);
        else insPlugin.Null(16).Null(17);
        if (!insPlugin.Run()) {
            *error = db.Message();
            return false;
        }
        for (size_t k = 0; k < p.masters.size(); ++k) {
            auto m = noByName.find(Lower(p.masters[k]));
            if (m == noByName.end()) {  // every master gets a number; report rather than end the build
                say("warning: %s: master %s has no number", p.name.c_str(), p.masters[k].c_str());
                continue;
            }
            insMaster.Int(1, p.no).Int(2, static_cast<int64_t>(k)).Int(3, m->second).Run();
        }
        // What db sync compares to see whether the plugin changed.
        if (p.inLoadOrder && p.exists && !p.path.empty()) {
            insInputs.Int(1, p.no).Int(2, p.fileTime);
            if (p.stringsStamp.empty()) insInputs.Null(3);
            else insInputs.Text(3, p.stringsStamp);
            if (!insInputs.Run()) {
                *error = db.Message();
                return false;
            }
        }
    }
    return true;
}

// What DecodeAndWrite did.
struct DecodeRun {
    int64_t forms = 0, strings = 0;
    size_t done = 0;
    int threads = 0;
    std::vector<int> failed;  // plugin_no of plugins that could not be read (load_error is set)
    std::vector<int> decoded; // plugin_no of plugins written whole (crc32, form_count set)
};

// Phase 2: decode workers (biggest plugin first) -> this thread writes forms,
// strings and the sink's rows. `byNo[no]` is plugin no (masters' light flags
// decide their dependents' keys). A plugin that cannot be read is recorded in
// run->failed with its load_error; its rows may be partly written (the caller
// removes them). False only when the database itself fails.
bool DecodeAndWrite(Db& db, RowSink& sink, const std::vector<PluginInfo>& byNo,
                    const std::unordered_map<std::string, int>& noByName, std::vector<int> work,
                    const std::string& language, const PatternCatalog& catalog, const Schema& schema,
                    const std::set<std::string>& modules, bool rebuild, int threadsOpt, const Logger& say,
                    DecodeRun* run, std::string* error, const WinnerSet* winners = nullptr) {
    Stmt insForm{db.Prepare("INSERT INTO forms VALUES(?,?,?,?,?,?,?,?,?,?)", error)};
    Stmt insString{db.Prepare("INSERT OR REPLACE INTO strings VALUES(?,?,?,?)", error)};
    Stmt setFacts{db.Prepare("UPDATE plugins SET crc32=?, form_count=?, load_error=NULL WHERE plugin_no=?", error)};
    Stmt setError{db.Prepare("UPDATE plugins SET load_error=? WHERE plugin_no=?", error)};
    if (!insForm.st || !insString.st || !setFacts.st || !setError.st) return false;
    if (work.empty()) return true;
    std::sort(work.begin(), work.end(), [&](int a, int b) { return byNo[a].size > byNo[b].size; });
    int threads = threadsOpt > 0 ? threadsOpt : std::max(1, static_cast<int>(std::thread::hardware_concurrency()) - 1);
    threads = std::min<int>(threads, static_cast<int>(work.size()));
    run->threads = threads;
    BatchQueue queue;
    queue.SetProducers(threads);
    std::atomic<size_t> nextWork{0};
    std::vector<std::thread> pool;
    for (int t = 0; t < threads; ++t) {
        pool.emplace_back([&] {
            platform::LowerThreadPriority();
            for (size_t w; (w = nextWork++) < work.size();) {
                // A plugin that cannot be read is reported and skipped;
                // it never takes the build (or the process) down.
                std::string failure;
                try {
                    DecodePlugin(byNo[work[w]], byNo, noByName, language, catalog, schema, modules, true, rebuild, &queue, winners);
                } catch (const std::exception& e) {
                    failure = e.what();
                } catch (...) {
                    failure = "unexpected error";
                }
                if (!failure.empty()) {
                    Batch fail;
                    fail.pluginNo = byNo[work[w]].no;
                    fail.last = true;
                    fail.error = "failed while decoding: " + failure;
                    queue.Push(std::move(fail));
                }
            }
            queue.ProducerDone();
        });
    }
    say("decoding %zu plugins with %d threads", work.size(), threads);
    static const char* kKinds[3] = {"strings", "dlstrings", "ilstrings"};
    std::string firstError;
    Batch b;
    while (queue.Pop(&b)) {
        for (const auto& f : b.forms)
            if (!InsertForm(insForm, f.id, f.key, b.pluginNo, f.type, f.edid, f.flags, f.formVersion, f.parent, f.storedId, f.winner) &&
                firstError.empty())
                firstError = db.Message();
        for (const auto& s : b.strings)
            insString.Int(1, b.pluginNo).Text(2, kKinds[s.kind]).Int(3, s.id).Text(4, s.text).Run();
        sink.Write(db, b.rows, &firstError);
        run->forms += static_cast<int64_t>(b.forms.size());
        run->strings += static_cast<int64_t>(b.strings.size());
        if (b.last) {
            ++run->done;
            if (!b.error.empty()) {
                run->failed.push_back(b.pluginNo);
                setError.Text(1, b.error).Int(2, b.pluginNo).Run();
                say("warning: %s skipped: %s", byNo[b.pluginNo].name.c_str(), b.error.c_str());
            } else {
                run->decoded.push_back(b.pluginNo);
                setFacts.Int(1, b.crc).Int(2, b.formCount).Int(3, b.pluginNo).Run();
            }
        }
    }
    for (auto& t : pool) t.join();
    if (!firstError.empty()) {  // the database itself failed
        *error = firstError;
        return false;
    }
    return true;
}

// ---- The early database (build-db --early) ----
//
// What search and the record list need, written in seconds before the full
// build starts: plugins, plugin_masters, forms (winners included), form_names
// and its substring index (fts_names_tri). The schema is the full one; every
// other table is empty and skqe_meta.build_state = 'early' tells readers so.
// Its forms and form_names rows equal the full build's (the unit tests check
// it); the full build then replaces the file.

struct EarlyBatch {
    int no = 0;
    std::vector<FormRow> forms;
    std::vector<char> winner;                            // per form row
    std::vector<std::pair<int64_t, std::string>> names;  // form_key -> FULL
};

void SetBuildState(const std::wstring& db, const char* state) {
    sqlite3* h = nullptr;
    if (skqe::SqliteOpen16(db, &h) == SQLITE_OK) {
        sqlite3_busy_timeout(h, 10000);
        const std::string sql = std::string("UPDATE skqe_meta SET value='") + state + "' WHERE key='build_state'";
        sqlite3_exec(h, sql.c_str(), nullptr, nullptr, nullptr);
    }
    sqlite3_close(h);
}

// Stored FormID -> key, as DecodePlugin computes it.
struct EarlyKeys {
    std::vector<int64_t> base;
    std::vector<uint32_t> mask;
    size_t self = 0;
    int64_t Of(uint32_t stored) const {
        const size_t i = std::min<size_t>(stored >> 24, self);
        return base[i] + (stored & mask[i]);
    }
};
bool EarlyKeysFor(const std::vector<PluginInfo>& all, const std::unordered_map<std::string, int>& noByName,
                  const PluginInfo& info, const Plugin& plugin, EarlyKeys* k) {
    for (const auto& m : plugin.masters()) {
        auto found = noByName.find(Lower(m));
        if (found == noByName.end()) return false;  // the full build reports it
        k->base.push_back(found->second * kKeyShift);
        k->mask.push_back(all[found->second].light ? 0xFFF : 0xFFFFFF);
    }
    k->base.push_back(info.no * kKeyShift);
    k->mask.push_back(info.light ? 0xFFF : 0xFFFFFF);
    k->self = k->base.size() - 1;
    return true;
}

// Pass A: every record header -> the winner of each key (highest load order, then the later record of the same
// plugin; the engine's forms lowest). Opens every plugin once (headers only).
WinnerSet ComputeWinners(const BuildOptions& opt, const std::vector<PluginInfo>& all,
                         const std::unordered_map<std::string, int>& noByName, size_t loaded, int engineNo,
                         const PatternCatalog& catalog) {
    int threads = opt.threads > 0 ? opt.threads : std::max(1, static_cast<int>(std::thread::hardware_concurrency()) - 1);
    threads = std::max(1, std::min<int>(threads, static_cast<int>(loaded)));
    struct Copy {
        int64_t key;
        int64_t rank;  // (load order + 1) << 32 | record index; the engine's forms rank lowest
        int no;
        uint32_t index;
    };
    std::vector<std::vector<Copy>> perThread(threads);
    {
        std::atomic<size_t> next{0};
        std::vector<std::thread> pool;
        for (int t = 0; t < threads; ++t) {
            pool.emplace_back([&, t] {
                for (size_t i; (i = next++) < loaded;) {
                    const PluginInfo& info = all[i];
                    try {
                        std::string err;
                        auto plugin = Plugin::Open(info.path, catalog, &err, opt.language);
                        EarlyKeys k;
                        if (!plugin || !EarlyKeysFor(all, noByName, info, *plugin, &k)) continue;
                        const auto& recs = plugin->records();
                        if (static_cast<int64_t>(recs.size()) > kFormIdSpan) continue;  // the full build reports it
                        for (size_t r = 1; r < recs.size(); ++r)
                            perThread[t].push_back({k.Of(recs[r].formId),
                                                    ((static_cast<int64_t>(info.loadOrder) + 1) << 32) | static_cast<int64_t>(r),
                                                    info.no, static_cast<uint32_t>(r)});
                    } catch (...) {
                    }
                }
            });
        }
        for (auto& th : pool) th.join();
    }
    std::vector<Copy> copies;
    {
        size_t n = 0;
        for (const auto& v : perThread) n += v.size();
        copies.reserve(n + 64);
        for (auto& v : perThread) {
            copies.insert(copies.end(), v.begin(), v.end());
            std::vector<Copy>().swap(v);
        }
    }
    if (engineNo >= 0) {
        const int64_t base = noByName.at("skyrim.esm") * kKeyShift;
        uint32_t i = 0;
        for (const auto& e : kEngineForms) copies.push_back({base + e.objectId, i, engineNo, i}), ++i;
    }
    std::sort(copies.begin(), copies.end(),
              [](const Copy& a, const Copy& b) { return a.key != b.key ? a.key < b.key : a.rank < b.rank; });
    WinnerSet ws;
    ws.copies = copies.size();
    for (size_t i = 0; i < copies.size(); ++i)
        if (i + 1 == copies.size() || copies[i + 1].key != copies[i].key)
            ws.winners.push_back({copies[i].key, copies[i].no, copies[i].index});
    return ws;
}

bool BuildEarly(const BuildOptions& opt, const std::wstring& data, const std::vector<PluginInfo>& all,
                const std::unordered_map<std::string, int>& noByName, size_t loaded, int engineNo,
                const PatternCatalog& catalog, const Schema& schema, const WinnerSet& winners, const Logger& say,
                std::string* error) {
    const std::wstring tmp = opt.out + L".early";
    if (bool shared = false; !platform::RemoveFile(tmp, &shared) && shared) {
        *error = Utf8(tmp) + " is in use";
        return false;
    }
    int threads = opt.threads > 0 ? opt.threads : std::max(1, static_cast<int>(std::thread::hardware_concurrency()) - 1);
    threads = std::max(1, std::min<int>(threads, static_cast<int>(loaded)));
    auto isWinner = [&](int64_t key, int no, uint32_t index) { return winners.IsWinner(key, no, index); };
    auto keysFor = [&](const PluginInfo& info, const Plugin& plugin, EarlyKeys* k) {
        return EarlyKeysFor(all, noByName, info, plugin, k);
    };
    using Keys = EarlyKeys;
    // Record types whose type table has a FULL column: their names go to form_names.
    std::set<std::string> fullTypes;
    for (const auto& t : schema.tables()) {
        if (!t.fs.empty()) continue;
        for (const auto& c : t.columns)
            if (c.path == "FULL") fullTypes.insert(t.rt);
    }

    Db db;
    if (!db.Open(tmp, error)) return false;
    sqlite3_busy_timeout(db.raw(), kBuildBusyMs);  // a reader peeking at the file must not fail the build (see BuildDb)
    if (!db.Exec("PRAGMA page_size=8192; PRAGMA journal_mode=OFF; PRAGMA synchronous=OFF;"
                 "PRAGMA locking_mode=EXCLUSIVE; PRAGMA temp_store=MEMORY; PRAGMA cache_size=-262144; PRAGMA threads=8;",
                 error) ||
        !db.Exec(kSchema, error) || !db.Exec("BEGIN", error))
        return false;
    if (!CreateDataTables(db, schema, error)) return false;
    {
        std::vector<const PluginInfo*> rows;
        for (const auto& p : all) rows.push_back(&p);
        if (!InsertPluginRows(db, rows, noByName, say, error)) return false;
    }
    if (!db.Exec("CREATE TEMP TABLE full_names(form_key INTEGER, plugin_no INTEGER, name TEXT, "
                 "PRIMARY KEY(form_key, plugin_no)) WITHOUT ROWID;",
                 error))
        return false;
    {
        Stmt insForm{db.Prepare("INSERT INTO forms VALUES(?,?,?,?,?,?,?,?,?,?)", error)};
        Stmt insName{db.Prepare("INSERT OR IGNORE INTO temp.full_names VALUES(?,?,?)", error)};
        if (!insForm.st || !insName.st) return false;
        if (engineNo >= 0) {
            const int64_t base = noByName.at("skyrim.esm") * kKeyShift;
            uint32_t i = 0;
            for (const auto& e : kEngineForms) {
                if (!InsertForm(insForm, FormRowId(engineNo, i + 1), base + e.objectId, engineNo, e.type, e.edid, 0, -1, -1,
                                e.objectId, isWinner(base + e.objectId, engineNo, i))) {
                    *error = db.Message();
                    return false;
                }
                ++i;
            }
        }

        // Pass B: rows (headers, EDID, FULL) from the workers, written here.
        BoundedQueue<EarlyBatch> queue;
        queue.SetProducers(threads);
        std::atomic<size_t> next{0};
        std::vector<std::thread> pool;
        for (int t = 0; t < threads; ++t) {
            pool.emplace_back([&] {
                platform::LowerThreadPriority();
                std::vector<uint8_t> scratch;
                const Plugin::SigFilter onlyFull = [](const std::string& fs) { return fs == "FULL"; };
                for (size_t i; (i = next++) < loaded;) {
                    const PluginInfo& info = all[i];
                    EarlyBatch b;
                    b.no = info.no;
                    try {
                        std::string err;
                        auto plugin = Plugin::Open(info.path, catalog, &err, opt.language);
                        Keys k;
                        if (plugin && keysFor(info, *plugin, &k) && static_cast<int64_t>(plugin->records().size()) <= kFormIdSpan) {
                            const auto& recs = plugin->records();
                            for (size_t r = 1; r < recs.size(); ++r) {
                                const Record& rec = recs[r];
                                FormRow row;
                                row.id = FormRowId(info.no, static_cast<int64_t>(r));
                                row.key = k.Of(rec.formId);
                                row.storedId = rec.formId;
                                row.flags = rec.flags;
                                row.formVersion = rec.formVersion;
                                memcpy(row.type, rec.type.data(), 4);
                                row.parent = rec.parent ? k.Of(rec.parent) : -1;
                                const uint8_t* body;
                                size_t size;
                                if (plugin->Body(rec, &scratch, &body, &size) && size >= 6 && memcmp(body, "EDID", 4) == 0) {
                                    const size_t n = std::min<size_t>(U16(body + 4), size - 6);
                                    row.edid = TextToUtf8(body + 6, strnlen(reinterpret_cast<const char*>(body + 6), n));
                                }
                                if (fullTypes.count(rec.type)) {
                                    for (const auto& f : plugin->Fields(rec, nullptr, &onlyFull)) {
                                        if (f.sig != "FULL" || !f.value.IsString()) continue;
                                        const std::string& name = f.value.AsString();
                                        if (name.rfind("[LSTRING:", 0) != 0) b.names.push_back({row.key, name});
                                        break;
                                    }
                                }
                                b.winner.push_back(isWinner(row.key, info.no, static_cast<uint32_t>(r)) ? 1 : 0);
                                b.forms.push_back(std::move(row));
                                if (b.forms.size() >= kBatchRows) {
                                    EarlyBatch nb;
                                    nb.no = info.no;
                                    std::swap(nb, b);
                                    queue.Push(std::move(nb));
                                }
                            }
                        }
                    } catch (...) {
                        // An unreadable plugin is left out here; the full build reports it.
                    }
                    queue.Push(std::move(b));
                }
                queue.ProducerDone();
            });
        }
        std::string firstError;
        int64_t forms = 0;
        EarlyBatch b;
        while (queue.Pop(&b)) {
            for (size_t i = 0; i < b.forms.size(); ++i) {
                const FormRow& f = b.forms[i];
                if (!InsertForm(insForm, f.id, f.key, b.no, f.type, f.edid, f.flags, f.formVersion, f.parent, f.storedId,
                                b.winner[i] != 0) &&
                    firstError.empty())
                    firstError = db.Message();
            }
            for (const auto& n : b.names) insName.Int(1, n.first).Int(2, b.no).Text(3, n.second).Run();
            forms += static_cast<int64_t>(b.forms.size());
        }
        for (auto& th : pool) th.join();
        if (!firstError.empty()) {
            *error = firstError;
            return false;
        }
        say("early: %lld forms written", static_cast<long long>(forms));
    }
    // The same form_names rows as BuildFtsNames; only the substring index (the word index is the full build's).
    const char* steps[][2] = {
        {"forms_key", "CREATE INDEX forms_key ON forms(form_key, plugin_no);"},
        {"form_names", "INSERT INTO form_names(form_key, plugin_no, edid, name) "
                       "SELECT f.form_key, f.plugin_no, f.edid, n.name FROM forms f "
                       "LEFT JOIN temp.full_names n ON n.form_key = f.form_key AND n.plugin_no = f.plugin_no "
                       "WHERE f.edid IS NOT NULL OR n.name IS NOT NULL ORDER BY f.form_key, f.plugin_no, f.id;"
                       "DROP TABLE temp.full_names;"},
        {"form_names_key", "CREATE INDEX form_names_key ON form_names(form_key, plugin_no);"},
        // Only the forms that have one (about 1 in 7): an equality lookup still uses it. The full build has the
        // full index and forms_type; the early database leaves them out (a type filter scans).
        {"forms_edid", "CREATE INDEX forms_edid ON forms(edid) WHERE edid IS NOT NULL;"},
    };
    for (const auto& st : steps) {
        if (!db.Exec(st[1], error)) return false;
        say("early: %s", st[0]);
    }
    if (!db.Exec("INSERT INTO fts_names_tri(fts_names_tri) VALUES('rebuild');", error)) return false;
    say("early: name search");
    if (!db.Exec(kViews, error) || !db.Exec(CompatViews(schema, false), error)) return false;
    {
        Stmt meta{db.Prepare("INSERT INTO skqe_meta VALUES(?,?)", error)};
        if (!meta.st) return false;
        auto putMeta = [&](const char* k, const std::string& v) { meta.Text(1, k).Text(2, v).Run(); };
        putMeta("schema_version", std::to_string(kSchemaVersion));
        putMeta("built_by", "skqe build-db");
        putMeta("built_at", NowIso());
        putMeta("build_stamp", opt.stamp);
        putMeta("data_dir", Utf8(data));
        putMeta("load_order_source", !opt.plugins.empty()       ? "--plugins"
                                     : !opt.loadOrderFile.empty() ? Utf8(opt.loadOrderFile)
                                                                  : "every plugin in data_dir");
        putMeta("language", opt.language);
        putMeta("key_scheme", "form_key = owner plugin_no * 16777216 + object id (12-bit when the owner is light)");
        putMeta("id_scheme", "forms.id = 2^40 + plugin_no * 2^24 + the record's index in its plugin");
        putMeta("child_tables", "without_rowid");
        putMeta("build_state", "early");
    }
    if (!db.Exec("COMMIT", error)) return false;
    db.Close();
    if (!platform::MoveReplacing(tmp, opt.out)) {
        *error = "cannot write " + Utf8(opt.out) + " (open in another program?)";
        return false;
    }
    say("early database ready: %s (search works now; the full build continues)", Utf8(opt.out).c_str());
    return true;
}

}  // namespace

// Views (the core views, the compatibility views over the t_<name> tables, winning_<table>, conditions_v), the data
// dictionary (st_tables, st_columns) and its reference bindings, once the rows are in. `coreViews`: kViews for a load
// order (build-db), the corpus views for a corpus; `winningViews`: whether to make the winning_<table> views.
static bool WriteViewsAndDictionary(Db& db, const Schema& schema, const PatternCatalog& catalog, bool tes4FormVersion,
                                    const std::string& coreViews, bool winningViews, std::string* error) {
    std::string sql = coreViews + CompatViews(schema, tes4FormVersion);
    for (const auto& t : schema.tables()) {
        if (!winningViews || !t.fs.empty()) continue;
        sql += "CREATE VIEW " + Quote("winning_" + t.name) + " AS SELECT " + ViewColumns(t, tes4FormVersion) + " FROM " +
               Quote(t.PhysicalName()) + " t JOIN forms f ON f.id = t." + std::string(t.KeyColumn()) + " WHERE f.is_winner;\n";
    }
    // Every condition of every record type in one view, with the
    // function's name (ut_ctda_functions).
    std::string conditions;
    for (const auto& t : schema.tables()) {
        if (t.fs != "CTDA") continue;
        std::set<std::string> have;
        for (const auto& c : t.columns) have.insert(c.name);
        auto col = [&](const char* name) { return have.count(name) ? Quote(name) : std::string("NULL"); };
        conditions += std::string(conditions.empty() ? "" : "UNION ALL ") + "SELECT f.form_key, f.plugin_no, '" +
                      t.rt + "' AS type, c.idx, " + col("type_flags") + " AS type_flags, " + col("func_idx") +
                      " AS func_idx, " + col("comp_value") + " AS comp_value, " + col("param1") + " AS param1, " +
                      col("param2") + " AS param2, " + col("run_on") + " AS run_on, " + col("reference") +
                      " AS reference, c.form_id FROM " + Quote(t.PhysicalName()) + " c JOIN forms f ON f.id = c.form_id\n";
    }
    if (!conditions.empty())
        sql += "CREATE VIEW conditions_v AS SELECT x.form_key, x.plugin_no, x.type, x.idx, x.type_flags, x.func_idx, "
               "x.comp_value, x.param1, x.param2, x.run_on, x.reference, u.name AS function, u.param1_fmt, u.param2_fmt, "
               "x.form_id FROM (\n" +
               conditions + ") x LEFT JOIN ut_ctda_functions u ON u.func_index = x.func_idx;\n";
    if (!db.Exec(sql, error)) return false;

    // The data dictionary.
    Stmt insT{db.Prepare("INSERT INTO st_tables VALUES(?,?,?,?,?,?,?)", error)};
    Stmt insC{db.Prepare("INSERT INTO st_columns VALUES(?,?,?,?,?,?,?,?,?,?,NULL,NULL,?)", error)};
    if (!insT.st || !insC.st) return false;
    for (const auto& ct : kCoreTables)
        insT.Text(1, ct[0]).Text(2, "core").Null(3).Null(4).Null(5).Text(6, ct[1]).Text(7, std::string(ct[0]) == "form_refs" ? "t_form_refs" : ct[0]).Run();
    for (const auto& et : kExtraTables)
        insT.Text(1, et[0]).Text(2, "extra").Null(3).Null(4).Text(5, et[1]).Text(6, et[2]).Text(7, et[0]).Run();
    for (const auto& rt : kReferenceTables)
        insT.Text(1, rt[0]).Text(2, "reference").Null(3).Null(4).Null(5).Text(6, rt[1]).Text(7, rt[0]).Run();
    if (!db.Exec("INSERT INTO st_columns SELECT m.table_name, p.name, p.cid, p.type, NULL, NULL, NULL, NULL, NULL, NULL, "
                 "NULL, NULL, NULL "
                 "FROM st_tables m, pragma_table_info(m.table_name) p;"
                 "UPDATE st_columns SET notes = '" + std::string(kBlobNote) + "' "
                 "WHERE table_name = 'subrecord_raw' AND column_name = 'bytes';"
                 "UPDATE st_columns SET description = CASE column_name "
                 "WHEN 'form_key' THEN 'the form (owner plugin_no * 16777216 + object ID)' "
                 "WHEN 'plugin_no' THEN 'the plugin this occurrence is recorded in' "
                 "WHEN 'path' THEN 'the plain normalized path: lower case, backslashes, from Data (meshes\\..., textures\\..., sound\\..., scripts\\<name>.pex); joins assets paths.path' "
                 "WHEN 'path_id' THEN 'the field this name comes from (ref_paths: record type and subrecord)' "
                 "WHEN 'form_id' THEN 'forms.id of the occurrence; NULL for the plugin header' "
                 "WHEN 'idx' THEN 'position inside the field: the list row, the VMAD script, the LOD level of STAT.MNAM; 0 for a single value' "
                 "WHEN 'kind' THEN 'nif | texture | animation | sound | script | other (by the extension)' "
                 "WHEN 'raw' THEN 'the name as the plugin stores it' "
                 "WHEN 'name' THEN 'the file name alone, lower case: WHERE name = ''sword.nif'' (indexed, no LIKE)' "
                 "WHEN 'alt' THEN '0 = the name the plugin gives; 1 = the .xwm the game plays when a sound field names a .wav that is not there' END, "
                 "refers_to = CASE column_name WHEN 'form_id' THEN 'forms.id' WHEN 'path_id' THEN 'ref_paths.path_id' "
                 "WHEN 'plugin_no' THEN 'plugins.plugin_no' END "
                 "WHERE table_name = 'asset_refs';"
                 "UPDATE st_columns SET description = CASE column_name "
                 "WHEN 'id' THEN 'row number' "
                 "WHEN 'column_name' THEN 'table.column_name of the physical table (t_armo.model): a plain column that holds one asset file name' "
                 "WHEN 'type' THEN 'what the file is: texture | mesh | animation | sound | voice | script | other (other also for columns of mixed kinds); voice is allowed but no plain column holds one' END "
                 "WHERE table_name = 'st_asset_columns'",
                 error) ||
        !FillAssetColumns(db, schema, error))
        return false;
    if (!WriteAssetNameDictionary(insT, insC)) {
        *error = db.Message();
        return false;
    }
    for (const auto& t : schema.tables()) {
        insT.Text(1, t.name).Text(2, t.fs.empty() ? "type" : "child").Text(3, t.rt);
        if (t.fs.empty()) insT.Null(4);
        else insT.Text(4, t.fs);
        if (t.module.empty()) insT.Null(5);
        else insT.Text(5, t.module);
        insT.Text(6, t.description).Text(7, t.PhysicalName()).Run();
        int pos = 0;
        auto key = [&](const char* name, const char* refers, const char* desc) {
            insC.Text(1, t.name).Text(2, name).Int(3, pos++).Text(4, "INTEGER").Text(5, "key").Null(6).Null(7);
            if (refers) insC.Text(8, refers);
            else insC.Null(8);
            insC.Text(9, desc).Null(10).Null(11).Run();
        };
        key("form_key", "forms.form_key", "the form (owner plugin_no * 16777216 + object ID)");
        key("plugin_no", "plugins.plugin_no", "the plugin this occurrence is recorded in");
        if (!t.fs.empty()) key("idx", nullptr, "position within the record");
        for (const auto& c : t.columns) {
            std::string fs = c.path.substr(0, c.path.find_first_of(".["));
            std::string display = catalog.Display(t.rt, fs);
            insC.Text(1, t.name).Text(2, c.name).Int(3, pos++);
            if (c.sqlType.empty()) insC.Null(4);
            else insC.Text(4, c.sqlType);
            insC.Text(5, c.kind).Text(6, fs).Text(7, c.path);
            if (c.kind == "formid") insC.Text(8, "forms.form_key");
            else insC.Null(8);
            if (display.empty()) insC.Null(9);
            else insC.Text(9, display);
            if (c.kind == "bytes") insC.Text(10, kBlobNote);
            else if (c.kind == "uint64") insC.Text(10, kUint64Note);
            else insC.Null(10);
            if (c.disp.empty()) insC.Null(11);
            else insC.Text(11, c.disp);
            insC.Run();
        }
        if (tes4FormVersion && t.name == "tes4") {
            insC.Text(1, t.name).Text(2, "form_version").Int(3, pos++).Text(4, "INTEGER").Text(5, "int").Text(6, "Record Header")
                .Text(7, "Record Header.form_version").Null(8)
                .Text(9, "the plugin's form version, from its TES4 record header: 44 = saved by an SE tool, 43 = LE")
                .Null(10)
                .Null(11)
                .Run();
        }
    }

    if (!db.Exec(kBindReference, error)) return false;
    return true;
}

int BuildDb(const BuildOptions& opt, std::string* error) {
    // Before anything is written: the database and its temp files never replace a file that is not a database.
    if (std::string why; !MayBuildDatabase(opt.out, {L".early", L".building"},
                                           {opt.loadOrderFile, opt.patterns, SettingsFile()}, &why)) {
        *error = why + "; nothing was written";
        return 1;
    }
    const Logger say(opt.quiet, opt.phaseLog);
    const std::wstring data = WithSlash(opt.data);

    // The pattern catalog decodes the fields; the schema is generated from it.
    PatternCatalog catalog;
    std::string inputsHash;  // the catalog and reference tables: db sync refuses a database built from others
    if (!LoadCatalog(opt.patterns, &catalog, error, &inputsHash)) return 2;
    Schema schema;
    schema.Build(catalog, UsableName);
    std::set<std::string> modules;  // optional modules built too (--with)
    std::set<std::string> extras;   // extras built (default ones unless --skip)
    for (const auto& e : kExtras)
        if (e.byDefault) extras.insert(e.name);
    bool rebuild = false;
    for (const auto& m : opt.modules) {
        if (m == "rebuild") {  // needs every module: a rebuild writes every field
            rebuild = true;
            for (const auto& km : Schema::Modules()) modules.insert(km.first);
            continue;
        }
        bool known = IsExtra(m);
        for (const auto& km : Schema::Modules()) known = known || km.first == m;
        if (!known) {
            *error = "unknown module '" + m + "' (skqe build-db --help lists them)";
            return 2;
        }
        (IsExtra(m) ? extras : modules).insert(m);
    }
    for (const auto& s : opt.skip) {
        if (!IsExtra(s)) {
            *error = "--skip: '" + s + "' is not an extra (skqe build-db --help lists them)";
            return 2;
        }
        extras.erase(s);
    }

    // Phase 1: load order and headers.
    std::vector<PluginInfo> all;
    std::unordered_map<std::string, int> noByName;
    size_t loaded = 0;
    int engineNo = -1;
    if (!ResolvePlugins(opt, data, say, &all, &noByName, &loaded, &engineNo, error)) return 1;

    // The early database first: search works in seconds; the full build replaces it.
    // Until then a failed build leaves it marked 'failed' rather than looking usable.
    struct EarlyGuard {
        const std::wstring* out = nullptr;
        ~EarlyGuard() {
            if (out) SetBuildState(*out, "failed");
        }
    } earlyGuard;
    // The winner of every form, in memory: the early database and the full build write is_winner from it.
    const WinnerSet winners = ComputeWinners(opt, all, noByName, loaded, engineNo, catalog);
    say("winners of %zu forms (in memory)", winners.winners.size());
    bool earlyBuilt = false;
    if (opt.early || opt.earlyOnly) {
        if (!BuildEarly(opt, data, all, noByName, loaded, engineNo, catalog, schema, winners, say, error)) return 1;
        if (opt.earlyOnly) return 0;
        earlyGuard.out = &opt.out;
        earlyBuilt = true;
        if (opt.afterEarlyForTest) opt.afterEarlyForTest(opt.out);  // test hook, see BuildOptions
    }

    // The database, written beside the target and moved over it at the end.
    std::wstring tmp = opt.out + L".building";
    if (bool shared = false; !platform::RemoveFile(tmp, &shared) && shared) {
        *error = Utf8(tmp) + " is in use: another build-db is writing this database";
        return 1;
    }
    {
        Db db;
        if (!db.Open(tmp, error)) return 1;
        // Until its first write takes the exclusive lock (locking_mode=EXCLUSIVE keeps it from then on), another
        // program reading the new file (a status check, a tool polling X.db.building) can hold a shared lock for an
        // instant; without a wait the schema write failed with "database is locked" and the whole build with it.
        sqlite3_busy_timeout(db.raw(), kBuildBusyMs);
        if (!db.Exec("PRAGMA page_size=8192; PRAGMA journal_mode=OFF; PRAGMA synchronous=OFF;"
                     "PRAGMA locking_mode=EXCLUSIVE; PRAGMA temp_store=MEMORY; PRAGMA cache_size=-262144; PRAGMA threads=8;",
                     error) ||
            !db.Exec(kSchema, error) || !db.Exec("BEGIN", error) || !LoadReference(db, opt.patterns, error, &inputsHash))
            return 1;
        if (!CreateDataTables(db, schema, error)) return 1;
        RowSink sink;
        if (!sink.Prepare(db, schema, error)) return 1;

        Stmt insForm{db.Prepare("INSERT INTO forms VALUES(?,?,?,?,?,?,?,?,?,?)", error)};
        Stmt setFacts{db.Prepare("UPDATE plugins SET crc32=?, form_count=? WHERE plugin_no=?", error)};
        if (!insForm.st || !setFacts.st) return 1;
        {
            std::vector<const PluginInfo*> rows;
            for (const auto& p : all) rows.push_back(&p);
            if (!InsertPluginRows(db, rows, noByName, say, error)) return 1;
        }

        if (engineNo >= 0) {
            const int64_t base = noByName.at("skyrim.esm") * kKeyShift;
            uint32_t engineIndex = 0;
            for (const auto& e : kEngineForms) {
                if (!InsertForm(insForm, FormRowId(engineNo, engineIndex + 1), base + e.objectId, engineNo, e.type, e.edid, 0, -1, -1,
                                e.objectId, winners.IsWinner(base + e.objectId, engineNo, engineIndex))) {
                    *error = db.Message();
                    return 1;
                }
                ++engineIndex;
            }
            setFacts.Null(1).Int(2, static_cast<int64_t>(std::size(kEngineForms))).Int(3, engineNo).Run();
            // Their type table rows: the EDID, and PlayerRef's link to the
            // Player NPC_ (Skyrim.esm 000007), also as an xref row.
            int64_t engineOrdinal = 0;
            for (const auto& e : kEngineForms) {
                ++engineOrdinal;
                int tt = schema.TypeTable(e.type);
                if (tt < 0) continue;
                const TableDef& t = schema.tables()[tt];
                std::vector<Cell> cells(1 + t.columns.size());
                cells[0] = Cell::Int(FormRowId(engineNo, engineOrdinal));
                for (size_t c = 0; c < t.columns.size(); ++c) {
                    if (t.columns[c].name == "edid") cells[1 + c] = Cell::Text(e.edid);
                    if (t.columns[c].name == "plyr" && std::string(e.type) == "PLYR") cells[1 + c] = Cell::Int(base + 7);
                }
                if (!BindRun(sink.insTable[tt].st, cells)) {
                    *error = db.Message();
                    return 1;
                }
                if (std::string(e.type) == "PLYR" && !sink.InsertRef(FormRowId(engineNo, engineOrdinal), 0, base + 7, sink.PathId("PLYR", "PLYR"))) {
                    *error = db.Message();
                    return 1;
                }
                if (std::string(e.type) == "PLYR") ++sink.refs;
            }
        }

        // Phase 2: decode workers (biggest plugin first) -> this thread writes.
        std::vector<int> work;
        for (size_t i = 0; i < loaded; ++i) work.push_back(static_cast<int>(i));
        DecodeRun run;
        if (!DecodeAndWrite(db, sink, all, noByName, work, opt.language, catalog, schema, modules, rebuild, opt.threads,
                            say, &run, error, &winners))
            return 1;
        const std::vector<int>& failed = run.failed;
        const int64_t forms = run.forms, strings = run.strings;
        const size_t done = run.done;
        // A plugin that failed part-way may have rows already: remove them, so
        // the database holds each plugin completely or not at all.
        for (int no : failed) {
            std::string del = "DELETE FROM forms WHERE plugin_no=" + std::to_string(no) + ";" +
                              "DELETE FROM strings WHERE plugin_no=" + std::to_string(no) + ";" +
                              DeleteDataRows(schema, no) +
                              "DELETE FROM subrecord_overflow WHERE plugin_no=" + std::to_string(no) + ";" +
                              "DELETE FROM subrecord_raw WHERE plugin_no=" + std::to_string(no) + ";" +
                              "DELETE FROM rb_nodes WHERE plugin_no=" + std::to_string(no) + ";" +
                              "DELETE FROM rb_files WHERE plugin_no=" + std::to_string(no) + ";" +
                              "DELETE FROM rb_stats WHERE plugin_no=" + std::to_string(no) + ";";
            if (!db.Exec(del, error)) return 1;
        }
        if (!ResolveCoed(db, sink, failed, error)) return 1;
        say("wrote %lld forms, %lld field rows, %lld references, %lld strings from %zu plugins",
            static_cast<long long>(forms), static_cast<long long>(sink.rows), static_cast<long long>(sink.refs),
            static_cast<long long>(strings), done);

        // is_winner was written with the rows. The SQL computation stays for what the in-memory set can't vouch
        // for: a plugin that failed (its rows were removed, so the next copy wins), or a row count that differs
        // from the headers' (a plugin the header pass could not read).
        const int64_t engineRows = engineNo >= 0 ? static_cast<int64_t>(std::size(kEngineForms)) : 0;
        int64_t flagged = -1;
        {
            Stmt q{db.Prepare("SELECT count(*) FROM forms WHERE is_winner", error)};
            if (!q.st) return 1;
            if (sqlite3_step(q.st) == SQLITE_ROW) flagged = sqlite3_column_int64(q.st, 0);
        }
        if (!failed.empty() || static_cast<size_t>(forms + engineRows) != winners.copies ||
            flagged != static_cast<int64_t>(winners.winners.size())) {
            if (!db.Exec("UPDATE forms SET is_winner = 0 WHERE is_winner;", error) || !db.Exec(kWinners, error)) return 1;
            say("winners (SQL)");
        } else {
            say("winners");
        }
        if (rebuild) {
            if (!db.Exec("CREATE INDEX rb_nodes_order ON rb_nodes(plugin_no, seq);", error)) return 1;
            say("rebuild data");
        }
        if (!FillAssetNameTables(db, schema, false, error)) return 1;
        say("asset names (stat_mnam, vmad_scripts)");
        ExtraContext ctx{db, schema, catalog, opt.threads};
        if (earlyBuilt && failed.empty() && static_cast<size_t>(forms + engineRows) == winners.copies)
            ctx.earlyDb = Utf8(opt.out);
        if (!BuildExtras(ctx, extras, [&](const char* name) { say("%s", name); }, error)) return 1;
        // The TES4 record header's form version: not a subrecord, so no pattern
        // column has it. Added after the pattern columns, so their positions stay.
        const bool tes4FormVersion = schema.TypeTable("TES4") >= 0;
        if (tes4FormVersion) {
            if (!db.Exec("ALTER TABLE t_tes4 ADD COLUMN form_version INTEGER", error)) return 1;
            Stmt up{db.Prepare("UPDATE t_tes4 SET form_version = ? WHERE plugin_no = ?", error)};
            if (!up.st) return 1;
            for (const auto& p : all)
                if (p.hasFormVersion) up.Int(1, p.formVersion).Int(2, p.no).Run();
        }
        if (!WriteViewsAndDictionary(db, schema, catalog, tes4FormVersion, kViews, true, error)) return 1;

        Stmt meta{db.Prepare("INSERT INTO skqe_meta VALUES(?,?)", error)};
        auto putMeta = [&](const char* k, const std::string& v) { meta.Text(1, k).Text(2, v).Run(); };
        putMeta("schema_version", std::to_string(kSchemaVersion));
        putMeta("built_by", "skqe build-db");
        putMeta("built_at", NowIso());
        putMeta("build_stamp", opt.stamp);
        putMeta("sqlite_version", sqlite3_libversion());
        putMeta("data_dir", Utf8(data));
        putMeta("data_source", opt.dataSource.empty() ? "the Data folder" : opt.dataSource);
        putMeta("load_order_source", !opt.plugins.empty()       ? "--plugins"
                                     : !opt.loadOrderFile.empty() ? Utf8(opt.loadOrderFile)
                                                                  : "every plugin in data_dir");
        // What db sync needs to resolve the same plugins again: an explicit list, an MO2 virtual Data.
        if (!opt.plugins.empty()) putMeta("plugins_list", JoinList(opt.plugins));
        if (!opt.mo2Instance.empty()) {
            putMeta("mo2_instance", Utf8(FullPathOf(opt.mo2Instance)));
            putMeta("mo2_profile", Utf8(opt.mo2Profile));
        }
        putMeta("language", opt.language);
        putMeta("inputs_hash", InputsHash(inputsHash));
        putMeta("key_scheme", "form_key = owner plugin_no * 16777216 + object id (12-bit when the owner is light)");
        putMeta("id_scheme", "forms.id = 2^40 + plugin_no * 2^24 + the record's index in its plugin");
        putMeta("child_tables", "without_rowid");
        std::string skipped;
        for (const auto& m : Schema::Modules())
            if (!modules.count(m.first)) skipped += (skipped.empty() ? "" : ",") + m.first;
        for (const auto& e : kExtras)
            if (!extras.count(e.name)) skipped += (skipped.empty() ? "" : ",") + std::string(e.name);
        putMeta("modules_not_built", skipped);
        putMeta("plugins_failed", std::to_string(failed.size()));
        {
            if (!db.Exec(kVersionTable, error)) return 1;
            const std::string by = std::string("skqe ") + SKQE_VERSION + " build-db", at = NowIso();
            Stmt v{db.Prepare("INSERT INTO skqe_version VALUES(?,?,?,?,?,?)", error)};
            v.Text(1, by).Text(2, at).Text(3, by).Text(4, at).Int(5, kSchemaVersion).Int(6, kDmlVersion).Run();
        }
        Stmt mod{db.Prepare("INSERT INTO skqe_modules VALUES(?, ?, NULL)", error)};
        mod.Text(1, "core").Text(2, NowIso()).Run();
        for (const auto& m : modules) mod.Text(1, m).Text(2, NowIso()).Run();
        for (const auto& e : extras) mod.Text(1, e).Text(2, NowIso()).Run();
        if (rebuild) mod.Text(1, "rebuild").Text(2, NowIso()).Run();
        if (!db.Exec("COMMIT; ANALYZE main;", error)) return 1;  // main only: never touch the attached early file
        if (ctx.earlyAttached) {
            // Not fatal: the database is committed, and closing the connection below detaches the early file anyway.
            std::string detachError;
            if (!db.Exec("DETACH DATABASE early;", &detachError)) say("warning: cannot detach the early database yet: %s", detachError.c_str());
        }
        say("committed");
    }
    if (earlyGuard.out) {
        // Readers of the early database see 'superseded', close it and reopen: wait for them.
        SetBuildState(opt.out, "superseded");
        bool moved = false;
        for (int i = 0; i < 600 && !(moved = platform::MoveReplacing(tmp, opt.out)); ++i) platform::SleepMs(200);
        if (!moved) {
            *error = "cannot replace the early database " + Utf8(opt.out) + " (still open in another program after 2 minutes); " +
                     "the full database is " + Utf8(tmp);
            return 1;
        }
        earlyGuard.out = nullptr;
    } else if (!platform::MoveReplacing(tmp, opt.out)) {
        *error = "cannot replace " + Utf8(opt.out) + " (open in another program?)";
        return 1;
    }
    say("done: %s", Utf8(opt.out).c_str());
    return 0;
}

std::vector<std::pair<std::string, std::string>> AvailableModules() { return Schema::Modules(); }

void BuildSchemaForRebuild(const PatternCatalog& catalog, Schema* schema) { schema->Build(catalog, UsableName); }

bool ReadPluginsTxt(const std::wstring& path, std::vector<std::string>* active, std::string* error) {
    std::vector<std::string> lines;
    if (!ReadLines(path, &lines)) {
        *error = "cannot read " + Utf8(path);
        return false;
    }
    active->clear();
    for (const auto& l : lines)
        if (!l.empty() && l[0] == '*') active->push_back(l.substr(1));  // '*' = active (the SSE format); a line without it is not
    return true;
}

std::vector<std::string> LoadOrder(const BuildOptions& opt, const std::vector<std::pair<std::string, std::wstring>>* present,
                                   std::string* error, std::vector<std::string>* missing) {
    const std::wstring data = WithSlash(opt.data);
    std::vector<std::string> names;
    std::unordered_map<std::string, std::wstring> pathOf;  // lower name -> file
    if (present) {
        for (const auto& p : *present) {
            names.push_back(p.first);
            pathOf[Lower(p.first)] = p.second;
        }
    }
    std::vector<std::string> order = ResolveLoadOrder(opt, data, error, present ? &names : nullptr, missing);
    // As build-db: masters (ESM flag, from the header) load first.
    std::vector<PluginInfo> all;
    std::set<std::string> seen;
    for (const auto& n : order) {
        if (!seen.insert(Lower(n)).second) continue;
        PluginInfo p;
        p.name = n;
        auto it = pathOf.find(Lower(n));
        p.path = it != pathOf.end() ? it->second : data + Widen(n);
        ReadHeader(&p);
        all.push_back(std::move(p));
    }
    std::stable_partition(all.begin(), all.end(), [](const PluginInfo& p) { return p.master; });
    order.clear();
    for (const auto& p : all) order.push_back(p.name);
    return order;
}

// skqe db drop: removes extras (an index, a fact table's rows) so they can be
// rebuilt later with db add; skqe_modules and modules_not_built follow.
// db add / db drop: a database they may change. An early (or superseded) database belongs to the build still writing
// it, a failed one is not complete, and a schema-19 database written while 19 had layout variants (child tables as
// rowid tables, a three-column t_form_refs) lacks what their SQL needs. Same wording as db sync's.
bool CheckEditable(Db& db, const std::wstring& path, std::string* error) {
    auto meta = [&](const char* key) {
        std::string v, e;
        Stmt q{db.Prepare("SELECT value FROM skqe_meta WHERE key=?", &e)};
        if (!q.st) return v;
        q.Text(1, key);
        if (sqlite3_step(q.st) == SQLITE_ROW && sqlite3_column_text(q.st, 0)) v = reinterpret_cast<const char*>(sqlite3_column_text(q.st, 0));
        return v;
    };
    const std::string state = meta("build_state");
    if (state == "early" || state == "superseded") {
        *error = Utf8(path) + " is still being built (an early database); change it when that build-db finishes";
        return false;
    }
    if (state == "failed") {
        *error = Utf8(path) + ": its build did not finish: rebuild it with build-db";
        return false;
    }
    const std::string layout = meta("child_tables");
    if (layout != "without_rowid") {  // (schema 19 once had layout variants; the version was checked by the caller)
        *error = "the database has a table layout this skqe does not write (child_tables = " + (layout.empty() ? std::string("?") : layout) +
                 "): rebuild it with build-db";
        return false;
    }
    return true;
}

int DropExtras(const AddOptions& opt, std::string* error) {
    Db db;
    if (!platform::Exists(opt.db)) {
        *error = "no database at " + Utf8(opt.db);
        return 1;
    }
    if (!db.Open(opt.db, error)) return 1;
    {
        Stmt q{db.Prepare("SELECT value FROM skqe_meta WHERE key='schema_version'", error)};
        if (!q.st) {
            *error = "the database has no skqe_meta table, so an older version built it: rebuild it with build-db";
            return 1;
        }
        std::string version = sqlite3_step(q.st) == SQLITE_ROW && sqlite3_column_text(q.st, 0)
                                  ? reinterpret_cast<const char*>(sqlite3_column_text(q.st, 0))
                                  : "";
        if (version != std::to_string(kSchemaVersion)) {
            *error = "the database has schema version " + (version.empty() ? std::string("?") : version) +
                     ", this skqe writes " + std::to_string(kSchemaVersion) + ": rebuild it with build-db";
            return 1;
        }
    }
    if (!CheckEditable(db, opt.db, error)) return 1;
    PatternCatalog catalog;
    if (!LoadCatalog(opt.patterns, &catalog, error)) return 2;
    Schema schema;
    schema.Build(catalog, UsableName);
    std::vector<const Extra*> drop;
    for (const auto& m : opt.modules) {
        const Extra* found = nullptr;
        for (const auto& e : kExtras)
            if (m == e.name) found = &e;
        if (!found) {
            *error = "'" + m + "' is not an extra (only extras can be dropped; skqe db --help lists them)";
            return 2;
        }
        Stmt q{db.Prepare("SELECT 1 FROM skqe_modules WHERE name=?", error)};
        if (!q.st) return 1;
        q.Text(1, m);
        if (sqlite3_step(q.st) != SQLITE_ROW) {
            *error = m + " is not built";
            return 1;
        }
        drop.push_back(found);
    }
    if (drop.empty()) {
        *error = "no extra given";
        return 2;
    }
    if (!db.Exec("BEGIN", error)) return 1;
    ExtraContext ctx{db, schema, catalog, opt.threads};
    Stmt del{db.Prepare("DELETE FROM skqe_modules WHERE name=?", error)};
    if (!del.st) return 1;
    for (const Extra* e : drop) {
        if (!(e->drop ? e->drop(ctx, error) : db.Exec(e->dropSql, error))) {
            std::string ignored;
            db.Exec("ROLLBACK", &ignored);
            return 1;
        }
        del.Text(1, e->name).Run();
        if (!opt.quiet) fprintf(stderr, "dropped %s\n", e->name);
    }
    std::string notBuilt;
    {
        Stmt q{db.Prepare("SELECT name FROM skqe_modules", error)};
        if (!q.st) return 1;
        std::set<std::string> built;
        while (sqlite3_step(q.st) == SQLITE_ROW) built.insert(reinterpret_cast<const char*>(sqlite3_column_text(q.st, 0)));
        for (const auto& m : Schema::Modules())
            if (!built.count(m.first)) notBuilt += (notBuilt.empty() ? "" : ",") + m.first;
        for (const auto& e : kExtras)
            if (!built.count(e.name)) notBuilt += (notBuilt.empty() ? "" : ",") + std::string(e.name);
    }
    Stmt meta{db.Prepare("UPDATE skqe_meta SET value=? WHERE key='modules_not_built'", error)};
    if (!meta.st) return 1;
    meta.Text(1, notBuilt).Run();
    return db.Exec("COMMIT", error) ? 0 : 1;
}

int AddModules(const AddOptions& opt, std::string* error) {
    using Clock = std::chrono::steady_clock;
    auto t0 = Clock::now();
    auto say = [&](const char* fmt, ...) {
        if (opt.quiet) return;
        double s = std::chrono::duration<double>(Clock::now() - t0).count();
        fprintf(stderr, "[%6.2fs] ", s);
        va_list ap;
        va_start(ap, fmt);
        vfprintf(stderr, fmt, ap);
        va_end(ap);
        fputc('\n', stderr);
    };

    if (!platform::Exists(opt.db)) {
        *error = "no database at " + Utf8(opt.db);
        return 1;
    }
    Db db;
    if (!db.Open(opt.db, error)) return 1;
    auto metaValue = [&](const char* key) {
        std::string v;
        std::string e;
        Stmt q{db.Prepare("SELECT value FROM skqe_meta WHERE key=?", &e)};
        if (!q.st) return v;
        q.Text(1, key);
        if (sqlite3_step(q.st) == SQLITE_ROW && sqlite3_column_text(q.st, 0))
            v = reinterpret_cast<const char*>(sqlite3_column_text(q.st, 0));
        return v;
    };
    std::string version = metaValue("schema_version");
    if (version != std::to_string(kSchemaVersion)) {
        *error = "the database has schema version " + (version.empty() ? std::string("?") : version) +
                 ", this skqe writes " + std::to_string(kSchemaVersion) + ": rebuild it with build-db";
        return 1;
    }
    if (!CheckEditable(db, opt.db, error)) return 1;

    PatternCatalog catalog;
    if (!LoadCatalog(opt.patterns, &catalog, error)) return 2;
    Schema schema;
    schema.Build(catalog, UsableName);

    // The modules (and extras) asked for: known, and not built yet.
    std::set<std::string> modules, extras;
    for (const auto& m : opt.modules) {
        bool known = IsExtra(m);
        for (const auto& km : Schema::Modules()) known = known || km.first == m;
        if (!known) {
            *error = "unknown module '" + m + "' (skqe db add --help lists them)";
            return 2;
        }
        Stmt q{db.Prepare("SELECT 1 FROM skqe_modules WHERE name=?", error)};
        if (!q.st) return 1;
        q.Text(1, m);
        if (sqlite3_step(q.st) == SQLITE_ROW) {
            *error = m + " is already built";
            return 1;
        }
        (IsExtra(m) ? extras : modules).insert(m);
    }
    if (modules.empty() && extras.empty()) {
        *error = "no module given";
        return 2;
    }

    // Modules re-read their subrecords from the plugins; extras need only
    // the database.
    if (!modules.empty()) {
        // The plugins as the build recorded them; any that changed since refuse
        // the add (their core rows would no longer match the new module rows).
        std::vector<PluginInfo> all;
        std::unordered_map<std::string, int> noByName;
        std::vector<int> work;
        std::vector<std::string> changed;
        {
            Stmt q{db.Prepare("SELECT plugin_no, name, load_order, is_light, file_exists, path, size, mtime, load_error "
                              "FROM plugins ORDER BY plugin_no",
                              error)};
            if (!q.st) return 1;
            while (sqlite3_step(q.st) == SQLITE_ROW) {
                PluginInfo p;
                p.no = sqlite3_column_int(q.st, 0);
                p.name = reinterpret_cast<const char*>(sqlite3_column_text(q.st, 1));
                p.inLoadOrder = sqlite3_column_type(q.st, 2) != SQLITE_NULL && sqlite3_column_int(q.st, 2) >= 0;
                p.light = sqlite3_column_int(q.st, 3) != 0;
                p.exists = sqlite3_column_int(q.st, 4) != 0;
                if (sqlite3_column_text(q.st, 5)) p.path = Widen(reinterpret_cast<const char*>(sqlite3_column_text(q.st, 5)));
                p.size = sqlite3_column_int64(q.st, 6);
                p.mtime = sqlite3_column_int64(q.st, 7);
                bool failed = sqlite3_column_type(q.st, 8) != SQLITE_NULL;
                // `all` is indexed by plugin_no; db sync keeps numbers, so there can be gaps.
                if (p.no < static_cast<int>(all.size()) || p.no > (1 << 20)) {
                    *error = "the plugins table has an unexpected plugin_no " + std::to_string(p.no);
                    return 1;
                }
                all.resize(static_cast<size_t>(p.no));
                noByName[Lower(p.name)] = p.no;
                if (p.inLoadOrder && p.exists && !failed) {
                    PluginInfo now = p;
                    ReadHeader(&now);
                    if (now.size != p.size || now.mtime != p.mtime) changed.push_back(p.name);
                    work.push_back(p.no);
                }
                all.push_back(std::move(p));
            }
        }
        if (!changed.empty()) {
            *error = std::to_string(changed.size()) + " plugin(s) changed since the build (first: " + changed[0] +
                     "); rebuild the database";
            return 1;
        }
        std::sort(work.begin(), work.end(), [&](int a, int b) { return all[a].size > all[b].size; });
        const std::string language = metaValue("language").empty() ? "english" : metaValue("language");

        // One transaction: a failure leaves the database as it was.
        if (!db.Exec("PRAGMA cache_size=-262144; PRAGMA temp_store=MEMORY; BEGIN", error)) return 1;
        RowSink sink;
        if (!sink.Prepare(db, schema, error) || !sink.LoadPaths(db, error)) return 1;

        int threads = opt.threads > 0 ? opt.threads : std::max(1, static_cast<int>(std::thread::hardware_concurrency()) - 1);
        threads = std::min<int>(threads, static_cast<int>(work.size()));
        BatchQueue queue;
        queue.SetProducers(threads);
        std::atomic<size_t> nextWork{0};
        std::vector<std::thread> pool;
        for (int t = 0; t < threads; ++t) {
            pool.emplace_back([&] {
                platform::LowerThreadPriority();
                for (size_t w; (w = nextWork++) < work.size();) {
                    std::string failure;
                    try {
                        DecodePlugin(all[work[w]], all, noByName, language, catalog, schema, modules, false, false, &queue);
                    } catch (const std::exception& e) {
                        failure = e.what();
                    } catch (...) {
                        failure = "unexpected error";
                    }
                    if (!failure.empty()) {
                        Batch fail;
                        fail.pluginNo = all[work[w]].no;
                        fail.last = true;
                        fail.error = "failed while decoding: " + failure;
                        queue.Push(std::move(fail));
                    }
                }
                queue.ProducerDone();
            });
        }
        std::string list;
        for (const auto& m : modules) list += (list.empty() ? "" : ",") + m;
        say("adding %s from %zu plugins with %d threads", list.c_str(), work.size(), threads);
        std::string firstError;
        Batch b;
        while (queue.Pop(&b)) {
            sink.Write(db, b.rows, &firstError);
            if (b.last && !b.error.empty() && firstError.empty()) firstError = all[b.pluginNo].name + ": " + b.error;
        }
        for (auto& t : pool) t.join();
        if (!firstError.empty()) {
            db.Exec("ROLLBACK", error);
            *error = firstError + " (nothing was added)";
            return 1;
        }
        say("wrote %lld rows, %lld references", static_cast<long long>(sink.rows), static_cast<long long>(sink.refs));
    } else if (!db.Exec("PRAGMA temp_store=MEMORY; BEGIN", error)) {
        return 1;
    }
    ExtraContext ctx{db, schema, catalog, opt.threads};
    if (!BuildExtras(ctx, extras, [&](const char* name) { say("%s", name); }, error)) {
        std::string ignored;
        db.Exec("ROLLBACK", &ignored);
        return 1;
    }

    {
        std::string ignored;  // databases from before schema 11 have no skqe_version
        Stmt v{db.Prepare("UPDATE skqe_version SET last_edited_by = ?, last_edited_at = ?", &ignored)};
        if (v.st) v.Text(1, std::string("skqe ") + SKQE_VERSION + " db add").Text(2, NowIso()).Run();
    }
    Stmt mod{db.Prepare("INSERT INTO skqe_modules VALUES(?, ?, NULL)", error)};
    if (!mod.st) return 1;
    for (const auto& m : modules) mod.Text(1, m).Text(2, NowIso()).Run();
    for (const auto& e : extras) mod.Text(1, e).Text(2, NowIso()).Run();
    std::string notBuilt;
    {
        Stmt q{db.Prepare("SELECT name FROM skqe_modules", error)};
        if (!q.st) return 1;
        std::set<std::string> built;
        while (sqlite3_step(q.st) == SQLITE_ROW) built.insert(reinterpret_cast<const char*>(sqlite3_column_text(q.st, 0)));
        for (const auto& m : Schema::Modules())
            if (!built.count(m.first)) notBuilt += (notBuilt.empty() ? "" : ",") + m.first;
        for (const auto& e : kExtras)
            if (!built.count(e.name)) notBuilt += (notBuilt.empty() ? "" : ",") + std::string(e.name);
    }
    Stmt meta{db.Prepare("UPDATE skqe_meta SET value=? WHERE key='modules_not_built'", error)};
    if (!meta.st) return 1;
    meta.Text(1, notBuilt).Run();
    if (!db.Exec("COMMIT; ANALYZE;", error)) return 1;
    say("done: %s", Utf8(opt.db).c_str());
    return 0;
}

// skqe db sync (its own file; it uses the build steps above).
#include "db_sync.inc"

// skqe corpus build --full (its own file; build-db's steps over a mod collection).
#include "db_build_corpus.inc"

bool DbReadsAssetColumn(const std::string& recordType, const std::string& path, const std::string& kind) {
    TableDef t;
    t.rt = recordType;
    ColumnDef c;
    c.path = path;
    c.kind = kind;
    std::string field;
    const char* root = nullptr;
    bool vmad = false;
    return AssetColumn(t, c, &field, &root, &vmad, true);
}

}  // namespace skqe
