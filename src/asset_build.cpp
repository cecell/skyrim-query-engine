#include "asset_build.h"
#include "settings.h"
#include "side_files.h"
#include "staging_find.h"

#include "platform/platform.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>

#include <asset/metadata.hpp>
#include <bsa/reader.hpp>
#include <papyrus/analysis.hpp>

#include "asset_facts.h"
#include "asset_readers.h"
#include "db_build.h"
#include "db_util.h"
#include "pattern_value.h"

namespace skqe {

// Vortex's own bookkeeping, not game files: deployment manifests (one per mod
// type, plus leftover temp copies) and the folder markers.
bool IsVortexBookkeeping(const std::wstring& name) {
    std::wstring n = name;
    for (auto& c : n)
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    if (n == L"__folder_managed_by_vortex") return true;
    static const std::wstring kPrefix = L"vortex.deployment";
    if (n.compare(0, kPrefix.size(), kPrefix) != 0) return false;
    const std::wstring rest = n.substr(kPrefix.size());
    auto endsWith = [&](const wchar_t* suffix) {
        const std::wstring t = suffix;
        return rest.size() >= t.size() && rest.compare(rest.size() - t.size(), t.size(), t) == 0;
    };
    if (rest == L".json") return true;
    if (rest.size() > 6 && rest[0] == L'.' && endsWith(L".json")) return true;  // vortex.deployment.<type>.json
    if (endsWith(L".tmp")) {  // vortex.deployment*.json.<random>.tmp
        const size_t pos = rest.rfind(L".json.");
        if (pos == std::wstring::npos) return false;
        const size_t from = pos + 6, to = rest.size() - 4;  // the random part between ".json." and ".tmp"
        if (from >= to) return false;
        return rest.find(L'.', from) >= to;
    }
    return false;
}

namespace {

constexpr int kAssetSchemaVersion = 7;  // 5: skqe_version; 6: files.file_ref, write_time, meta load_order_option;
                                        // 7: nif_textures.raw / name and more sources (sky shader, NiSourceTexture, .btr / .bto), nif_refs,
                                        // hkx_refs, pex.parent_path, pex_form_refs, pex_lookups
constexpr int kAssetDmlVersion = 2;     // 2: the rows of schema 7
#ifndef SKQE_VERSION
#define SKQE_VERSION "dev"
#endif
constexpr size_t kBatchRows = 20000;
// Header reads: how much of a file a reader may need. Whole files are read
// for NIF texture paths, PEX and TRI (names at the end), up to these caps.
constexpr size_t kAudioProbe = asset::kAudioProbeBytes;
constexpr size_t kHkxMax = size_t{64} << 20;
constexpr size_t kAudioMax = size_t{64} << 20;
constexpr size_t kPackedMax = size_t{128} << 20;  // largest packed file decompressed for headers / hash
constexpr size_t kHashChunk = size_t{1} << 20;

std::string Lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string Utf8(const std::wstring& w) {
    return platform::ToUtf8(w);
}

std::wstring Widen(const std::string& s) {
    return platform::FromUtf8(s);
}

// Absolute, backslashes, trailing backslash (Linux: slashes).
std::wstring FullDir(const std::wstring& d) { return platform::FullDir(d); }

// \\?\ form for long paths.
std::wstring LongPath(const std::wstring& p) { return platform::ExtendedPath(p); }

int64_t UnixTime(int64_t fileTime) { return fileTime / 10000000 - 11644473600LL; }

bool IsDir(const std::wstring& p) { return platform::IsDir(p); }

bool ReadTextFile(const std::wstring& path, std::vector<std::string>* lines) {
    FILE* fp = platform::OpenFile(path, "rb");
    if (!fp) return false;
    char buf[4096];
    while (fgets(buf, sizeof(buf), fp)) {
        std::string s(buf);
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        if (lines->empty() && s.size() >= 3 && static_cast<uint8_t>(s[0]) == 0xEF) s.erase(0, 3);  // BOM
        lines->push_back(s);
    }
    fclose(fp);
    return true;
}

// key's value in [section] of an ini file; false when absent.
bool IniValue(const std::wstring& file, const char* section, const char* key, std::string* value) {
    std::vector<std::string> lines;
    if (!ReadTextFile(file, &lines)) return false;
    std::string cur;
    bool found = false;
    for (const auto& raw : lines) {
        size_t a = raw.find_first_not_of(" \t");
        if (a == std::string::npos || raw[a] == ';' || raw[a] == '#') continue;
        std::string l = raw.substr(a);
        if (l[0] == '[') {
            cur = Lower(l.substr(1, l.find(']') == std::string::npos ? std::string::npos : l.find(']') - 1));
            continue;
        }
        size_t eq = l.find('=');
        if (eq == std::string::npos || cur != Lower(section)) continue;
        std::string k = l.substr(0, eq);
        while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
        if (Lower(k) != Lower(key)) continue;
        std::string v = l.substr(eq + 1);
        size_t b = v.find_first_not_of(" \t");
        *value = b == std::string::npos ? "" : v.substr(b);
        found = true;  // the last occurrence wins, as the game reads it
    }
    return found;
}

// ---- SHA-256 (Windows CNG; a portable one elsewhere) ----

using Sha256 = platform::Sha256;

// ---- Roots and the folder walk ----

struct Root {
    int64_t id = 0;
    std::string kind, name, manager;  // manager '' = NULL
    std::wstring path;                // absolute, trailing backslash
    int enabled = -1;                 // -1 = NULL
    int64_t priority = 0;
    bool hasPriority = false;
    int64_t fileCount = 0, totalSize = 0, maxMtime = 0;
    int64_t skippedFiles = 0, skippedSize = 0;  // Vortex bookkeeping, not stored
    uint32_t volume = 0;
    std::string walkError;
};

// One loose file as the walk found it.
struct Loose {
    std::string path;     // normalized, relative to its root
    std::string topName;  // the name as on disk, for files directly in the root (plugins, archives)
    int64_t size = 0, mtime = 0;
    int64_t writeTime = 0;  // FILETIME, 100 ns units
    uint64_t fileId = 0;
    int root = 0;         // index into roots
    bool inData = false;
    int64_t dbId = 0;
};

// Per-root totals one walk thread gathered.
struct RootTally {
    int64_t files = 0, size = 0, maxMtime = 0;
    int64_t skippedFiles = 0, skippedSize = 0;
};

// One folder of a root, from its directory listing (FileIdBothDirectoryInfo):
// no file is opened. Files go to `out`, subfolders to `dirs`. Directory
// reparse points (junctions, links) are not followed. False when the folder
// cannot be opened.
bool WalkDir(Root* root, int rootIndex, const std::wstring& rel, std::vector<platform::DirEntry>* buf, std::vector<Loose>* out,
             std::vector<std::wstring>* dirs, RootTally* tally, std::atomic<int64_t>* reparse) {
    uint32_t volume = 0;
    if (!platform::ListDir(LongPath(root->path) + rel, buf, &volume)) return false;
    if (rel.empty()) root->volume = volume;
    for (const auto& e : *buf) {
        const std::wstring& name = e.name;
        if (e.isDir) {
            if (e.isLink) ++*reparse;
            else dirs->push_back(rel + name + L"\\");
        } else if (IsVortexBookkeeping(name)) {
            ++tally->skippedFiles;
            tally->skippedSize += static_cast<int64_t>(e.size);
        } else {
            Loose f;
            f.path = assets::NormalizePath(Utf8(rel + name));
            if (rel.empty()) f.topName = Utf8(name);
            f.size = static_cast<int64_t>(e.size);
            f.mtime = UnixTime(e.writeTime);
            f.writeTime = e.writeTime;
            f.fileId = e.fileId;
            f.root = rootIndex;
            ++tally->files;
            tally->size += f.size;
            tally->maxMtime = std::max(tally->maxMtime, f.mtime);
            out->push_back(std::move(f));
        }
    }
    return true;
}

// Every file under every root, walked by `threads` threads sharing one stack
// of folders (so one big Data folder is walked in parallel too). walked[r]
// holds root r's files, sorted by path.
void WalkRoots(std::vector<Root>* roots, int threads, std::vector<std::vector<Loose>>* walked,
               std::atomic<int64_t>* reparse) {
    struct Job {
        int root;
        std::wstring rel;
    };
    std::vector<Job> stack;
    for (int r = static_cast<int>(roots->size()) - 1; r >= 0; --r) stack.push_back({r, L""});  // Data on top
    std::mutex m;
    std::condition_variable cv;
    int busy = 0;
    const size_t n = roots->size();
    std::vector<std::vector<std::vector<Loose>>> parts(threads, std::vector<std::vector<Loose>>(n));
    std::vector<std::vector<RootTally>> tallies(threads, std::vector<RootTally>(n));
    std::vector<std::thread> pool;
    for (int t = 0; t < threads; ++t) {
        pool.emplace_back([&, t] {
            platform::LowerThreadPriority();
            std::vector<platform::DirEntry> buf;
            std::vector<std::wstring> dirs;
            for (;;) {
                Job job;
                {
                    std::unique_lock<std::mutex> lk(m);
                    cv.wait(lk, [&] { return !stack.empty() || busy == 0; });
                    if (stack.empty()) break;  // and nobody busy: done
                    job = std::move(stack.back());
                    stack.pop_back();
                    ++busy;
                }
                dirs.clear();
                Root* root = &(*roots)[job.root];
                if (!WalkDir(root, job.root, job.rel, &buf, &parts[t][job.root], &dirs, &tallies[t][job.root], reparse) &&
                    job.rel.empty())
                    root->walkError = "cannot open the folder";
                {
                    std::lock_guard<std::mutex> lk(m);
                    for (auto& d : dirs) stack.push_back({job.root, std::move(d)});
                    --busy;
                }
                cv.notify_all();
            }
            cv.notify_all();
        });
    }
    for (auto& t : pool) t.join();
    for (size_t r = 0; r < n; ++r) {
        Root& root = (*roots)[r];
        size_t total = 0;
        for (int t = 0; t < threads; ++t) {
            total += parts[t][r].size();
            root.fileCount += tallies[t][r].files;
            root.totalSize += tallies[t][r].size;
            root.maxMtime = std::max(root.maxMtime, tallies[t][r].maxMtime);
            root.skippedFiles += tallies[t][r].skippedFiles;
            root.skippedSize += tallies[t][r].skippedSize;
        }
        auto& out = (*walked)[r];
        out.reserve(total);
        for (int t = 0; t < threads; ++t) {
            for (auto& f : parts[t][r]) out.push_back(std::move(f));
            std::vector<Loose>().swap(parts[t][r]);
        }
    }
    // The same order on every walk, whichever thread found what.
    std::atomic<size_t> next{0};
    std::vector<std::thread> sorters;
    for (int t = 0; t < threads; ++t)
        sorters.emplace_back([&] {
            for (size_t r; (r = next++) < n;)
                std::sort((*walked)[r].begin(), (*walked)[r].end(),
                          [](const Loose& a, const Loose& b) { return a.path < b.path; });
        });
    for (auto& t : sorters) t.join();
}

// ---- Rows flowing from the read workers to the writer ----

enum Table { kArchives, kDds, kTga, kNif, kNifTextures, kAudio, kPex, kHkx, kTri, kTriMorphs, kLip, kHkxNames, kNifRefs, kHkxRefs, kPexFormRefs, kPexLookups, kTableCount };
const char* kTableNames[kTableCount] = {"archives", "dds", "tga", "nif", "nif_textures", "audio", "pex", "hkx", "tri",
                                        "tri_morphs", "lip", "hkx_names", "nif_refs", "hkx_refs", "pex_form_refs", "pex_lookups"};
const int kTableColumns[kTableCount] = {9, 11, 7, 11, 8, 10, 4, 15, 7, 4, 3, 7, 9, 8, 14, 9};
// The columns of the tables that existed before schema 7 when other writers (skqe corpus add-files) take the rows: they read
// these many cells (src/asset_facts.h); the rows of any table not listed here are not theirs.
const int kLegacyColumns[kTableCount] = {9, 11, 7, 11, 6, 10, 3, 15, 7, 4, 3, 7, 0, 0, 0, 0};

struct FileRow {
    int64_t id = 0;
    std::string path;
    int64_t root = 0;
    int64_t archive = -1;  // -1 = loose
    int64_t size = 0;
    int64_t packed = -1;   // -1 = NULL
    int64_t mtime = -1;    // -1 = NULL
    int inData = 0;
    int64_t fileRef = 0, writeTime = 0;  // loose only (stored when hasStamp)
    bool hasStamp = false;
    std::string hash, error;
};

// A loose file's row: the facts the walk gave.
FileRow LooseRow(const Loose& f, int64_t rootId) {
    FileRow row;
    row.id = f.dbId;
    row.path = f.path;
    row.root = rootId;
    row.size = f.size;
    row.mtime = f.mtime;
    row.inData = f.inData;
    row.fileRef = static_cast<int64_t>(f.fileId);
    row.writeTime = f.writeTime;
    row.hasStamp = true;
    return row;
}

struct TableRow {
    int table;
    std::vector<Cell> cells;
};

struct AssetBatch {
    std::vector<FileRow> files;
    std::vector<TableRow> rows;
    size_t Size() const { return files.size() + rows.size(); }
};

using AssetQueue = BoundedQueue<AssetBatch>;

Cell OptInt(bool has, int64_t v) { return has ? Cell::Int(v) : Cell(); }
Cell OptText(const std::string& s) { return s.empty() ? Cell() : Cell::Text(s); }

// How many bytes of a file its reader needs (0 = no reader for that type).
size_t BytesNeeded(const std::string& ext) {
    if (ext == "dds") return asset::kDdsProbeBytes;
    if (ext == "tga") return asset::kTgaProbeBytes;
    if (ext == "hkx") return kHkxMax;  // animations / behaviours: the whole packfile
    if (ext == "lip") return 64;
    if (ext == "wav" || ext == "xwm" || ext == "fuz") return kAudioProbe;
    if (ext == "nif" || ext == "btr" || ext == "bto") return asset::kNifMaxBytes;  // the game label needs the skin partitions too
    if (ext == "pex") return assets::kPexMaxBytes;
    if (ext == "tri") return assets::kTriMaxBytes;
    return 0;
}

// Header facts of one file into detail rows. `whole`: d holds the whole file.
// Returns the error text for files.error ('' when fine). `more` is set when
// the reader needs more bytes than d holds (audio, NIF headers).
// Utf8 text of a name stored as Windows-1252 or UTF-8.
std::string NameText(const std::string& s) { return TextToUtf8(reinterpret_cast<const uint8_t*>(s.data()), s.size()); }

// The file name alone of a normalized path.
std::string BaseOf(const std::string& path) {
    const size_t slash = path.rfind('\\');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

// A name the way paths.path writes it when the folder is not known: lower case, backslashes, blanks and slashes trimmed. Empty
// when the name is blank.
std::string LooseName(const std::string& raw) {
    std::string s = assets::NormalizePath(raw);
    while (!s.empty() && (static_cast<unsigned char>(s.back()) <= ' ' || s.back() == '\\')) s.pop_back();
    size_t lead = 0;
    while (lead < s.size() && (static_cast<unsigned char>(s[lead]) <= ' ' || s[lead] == '\\')) ++lead;
    return s.substr(lead);
}

// nif_textures rows (the shader textures first, then sky and NiSourceTexture ones) and nif_refs rows of a mesh body. A name that
// does not normalize keeps a row with what the file says, lower case.
void NifNameRows(int64_t id, const asset::NifBody& body, std::vector<TableRow>* rows, bool full) {
    int64_t idx = 0;
    auto texture = [&](const asset::NifTexture& t) {
        const std::string raw = NameText(t.path);
        std::string norm = assets::NormalizeTexturePath(raw);
        if (norm.empty() || norm == "textures\\") norm = LooseName(raw);
        if (norm.empty()) return;
        rows->push_back({kNifTextures, {Cell::Int(id), Cell::Int(idx++), Cell::Text(t.block), Cell::Int(t.slot), Cell::Text(norm),
                                        Cell(), Cell::Text(raw), Cell::Text(BaseOf(norm))}});
    };
    for (const auto& t : body.textures) texture(t);
    if (!full) return;  // schema 6's rows: the shader textures only
    for (const auto& t : body.moreTextures) texture(t);
    // Other files a mesh names: a behaviour graph, and the string extra data that hold a file name (BODYTRI's .tri, the
    // physics engines' .xml, ...); the others (node names, JSON) name no file.
    static const std::set<std::string> kFileExts = {"hkx", "kf", "nif", "tri", "egm", "egt", "xml", "json", "ini", "dds", "tga"};
    idx = 0;
    for (const auto& r : body.refs) {
        std::string raw = NameText(r.path);
        while (!raw.empty() && static_cast<unsigned char>(raw.back()) <= ' ') raw.pop_back();
        const std::string ext = assets::SplitPath(Lower(raw)).ext;
        if (r.block != "BSBehaviorGraphExtraData" && !kFileExts.count(ext)) continue;
        const char* root = ext == "dds" || ext == "tga" ? "textures\\" : ext == "xml" || ext == "json" || ext == "ini" ? "" : "meshes\\";
        std::string path = assets::NormalizeAssetPath(raw, root);
        if (path.empty() || path == root) continue;
        const char* kind = ext == "hkx" || ext == "kf" || r.block == "BSBehaviorGraphExtraData" ? "animation"
                           : ext == "nif"                                                          ? "nif"
                           : ext == "dds" || ext == "tga"                                            ? "texture"
                                                                                                    : "other";
        rows->push_back({kNifRefs, {Cell::Int(id), Cell::Int(idx++), Cell::Text(r.block), Cell::Text(NameText(r.field)), Cell::Text(kind),
                                    Cell::Text(raw), Cell::Text(path), Cell::Text(BaseOf(path)), Cell()}});
    }
}

// pex_form_refs and pex_lookups rows of one compiled script: where it fetches a form by a number and a plugin name, and by an
// EditorID or a mod name. The reading is skqe-papyrus-tools' (papyrus::pex).
//   pex_form_refs: Game.GetFormFromFile, Game.GetForm, Game.GetFormEx and any call that passes an integer and then a plugin
//     name (wrappers in mods); not the getForm of JContainers' JMap / JArray / JFormDB, which read stored values.
//   pex_lookups: Quest.GetQuest, Keyword.GetKeyword, any GetFormFromEditorID (editor_id), Game.GetModByName and
//     GetLightModByName (mod_name), with the literal text when the call has one.
// Returns "" or, when the Papyrus reader refuses the script (its header was fine), "pex calls: <status>" for files.error: the script
// then holds no form lookups here, and check-assets says how many scripts that is.
std::string PexCallRows(int64_t id, const uint8_t* d, size_t n, std::vector<TableRow>* rows) {
    papyrus::pex::Script script;
    if (const papyrus::pex::Status ps = papyrus::pex::read(d, n, script); ps != papyrus::pex::Status::Ok)
        return std::string("pex calls: ") + papyrus::pex::to_string(ps);
    int64_t idx = 0;
    for (const auto& r : papyrus::pex::find_form_refs(script)) {
        const size_t dot = r.callee.rfind('.');
        const std::string fn = Lower(dot == std::string::npos ? r.callee : r.callee.substr(dot + 1));
        const std::string cls = dot == std::string::npos ? "" : Lower(r.callee.substr(0, dot));
        if ((fn == "getform" || fn == "getformex") && cls != "game") continue;
        std::string kind = papyrus::pex::to_string(r.kind);
        for (char& c : kind) c = c == '-' ? '_' : c;
        const bool known = r.kind != papyrus::pex::RefKind::Dynamic;
        const uint32_t raw = static_cast<uint32_t>(r.formId);
        const bool hasPlugin = !r.plugin.empty();
        rows->push_back({kPexFormRefs,
                         {Cell::Int(id), Cell::Int(idx++), Cell::Text(NameText(r.object)), Cell::Text(NameText(r.state)),
                          Cell::Text(NameText(r.function)), Cell::Int(r.ip), Cell::Text(NameText(r.callee)), Cell::Text(kind),
                          known ? Cell::Int(raw) : Cell(), known ? Cell::Int(raw & 0xFFFFFFu) : Cell(),
                          r.pluginLiteral ? Cell::Text(Lower(NameText(r.plugin))) : Cell(),
                          Cell::Text(r.pluginLiteral ? "literal" : hasPlugin ? "variable" : "none"),
                          OptText(NameText(r.variable)), hasPlugin && !r.pluginLiteral ? Cell::Text(NameText(r.plugin)) : Cell()}});
    }
    idx = 0;
    auto scan = [&](const papyrus::pex::Function& f, const std::string& object, const std::string& state, const std::string& function) {
        for (size_t ip = 0; ip < f.code.size(); ++ip) {
            const auto& ins = f.code[ip];
            if (ins.op != papyrus::pex::Opcode::CallStatic || ins.args.size() < 3) continue;
            const std::string cname(script.str(ins.args[0].str())), fname(script.str(ins.args[1].str()));
            const std::string cls = Lower(cname), fn = Lower(fname);
            const char* kind = (cls == "quest" && fn == "getquest") || (cls == "keyword" && fn == "getkeyword") || fn == "getformfromeditorid" ? "editor_id"
                               : cls == "game" && (fn == "getmodbyname" || fn == "getlightmodbyname")                                              ? "mod_name"
                                                                                                                                                : nullptr;
            if (!kind) continue;
            const bool literal = ins.args.size() > 3 && ins.args[3].type == papyrus::pex::ValueType::String;
            rows->push_back({kPexLookups,
                             {Cell::Int(id), Cell::Int(idx++), Cell::Text(NameText(object)), Cell::Text(NameText(state)),
                              Cell::Text(NameText(function)), Cell::Int(static_cast<int64_t>(ip)), Cell::Text(NameText(cname + "." + fname)),
                              Cell::Text(kind), literal ? Cell::Text(NameText(std::string(script.str(ins.args[3].str())))) : Cell()}});
        }
    };
    for (const auto& o : script.objects) {
        const std::string object(script.str(o.name));
        for (const auto& st : o.states)
            for (const auto& nf : st.functions) scan(nf.body, object, std::string(script.str(st.name)), std::string(script.str(nf.name)));
        for (const auto& pr : o.properties) {
            if (pr.getter) scan(*pr.getter, object, "", std::string(script.str(pr.name)) + ".get");
            if (pr.setter) scan(*pr.setter, object, "", std::string(script.str(pr.name)) + ".set");
        }
    }
    return std::string();
}

// `full`: every table of build-assets (nif_refs, and the textures of the sky shaders, NiSourceTexture and the .btr / .bto LOD
// meshes). False for the writers of other databases that read the same facts (src/asset_facts.h), which keep the rows of
// schema 6.
std::string ReadFacts(int64_t id, const std::string& ext, const uint8_t* d, size_t n, bool whole, bool textures,
                      std::vector<TableRow>* rows, bool* more, bool full = true) {
    *more = false;
    // The reader's status, and for a refused file what it holds instead
    // (a DDS named .tga, an MP3 named .wav).
    auto st = [&](asset::Status s, const char* what) {
        std::string e = std::string(what) + ": " + asset::to_string(s);
        if (n == 0) return e + " (empty file)";
        if (s != asset::Status::NotRecognized && s != asset::Status::Corrupt) return e;
        static const char* kKinds[] = {nullptr, "DDS", "NIF", "FUZ", "WAV", "XWM"};
        const char* kind = kKinds[static_cast<int>(asset::detect(d, n))];
        if (n >= 3 && memcmp(d, "ID3", 3) == 0) kind = "MP3";
        else if (n >= 4 && memcmp(d, "OggS", 4) == 0) kind = "OGG";
        else if (n >= 4 && memcmp(d + 1, "PNG", 3) == 0) kind = "PNG";
        if (kind) e += std::string(" (content is ") + kind + ")";
        return e;
    };
    if (ext == "dds") {
        asset::DdsInfo i;
        asset::Status s = asset::read_dds(d, n, i);
        if (s != asset::Status::Ok) return st(s, "dds");
        std::string fmt = asset::to_string(i.format);
        if (i.format == asset::DdsFormat::Other) fmt = i.fourcc[0] ? i.fourcc : "DXGI " + std::to_string(i.dxgiFormat);
        rows->push_back({kDds,
                         {Cell::Int(id), Cell::Int(i.width), Cell::Int(i.height), Cell::Text(fmt),
                          OptInt(i.dx10, i.dxgiFormat), Cell::Int(i.mipmaps), Cell::Int(i.cubemap), Cell::Int(i.srgb),
                          Cell::Int(i.hasAlpha), Cell::Int(i.dx10), Cell::Int(i.arraySize)}});
    } else if (ext == "tga") {
        asset::TgaInfo i;
        asset::Status s = asset::read_tga(d, n, i);
        if (s != asset::Status::Ok) return st(s, "tga");
        rows->push_back({kTga,
                         {Cell::Int(id), Cell::Int(i.width), Cell::Int(i.height), Cell::Int(i.bitsPerPixel),
                          Cell::Int(i.imageType), Cell::Int(i.alphaBits > 0), Cell::Int(i.rle)}});
    } else if (ext == "nif") {
        asset::NifInfo i;
        asset::Status s = asset::read_nif(d, n, i);
        if (s == asset::Status::Truncated && !whole) {
            *more = true;
            return {};
        }
        if (s != asset::Status::Ok) return st(s, "nif");
        static const std::set<std::string> kShapes = {"BSTriShape", "BSDynamicTriShape", "BSMeshLODTriShape",
                                                      "BSSubIndexTriShape", "BSLODTriShape", "BSSegmentedTriShape",
                                                      "NiTriShape", "NiTriStrips"};
        int64_t shapes = 0;
        for (uint16_t t : i.blockTypeIndex)
            if (t < i.blockTypes.size() && kShapes.count(i.blockTypes[t])) ++shapes;
        // The game, by Cathedral Assets Optimizer's rule (beth-asset-metadata):
        // se with BSTriShape-family geometry, le only with strips (shapes or
        // skin partitions, which SE cannot use), both otherwise.
        asset::NifBody body;
        const asset::Status ts = whole ? asset::read_nif_body(d, n, body) : asset::Status::Truncated;
        const asset::NifEngine engine = asset::nif_engine(i, body);
        const char* game = engine == asset::NifEngine::SkyrimSe       ? "se"
                         : engine == asset::NifEngine::SkyrimLe       ? "le"
                         : engine == asset::NifEngine::SkyrimEither   ? "both"
                                                                      : "unknown";
        // Counts only when every shape's layout checked out.
        const bool counted = ts == asset::Status::Ok && body.shapesUnread == 0;
        rows->push_back({kNif,
                         {Cell::Int(id), Cell::Text(asset::nif_version_string(i.version)), Cell::Int(i.userVersion),
                          OptInt(i.hasBsHeader, i.bsVersion), Cell::Int(i.blockCount), Cell::Int(shapes),
                          OptInt(counted, static_cast<int64_t>(body.vertices)),
                          OptInt(counted, static_cast<int64_t>(body.triangles)), Cell::Text(game),
                          OptInt(ts == asset::Status::Ok, body.skinStrips ? 1 : 0),
                          OptInt(ts == asset::Status::Ok, body.shapesUnread)}});
        if (ts != asset::Status::Ok && i.engine != asset::NifEngine::Unknown) return st(ts, "nif body");
        if (textures) NifNameRows(id, body, rows, full);
    } else if ((ext == "btr" || ext == "bto") && full) {
        // Terrain and object LOD meshes (NIF files): only the names they hold; no nif row (they are not meshes a record names).
        if (!whole) return std::string(ext) + ": larger than the read cap";
        asset::NifBody body;
        const asset::Status ts = asset::read_nif_body(d, n, body);
        if (ts != asset::Status::Ok) return st(ts, "lod mesh");
        if (textures) NifNameRows(id, body, rows, full);
    } else if (ext == "wav" || ext == "xwm" || ext == "fuz") {
        asset::AudioInfo i;
        asset::Status s = asset::read_audio(d, n, i);
        if ((s == asset::Status::Truncated || (s == asset::Status::Ok && i.dpdsTruncated)) && !whole) {
            *more = true;
            return {};
        }
        if (s != asset::Status::Ok) return st(s, "audio");
        // A FUZ's lip block follows its 12-byte header.
        asset::LipInfo lip;
        const bool lipOk = i.container == asset::AudioContainer::Fuz && i.lipBytes >= 16 && 12 + uint64_t{i.lipBytes} <= n &&
                           asset::read_lip(d + 12, i.lipBytes, lip) == asset::Status::Ok;
        rows->push_back({kAudio,
                         {Cell::Int(id), Cell::Text(asset::to_string(i.container)),
                          Cell::Text(asset::codec_name(i.formatTag, i.payload)), Cell::Int(i.sampleRate),
                          Cell::Int(i.channels), Cell::Int(i.bitsPerSample), Cell::Int(i.bitRate),
                          i.durationSeconds > 0 ? Cell::Real(i.durationSeconds) : Cell(),
                          OptInt(i.container == asset::AudioContainer::Fuz, i.lipBytes), OptInt(lipOk, lip.units)}});
    } else if (ext == "lip") {
        asset::LipInfo i;
        asset::Status s = asset::read_lip(d, n, i);
        if (s != asset::Status::Ok) return st(s, "lip");
        rows->push_back({kLip, {Cell::Int(id), Cell::Int(i.version), Cell::Int(i.units)}});
    } else if (ext == "pex") {
        assets::PexInfo i;
        std::string err;
        if (!assets::ReadPex(d, n, &i, &err)) return err;
        rows->push_back({kPex, {Cell::Int(id), Cell::Text(i.scriptName), OptText(i.parentScript),
                                i.parentScript.empty() ? Cell() : Cell::Text("scripts\\" + Lower(NameText(i.parentScript)) + ".pex")}});
        if (full && err.empty()) err = PexCallRows(id, d, n, rows);
        return err;
    } else if (ext == "hkx") {
        asset::HkxInfo i;
        asset::Status s = whole ? asset::read_hkx(d, n, i) : asset::Status::Truncated;
        const bool valid = s == asset::Status::Ok;
        const bool anim = valid && i.hasAnimation;
        const bool beh = valid && (!i.variables.empty() || !i.events.empty());
        rows->push_back({kHkx,
                         {Cell::Int(id), OptText(i.version), OptInt(i.pointerSize > 0, i.pointerSize),
                          valid ? Cell::Text(i.pointerSize == 8 ? "se" : "le") : Cell(), Cell::Int(valid),
                          valid ? Cell::Text(asset::to_string(i.content)) : Cell(),
                          anim ? Cell::Real(i.duration) : Cell(), OptInt(anim && i.frameCount >= 0, i.frameCount),
                          OptInt(anim, static_cast<int64_t>(i.annotations.size())),
                          OptInt(beh, static_cast<int64_t>(i.variables.size())),
                          OptInt(anim, i.transformTracks), OptInt(anim, i.floatTracks),
                          OptInt(beh, static_cast<int64_t>(i.events.size())),
                          OptInt(valid && !i.clipAnimations.empty(), static_cast<int64_t>(i.clipAnimations.size())),
                          OptInt(valid && !i.animationNames.empty(), static_cast<int64_t>(i.animationNames.size()))}});
        if (valid) {
            // Every name the packfile carries, for searching and for a viewer:
            // kind, name, then a time (annotation) or a type (variable).
            int64_t idx = 0;
            auto name = [&](const char* kind, const std::string& text, Cell value, Cell type, Cell track) {
                rows->push_back({kHkxNames, {Cell::Int(id), Cell::Int(idx++), Cell::Text(kind),
                                             Cell::Text(TextToUtf8(reinterpret_cast<const uint8_t*>(text.data()), text.size())),
                                             value, type, track}});
            };
            for (const auto& c : i.classes) name("class", c, Cell(), Cell(), Cell());
            for (const auto& a : i.annotations) name("annotation", a.text, Cell::Real(a.time), Cell(), Cell::Int(a.track));
            for (const auto& e : i.events) name("event", e, Cell(), Cell(), Cell());
            for (size_t v = 0; v < i.variables.size(); ++v) {
                const bool typed = v < i.variableTypes.size();
                name("variable", i.variables[v], Cell(),
                     typed ? Cell::Text(asset::hkx_variable_type_name(i.variableTypes[v])) : Cell(), Cell());
            }
            for (const auto& c : i.characterProperties) name("character_property", c, Cell(), Cell(), Cell());
            for (const auto& c : i.clipAnimations) name("clip_animation", c, Cell(), Cell(), Cell());
            for (const auto& c : i.animationNames) name("animation", c, Cell(), Cell(), Cell());
            if (full) {
                // The names that link Havok files, as stored (relative to the project's folder); BuildHkxRefs resolves them.
                int64_t r = 0;
                auto link = [&](const char* kind, const std::string& text) {
                    const std::string raw = NameText(text);
                    const std::string loose = LooseName(raw);
                    if (loose.empty()) return;
                    rows->push_back({kHkxRefs, {Cell::Int(id), Cell::Int(r++), Cell::Text(kind), Cell::Text(raw), Cell(),
                                                Cell::Text(BaseOf(loose)), Cell(), Cell()}});
                };
                for (const auto& c : i.characterFilenames) link("character", c);
                link("behavior", i.behaviorFilename);
                link("rig", i.rigName);
                link("ragdoll", i.ragdollName);
                for (const auto& c : i.animationNames) link("animation", c);
                for (const auto& c : i.clipAnimations) link("clip", c);
                for (const auto& c : i.behaviorReferences) link("behavior_ref", c);
                for (const auto& c : i.sequenceNames) link("sequence", c);
            }
            return {};
        }
        const bool xml = (n >= 5 && memcmp(d, "<?xml", 5) == 0) || (n >= 6 && memcmp(d, "\xEF\xBB\xBF<?x", 6) == 0);
        if (xml) return "hkx: XML (the game loads binary packfiles)";
        if (s == asset::Status::Unsupported) return "hkx: tagfile or other unsupported layout";
        return !whole ? std::string("hkx: larger than the read cap") : st(s, "hkx");
    } else if (ext == "tri") {
        assets::TriInfo i;
        std::string err;
        if (!assets::ReadTri(d, n, &i, &err)) return err;
        if (!whole && err.empty()) err = "tri: larger than the read cap (names not read)";
        const bool g = !i.bodySlide;  // BodySlide morphs carry no geometry counts
        rows->push_back({kTri,
                         {Cell::Int(id), Cell::Text(i.version), OptInt(g, i.vertexCount), OptInt(g, i.triangleCount),
                          OptInt(g, i.uvCount), Cell::Int(i.morphCount), OptInt(g, i.modifierCount)}});
        int64_t idx = 0;
        if (whole) {
            for (const auto& m : i.morphs)
                rows->push_back({kTriMorphs, {Cell::Int(id), Cell::Int(idx++), Cell::Text("morph"), Cell::Text(m)}});
            for (const auto& m : i.modifiers)
                rows->push_back({kTriMorphs, {Cell::Int(id), Cell::Int(idx++), Cell::Text("modifier"), Cell::Text(m)}});
        }
        return err;
    }
    return {};
}

// Reads the first `want` bytes of a file (the whole file when hashing,
// keeping only `want` of it). False with `error` when it cannot be read.
bool ReadLoose(const std::wstring& path, size_t want, int64_t size, Sha256* hash, std::vector<uint8_t>* out,
               std::string* error) {
    platform::InputFile in;
    std::string why;
    if (!in.Open(LongPath(path), &why)) {
        *error = "cannot open (" + why + ")";
        return false;
    }
    want = static_cast<size_t>(std::min<int64_t>(static_cast<int64_t>(want), size));
    out->resize(want);
    size_t have = 0;
    bool ok = true;
    std::vector<uint8_t> chunk;
    for (;;) {
        // Into `out` until it holds `want`; past that (hashing) through a chunk.
        uint8_t* dst;
        size_t ask;
        if (have < want) {
            dst = out->data() + have;
            ask = std::min<size_t>(want - have, kHashChunk);
        } else if (hash) {
            chunk.resize(kHashChunk);
            dst = chunk.data();
            ask = kHashChunk;
        } else {
            break;
        }
        size_t got = 0;
        if (!in.Read(dst, ask, &got)) {
            ok = false;
            break;
        }
        if (got == 0) break;
        if (hash) hash->Add(dst, got);
        if (have < want) have += got;
    }
    in.Close();
    out->resize(have);
    if (!ok) *error = "read failed";
    return ok;
}

struct ArchivePlanEntry {
    std::string loadedBy, plugin;
    int rank = -1;
};

struct Shared {
    const std::vector<Root>* roots;
    const std::vector<Loose>* files;
    const std::unordered_map<size_t, ArchivePlanEntry>* plan;  // loose index -> load facts (loaded archives)
    bool hash = false, textures = true;
    std::atomic<int64_t>* nextFileId;
};

void FlushIfFull(AssetBatch* b, AssetQueue* q) {
    if (b->Size() < kBatchRows) return;
    AssetBatch next;
    std::swap(next, *b);
    q->Push(std::move(next));
}

// One loose file: header facts (and hash) -> its file row and detail rows.
void ProcessLoose(const Shared& sh, size_t index, AssetBatch* batch) {
    const Loose& f = (*sh.files)[index];
    const Root& r = (*sh.roots)[f.root];
    FileRow row = LooseRow(f, r.id);
    std::vector<TableRow> rows;
    const std::string ext = assets::SplitPath(f.path).ext;
    size_t want = BytesNeeded(ext);
    std::vector<uint8_t> bytes;
    std::unique_ptr<Sha256> hash(sh.hash ? new Sha256 : nullptr);
    const std::wstring full = r.path + Widen(f.path);
    if (ReadLoose(full, want, f.size, hash.get(), &bytes, &row.error)) {
        if (hash) row.hash = hash->Finish();
        if (want) {
            bool more = false;
            bool whole = static_cast<int64_t>(bytes.size()) >= f.size;
            row.error = ReadFacts(f.dbId, ext, bytes.data(), bytes.size(), whole, sh.textures, &rows, &more);
            if (more) {  // audio / NIF header longer than the probe: read more
                size_t cap = ext == "nif" || ext == "btr" || ext == "bto" ? asset::kNifMaxBytes : kAudioMax;
                std::string err;
                if (ReadLoose(full, cap, f.size, nullptr, &bytes, &err)) {
                    whole = static_cast<int64_t>(bytes.size()) >= f.size;
                    rows.clear();
                    row.error = ReadFacts(f.dbId, ext, bytes.data(), bytes.size(), true, sh.textures && whole, &rows,
                                          &more);
                } else {
                    row.error = err;
                }
            }
        }
    }
    batch->files.push_back(std::move(row));
    for (auto& t : rows) batch->rows.push_back(std::move(t));
}

// One BSA: its file row, archives row, and a file row (plus header facts)
// per packed file. Packed files take file ids from a range reserved here.
void ProcessArchive(const Shared& sh, size_t index, AssetBatch* batch, AssetQueue* queue) {
    const Loose& f = (*sh.files)[index];
    const Root& r = (*sh.roots)[f.root];
    FileRow row = LooseRow(f, r.id);
    auto pl = sh.plan->find(index);
    auto archiveRow = [&](const bsa::Header* h) {
        TableRow a{kArchives, std::vector<Cell>(9)};
        a.cells[0] = Cell::Int(f.dbId);
        if (h) {
            a.cells[1] = Cell::Int(h->version);
            a.cells[2] = Cell::Int(h->archiveFlags);
            a.cells[3] = Cell::Int(h->fileFlags);
            a.cells[4] = Cell::Int(h->fileCount);
            a.cells[5] = Cell::Int((h->archiveFlags & bsa::archive_flags::Compressed) != 0);
        }
        if (pl != sh.plan->end()) {
            a.cells[6] = Cell::Text(pl->second.loadedBy);
            a.cells[7] = OptText(pl->second.plugin);
            a.cells[8] = Cell::Int(pl->second.rank);
        }
        return a;
    };
    const std::wstring full = r.path + Widen(f.path);
    if (sh.hash) {
        Sha256 h;
        std::vector<uint8_t> none;
        std::string err;
        if (ReadLoose(full, 0, f.size, &h, &none, &err)) row.hash = h.Finish();
    }
    bsa::Reader reader;
    bsa::Status s = reader.open(platform::ResolveCase(LongPath(full)));
    if (s != bsa::Status::Ok) {
        row.error = std::string("bsa: ") + bsa::to_string(s);
        batch->files.push_back(std::move(row));
        batch->rows.push_back(archiveRow(nullptr));
        return;
    }
    const bsa::Header& h = reader.header();
    // The archive's own rows go last: its error counts the entries that
    // failed, and a flush in between must not separate them.
    TableRow archive = archiveRow(&h);
    const int64_t base = sh.nextFileId->fetch_add(h.fileCount);
    std::vector<uint8_t> buf;
    int64_t failed = 0;
    for (uint32_t i = 0; i < h.fileCount; ++i) {
        bsa::Entry e;
        std::string_view folder, name;
        if (reader.entry(i, e) != bsa::Status::Ok || reader.folder_name(e.folderIndex, folder) != bsa::Status::Ok ||
            reader.file_name(e, name) != bsa::Status::Ok) {
            ++failed;
            continue;
        }
        FileRow p;
        p.id = base + i;
        std::string rel(folder);
        if (!rel.empty()) rel += '\\';
        rel.append(name);
        p.path = assets::NormalizePath(TextToUtf8(reinterpret_cast<const uint8_t*>(rel.data()), rel.size()));
        p.root = r.id;
        p.archive = f.dbId;
        p.inData = f.inData;
        uint32_t usize = 0;
        if (reader.uncompressed_size(e, usize) != bsa::Status::Ok) {
            p.error = "bsa: entry size unreadable";
            batch->files.push_back(std::move(p));
            continue;
        }
        p.size = usize;
        const uint8_t* raw = nullptr;
        size_t rawSize = 0;
        bool haveRaw = reader.raw(e, raw, rawSize) == bsa::Status::Ok;
        if (e.compressed && haveRaw) p.packed = static_cast<int64_t>(rawSize);
        const std::string ext = assets::SplitPath(p.path).ext;
        const size_t want = BytesNeeded(ext);
        std::vector<TableRow> rows;
        if (want || sh.hash) {
            const uint8_t* d = nullptr;
            size_t n = 0;
            if (!e.compressed && haveRaw) {  // stored as is: read in place
                d = raw;
                n = rawSize;
            } else {
                bsa::Status rs = reader.read(e, buf, kPackedMax);
                if (rs == bsa::Status::Ok) {
                    d = buf.data();
                    n = buf.size();
                } else {
                    p.error = std::string("bsa: ") + bsa::to_string(rs);
                }
            }
            if (d) {
                if (sh.hash) {
                    Sha256 hh;
                    hh.Add(d, n);
                    p.hash = hh.Finish();
                }
                if (want) {
                    bool more = false;
                    p.error = ReadFacts(p.id, ext, d, n, true, sh.textures, &rows, &more);
                }
            }
        }
        batch->files.push_back(std::move(p));
        for (auto& t : rows) batch->rows.push_back(std::move(t));
        FlushIfFull(batch, queue);
    }
    if (failed) row.error = "bsa: " + std::to_string(failed) + " entries unreadable";  // names did not read
    batch->files.push_back(std::move(row));
    batch->rows.push_back(std::move(archive));
}

// ---- SQL ----

const char kSchema[] = R"SQL(
CREATE TABLE skqe_meta(key TEXT PRIMARY KEY, value TEXT) WITHOUT ROWID;

CREATE TABLE roots(
  root_id    INTEGER PRIMARY KEY,
  kind       TEXT NOT NULL,
  name       TEXT NOT NULL,
  path       TEXT NOT NULL UNIQUE,
  manager    TEXT,
  enabled    INTEGER,
  priority   INTEGER,
  file_count INTEGER,
  total_size INTEGER,
  max_mtime  INTEGER
);

CREATE TABLE paths(
  path_id INTEGER PRIMARY KEY,
  path    TEXT NOT NULL UNIQUE,
  dir     TEXT NOT NULL,
  name    TEXT NOT NULL,
  ext     TEXT NOT NULL,
  kind    TEXT NOT NULL
);

CREATE TABLE files(
  file_id     INTEGER PRIMARY KEY,
  path_id     INTEGER NOT NULL REFERENCES paths,
  root_id     INTEGER NOT NULL REFERENCES roots,
  archive_id  INTEGER REFERENCES files,
  size        INTEGER NOT NULL,
  packed_size INTEGER,
  mtime       INTEGER,
  in_data     INTEGER NOT NULL,
  is_winner   INTEGER NOT NULL,
  hash        BLOB,
  error       TEXT,
  file_ref    INTEGER,
  write_time  INTEGER
);

CREATE TABLE archives(
  file_id    INTEGER PRIMARY KEY REFERENCES files,
  version    INTEGER,
  flags      INTEGER,
  file_flags INTEGER,
  file_count INTEGER,
  compressed INTEGER,
  loaded_by  TEXT,
  plugin     TEXT,
  load_rank  INTEGER
);

CREATE TABLE dds(file_id INTEGER PRIMARY KEY, width INTEGER, height INTEGER, format TEXT,
  dxgi INTEGER, mips INTEGER, is_cubemap INTEGER, is_srgb INTEGER, has_alpha INTEGER,
  is_dx10 INTEGER, array_size INTEGER);
CREATE TABLE tga(file_id INTEGER PRIMARY KEY, width INTEGER, height INTEGER, bits INTEGER,
  image_type INTEGER, has_alpha INTEGER, rle INTEGER);
CREATE TABLE nif(file_id INTEGER PRIMARY KEY, version TEXT, user_version INTEGER,
  bs_version INTEGER, block_count INTEGER, shape_count INTEGER, vertex_count INTEGER,
  triangle_count INTEGER, game TEXT, skin_strips INTEGER, unread_shapes INTEGER);
CREATE TABLE nif_textures(
  file_id INTEGER NOT NULL, idx INTEGER NOT NULL, block TEXT, slot INTEGER,
  texture TEXT NOT NULL,
  path_id INTEGER,
  raw TEXT,
  name TEXT,
  PRIMARY KEY(file_id, idx)) WITHOUT ROWID;
CREATE TABLE nif_refs(
  file_id INTEGER NOT NULL, idx INTEGER NOT NULL, block TEXT, field TEXT, kind TEXT, raw TEXT,
  path TEXT NOT NULL,
  name TEXT NOT NULL,
  path_id INTEGER,
  PRIMARY KEY(file_id, idx)) WITHOUT ROWID;
CREATE TABLE audio(file_id INTEGER PRIMARY KEY, container TEXT, codec TEXT,
  sample_rate INTEGER, channels INTEGER, bits_per_sample INTEGER, avg_bit_rate INTEGER,
  duration REAL, lip_size INTEGER, lip_units INTEGER);
CREATE TABLE lip(file_id INTEGER PRIMARY KEY, version INTEGER, units INTEGER);
CREATE TABLE voice(
  file_id INTEGER PRIMARY KEY, plugin TEXT NOT NULL, voice_type TEXT NOT NULL,
  object_id INTEGER NOT NULL,
  response INTEGER NOT NULL);
CREATE TABLE facegen(
  file_id INTEGER PRIMARY KEY, kind TEXT NOT NULL,
  plugin TEXT NOT NULL, object_id INTEGER NOT NULL);
CREATE TABLE pex(file_id INTEGER PRIMARY KEY, script_name TEXT, parent_script TEXT, parent_path TEXT);
CREATE TABLE pex_form_refs(file_id INTEGER NOT NULL, idx INTEGER NOT NULL, object TEXT, state TEXT, function TEXT, ip INTEGER,
  callee TEXT NOT NULL, kind TEXT NOT NULL, raw_id INTEGER, form_id INTEGER, plugin TEXT, plugin_kind TEXT NOT NULL,
  variable TEXT, plugin_variable TEXT, PRIMARY KEY(file_id, idx)) WITHOUT ROWID;
CREATE TABLE pex_lookups(file_id INTEGER NOT NULL, idx INTEGER NOT NULL, object TEXT, state TEXT, function TEXT, ip INTEGER,
  callee TEXT NOT NULL, kind TEXT NOT NULL, arg TEXT COLLATE NOCASE, PRIMARY KEY(file_id, idx)) WITHOUT ROWID;
CREATE TABLE hkx(file_id INTEGER PRIMARY KEY, havok_version TEXT, pointer_size INTEGER,
  game TEXT, is_valid INTEGER, content TEXT, duration REAL, frame_count INTEGER,
  annotation_count INTEGER, variable_count INTEGER, transform_tracks INTEGER, float_tracks INTEGER,
  event_count INTEGER, clip_count INTEGER, animation_count INTEGER);
CREATE TABLE hkx_names(file_id INTEGER NOT NULL, idx INTEGER NOT NULL, kind TEXT NOT NULL,
  name TEXT NOT NULL, time REAL, type TEXT, track INTEGER, PRIMARY KEY(file_id, idx)) WITHOUT ROWID;
CREATE TABLE hkx_refs(file_id INTEGER NOT NULL, idx INTEGER NOT NULL, kind TEXT NOT NULL, raw TEXT NOT NULL, path TEXT,
  name TEXT NOT NULL, path_id INTEGER, project_file_id INTEGER);
CREATE TABLE tri(file_id INTEGER PRIMARY KEY, version TEXT, vertex_count INTEGER,
  triangle_count INTEGER, uv_count INTEGER, morph_count INTEGER, modifier_count INTEGER);
CREATE TABLE tri_morphs(file_id INTEGER NOT NULL, idx INTEGER NOT NULL,
  kind TEXT NOT NULL,
  name TEXT NOT NULL, PRIMARY KEY(file_id, idx)) WITHOUT ROWID;

CREATE TABLE st_tables(
  table_name  TEXT PRIMARY KEY,
  kind        TEXT NOT NULL,
  record_type TEXT,
  subrecord   TEXT,
  module      TEXT,
  description TEXT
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
  PRIMARY KEY(table_name, column_name)
) WITHOUT ROWID;
)SQL";

// The copy the game loads. A loose copy in Data wins outright; otherwise the
// copy in the loaded archive with the highest load_rank. Paths the game does
// not see (only in staging, or in archives nothing loads) have no winner.
const char kWinners[] = R"SQL(
UPDATE files SET is_winner = 1 WHERE file_id IN (
  SELECT file_id FROM (
    SELECT f.file_id,
           ROW_NUMBER() OVER (PARTITION BY f.path_id
                              ORDER BY f.archive_id IS NULL DESC, a.load_rank DESC, f.file_id DESC) AS rn
    FROM files f LEFT JOIN archives a ON a.file_id = f.archive_id
    WHERE f.in_data = 1 AND (f.archive_id IS NULL OR a.load_rank IS NOT NULL))
  WHERE rn = 1);
)SQL";

const char kViews[] = R"SQL(
CREATE VIEW winning_files AS
SELECT p.path, p.kind, r.name AS root, r.kind AS root_kind, ap.path AS archive, f.size, f.packed_size, f.mtime,
       f.file_id, f.path_id, f.root_id, f.archive_id
FROM files f
JOIN paths p ON p.path_id = f.path_id
JOIN roots r ON r.root_id = f.root_id
LEFT JOIN files af ON af.file_id = f.archive_id
LEFT JOIN paths ap ON ap.path_id = af.path_id
WHERE f.is_winner;

CREATE VIEW conflicts AS
SELECT p.path, p.kind, r.name AS root, ap.path AS archive, f.in_data, f.is_winner, f.size,
       f.file_id, f.path_id, f.root_id, f.archive_id
FROM files f
JOIN paths p ON p.path_id = f.path_id
JOIN roots r ON r.root_id = f.root_id
LEFT JOIN files af ON af.file_id = f.archive_id
LEFT JOIN paths ap ON ap.path_id = af.path_id
WHERE f.path_id IN (SELECT path_id FROM files GROUP BY path_id HAVING count(*) > 1);
)SQL";

// Extras: optional, on by default; --skip leaves them out. nif_textures is
// read from the meshes; the indexes are plain CREATE INDEX statements.
struct AssetExtra {
    const char* name;
    const char* description;
    const char* sql;  // nullptr = filled while reading
};
const AssetExtra kAssetExtras[] = {
    {"nif_textures", "every texture path a mesh expects, and every other file it names (nif_textures and nif_refs rows)", nullptr},
    {"files_path", "index files(path_id): every copy of a path", "CREATE INDEX files_path ON files(path_id);"},
    {"files_root", "index files(root_id): every file of a root", "CREATE INDEX files_root ON files(root_id);"},
    {"files_archive", "index files(archive_id): every file packed in an archive",
     "CREATE INDEX files_archive ON files(archive_id) WHERE archive_id IS NOT NULL;"},
    {"paths_kind", "index paths(kind)", "CREATE INDEX paths_kind ON paths(kind);"},
    {"paths_name", "index paths(name): find a file by its name alone", "CREATE INDEX paths_name ON paths(name);"},
    {"nif_textures_path", "index nif_textures(path_id): which meshes use a texture",
     "CREATE INDEX nif_textures_path ON nif_textures(path_id);"},
    {"nif_textures_name", "index nif_textures(name): which meshes use a texture, by its file name",
     "CREATE INDEX nif_textures_name ON nif_textures(name);"},
    {"nif_refs_path", "index nif_refs(path_id): which meshes name a file", "CREATE INDEX nif_refs_path ON nif_refs(path_id);"},
    {"nif_refs_name", "index nif_refs(name): which meshes name a file, by its file name", "CREATE INDEX nif_refs_name ON nif_refs(name);"},
    {"pex_parent_path", "index pex(parent_path): the scripts that extend a script", "CREATE INDEX pex_parent_path ON pex(parent_path);"},
    {"pex_form_refs_form", "index pex_form_refs(plugin, form_id): the scripts that fetch a form",
     "CREATE INDEX pex_form_refs_form ON pex_form_refs(plugin, form_id);"},
    {"pex_lookups_arg", "index pex_lookups(arg): the scripts that fetch a form by EditorID or mod name",
     "CREATE INDEX pex_lookups_arg ON pex_lookups(arg);"},
    {"hkx_refs_file", "index hkx_refs(file_id): the names a Havok file holds", "CREATE INDEX hkx_refs_file ON hkx_refs(file_id);"},
    {"hkx_refs_path", "index hkx_refs(path_id): which Havok files name a file", "CREATE INDEX hkx_refs_path ON hkx_refs(path_id);"},
    {"hkx_refs_name", "index hkx_refs(name): which Havok files name a file, by its file name", "CREATE INDEX hkx_refs_name ON hkx_refs(name);"},
};

// st_tables rows: name, kind, description.
const char* kTableDocs[][3] = {
    {"skqe_meta", "core", "Build settings, sources and counts."},
    {"roots", "core", "Where files come from: the Data folder, each staging (mod) folder, MO2's overwrite folder."},
    {"paths", "core", "Every normalized relative path (lower case, backslashes, relative to Data), once."},
    {"files", "core", "Every copy of every file: loose in a root, or packed in an archive (archive_id)."},
    {"archives", "core", "One row per .bsa (its own files row): header facts and whether / why / in which order the game loads it."},
    {"dds", "detail", "DDS texture headers."},
    {"tga", "detail", "TGA texture headers."},
    {"nif", "detail", "NIF mesh headers."},
    {"nif_textures", "extra", "Every texture path a mesh expects (.nif, and the .btr / .bto terrain and object LOD meshes): the BSShaderTextureSet, BSEffectShaderProperty and BSSkyShaderProperty blocks and every NiSourceTexture that reads a file. One row per name; texture is the plain normalized path, name its file name."},
    {"nif_refs", "extra", "The other files a mesh names: its behaviour graph (BSBehaviorGraphExtraData) and the string extra data that hold a file name (BODYTRI's .tri, a physics engine's .xml, ...). One row per name; path is the plain normalized path, name its file name."},
    {"audio", "detail", "WAV / XWM / FUZ headers."},
    {"voice", "detail", "Voice files, from the path: Sound\\Voice\\<plugin>\\<voicetype>\\<x>_<formid>_<n>.<ext>."},
    {"facegen", "detail", "FaceGen files, from the path: FaceGenData\\FaceGeom|FaceTint\\<plugin>\\<formid>.nif|.dds."},
    {"pex", "detail", "Compiled Papyrus scripts: the script and the script it extends (parent_path: its file)."},
    {"pex_form_refs", "detail", "Where a script fetches a form by a number and a plugin name (Game.GetFormFromFile, GetForm, GetFormEx and wrappers that pass an integer, then a plugin name): one row per call, the literals as the script holds them. A form fetched this way is used whatever any plugin says."},
    {"pex_lookups", "detail", "Where a script fetches a form by an EditorID (Quest.GetQuest, Keyword.GetKeyword, GetFormFromEditorID) or a plugin by name (Game.GetModByName, GetLightModByName): one row per call, arg the literal text (NULL when computed)."},
    {"hkx", "detail", "Havok packfiles: header, content kind, animation duration / frames / tracks, and how many annotations, behaviour events and variables, clip animations and character animations it holds."},
    {"hkx_refs", "detail", "The names that link Havok files: a project's characters, a character's behaviour graph, skeleton, ragdoll and animations, a behaviour graph's clips, called behaviour graphs and .kf sequences. One row per name as the file stores it (project_file_id NULL), and one row per project that reaches the file with the name resolved to a plain normalized path (relative to that project's folder, ..\\ resolved)."},
    {"hkx_names", "detail", "Every name a Havok packfile carries: its object classes, animation annotations (with their times), behaviour events and variables (with their types), character properties, clip generators' animations and a character's animation list."},
    {"lip", "detail", "Lip-sync (.lip) headers; the keyframe stream is not decoded."},
    {"tri", "detail", "FaceGen TRI (morph) headers."},
    {"tri_morphs", "detail", "The named morphs (difference morphs) and modifiers (stat morphs) of each TRI."},
    {"st_tables", "core", "The data dictionary: tables."},
    {"st_columns", "core", "The data dictionary: columns."},
    {"winning_files", "view", "The copy of each path the game loads: path, root, archive, size."},
    {"conflicts", "view", "Paths with more than one copy: one row per copy, the winner marked."},
};

// st_columns descriptions (and refers_to, notes) for the columns that need one.
const char* kColumnDocs[][5] = {
    {"skqe_meta", "key", "setting name", nullptr, nullptr},
    {"skqe_meta", "value", "its value", nullptr, nullptr},
    {"roots", "root_id", "the root", nullptr, nullptr},
    {"roots", "kind", "data | staging | overwrite (MO2)", nullptr, nullptr},
    {"roots", "name", "mod / folder name", nullptr, nullptr},
    {"roots", "path", "absolute folder path", nullptr, nullptr},
    {"roots", "manager", "vortex | mo2 | NULL", nullptr, nullptr},
    {"roots", "enabled", "from the mod manager; NULL = unknown", nullptr, nullptr},
    {"roots", "priority", "MO2 order, higher wins; NULL otherwise", nullptr, nullptr},
    {"roots", "file_count", "loose files in the folder at build time", nullptr, "fingerprint: rescan a root only when file_count, total_size or max_mtime changed"},
    {"roots", "total_size", "their total size in bytes", nullptr, nullptr},
    {"roots", "max_mtime", "their newest mtime, Unix seconds", nullptr, nullptr},
    {"paths", "path", "textures\\armor\\iron\\cuirass.dds", nullptr, "join with the plugin DB on this text"},
    {"paths", "dir", "the folder part ('' at the top)", nullptr, nullptr},
    {"paths", "name", "the file name", nullptr, nullptr},
    {"paths", "ext", "the extension without the dot; '' when none", nullptr, nullptr},
    {"paths", "kind", "texture mesh audio voice script animation plugin archive strings interface facegen bodyslide other", nullptr, nullptr},
    {"files", "path_id", "the path", "paths.path_id", nullptr},
    {"files", "root_id", "the root it is in; packed: the archive's root", "roots.root_id", nullptr},
    {"files", "archive_id", "the .bsa it is packed in; NULL = loose", "files.file_id", nullptr},
    {"files", "size", "bytes; packed: the unpacked size", nullptr, nullptr},
    {"files", "packed_size", "packed and compressed only: the stored size", nullptr, nullptr},
    {"files", "mtime", "loose only, Unix seconds", nullptr, nullptr},
    {"files", "in_data", "1 = the game sees this copy in Data: a loose Data file (or the staging file hardlinked to it, stored once), or packed in such an archive", nullptr, "MO2 with nothing deployed: the virtual Data (enabled mods by priority over Data)"},
    {"files", "is_winner", "1 = the copy the game loads: the loose in_data copy, else the copy in the loaded archive with the highest load_rank", nullptr, nullptr},
    {"files", "hash", "SHA-256 (--hash only); packed: of the unpacked bytes", nullptr, "raw bytes; SELECT hex(col) for hex text"},
    {"files", "error", "why the file or its header could not be read", nullptr, nullptr},
    {"files", "file_ref", "loose only: the NTFS file ID", nullptr, "with size and write_time, how `skqe assets sync` tells a file changed"},
    {"files", "write_time", "loose only: the last-write time in 100 ns units (FILETIME)", nullptr, nullptr},
    {"archives", "file_id", "the archive's files row", "files.file_id", nullptr},
    {"archives", "version", "103 / 104 / 105", nullptr, nullptr},
    {"archives", "flags", "archive flags", nullptr, nullptr},
    {"archives", "file_flags", "content types: 1 meshes, 2 textures, 4 menus, 8 sounds, 16 voices, 32 shaders, 64 trees, 128 fonts, 256 misc", nullptr, nullptr},
    {"archives", "file_count", "packed files", nullptr, nullptr},
    {"archives", "compressed", "1 = files are compressed by default", nullptr, nullptr},
    {"archives", "loaded_by", "ini | plugin | NULL (not loaded)", nullptr, nullptr},
    {"archives", "plugin", "the plugin that loads it", nullptr, nullptr},
    {"archives", "load_rank", "order among loaded archives; higher wins", nullptr, nullptr},
    {"dds", "format", "BC1..BC7, R8G8B8A8, ...; a FourCC or 'DXGI n' when not in the list", nullptr, nullptr},
    {"dds", "dxgi", "DXGI_FORMAT number (DX10 headers only)", nullptr, nullptr},
    {"tga", "image_type", "1/2/3 plain, 9/10/11 RLE", nullptr, nullptr},
    {"nif", "version", "\"20.2.0.7\"", nullptr, nullptr},
    {"nif", "bs_version", "Bethesda header version (83 LE, 100 LE and vanilla SE, 130 FO4)", nullptr, "not the game: see game"},
    {"nif", "shape_count", "geometry blocks (BSTriShape family, NiTriShape, NiTriStrips)", nullptr, nullptr},
    {"nif", "vertex_count", "every shape's vertices (skinned SE shapes: from the skin partition); NULL when a shape's layout did not check out", nullptr, nullptr},
    {"nif", "triangle_count", "every shape's triangles, same rules as vertex_count", nullptr, nullptr},
    {"nif", "skin_strips", "1 = a skin partition stores strips, which SE cannot use (CAO converts them)", nullptr, nullptr},
    {"nif", "unread_shapes", "shapes whose layout did not check out; vertex_count and triangle_count are NULL when this is not 0", nullptr, nullptr},
    {"nif", "game", "le | se | both | unknown, by Cathedral Assets Optimizer's rule: se = BSTriShape family; le = strips (NiTriStrips or skin-partition strips), which SE cannot use; both = NiTriShape without strips, or no geometry", nullptr, nullptr},
    {"nif_textures", "file_id", "the mesh", "files.file_id", nullptr},
    {"nif_textures", "idx", "position within the mesh", nullptr, nullptr},
    {"nif_textures", "block", "BSShaderTextureSet | BSEffectShaderProperty | BSSkyShaderProperty | NiSourceTexture", nullptr, nullptr},
    {"nif_textures", "slot", "position in the texture set (0 diffuse, 1 normal, 2 glow, 3 height, 4 environment, 5 env mask, 6 multilayer, 7 specular / back light); effect shader: 0 source, 1 greyscale; sky shader and NiSourceTexture: 0", nullptr, nullptr},
    {"nif_textures", "texture", "the plain normalized path, as in paths, under textures\\ (a name that does not normalize: what the file says, lower case)", nullptr, "joins paths.path; WHERE texture = 'textures\\x\\y.dds' or WHERE name = 'y.dds', no LIKE"},
    {"nif_textures", "path_id", "NULL when no such file exists anywhere", "paths.path_id", nullptr},
    {"nif_textures", "raw", "the name as the mesh stores it", nullptr, nullptr},
    {"nif_textures", "name", "the file name alone, lower case (indexed)", nullptr, nullptr},
    {"nif_refs", "idx", "position within the mesh", nullptr, nullptr},
    {"nif_refs", "block", "BSBehaviorGraphExtraData | NiStringExtraData", nullptr, nullptr},
    {"nif_refs", "field", "the extra data's name (BODYTRI, HDT Skinned Mesh Physics Object, ...)", nullptr, nullptr},
    {"nif_refs", "kind", "nif | texture | animation | other", nullptr, nullptr},
    {"nif_refs", "raw", "the name as the mesh stores it", nullptr, nullptr},
    {"nif_refs", "path", "the plain normalized path (meshes\\... for a behaviour graph, .tri, .nif; textures\\...; Data-relative for an .xml)", nullptr, "joins paths.path"},
    {"nif_refs", "name", "the file name alone, lower case (indexed)", nullptr, nullptr},
    {"nif_refs", "path_id", "NULL when no such file exists anywhere", "paths.path_id", nullptr},
    {"audio", "container", "wav | xwm | fuz", nullptr, nullptr},
    {"audio", "codec", "PCM, WMAv2, ...", nullptr, nullptr},
    {"audio", "avg_bit_rate", "bits per second", nullptr, nullptr},
    {"audio", "duration", "seconds; NULL when unknown", nullptr, nullptr},
    {"audio", "lip_size", "fuz: bytes of embedded lip data", nullptr, nullptr},
    {"audio", "lip_units", "fuz: the embedded lip block's unit count (grows with the line's length)", nullptr, nullptr},
    {"lip", "version", "always 1", nullptr, nullptr},
    {"lip", "units", "(size field - 28) / 132; grows with the line's length (unit unknown)", nullptr, nullptr},
    {"voice", "plugin", "the plugin folder in the path", nullptr, nullptr},
    {"voice", "voice_type", "the voice type folder", nullptr, nullptr},
    {"voice", "object_id", "INFO object id in that plugin (low 24 bits of the FormID in the name)", nullptr, nullptr},
    {"voice", "response", "the response number", nullptr, nullptr},
    {"facegen", "kind", "geom | tint", nullptr, nullptr},
    {"facegen", "plugin", "the plugin folder in the path", nullptr, nullptr},
    {"facegen", "object_id", "the NPC's object id (low 24 bits of the file name)", nullptr, nullptr},
    {"pex", "script_name", "the script (object) name", nullptr, nullptr},
    {"pex", "parent_script", "the script it extends; NULL when none", nullptr, nullptr},
    {"pex", "parent_path", "the file of that script: scripts\\<lower case name>.pex; NULL when none", nullptr, "joins paths.path"},
    {"pex_form_refs", "idx", "order within the script", nullptr, nullptr},
    {"pex_form_refs", "object", "the script (object) name", nullptr, nullptr},
    {"pex_form_refs", "state", "the state of the function ('' = the default state)", nullptr, nullptr},
    {"pex_form_refs", "function", "the function; Prop.get / Prop.set for a property accessor", nullptr, nullptr},
    {"pex_form_refs", "ip", "instruction number of the call", nullptr, nullptr},
    {"pex_form_refs", "callee", "Game.GetFormFromFile, Game.GetForm, Game.GetFormEx, or the wrapper called", nullptr, nullptr},
    {"pex_form_refs", "kind", "how the number is known: literal (an operand of the call) | propagated (a variable assigned a literal) | property_default (an auto property or script variable never assigned) | dynamic (computed or passed in)", nullptr, nullptr},
    {"pex_form_refs", "raw_id", "the integer as the script holds it (32 bits, the load order byte included); NULL when dynamic", nullptr, nullptr},
    {"pex_form_refs", "form_id", "raw_id & 0xFFFFFF, the id inside the plugin (a light plugin's: the low 12 bits); NULL when dynamic", nullptr, nullptr},
    {"pex_form_refs", "plugin", "the plugin file name, lower case, when the script passes a literal; NULL otherwise (GetForm and GetFormEx name none)", nullptr, nullptr},
    {"pex_form_refs", "plugin_kind", "literal | variable (computed or passed in: plugin_variable names it) | none", nullptr, nullptr},
    {"pex_form_refs", "variable", "the variable that holds the number (propagated, property_default)", nullptr, nullptr},
    {"pex_form_refs", "plugin_variable", "the variable that holds the plugin name when plugin_kind is variable", nullptr, nullptr},
    {"pex_lookups", "idx", "order within the script", nullptr, nullptr},
    {"pex_lookups", "object", "the script (object) name", nullptr, nullptr},
    {"pex_lookups", "state", "the state of the function ('' = the default state)", nullptr, nullptr},
    {"pex_lookups", "function", "the function; Prop.get / Prop.set for a property accessor", nullptr, nullptr},
    {"pex_lookups", "ip", "instruction number of the call", nullptr, nullptr},
    {"pex_lookups", "callee", "Quest.GetQuest, Keyword.GetKeyword, ...GetFormFromEditorID, Game.GetModByName, Game.GetLightModByName", nullptr, nullptr},
    {"pex_lookups", "kind", "editor_id | mod_name", nullptr, nullptr},
    {"pex_lookups", "arg", "the literal the script passes (compared without case); NULL when computed", nullptr, "forms.edid = arg for an editor_id"},
    {"hkx", "havok_version", "\"hk_2010.2.0-r1\"", nullptr, nullptr},
    {"hkx", "pointer_size", "4 or 8", nullptr, nullptr},
    {"hkx", "game", "le (4-byte pointers) | se (8)", nullptr, nullptr},
    {"hkx", "is_valid", "1 = a binary packfile the game can load", nullptr, nullptr},
    {"hkx", "content", "animation | behavior | character | project | skeleton | other", nullptr, nullptr},
    {"hkx", "duration", "animation: seconds", nullptr, nullptr},
    {"hkx", "frame_count", "spline-compressed animation: frames", nullptr, nullptr},
    {"hkx", "annotation_count", "animation: annotations (events such as weaponSwing, SoundPlay.*)", nullptr, nullptr},
    {"hkx", "variable_count", "behaviour graph: variables", nullptr, nullptr},
    {"hkx", "transform_tracks", "animation: transform tracks (bones)", nullptr, nullptr},
    {"hkx", "float_tracks", "animation: float tracks", nullptr, nullptr},
    {"hkx", "event_count", "behaviour graph: events", nullptr, nullptr},
    {"hkx", "clip_count", "behaviour graph: clip generators' animations", nullptr, nullptr},
    {"hkx", "animation_count", "character: the animations it lists", nullptr, nullptr},
    {"hkx_refs", "file_id", "the Havok file that holds the name", "files.file_id", nullptr},
    {"hkx_refs", "idx", "order within the file", nullptr, nullptr},
    {"hkx_refs", "kind", "character (a project's) | behavior (a character's root graph) | rig | ragdoll | animation (a character's list) | clip (a graph's clip generator) | behavior_ref (a graph calls another) | sequence (a .kf)", nullptr, nullptr},
    {"hkx_refs", "raw", "the name as the file stores it: relative to the project's folder, case and ..\\ as written", nullptr, nullptr},
    {"hkx_refs", "path", "project_file_id set: the plain normalized path (lower case, from Data, ..\\ resolved); NULL for the row as stored (project_file_id NULL), or when the name leaves Data", nullptr, "joins paths.path; WHERE path = 'meshes\\actors\\x\\behaviors\\xbehavior.hkx'"},
    {"hkx_refs", "name", "the file name alone, lower case (indexed)", nullptr, nullptr},
    {"hkx_refs", "path_id", "NULL when no such file exists anywhere (or path is NULL)", "paths.path_id", nullptr},
    {"hkx_refs", "project_file_id", "the project the name was resolved for: the winning .hkx project file that reaches file_id through project -> character -> behaviour; NULL = the row as stored", "files.file_id", "a behaviour graph two projects reach has a row per project (their folders differ)"},
    {"hkx_names", "idx", "order within the file", nullptr, nullptr},
    {"hkx_names", "kind", "class | annotation | event | variable | character_property | clip_animation | animation", nullptr, nullptr},
    {"hkx_names", "name", "the text (\"weaponSwing\", \"SoundPlay.FSTWalk\", \"Animations\\MT_Jump.hkx\", a class name...)", nullptr, nullptr},
    {"hkx_names", "time", "annotation: seconds into the animation (can exceed the duration in a few mod files)", nullptr, nullptr},
    {"hkx_names", "type", "variable: bool | int8 | int16 | int32 | real | pointer | vector3 | vector4 | quaternion", nullptr, nullptr},
    {"hkx_names", "track", "annotation: its transform track (0 for nearly all)", nullptr, nullptr},
    {"tri", "version", "\"FRTRI003\"", nullptr, nullptr},
    {"tri", "uv_count", "texture coordinates", nullptr, nullptr},
    {"tri", "morph_count", "difference morphs", nullptr, nullptr},
    {"tri", "modifier_count", "stat morphs", nullptr, nullptr},
    {"tri_morphs", "kind", "morph | modifier", nullptr, nullptr},
    {"tri_morphs", "name", "its name", nullptr, nullptr},
};

const char* kDefaultArchives1 =
    "Skyrim - Misc.bsa, Skyrim - Shaders.bsa, Skyrim - Interface.bsa, Skyrim - Animations.bsa, Skyrim - Meshes0.bsa, "
    "Skyrim - Meshes1.bsa, Skyrim - Sounds.bsa";
const char* kDefaultArchives2 =
    "Skyrim - Voices_en0.bsa, Skyrim - Textures0.bsa, Skyrim - Textures1.bsa, Skyrim - Textures2.bsa, Skyrim - "
    "Textures3.bsa, Skyrim - Textures4.bsa, Skyrim - Textures5.bsa, Skyrim - Textures6.bsa, Skyrim - Textures7.bsa, "
    "Skyrim - Textures8.bsa, Skyrim - Patch.bsa";

// The Documents folder (on Linux the one in the game's Proton prefix): My Games\\Skyrim Special Edition is in it.
std::wstring DocumentsDir() { return platform::GameWindowsFolder("DOCUMENTS"); }

// The ini archive lists: Skyrim.ini, then SkyrimCustom.ini overriding it
// (MO2 profile-local inis first when they exist); the vanilla list when
// neither sets them. `source` says which.
std::vector<std::string> IniArchives(const std::vector<std::wstring>& iniDirs, std::string* source) {
    std::string list1 = kDefaultArchives1, list2 = kDefaultArchives2;
    std::string from;
    for (const auto& dir : iniDirs) {
        bool any = false;
        for (const wchar_t* name : {L"Skyrim.ini", L"SkyrimCustom.ini"}) {
            std::wstring file = dir + name;
            if (!platform::Exists(file)) continue;
            any = true;
            std::string v;
            bool used = false;
            if (IniValue(file, "Archive", "sResourceArchiveList", &v)) list1 = v, used = true;
            if (IniValue(file, "Archive", "sResourceArchiveList2", &v)) list2 = v, used = true;
            if (used) from += (from.empty() ? "" : " + ") + Utf8(file);
        }
        if (any) break;  // the first folder that has inis is the one the game reads
    }
    *source = from.empty() ? "default vanilla list (no Skyrim.ini / SkyrimCustom.ini sets one)" : from;
    std::vector<std::string> out = assets::SplitArchiveList(list1);
    for (auto& n : assets::SplitArchiveList(list2)) out.push_back(n);
    return out;
}

struct Mo2Layout {
    std::wstring mods, overwrite, profileDir;
    std::vector<std::pair<std::string, int>> modlist;  // name, +1 enabled / 0 disabled; highest priority first
};

// ModOrganizer.ini's folders (custom base / mod / overwrite / profiles
// directories, %BASE_DIR%), and the profile's modlist.txt.
bool ReadMo2(const std::wstring& instance, const std::wstring& profile, Mo2Layout* out, std::string* error) {
    const Mo2Folders folders = ResolveMo2Folders(instance);
    out->mods = folders.mods;
    out->overwrite = folders.overwrite;
    out->profileDir = folders.profiles + profile + L"\\";
    if (!IsDir(out->mods)) {
        *error = "MO2: no mods folder at " + Utf8(out->mods);
        return false;
    }
    std::vector<std::string> lines;
    if (!ReadTextFile(out->profileDir + L"modlist.txt", &lines)) {
        *error = "MO2: cannot read " + Utf8(out->profileDir) + "modlist.txt";
        return false;
    }
    for (const auto& l : lines) {
        if (l.size() < 2 || l[0] == '#') continue;
        if (l[0] == '+' || l[0] == '-') out->modlist.push_back({l.substr(1), l[0] == '+' ? 1 : 0});
    }
    return true;
}

}  // namespace

bool Mo2VirtualPlugins(const std::wstring& dataIn, const std::wstring& instance, const std::wstring& profile,
                       std::vector<std::pair<std::string, std::wstring>>* plugins, std::wstring* pluginsTxt,
                       std::string* error) {
    Mo2Layout mo2;
    if (!ReadMo2(FullDir(instance), profile, &mo2, error)) return false;
    // name (lower) -> priority, name, file; a higher priority replaces.
    std::unordered_map<std::string, std::tuple<int64_t, std::string, std::wstring>> top;
    auto scan = [&](const std::wstring& dir, int64_t priority) {
        std::vector<platform::DirEntry> entries;
        if (!platform::ListMatching(dir + L"*", &entries)) return;
        for (const auto& fd : entries) {
            if (fd.isDir) continue;
            const std::string name = Utf8(fd.name);
            const std::string ext = assets::SplitPath(Lower(name)).ext;
            if (ext != "esm" && ext != "esp" && ext != "esl") continue;
            auto& slot = top[Lower(name)];
            if (std::get<2>(slot).empty() || priority > std::get<0>(slot)) slot = {priority, name, dir + fd.name};
        }
    };
    scan(FullDir(dataIn), 0);
    const int64_t n = static_cast<int64_t>(mo2.modlist.size());
    for (int64_t i = 0; i < n; ++i)
        if (mo2.modlist[i].second == 1) scan(mo2.mods + Widen(mo2.modlist[i].first) + L"\\", n - i);  // MO2's folders end in a backslash
    if (IsDir(mo2.overwrite)) scan(mo2.overwrite, n + 1);
    plugins->clear();
    for (const auto& kv : top) plugins->push_back({std::get<1>(kv.second), std::get<2>(kv.second)});
    std::sort(plugins->begin(), plugins->end(), [](const auto& a, const auto& b) { return Lower(a.first) < Lower(b.first); });
    const std::wstring txt = mo2.profileDir + L"plugins.txt";
    *pluginsTxt = platform::Exists(txt) ? txt : std::wstring();
    return true;
}

bool LoadedArchiveRanks(const std::wstring& dataIn, const std::wstring& loadOrderFile,
                        std::unordered_map<std::string, int>* ranks, std::string* error) {
    const std::wstring data = FullDir(dataIn);
    BuildOptions lo;
    lo.data = data;
    lo.loadOrderFile = loadOrderFile;
    std::string err;
    const std::vector<std::string> order = LoadOrder(lo, nullptr, &err);
    if (!err.empty()) {
        *error = err;
        return false;
    }
    std::vector<std::string> names;
    std::vector<platform::DirEntry> bsas;
    platform::ListMatching(data + L"*.bsa", &bsas);
    for (const auto& fd : bsas)
        if (!fd.isDir) names.push_back(Utf8(fd.name));
    std::vector<std::wstring> iniDirs;
    const std::wstring docs = DocumentsDir();
    if (!docs.empty()) iniDirs.push_back(docs + L"\\My Games\\Skyrim Special Edition\\");
    std::string source;
    for (const auto& a : assets::PlanArchives(names, IniArchives(iniDirs, &source), order)) (*ranks)[Lower(a.name)] = a.rank;
    return true;
}

std::vector<std::pair<std::string, std::string>> AssetExtras() {
    std::vector<std::pair<std::string, std::string>> out;
    for (const auto& e : kAssetExtras) out.push_back({e.name, e.description});
    return out;
}

namespace assets {

std::vector<ArchiveLoad> PlanArchives(const std::vector<std::string>& archivesInData,
                                      const std::vector<std::string>& iniList,
                                      const std::vector<std::string>& loadOrder) {
    std::unordered_map<std::string, size_t> byLower;
    for (size_t i = 0; i < archivesInData.size(); ++i) byLower.emplace(Lower(archivesInData[i]), i);
    std::vector<ArchiveLoad> out;
    std::set<size_t> loaded;
    auto claim = [&](const std::string& name, const char* by, const std::string& plugin) {
        auto it = byLower.find(Lower(name));
        if (it == byLower.end() || !loaded.insert(it->second).second) return;
        out.push_back({archivesInData[it->second], by, plugin, static_cast<int>(out.size())});
    };
    for (const auto& n : iniList) claim(n, "ini", "");
    for (const auto& p : loadOrder) {
        size_t dot = p.rfind('.');
        std::string base = dot == std::string::npos ? p : p.substr(0, dot);
        claim(base + ".bsa", "plugin", p);
        claim(base + " - Textures.bsa", "plugin", p);
    }
    return out;
}

// src/asset_facts.h: the reading above, for other writers of the same facts.
// (build-assets also reads .btr / .bto, which these never did: no reader for them here.)
bool HasFactReader(const std::string& ext) { return ext != "btr" && ext != "bto" && BytesNeeded(ext) > 0; }
size_t FactProbeBytes(const std::string& ext) { return HasFactReader(ext) ? BytesNeeded(ext) : 0; }
size_t FactMaxBytes(const std::string& ext) {
    if (ext == "nif") return asset::kNifMaxBytes;
    if (ext == "wav" || ext == "xwm" || ext == "fuz") return kAudioMax;
    return FactProbeBytes(ext);
}
// The rows of schema 6 only, in schema 6's columns: the tables and columns later schemas of build-assets added are left out,
// so a writer that copies these rows by position gets what it always got.
std::string ReadFileFacts(const std::string& ext, const uint8_t* d, size_t n, bool whole, bool textures,
                          std::vector<FactRow>* rows, bool* more, bool full) {
    std::vector<TableRow> got;
    std::string error = ReadFacts(0, ext, d, n, whole, textures, &got, more, full);
    for (auto& t : got) {
        if (!full) {
            if (kLegacyColumns[t.table] == 0) continue;
            t.cells.resize(static_cast<size_t>(kLegacyColumns[t.table]));
        }
        rows->push_back({kTableNames[t.table], std::move(t.cells)});
    }
    return error;
}

}  // namespace assets

namespace {

using Clock = std::chrono::steady_clock;

// Progress lines with the time since the start, as the build prints them.
struct Log {
    bool quiet = false;
    std::vector<std::string>* sink = nullptr;  // AssetOptions::phaseLog
    Clock::time_point t0 = Clock::now();
    void operator()(const char* fmt, ...) const {
        if (quiet && !sink) return;
        double s = std::chrono::duration<double>(Clock::now() - t0).count();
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
        if (!quiet) fprintf(stderr, "%s%s\n", head, body.c_str());
        if (sink) {
            static std::mutex lock;
            std::lock_guard<std::mutex> g(lock);
            sink->push_back(head + body);
        }
    }
};

// Everything a build derives from its inputs before it reads a file: the
// roots, every loose file stored (with in_data), the load order and which
// archives load. Build and sync share it, so both see the same thing.
struct Scan {
    std::wstring data, stagingRoot, loadOrderFile;  // loadOrderFile: the one used ('' = every plugin)
    bool isMo2 = false, virtualData = false;
    int64_t hardlinks = 0;
    std::set<std::string> extras;
    int threads = 1;
    std::vector<Root> roots;   // ids 1..n
    std::vector<Loose> files;  // root order; dbId not set
    std::unordered_map<size_t, ArchivePlanEntry> plan;
    size_t order = 0;          // plugins in the load order
    std::string orderPlugins;  // the plugin files of the load order, one "name|size|mtime" line each (skqe_meta.load_order_plugins)
    size_t archivesInData = 0;
    std::string iniSource;
};

int ScanInputs(const AssetOptions& opt, const Log& say, Scan* s, std::string* error) {
    for (const auto& e : kAssetExtras) s->extras.insert(e.name);
    for (const auto& k : opt.skip) {
        if (!s->extras.count(k)) {
            *error = "--skip: '" + k + "' is not an extra (skqe build-assets --help lists them)";
            return 2;
        }
        s->extras.erase(k);
    }
    if (!opt.mo2.empty() && !opt.staging.empty()) {
        *error = "give --staging or --mo2, not both (MO2's mods folder is its staging)";
        return 2;
    }
    if (!opt.mo2.empty() && opt.profile.empty()) {
        *error = "--mo2 needs --profile";
        return 2;
    }
    const std::wstring data = FullDir(opt.data);
    s->data = data;
    if (!IsDir(data)) {
        *error = "no Data folder at " + Utf8(data);
        return 1;
    }

    // Roots: Data first, then staging folders (by name) or MO2 mods.
    std::vector<Root>& roots = s->roots;
    {
        Root d;
        d.kind = "data";
        d.name = "Data";
        d.path = data;
        roots.push_back(d);
    }
    Mo2Layout mo2;
    const bool isMo2 = !opt.mo2.empty();
    s->isMo2 = isMo2;
    std::wstring stagingRoot;
    std::string manager;
    if (isMo2) {
        if (!ReadMo2(opt.mo2, opt.profile, &mo2, error)) return 1;
        stagingRoot = mo2.mods;
        manager = "mo2";
    } else if (!opt.staging.empty()) {
        stagingRoot = FullDir(opt.staging);
        if (!IsDir(stagingRoot)) {
            *error = "no staging folder at " + Utf8(stagingRoot);
            return 1;
        }
        if (platform::Exists(stagingRoot + L"__vortex_staging_folder"))
            manager = "vortex";
    }
    s->stagingRoot = stagingRoot;
    if (!stagingRoot.empty()) {
        std::vector<std::wstring> names;
        std::vector<platform::DirEntry> entries;
        platform::ListMatching(stagingRoot + L"*", &entries);
        for (const auto& fd : entries)
            if (fd.isDir) names.push_back(fd.name);
        std::sort(names.begin(), names.end(), [](const std::wstring& a, const std::wstring& b) {
            return platform::CompareIgnoreCase(a, b) < 0;
        });
        std::unordered_map<std::string, std::pair<int, int64_t>> order;  // lower name -> enabled, priority
        for (size_t i = 0; i < mo2.modlist.size(); ++i)
            order[Lower(mo2.modlist[i].first)] = {mo2.modlist[i].second,
                                                  static_cast<int64_t>(mo2.modlist.size() - i)};
        for (const auto& n : names) {
            Root r;
            r.kind = "staging";
            r.name = Utf8(n);
            r.path = stagingRoot + n + L"\\";
            r.manager = manager;
            if (isMo2) {
                auto it = order.find(Lower(r.name));
                r.enabled = it != order.end() ? it->second.first : 0;
                if (it != order.end()) r.priority = it->second.second, r.hasPriority = true;
            }
            roots.push_back(r);
        }
        if (isMo2 && IsDir(mo2.overwrite)) {
            Root o;
            o.kind = "overwrite";
            o.name = "Overwrite";
            o.path = mo2.overwrite;
            o.manager = "mo2";
            o.enabled = 1;
            o.priority = static_cast<int64_t>(mo2.modlist.size()) + 1;
            o.hasPriority = true;
            roots.push_back(o);
        }
    }
    for (size_t i = 0; i < roots.size(); ++i) roots[i].id = static_cast<int64_t>(i) + 1;
    const int threads = opt.threads > 0 ? opt.threads
                                        : std::max(1, static_cast<int>(std::thread::hardware_concurrency()) - 1);
    s->threads = threads;

    // Phase 1: walk every root, folders in parallel.
    std::vector<std::vector<Loose>> walked(roots.size());
    {
        std::atomic<int64_t> reparse{0};
        WalkRoots(&roots, threads, &walked, &reparse);
        int64_t total = 0;
        for (const auto& w : walked) total += static_cast<int64_t>(w.size());
        say("walked %zu roots: %lld files%s", roots.size(), static_cast<long long>(total),
            reparse ? (", " + std::to_string(reparse.load()) + " linked folders not followed").c_str() : "");
        int64_t skipped = 0, skippedSize = 0;
        for (const auto& r : roots) {
            skipped += r.skippedFiles;
            skippedSize += r.skippedSize;
        }
        if (skipped)
            say("skipped vortex bookkeeping: %lld files (%.1f MB)", static_cast<long long>(skipped),
                static_cast<double>(skippedSize) / 1048576.0);
        if (!roots[0].walkError.empty()) {
            *error = "cannot read the Data folder";
            return 1;
        }
    }

    // Phase 2: in_data. A staging file that is the same physical file as the
    // Data file at its path (hardlink: same volume and file ID) is stored once,
    // with its staging root. Unmatched Data files keep the Data root.
    int64_t hardlinks = 0;
    std::vector<char> claimed(walked[0].size(), 0);
    {
        // Data's files are sorted by path (the walk sorts them).
        const std::vector<Loose>& dataFiles = walked[0];
        for (size_t r = 1; r < roots.size(); ++r) {
            for (auto& f : walked[r]) {
                auto it = std::lower_bound(dataFiles.begin(), dataFiles.end(), f.path,
                                           [](const Loose& a, const std::string& p) { return a.path < p; });
                if (it == dataFiles.end() || it->path != f.path) continue;
                const size_t k = static_cast<size_t>(it - dataFiles.begin());
                if (claimed[k]) continue;
                const Loose& d = *it;
                if (d.fileId == f.fileId && roots[0].volume == roots[r].volume && d.fileId != 0) {
                    claimed[k] = 1;
                    f.inData = true;
                    ++hardlinks;
                }
            }
        }
        for (auto& f : walked[0]) f.inData = true;
    }
    s->hardlinks = hardlinks;
    // MO2 with nothing deployed: the virtual Data is the enabled roots by
    // priority over the real Data; the top copy of each path is in_data.
    const bool virtualData = isMo2 && hardlinks == 0;
    s->virtualData = virtualData;
    if (virtualData) {
        std::unordered_map<std::string, std::pair<int64_t, Loose*>> top;
        for (size_t r = 0; r < roots.size(); ++r) {
            if (r > 0 && roots[r].enabled != 1) continue;
            const int64_t pri = r == 0 ? LLONG_MIN : roots[r].hasPriority ? roots[r].priority : LLONG_MIN + 1;
            for (auto& f : walked[r]) {
                f.inData = false;
                auto& slot = top[f.path];
                if (!slot.second || pri > slot.first) slot = {pri, &f};
            }
        }
        for (auto& kv : top) kv.second.second->inData = true;
    } else if (isMo2) {
        say("warning: MO2 files are deployed in Data (%lld hardlinks): winners from Data, not the profile",
            static_cast<long long>(hardlinks));
    }

    // One list of every loose file stored, in root order.
    std::vector<Loose>& files = s->files;
    {
        size_t n = 0;
        for (const auto& w : walked) n += w.size();
        files.reserve(n);
        for (size_t r = 0; r < walked.size(); ++r) {
            for (size_t i = 0; i < walked[r].size(); ++i) {
                if (r == 0 && claimed[i]) continue;
                files.push_back(std::move(walked[r][i]));
            }
            std::vector<Loose>().swap(walked[r]);
        }
    }
    say("in_data: %lld staging files hardlinked to Data%s", static_cast<long long>(hardlinks),
        virtualData ? "; MO2 virtual Data" : "");

    // The load order (plugins in the visible Data) and which archives load.
    BuildOptions lo;
    lo.data = data;
    lo.loadOrderFile = opt.loadOrderFile;
    if (lo.loadOrderFile.empty() && isMo2 &&
        platform::Exists(mo2.profileDir + L"plugins.txt"))
        lo.loadOrderFile = mo2.profileDir + L"plugins.txt";
    s->loadOrderFile = lo.loadOrderFile;
    std::vector<std::pair<std::string, std::wstring>> present;
    std::vector<std::string> archiveNames;
    std::vector<size_t> archiveIdx;
    for (size_t i = 0; i < files.size(); ++i) {
        const Loose& f = files[i];
        if (!f.inData || f.topName.empty()) continue;
        const std::string ext = assets::SplitPath(f.path).ext;
        if (ext == "esm" || ext == "esp" || ext == "esl")
            present.push_back({f.topName, roots[f.root].path + Widen(f.topName)});
        if (ext == "bsa") {
            archiveNames.push_back(f.topName);
            archiveIdx.push_back(i);
        }
    }
    std::string loErr;
    std::vector<std::string> order = LoadOrder(lo, virtualData ? &present : nullptr, &loErr);
    if (!loErr.empty()) {
        *error = loErr;
        return 1;
    }
    s->order = order.size();
    {
        // What check-assets compares with the plugin database's own plugins table: the same plugins, in the same order, as the
        // same files (size and write time in unix seconds, as build-db stores them). "-" for a plugin with no file in Data.
        std::unordered_map<std::string, const Loose*> byName;
        for (const Loose& f : files) {
            if (!f.inData || f.topName.empty()) continue;
            const std::string ext = assets::SplitPath(f.path).ext;
            if (ext == "esm" || ext == "esp" || ext == "esl") byName[Lower(f.topName)] = &f;
        }
        // The size and write time come from the plugin FILE (db_util.h ReadPluginFileStamp, the helper build-db's ReadHeader uses too), not
        // from the directory listing the walk made: a hard link's other names (a Vortex staging copy) can keep a stale size and time in
        // their directory entries after the file was rewritten through the Data name. The path is the one the game loads: the Data
        // folder (a staging copy and its Data name are one file), or the winning root's own path in an MO2 virtual Data.
        for (const std::string& name : order) {
            auto it = byName.find(Lower(name));
            std::string cells = "-|-";
            if (it != byName.end()) {
                const Loose& f = *it->second;
                const std::wstring path = (virtualData ? roots[f.root].path : roots[0].path) + Widen(f.topName);
                PluginFileStamp stamp;
                if (ReadPluginFileStamp(LongPath(path), &stamp)) cells = std::to_string(stamp.size) + "|" + std::to_string(stamp.mtime);
            }
            s->orderPlugins += Lower(name) + "|" + cells + "\n";
        }
    }
    std::vector<std::wstring> iniDirs;
    if (isMo2) iniDirs.push_back(mo2.profileDir);
    const std::wstring docs = DocumentsDir();
    if (!docs.empty()) iniDirs.push_back(docs + L"\\My Games\\Skyrim Special Edition\\");
    std::vector<std::string> iniList = IniArchives(iniDirs, &s->iniSource);
    {
        std::unordered_map<std::string, size_t> byName;
        for (size_t k = 0; k < archiveNames.size(); ++k) byName[Lower(archiveNames[k])] = archiveIdx[k];
        for (const auto& a : assets::PlanArchives(archiveNames, iniList, order))
            s->plan[byName.at(Lower(a.name))] = {a.loadedBy, a.plugin, a.rank};
    }
    s->archivesInData = archiveNames.size();
    say("load order: %zu plugins; %zu of %zu archives in Data load (archive lists: %s)", order.size(), s->plan.size(),
        archiveNames.size(), s->iniSource.c_str());
    return 0;
}

const char* const kDetailTables[] = {"archives", "dds", "tga", "nif", "nif_textures", "nif_refs", "audio", "lip", "voice",
                                     "facegen", "pex", "pex_form_refs", "pex_lookups", "hkx", "hkx_names", "hkx_refs", "tri", "tri_morphs"};

// Writes file rows (interning their paths) and detail rows, on one thread.
// A build starts with no paths; a sync looks existing ones up and numbers
// new ones after the highest, remembering which it added and touched.
struct AssetWriter {
    Db* db = nullptr;
    Stmt insPath, insFile, insVoice, insFace, findPath;
    std::vector<Stmt> insTable;
    std::unordered_map<std::string, int64_t> pathIds;
    int64_t nextPathId = 1;
    bool sync = false;
    std::vector<std::string> newPaths;   // sync: paths added
    std::vector<int64_t> touchedPaths;   // sync: path of every row written
    int64_t fileRows = 0, errors = 0, detailRows = 0;
    std::string firstError;

    bool Prepare(std::string* error) {
        insPath.st = db->Prepare("INSERT INTO paths VALUES(?,?,?,?,?,?)", error);
        insFile.st = db->Prepare("INSERT INTO files VALUES(?,?,?,?,?,?,?,?,0,?,?,?,?)", error);
        insVoice.st = db->Prepare("INSERT INTO voice VALUES(?,?,?,?,?)", error);
        insFace.st = db->Prepare("INSERT INTO facegen VALUES(?,?,?,?)", error);
        if (!insPath.st || !insFile.st || !insVoice.st || !insFace.st) return false;
        if (sync && !(findPath.st = db->Prepare("SELECT path_id FROM paths WHERE path = ?", error))) return false;
        insTable.resize(kTableCount);
        for (int t = 0; t < kTableCount; ++t) {
            std::string sql = std::string("INSERT INTO ") + kTableNames[t] + " VALUES(";
            for (int c = 0; c < kTableColumns[t]; ++c) sql += c ? ",?" : "?";
            insTable[t].st = db->Prepare((sql + ")").c_str(), error);
            if (!insTable[t].st) return false;
        }
        return true;
    }

    int64_t PathId(const std::string& path) {
        auto it = pathIds.find(path);
        if (it != pathIds.end()) return it->second;
        if (sync) {
            findPath.Text(1, path);
            int64_t id = 0;
            if (sqlite3_step(findPath.st) == SQLITE_ROW) id = sqlite3_column_int64(findPath.st, 0);
            sqlite3_reset(findPath.st);
            if (id) return pathIds.emplace(path, id).first->second;
        }
        const int64_t id = nextPathId++;
        pathIds.emplace(path, id);
        if (sync) newPaths.push_back(path);
        assets::PathParts pp = assets::SplitPath(path);
        insPath.Int(1, id).Text(2, path).Text(3, pp.dir).Text(4, pp.name).Text(5, pp.ext).Text(6, assets::PathKind(path));
        if (!insPath.Run() && firstError.empty()) firstError = db->Message();
        return id;
    }

    // One file row, and the facts its path alone gives (voice, FaceGen).
    void WriteFile(const FileRow& f) {
        const int64_t pathId = PathId(f.path);
        if (sync) touchedPaths.push_back(pathId);
        insFile.Int(1, f.id).Int(2, pathId).Int(3, f.root);
        if (f.archive < 0) insFile.Null(4);
        else insFile.Int(4, f.archive);
        insFile.Int(5, f.size);
        if (f.packed < 0) insFile.Null(6);
        else insFile.Int(6, f.packed);
        if (f.mtime < 0 || f.archive >= 0) insFile.Null(7);
        else insFile.Int(7, f.mtime);
        insFile.Int(8, f.inData);
        if (f.hash.empty()) insFile.Null(9);
        else insFile.Blob(9, f.hash);
        if (f.error.empty()) insFile.Null(10);
        else insFile.Text(10, f.error), ++errors;
        if (f.hasStamp && f.archive < 0) insFile.Int(11, f.fileRef).Int(12, f.writeTime);
        else insFile.Null(11).Null(12);
        if (!insFile.Run() && firstError.empty()) firstError = db->Message();
        ++fileRows;
        if (f.path.compare(0, 12, "sound\\voice\\") == 0) {
            assets::VoicePath v;
            if (assets::ParseVoicePath(f.path, &v))
                insVoice.Int(1, f.id).Text(2, v.plugin).Text(3, v.voiceType).Int(4, v.objectId).Int(5, v.response).Run();
        } else if (f.path.find("facegendata\\") != std::string::npos) {
            assets::FaceGenPath g;
            if (assets::ParseFaceGenPath(f.path, &g)) insFace.Int(1, f.id).Text(2, g.kind).Text(3, g.plugin).Int(4, g.objectId).Run();
        }
    }

    void WriteRow(const TableRow& r) {
        if (!BindRun(insTable[r.table].st, r.cells) && firstError.empty())
            firstError = std::string(kTableNames[r.table]) + ": " + db->Message();
        ++detailRows;
    }
};

// The path a name resolves to for a project's folder: lower case, backslashes, "." and ".." applied, as paths.path writes it.
// Empty when the name leaves the Data folder (more ".." than folders).
std::string ResolveBeside(const std::string& dir, const std::string& raw) {
    std::vector<std::string> parts;
    auto walk = [&](const std::string& text, bool name) {
        size_t a = 0;
        while (a <= text.size()) {
            size_t b = text.find('\\', a);
            if (b == std::string::npos) b = text.size();
            const std::string seg = text.substr(a, b - a);
            a = b + 1;
            if (seg.empty() || seg == ".") continue;
            if (seg == "..") {
                if (parts.empty()) return false;
                parts.pop_back();
            } else {
                parts.push_back(seg);
            }
            (void)name;
        }
        return true;
    };
    if (!walk(dir, false) || !walk(LooseName(raw), true)) return {};
    std::string out;
    for (const auto& p : parts) out += (out.empty() ? "" : "\\") + p;
    return out;
}

// hkx_refs rows with project_file_id set: for every winning project file, the files it reaches through project -> character ->
// behaviour (-> the behaviours that call), each name of each of them resolved against the project's folder. A file two projects
// reach gets a row per project. The rows as stored (project_file_id NULL) are left as they are. Run after the winners are known;
// a sync runs it again over everything (it reads the database only, no file).
bool BuildHkxRefs(Db& db, std::string* error) {
    if (!db.Exec("DELETE FROM hkx_refs WHERE project_file_id IS NOT NULL;", error)) return false;
    struct Link {
        int64_t idx;
        std::string kind, raw, name;
    };
    std::unordered_map<std::string, int64_t> byPath;  // winning hkx files: path -> file_id
    std::unordered_map<int64_t, std::string> pathOf;
    std::vector<int64_t> projects;
    {
        Stmt q{db.Prepare("SELECT f.file_id, p.path, h.content FROM files f JOIN paths p ON p.path_id = f.path_id "
                          "JOIN hkx h ON h.file_id = f.file_id WHERE f.is_winner = 1 ORDER BY f.file_id", error)};
        if (!q.st) return false;
        while (sqlite3_step(q.st) == SQLITE_ROW) {
            const int64_t id = sqlite3_column_int64(q.st, 0);
            const std::string path = reinterpret_cast<const char*>(sqlite3_column_text(q.st, 1));
            const char* content = reinterpret_cast<const char*>(sqlite3_column_text(q.st, 2));
            byPath[path] = id;
            pathOf[id] = path;
            if (content && !strcmp(content, "project")) projects.push_back(id);
        }
    }
    if (projects.empty()) return true;
    std::unordered_map<int64_t, std::vector<Link>> links;
    {
        Stmt q{db.Prepare("SELECT file_id, idx, kind, raw, name FROM hkx_refs WHERE project_file_id IS NULL ORDER BY file_id, idx", error)};
        if (!q.st) return false;
        while (sqlite3_step(q.st) == SQLITE_ROW) {
            const int64_t id = sqlite3_column_int64(q.st, 0);
            if (!pathOf.count(id)) continue;  // a copy that loses
            links[id].push_back({sqlite3_column_int64(q.st, 1), reinterpret_cast<const char*>(sqlite3_column_text(q.st, 2)),
                                 reinterpret_cast<const char*>(sqlite3_column_text(q.st, 3)),
                                 reinterpret_cast<const char*>(sqlite3_column_text(q.st, 4))});
        }
    }
    Stmt ins{db.Prepare("INSERT INTO hkx_refs(file_id, idx, kind, raw, path, name, path_id, project_file_id) VALUES(?,?,?,?,?,?,NULL,?)", error)};
    if (!ins.st) return false;
    for (const int64_t project : projects) {
        const std::string& ppath = pathOf[project];
        const size_t slash = ppath.rfind('\\');
        const std::string dir = slash == std::string::npos ? "" : ppath.substr(0, slash);
        std::vector<int64_t> queue{project};
        std::set<int64_t> seen{project};
        for (size_t q = 0; q < queue.size(); ++q) {
            const int64_t file = queue[q];
            auto it = links.find(file);
            if (it == links.end()) continue;
            for (const Link& l : it->second) {
                const std::string path = ResolveBeside(dir, l.raw);
                ins.Int(1, file).Int(2, l.idx).Text(3, l.kind).Text(4, l.raw);
                if (path.empty()) ins.Null(5);
                else ins.Text(5, path);
                ins.Text(6, l.name).Int(7, project).Run();
                if (path.empty() || (l.kind != "character" && l.kind != "behavior" && l.kind != "behavior_ref")) continue;
                auto target = byPath.find(path);
                if (target != byPath.end() && seen.insert(target->second).second) queue.push_back(target->second);
            }
        }
    }
    return db.Exec("UPDATE hkx_refs SET path_id = (SELECT p.path_id FROM paths p WHERE p.path = hkx_refs.path) WHERE path IS NOT NULL;", error);
}

// Reads the loose files `which` (indexes into s.files, dbId set) and writes
// their rows: files with no reader (and no hash wanted) directly, the rest
// by the read workers (archives first, then largest first); packed files
// take ids from firstPackedId on. False when a row could not be written.
bool ReadAndWrite(const Scan& s, const std::vector<size_t>& which, bool hash, int64_t firstPackedId, AssetWriter* w,
                  const Log& say, bool quiet, std::string* error) {
    std::vector<size_t> work;
    std::vector<char> isArchive(s.files.size(), 0);
    size_t archives = 0;
    for (size_t i : which) {
        const std::string ext = assets::SplitPath(s.files[i].path).ext;
        if (ext == "bsa") isArchive[i] = 1, ++archives;
        if (isArchive[i] || hash || BytesNeeded(ext)) work.push_back(i);
        else w->WriteFile(LooseRow(s.files[i], s.roots[s.files[i].root].id));
    }
    std::sort(work.begin(), work.end(), [&](size_t a, size_t b) {
        if (isArchive[a] != isArchive[b]) return isArchive[a] > isArchive[b];
        return s.files[a].size > s.files[b].size;
    });
    std::atomic<int64_t> nextFileId{firstPackedId};
    Shared sh{&s.roots, &s.files, &s.plan, hash, s.extras.count("nif_textures") != 0, &nextFileId};
    const int workers = std::max(1, std::min<int>(s.threads, static_cast<int>(work.size())));
    AssetQueue queue;
    queue.SetProducers(workers);
    std::atomic<size_t> nextWork{0};
    std::vector<std::thread> pool;
    for (int t = 0; t < workers; ++t) {
        pool.emplace_back([&] {
            platform::LowerThreadPriority();
            AssetBatch batch;
            for (size_t k; (k = nextWork++) < work.size();) {
                const size_t i = work[k];
                // A file that cannot be read is recorded with the reason;
                // it never takes the build (or the process) down.
                std::string failure;
                try {
                    if (isArchive[i]) ProcessArchive(sh, i, &batch, &queue);
                    else ProcessLoose(sh, i, &batch);
                } catch (const std::exception& e) {
                    failure = e.what();
                } catch (...) {
                    failure = "unexpected error";
                }
                if (!failure.empty()) {
                    bool have = false;
                    for (auto& fr : batch.files)
                        if (fr.id == s.files[i].dbId) fr.error = "failed while reading: " + failure, have = true;
                    if (!have) {
                        FileRow row = LooseRow(s.files[i], s.roots[s.files[i].root].id);
                        row.error = "failed while reading: " + failure;
                        batch.files.push_back(std::move(row));
                    }
                }
                FlushIfFull(&batch, &queue);
            }
            if (batch.Size()) queue.Push(std::move(batch));
            queue.ProducerDone();
        });
    }
    if (!work.empty()) say("reading %zu files (%zu archives) with %d threads", work.size(), archives, workers);
    AssetBatch b;
    auto lastReport = Clock::now();
    while (queue.Pop(&b)) {
        for (const auto& f : b.files) w->WriteFile(f);
        for (const auto& r : b.rows) w->WriteRow(r);
        if (!quiet && Clock::now() - lastReport > std::chrono::seconds(30)) {
            lastReport = Clock::now();
            say("  %lld file rows, %zu/%zu work items started", static_cast<long long>(w->fileRows),
                std::min(nextWork.load(), work.size()), work.size());
        }
    }
    for (auto& t : pool) t.join();
    if (!w->firstError.empty()) {
        *error = w->firstError;
        return false;
    }
    return true;
}

// skqe_meta rows that describe the inputs and the counts (all but
// schema_version, built_by, built_at).
std::vector<std::pair<std::string, std::string>> InputMeta(const AssetOptions& opt, const Scan& s) {
    std::string skipped;
    for (const auto& e : kAssetExtras)
        if (!s.extras.count(e.name)) skipped += (skipped.empty() ? "" : ",") + std::string(e.name);
    return {
        {"sqlite_version", sqlite3_libversion()},
        {"data_dir", Utf8(s.data)},
        {"staging_root", s.isMo2 ? "" : Utf8(s.stagingRoot)},
        {"mo2_instance", s.isMo2 ? Utf8(FullDir(opt.mo2)) : ""},
        {"mo2_profile", s.isMo2 ? Utf8(opt.profile) : ""},
        {"mo2_virtual_data", s.virtualData ? "1" : "0"},
        {"load_order_option", opt.loadOrderFile.empty() ? "" : Utf8(opt.loadOrderFile)},
        {"load_order_source", !s.loadOrderFile.empty() ? Utf8(s.loadOrderFile) : "every plugin in Data"},
        {"load_order_count", std::to_string(s.order)},
        {"load_order_plugins", s.orderPlugins},
        {"archive_list_source", s.iniSource},
        {"hashed", opt.hash ? "1" : "0"},
        {"hardlink_matches", std::to_string(s.hardlinks)},
        {"count_roots", std::to_string(s.roots.size())},
        {"modules_not_built", skipped},
    };
}

bool InsertRoot(Stmt& st, const Root& r) {
    st.Int(1, r.id).Text(2, r.kind).Text(3, r.name).Text(4, Utf8(r.path));
    if (r.manager.empty()) st.Null(5);
    else st.Text(5, r.manager);
    if (r.enabled < 0) st.Null(6);
    else st.Int(6, r.enabled);
    if (r.hasPriority) st.Int(7, r.priority);
    else st.Null(7);
    st.Int(8, r.fileCount).Int(9, r.totalSize).Int(10, r.maxMtime);
    return st.Run();
}

// The winner query restricted to the paths in temp.sync_paths.
const char kWinnersFor[] = R"SQL(
UPDATE files SET is_winner = 0 WHERE is_winner <> 0 AND path_id IN (SELECT path_id FROM temp.sync_paths);
UPDATE files SET is_winner = 1 WHERE file_id IN (
  SELECT file_id FROM (
    SELECT f.file_id,
           ROW_NUMBER() OVER (PARTITION BY f.path_id
                              ORDER BY f.archive_id IS NULL DESC, a.load_rank DESC, f.file_id DESC) AS rn
    FROM files f LEFT JOIN archives a ON a.file_id = f.archive_id
    WHERE f.path_id IN (SELECT path_id FROM temp.sync_paths)
      AND f.in_data = 1 AND (f.archive_id IS NULL OR a.load_rank IS NOT NULL))
  WHERE rn = 1);
)SQL";

}  // namespace

int BuildAssets(const AssetOptions& opt, std::string* error) {
    // Before anything is written: the database and its temp file never replace a file that is not a database.
    if (std::string why; !MayBuildDatabase(opt.out, {L".building"}, {opt.loadOrderFile, SettingsFile()}, &why)) {
        *error = why + "; nothing was written";
        return 1;
    }
    Log say;
    say.quiet = opt.quiet;
    say.sink = opt.phaseLog;
    Scan s;
    if (int rc = ScanInputs(opt, say, &s, error)) return rc;
    std::vector<Loose>& files = s.files;
    for (size_t i = 0; i < files.size(); ++i) files[i].dbId = static_cast<int64_t>(i) + 1;

    // The database, written beside the target and moved over it at the end.
    std::wstring tmp = opt.out + L".building";
    if (bool shared = false; !platform::RemoveFile(tmp, &shared) && shared) {
        *error = Utf8(tmp) + " is in use: another build is writing this database";
        return 1;
    }
    {
        Db db;
        if (!db.Open(tmp, error)) return 1;
        if (!db.Exec("PRAGMA page_size=8192; PRAGMA journal_mode=OFF; PRAGMA synchronous=OFF;"
                     "PRAGMA locking_mode=EXCLUSIVE; PRAGMA temp_store=MEMORY; PRAGMA cache_size=-262144;",
                     error) ||
            !db.Exec(kSchema, error) || !db.Exec("BEGIN", error))
            return 1;
        Stmt insRoot{db.Prepare("INSERT INTO roots VALUES(?,?,?,?,?,?,?,?,?,?)", error)};
        if (!insRoot.st) return 1;
        for (const auto& r : s.roots) {
            if (!InsertRoot(insRoot, r)) {
                *error = db.Message();
                return 1;
            }
        }
        AssetWriter w;
        w.db = &db;
        if (!w.Prepare(error)) return 1;

        // Phase 3: read workers -> this thread writes.
        std::vector<size_t> all(files.size());
        for (size_t i = 0; i < files.size(); ++i) all[i] = i;
        if (!ReadAndWrite(s, all, opt.hash, static_cast<int64_t>(files.size()) + 1, &w, say, opt.quiet, error))
            return 1;
        const int64_t pathCount = static_cast<int64_t>(w.pathIds.size());
        say("wrote %lld file rows (%lld paths), %lld detail rows, %lld errors", static_cast<long long>(w.fileRows),
            static_cast<long long>(pathCount), static_cast<long long>(w.detailRows), static_cast<long long>(w.errors));

        std::string sql;
        const std::set<std::string> late = {"nif_textures_path", "nif_refs_path", "hkx_refs_path"};  // after path_id is filled in
        for (const auto& e : kAssetExtras)
            if (e.sql && s.extras.count(e.name) && !late.count(e.name)) sql += e.sql;
        if (!sql.empty() && !db.Exec(sql, error)) return 1;
        say("indexes");
        if (!db.Exec(kWinners, error)) return 1;
        if (s.extras.count("nif_textures") &&
            !db.Exec("UPDATE nif_textures SET path_id = (SELECT p.path_id FROM paths p WHERE p.path = nif_textures.texture);"
                     "UPDATE nif_refs SET path_id = (SELECT p.path_id FROM paths p WHERE p.path = nif_refs.path);",
                     error))
            return 1;
        if (!BuildHkxRefs(db, error)) return 1;
        for (const auto& e : kAssetExtras)
            if (late.count(e.name) && s.extras.count(e.name) && (e.name == std::string("hkx_refs_path") || s.extras.count("nif_textures")) &&
                !db.Exec(e.sql, error))
                return 1;
        if (!db.Exec(kViews, error)) return 1;
        say("winners");

        // The data dictionary.
        Stmt insT{db.Prepare("INSERT INTO st_tables VALUES(?,?,NULL,NULL,?,?)", error)};
        Stmt setC{db.Prepare("UPDATE st_columns SET description=?, refers_to=?, notes=? WHERE table_name=? AND column_name=?",
                             error)};
        if (!insT.st || !setC.st) return 1;
        for (const auto& t : kTableDocs) {
            insT.Text(1, t[0]).Text(2, t[1]);
            if (std::string(t[1]) == "extra") insT.Text(3, t[0]);
            else insT.Null(3);
            insT.Text(4, t[2]).Run();
        }
        if (!db.Exec("INSERT INTO st_columns SELECT m.table_name, p.name, p.cid, p.type, NULL, NULL, NULL, NULL, NULL, NULL "
                     "FROM st_tables m, pragma_table_info(m.table_name) p;"
                     "UPDATE st_columns SET description = 'the file', refers_to = 'files.file_id' "
                     "WHERE column_name = 'file_id' AND table_name NOT IN ('files', 'winning_files', 'conflicts');",
                     error))
            return 1;
        for (const auto& c : kColumnDocs) {
            setC.Text(1, c[2]);
            if (c[3]) setC.Text(2, c[3]);
            else setC.Null(2);
            if (c[4]) setC.Text(3, c[4]);
            else setC.Null(3);
            setC.Text(4, c[0]).Text(5, c[1]).Run();
        }

        Stmt meta{db.Prepare("INSERT INTO skqe_meta VALUES(?,?)", error)};
        auto putMeta = [&](const std::string& k, const std::string& v) { meta.Text(1, k).Text(2, v).Run(); };
        putMeta("schema_version", std::to_string(kAssetSchemaVersion));
        putMeta("built_by", "skqe build-assets");
        {
            const char* ddl = "CREATE TABLE skqe_version(built_by TEXT NOT NULL, built_at TEXT NOT NULL, last_edited_by TEXT NOT NULL, "
                              "last_edited_at TEXT NOT NULL, ddl_version INTEGER NOT NULL, dml_version INTEGER NOT NULL);";
            if (!db.Exec(ddl, error)) return 1;
            const std::string by = std::string("skqe ") + SKQE_VERSION + " build-assets", at = NowIso();
            Stmt v{db.Prepare("INSERT INTO skqe_version VALUES(?,?,?,?,?,?)", error)};
            v.Text(1, by).Text(2, at).Text(3, by).Text(4, at).Int(5, kAssetSchemaVersion).Int(6, kAssetDmlVersion).Run();
        }
        putMeta("built_at", NowIso());
        putMeta("build_stamp", opt.stamp);
        for (const auto& kv : InputMeta(opt, s)) putMeta(kv.first, kv.second);
        putMeta("count_files", std::to_string(w.fileRows));
        putMeta("count_paths", std::to_string(pathCount));
        putMeta("count_errors", std::to_string(w.errors));
        if (!db.Exec("COMMIT; ANALYZE;", error)) return 1;
        say("committed");
    }
    if (!platform::MoveReplacing(tmp, opt.out)) {
        *error = "cannot replace " + Utf8(opt.out) + " (open in another program?)";
        return 1;
    }
    say("done: %s", Utf8(opt.out).c_str());
    return 0;
}

// ---- assets sync ----

namespace {

// One loose files row as the database has it.
struct DbLoose {
    int64_t id = 0, rootId = 0, pathId = 0, size = 0, mtime = -1, fileRef = -1, writeTime = -1;
    int inData = 0;
    bool retry = false;  // its read failed in a way a new attempt may fix
    bool seen = false;
};

uint64_t LooseKey(int64_t rootId, const std::string& path) {
    uint64_t h = 1469598103934665603ULL ^ static_cast<uint64_t>(rootId) * 0x9E3779B97F4A7C15ULL;
    for (unsigned char c : path) h = (h ^ c) * 1099511628211ULL;
    return h ^ (h >> 29);
}

struct DbArchive {
    std::string loadedBy, plugin;  // loadedBy '' = not loaded
    int64_t rank = -1, fileCount = 0;
};

std::string ColText(sqlite3_stmt* st, int c) {
    const unsigned char* t = sqlite3_column_text(st, c);
    return t ? reinterpret_cast<const char*>(t) : std::string();
}

int64_t ColInt(sqlite3_stmt* st, int c, int64_t null) {
    return sqlite3_column_type(st, c) == SQLITE_NULL ? null : sqlite3_column_int64(st, c);
}

// What the database holds, as sync compares it: roots by path, every loose
// file by root and path, the archives' load facts, the counts.
struct DbState {
    std::unordered_map<std::string, int64_t> rootByPath;  // lower path -> root_id
    std::set<int64_t> roots;
    int64_t maxRoot = 0, maxFile = 0, maxPath = 0, packed = 0;
    int64_t countFiles = 0, countPaths = 0, countErrors = 0;
    std::vector<std::string> paths;  // by path_id (loose files' paths only)
    std::vector<DbLoose> loose;
    std::unordered_map<uint64_t, uint32_t> index;  // LooseKey -> loose[]
    std::vector<uint32_t> collided;                // rows whose key another row took
    std::vector<int64_t> dupes;                    // a second row of one root and path (never from a build)
    std::unordered_map<int64_t, DbArchive> archives;
    std::string error;

    DbLoose* Find(int64_t rootId, const std::string& path) {
        auto it = index.find(LooseKey(rootId, path));
        if (it != index.end()) {
            DbLoose& d = loose[it->second];
            if (d.rootId == rootId && paths[d.pathId] == path) return d.seen ? nullptr : &d;
        }
        for (uint32_t k : collided)  // a 64-bit key collision: practically never
            if (loose[k].rootId == rootId && paths[loose[k].pathId] == path && !loose[k].seen) return &loose[k];
        return nullptr;
    }
};

bool LoadDbState(Db& db, DbState* st) {
    std::string& e = st->error;
    Stmt r{db.Prepare("SELECT root_id, path FROM roots", &e)};
    Stmt m{db.Prepare("SELECT (SELECT max(file_id) FROM files), (SELECT max(path_id) FROM paths), "
                      "(SELECT sum(file_count) FROM archives)",
                      &e)};
    Stmt f{db.Prepare("SELECT file_id, root_id, path_id, size, mtime, file_ref, write_time, in_data, error FROM files "
                      "WHERE archive_id IS NULL",
                      &e)};
    Stmt p{db.Prepare("SELECT path_id, path FROM paths", &e)};
    Stmt a{db.Prepare("SELECT file_id, loaded_by, plugin, load_rank, file_count FROM archives", &e)};
    Stmt c{db.Prepare("SELECT key, value FROM skqe_meta WHERE key IN ('count_files', 'count_paths', 'count_errors')", &e)};
    if (!r.st || !f.st || !p.st || !a.st || !m.st || !c.st) return false;
    while (sqlite3_step(r.st) == SQLITE_ROW) {
        const int64_t id = sqlite3_column_int64(r.st, 0);
        st->rootByPath[Lower(ColText(r.st, 1))] = id;
        st->roots.insert(id);
        st->maxRoot = std::max(st->maxRoot, id);
    }
    if (sqlite3_step(m.st) == SQLITE_ROW) {
        st->maxFile = ColInt(m.st, 0, 0);
        st->maxPath = ColInt(m.st, 1, 0);
        st->packed = ColInt(m.st, 2, 0);
    }
    while (sqlite3_step(c.st) == SQLITE_ROW) {
        const std::string k = ColText(c.st, 0);
        const int64_t v = std::atoll(ColText(c.st, 1).c_str());
        (k == "count_files" ? st->countFiles : k == "count_paths" ? st->countPaths : st->countErrors) = v;
    }
    // Rows first, then the text of the paths they use (one pass over paths
    // in order beats a join's lookup per row).
    std::vector<char> used(static_cast<size_t>(st->maxPath) + 1, 0);
    while (sqlite3_step(f.st) == SQLITE_ROW) {
        DbLoose d;
        d.id = sqlite3_column_int64(f.st, 0);
        d.rootId = sqlite3_column_int64(f.st, 1);
        d.pathId = sqlite3_column_int64(f.st, 2);
        d.size = sqlite3_column_int64(f.st, 3);
        d.mtime = ColInt(f.st, 4, -1);
        d.fileRef = ColInt(f.st, 5, -1);
        d.writeTime = ColInt(f.st, 6, -1);
        d.inData = static_cast<int>(sqlite3_column_int64(f.st, 7));
        if (sqlite3_column_type(f.st, 8) != SQLITE_NULL) {
            const std::string err = ColText(f.st, 8);
            d.retry = err.compare(0, 11, "cannot open") == 0 || err == "read failed" ||
                      err.compare(0, 20, "failed while reading") == 0;
        }
        if (d.pathId <= 0 || d.pathId > st->maxPath) {
            e = "files row " + std::to_string(d.id) + " has no path";
            return false;
        }
        used[static_cast<size_t>(d.pathId)] = 1;
        st->loose.push_back(d);
    }
    st->paths.resize(used.size());
    while (sqlite3_step(p.st) == SQLITE_ROW) {
        const int64_t id = sqlite3_column_int64(p.st, 0);
        if (id > 0 && id < static_cast<int64_t>(used.size()) && used[static_cast<size_t>(id)])
            st->paths[static_cast<size_t>(id)].assign(reinterpret_cast<const char*>(sqlite3_column_text(p.st, 1)),
                                                      static_cast<size_t>(sqlite3_column_bytes(p.st, 1)));
    }
    st->index.reserve(st->loose.size() * 2);
    for (uint32_t k = 0; k < st->loose.size(); ++k) {
        DbLoose& d = st->loose[k];
        auto ins = st->index.emplace(LooseKey(d.rootId, st->paths[d.pathId]), k);
        if (ins.second) continue;
        const DbLoose& o = st->loose[ins.first->second];
        if (o.rootId == d.rootId && st->paths[o.pathId] == st->paths[d.pathId]) {
            st->dupes.push_back(d.id);  // dropped; its copy is read again
            d.seen = true;
        } else {
            st->collided.push_back(k);
        }
    }
    while (sqlite3_step(a.st) == SQLITE_ROW) {
        DbArchive d;
        d.loadedBy = ColText(a.st, 1);
        d.plugin = ColText(a.st, 2);
        d.rank = ColInt(a.st, 3, -1);
        d.fileCount = ColInt(a.st, 4, 0);
        st->archives[sqlite3_column_int64(a.st, 0)] = d;
    }
    return true;
}

bool HasColumn(Db& db, const char* table, const char* column) {
    std::string e;
    Stmt st{db.Prepare(("SELECT 1 FROM pragma_table_info('" + std::string(table) + "') WHERE name = '" + column + "'").c_str(), &e)};
    return st.st && sqlite3_step(st.st) == SQLITE_ROW;
}

}  // namespace

int SyncAssets(const AssetSyncOptions& so, std::string* error) {
    Log say;
    say.quiet = so.quiet;
    AssetSyncResult local;
    AssetSyncResult& res = so.result ? *so.result : local;
    res = AssetSyncResult();
    if (!platform::Exists(so.db)) {
        *error = "no database at " + Utf8(so.db) + " (skqe build-assets makes one)";
        return 1;
    }
    auto db = std::make_unique<Db>();
    if (!db->Open(so.db, error)) return 1;
    sqlite3_busy_timeout(db->raw(), 10000);

    // The recorded inputs, overridden by the options given.
    std::map<std::string, std::string> meta;
    {
        std::string e;
        Stmt st{db->Prepare("SELECT key, value FROM skqe_meta", &e)};
        if (!st.st || !HasColumn(*db, "roots", "root_id")) {
            *error = Utf8(so.db) + " is not an asset database (skqe build-assets makes one)";
            return 1;
        }
        while (sqlite3_step(st.st) == SQLITE_ROW) meta[ColText(st.st, 0)] = ColText(st.st, 1);
    }
    AssetOptions opt;
    opt.out = so.db;
    opt.threads = so.threads;
    opt.quiet = so.quiet;
    opt.data = !so.data.empty() ? so.data : Widen(meta["data_dir"]);
    if (opt.data.empty()) {
        *error = "the database records no Data folder: give --data";
        return 2;
    }
    if (!so.staging.empty() || !so.mo2.empty()) {
        opt.staging = so.staging;
        opt.mo2 = so.mo2;
        opt.profile = so.profile;
    } else {
        opt.staging = Widen(meta["staging_root"]);
        opt.mo2 = Widen(meta["mo2_instance"]);
        opt.profile = !so.profile.empty() ? so.profile : Widen(meta["mo2_profile"]);
    }
    if (opt.staging == L"auto") {
        StagingResult found;
        if (!FindStaging(opt.data, "", CurrentStagingEnv(), &found, error)) return 1;
        opt.staging.clear();
        if (found.chosen.manager == "mo2") {
            opt.mo2 = found.chosen.instance;
            if (opt.profile.empty()) opt.profile = Widen(found.chosen.profile);
        } else {
            opt.staging = found.chosen.staging;
        }
        say("staging: %s, %s", found.chosen.manager.c_str(), Utf8(found.chosen.staging).c_str());
    }
    std::string why;  // set = rebuild
    if (!so.loadOrderFile.empty()) {
        opt.loadOrderFile = so.loadOrderFile;
    } else if (meta.count("load_order_option")) {
        opt.loadOrderFile = Widen(meta["load_order_option"]);
    } else {
        const std::string& src = meta["load_order_source"];
        if (src != "every plugin in Data" && !src.empty() && opt.mo2.empty()) opt.loadOrderFile = Widen(src);
    }
    opt.hash = meta["hashed"] == "1";
    {
        const std::string& list = meta["modules_not_built"];
        for (size_t a = 0; a < list.size();) {
            size_t b = list.find(',', a);
            if (b == std::string::npos) b = list.size();
            if (b > a) opt.skip.push_back(list.substr(a, b - a));
            a = b + 1;
        }
    }
    if (meta["built_by"] != "skqe build-assets") why = "not built by skqe build-assets";
    else if (meta["schema_version"] != std::to_string(kAssetSchemaVersion))
        why = "schema version " + meta["schema_version"] + "; this skqe writes " + std::to_string(kAssetSchemaVersion);
    else if (!meta.count("load_order_option") || !HasColumn(*db, "files", "file_ref"))
        why = "built by an older skqe (no file stamps to compare)";

    auto rebuild = [&](const std::string& reason) -> int {
        res.rebuilt = true;
        res.reason = reason;
        if (so.noRebuild) {
            *error = "sync would need a rebuild (" + reason + "); --no-rebuild given";
            return 1;
        }
        if (so.dryRun) {
            if (!so.quiet) fprintf(stderr, "dry run: would rebuild: %s\n", reason.c_str());
            return 0;
        }
        say("rebuilding: %s", reason.c_str());
        db.reset();
        return BuildAssets(opt, error);
    };
    if (!why.empty()) return rebuild(why);

    // What the inputs hold now, and (at the same time) what the database holds.
    DbState dbs;
    bool dbOk = false;
    std::thread loader([&] { dbOk = LoadDbState(*db, &dbs); });
    Scan s;
    const int scanRc = ScanInputs(opt, say, &s, error);
    loader.join();
    if (scanRc) return scanRc;
    if (!dbOk) {
        *error = "reading the database: " + dbs.error;
        return 1;
    }
    say("database: %zu loose files, %zu archives, %zu roots", dbs.loose.size(), dbs.archives.size(), dbs.roots.size());
    auto& rootByPath = dbs.rootByPath;
    auto& dbRoots = dbs.roots;
    auto& archives = dbs.archives;
    int64_t maxRoot = dbs.maxRoot;
    const int64_t maxFile = dbs.maxFile, maxPath = dbs.maxPath, dbPacked = dbs.packed;

    // Roots by path; new ones numbered after the highest.
    std::vector<char> rootIsNew(s.roots.size(), 0);
    std::set<int64_t> keptRoots;
    for (size_t i = 0; i < s.roots.size(); ++i) {
        auto it = rootByPath.find(Lower(Utf8(s.roots[i].path)));
        if (it != rootByPath.end()) {
            s.roots[i].id = it->second;
            keptRoots.insert(it->second);
        } else {
            s.roots[i].id = ++maxRoot;
            rootIsNew[i] = 1;
            ++res.rootsAdded;
        }
    }
    std::vector<int64_t> goneRoots;
    for (int64_t id : dbRoots)
        if (!keptRoots.count(id)) goneRoots.push_back(id), ++res.rootsRemoved;

    // Loose files: unchanged (same size, mtime, NTFS file ID and write time)
    // keep their rows; changed and new ones are read; the rest go.
    std::vector<size_t> work;
    std::vector<int64_t> delLoose = dbs.dupes, delArchives;
    std::vector<std::pair<int64_t, int>> inDataFix;  // file_id, new in_data
    std::vector<std::pair<int64_t, size_t>> rankFix;  // archive file_id, index into s.files
    std::set<int64_t> touchedArchives;               // in_data or rank changed: their packed paths re-rank
    int64_t fullCost = 0, cost = 0;
    for (size_t i = 0; i < s.files.size(); ++i) {
        Loose& f = s.files[i];
        const std::string ext = assets::SplitPath(f.path).ext;
        const bool isBsa = ext == "bsa";
        const bool reads = isBsa || opt.hash || BytesNeeded(ext);
        DbLoose* d = rootIsNew[f.root] ? nullptr : dbs.Find(s.roots[f.root].id, f.path);
        int64_t packedCount = 0;
        if (isBsa && d) {
            auto a = archives.find(d->id);
            if (a != archives.end()) packedCount = a->second.fileCount;
        }
        fullCost += reads ? 1 : 0;
        if (d) {
            d->seen = true;
            const bool same = d->size == f.size && d->mtime == (f.mtime < 0 ? -1 : f.mtime) &&
                              d->fileRef == static_cast<int64_t>(f.fileId) && d->writeTime == f.writeTime && !d->retry;
            if (same) {
                f.dbId = d->id;
                if (d->inData != static_cast<int>(f.inData)) {
                    inDataFix.push_back({d->id, f.inData ? 1 : 0});
                    if (isBsa) touchedArchives.insert(d->id);
                }
                if (isBsa) {
                    auto a = archives.find(d->id);
                    auto p = s.plan.find(i);
                    const DbArchive have = a != archives.end() ? a->second : DbArchive();
                    const bool loaded = p != s.plan.end();
                    if (loaded != !have.loadedBy.empty() ||
                        (loaded && (p->second.loadedBy != have.loadedBy || p->second.plugin != have.plugin ||
                                    p->second.rank != have.rank))) {
                        rankFix.push_back({d->id, i});
                        touchedArchives.insert(d->id);
                    }
                }
                continue;
            }
            delLoose.push_back(d->id);
            if (isBsa) delArchives.push_back(d->id);
            ++res.changed;
        } else {
            ++res.added;
        }
        work.push_back(i);
        if (isBsa) {
            if (!packedCount) {  // a new archive: its header says how many files it packs
                bsa::Reader reader;
                if (reader.open(platform::ResolveCase(LongPath(s.roots[f.root].path + Widen(f.path)))) == bsa::Status::Ok)
                    packedCount = reader.header().fileCount;
            }
        }
        cost += (reads ? 1 : 0) + packedCount;
    }
    for (const auto& d : dbs.loose)
        if (!d.seen) {
            delLoose.push_back(d.id);
            if (archives.count(d.id)) delArchives.push_back(d.id);
            ++res.removed;
        }
    fullCost += dbPacked;
    res.inDataChanged = static_cast<int64_t>(inDataFix.size());
    res.archivesReranked = static_cast<int64_t>(rankFix.size());
    say("compared: %lld new, %lld changed, %lld gone, %lld in_data changes, %lld archives re-ranked, roots +%lld -%lld; "
        "about %lld files to read",
        static_cast<long long>(res.added), static_cast<long long>(res.changed), static_cast<long long>(res.removed),
        static_cast<long long>(res.inDataChanged), static_cast<long long>(res.archivesReranked),
        static_cast<long long>(res.rootsAdded), static_cast<long long>(res.rootsRemoved), static_cast<long long>(cost));
    if (fullCost > 0 && static_cast<double>(cost) > so.maxChange * static_cast<double>(fullCost)) {
        char buf[160];
        snprintf(buf, sizeof(buf), "%lld of %lld reads to redo: a fresh build is faster", static_cast<long long>(cost),
                 static_cast<long long>(fullCost));
        return rebuild(buf);
    }
    const bool nothing = work.empty() && delLoose.empty() && inDataFix.empty() && rankFix.empty() &&
                         res.rootsAdded == 0 && res.rootsRemoved == 0;
    if (so.dryRun) {
        if (!so.quiet) fprintf(stderr, "dry run: %s\n", nothing ? "the database is up to date" : "would sync the changes above");
        return 0;
    }

    // Apply, in one transaction: any failure leaves the database as it was.
    if (!db->Exec("PRAGMA temp_store=MEMORY; PRAGMA cache_size=-262144; BEGIN IMMEDIATE;", error)) return 1;
    auto fail = [&](const std::string& e) {
        *error = e;
        std::string ignored;
        db->Exec("ROLLBACK", &ignored);
        return 1;
    };
    std::string e;
    if (!db->Exec("CREATE TEMP TABLE sync_del(file_id INTEGER PRIMARY KEY);"
                  "CREATE TEMP TABLE sync_del_arch(file_id INTEGER PRIMARY KEY);"
                  "CREATE TEMP TABLE sync_arch(file_id INTEGER PRIMARY KEY);"
                  "CREATE TEMP TABLE sync_paths(path_id INTEGER PRIMARY KEY);"
                  "CREATE TEMP TABLE sync_live(path_id INTEGER PRIMARY KEY);"
                  "CREATE TEMP TABLE sync_newtex(path TEXT PRIMARY KEY);",
                  &e))
        return fail(e);
    auto fillIds = [&](const char* table, const std::vector<int64_t>& ids) {
        Stmt st{db->Prepare((std::string("INSERT OR IGNORE INTO temp.") + table + " VALUES(?)").c_str(), &e)};
        for (int64_t id : ids) st.Int(1, id).Run();
    };
    fillIds("sync_del", delLoose);
    fillIds("sync_del_arch", delArchives);
    {
        std::string sql;
        if (!delArchives.empty())
            sql += "INSERT OR IGNORE INTO temp.sync_del SELECT file_id FROM files WHERE archive_id IN (SELECT file_id FROM temp.sync_del_arch);";
        sql += "INSERT OR IGNORE INTO temp.sync_paths SELECT path_id FROM files WHERE file_id IN (SELECT file_id FROM temp.sync_del);";
        sql += "CREATE TEMP TABLE sync_del_count AS SELECT count(*) AS n, count(error) AS errors FROM files "
               "WHERE file_id IN (SELECT file_id FROM temp.sync_del);";
        for (const char* t : kDetailTables)
            sql += std::string("DELETE FROM ") + t + " WHERE file_id IN (SELECT file_id FROM temp.sync_del);";
        sql += "DELETE FROM files WHERE file_id IN (SELECT file_id FROM temp.sync_del);";
        if (!delLoose.empty() && !db->Exec(sql, &e)) return fail(e);
        if (!delLoose.empty()) {
            Stmt n{db->Prepare("SELECT n, errors FROM temp.sync_del_count", &e)};
            if (n.st && sqlite3_step(n.st) == SQLITE_ROW) {
                dbs.countFiles -= sqlite3_column_int64(n.st, 0);
                dbs.countErrors -= sqlite3_column_int64(n.st, 1);
            }
        }
    }
    say("deleted %lld file rows' data", static_cast<long long>(delLoose.size()));

    // Roots: gone ones out, new ones in, every one's facts as walked.
    {
        Stmt del{db->Prepare("DELETE FROM roots WHERE root_id = ?", &e)};
        Stmt ins{db->Prepare("INSERT INTO roots VALUES(?,?,?,?,?,?,?,?,?,?)", &e)};
        Stmt upd{db->Prepare("UPDATE roots SET kind=?2, name=?3, path=?4, manager=?5, enabled=?6, priority=?7, "
                             "file_count=?8, total_size=?9, max_mtime=?10 WHERE root_id=?1",
                             &e)};
        if (!del.st || !ins.st || !upd.st) return fail(e);
        for (int64_t id : goneRoots) del.Int(1, id).Run();
        for (size_t i = 0; i < s.roots.size(); ++i)
            if (!InsertRoot(rootIsNew[i] ? ins : upd, s.roots[i])) return fail(db->Message());
    }

    // in_data and archive load facts of rows kept.
    {
        Stmt upd{db->Prepare("UPDATE files SET in_data = ? WHERE file_id = ?", &e)};
        Stmt path{db->Prepare("INSERT OR IGNORE INTO temp.sync_paths SELECT path_id FROM files WHERE file_id = ?", &e)};
        Stmt rank{db->Prepare("UPDATE archives SET loaded_by = ?, plugin = ?, load_rank = ? WHERE file_id = ?", &e)};
        if (!upd.st || !path.st || !rank.st) return fail(e);
        for (const auto& kv : inDataFix) {
            upd.Int(1, kv.second).Int(2, kv.first).Run();
            path.Int(1, kv.first).Run();
        }
        for (const auto& kv : rankFix) {
            auto p = s.plan.find(kv.second);
            if (p == s.plan.end()) rank.Null(1).Null(2).Null(3);
            else {
                rank.Text(1, p->second.loadedBy);
                if (p->second.plugin.empty()) rank.Null(2);
                else rank.Text(2, p->second.plugin);
                rank.Int(3, p->second.rank);
            }
            rank.Int(4, kv.first).Run();
        }
        fillIds("sync_arch", std::vector<int64_t>(touchedArchives.begin(), touchedArchives.end()));
        if (!touchedArchives.empty() &&
            !db->Exec("UPDATE files SET in_data = (SELECT a.in_data FROM files a WHERE a.file_id = files.archive_id) "
                      "WHERE archive_id IN (SELECT file_id FROM temp.sync_arch);"
                      "INSERT OR IGNORE INTO temp.sync_paths SELECT path_id FROM files "
                      "WHERE archive_id IN (SELECT file_id FROM temp.sync_arch);",
                      &e))
            return fail(e);
    }

    // New and changed files: read, written with ids after the highest.
    int64_t firstNew = maxFile + 1;
    {
        int64_t next = firstNew;
        for (size_t i : work) s.files[i].dbId = next++;
        AssetWriter w;
        w.db = db.get();
        w.sync = true;
        w.nextPathId = maxPath + 1;
        if (!w.Prepare(&e)) return fail(e);
        if (!ReadAndWrite(s, work, opt.hash, next, &w, say, opt.quiet, &e)) return fail(e);
        res.packedReread = w.fileRows - static_cast<int64_t>(work.size());
        dbs.countFiles += w.fileRows;
        dbs.countErrors += w.errors;
        dbs.countPaths += static_cast<int64_t>(w.newPaths.size());
        say("wrote %lld file rows (%zu new paths), %lld detail rows", static_cast<long long>(w.fileRows),
            w.newPaths.size(), static_cast<long long>(w.detailRows));
        fillIds("sync_paths", w.touchedPaths);
        Stmt tex{db->Prepare("INSERT OR IGNORE INTO temp.sync_newtex VALUES(?)", &e)};
        for (const auto& p : w.newPaths)
            if (p.compare(0, 9, "textures\\") == 0) tex.Text(1, p).Run();
    }

    // Paths no file has any more; nif_textures.path_id for new rows, new
    // paths and paths gone.
    const bool textures = s.extras.count("nif_textures") != 0;
    int64_t gone = 0, newtex = 0;
    {
        std::string sql =
            "INSERT INTO temp.sync_live SELECT DISTINCT path_id FROM files "
            "WHERE path_id IN (SELECT path_id FROM temp.sync_paths);"
            "CREATE TEMP TABLE sync_gone AS SELECT path_id FROM temp.sync_paths "
            "WHERE path_id NOT IN (SELECT path_id FROM temp.sync_live);"
            "DELETE FROM paths WHERE path_id IN (SELECT path_id FROM temp.sync_gone);";
        if (textures) {
            sql += "UPDATE nif_textures SET path_id = (SELECT p.path_id FROM paths p WHERE p.path = nif_textures.texture) "
                   "WHERE file_id >= " + std::to_string(firstNew) + ";";
            sql += "UPDATE nif_refs SET path_id = (SELECT p.path_id FROM paths p WHERE p.path = nif_refs.path) "
                   "WHERE file_id >= " + std::to_string(firstNew) + ";";
        }
        if (!db->Exec(sql, &e)) return fail(e);
        if (!textures) {
            Stmt n{db->Prepare("SELECT count(*) FROM temp.sync_gone", &e)};
            if (n.st && sqlite3_step(n.st) == SQLITE_ROW) gone = sqlite3_column_int64(n.st, 0);
        }
        if (textures) {
            Stmt n{db->Prepare("SELECT (SELECT count(*) FROM temp.sync_gone), (SELECT count(*) FROM temp.sync_newtex)", &e)};
            if (n.st && sqlite3_step(n.st) == SQLITE_ROW) gone = sqlite3_column_int64(n.st, 0), newtex = sqlite3_column_int64(n.st, 1);
            if (gone && !db->Exec("UPDATE nif_textures SET path_id = NULL WHERE path_id IN (SELECT path_id FROM temp.sync_gone);"
                                  "UPDATE nif_refs SET path_id = NULL WHERE path_id IN (SELECT path_id FROM temp.sync_gone);",
                                  &e))
                return fail(e);
            if (!db->Exec("UPDATE nif_refs SET path_id = (SELECT p.path_id FROM paths p WHERE p.path = nif_refs.path) "
                                    "WHERE path_id IS NULL;",
                                    &e))
                return fail(e);
            if (newtex &&
                !db->Exec("UPDATE nif_textures SET path_id = (SELECT p.path_id FROM paths p WHERE p.path = nif_textures.texture) "
                          "WHERE path_id IS NULL AND texture IN (SELECT path FROM temp.sync_newtex);",
                          &e))
                return fail(e);
        }
    }
    dbs.countPaths -= gone;
    say("paths (%lld gone)", static_cast<long long>(gone));

    // Winners: for the paths touched (by index), or all when that is most of them.
    {
        int64_t touched = 0, paths = 0;
        Stmt n{db->Prepare("SELECT (SELECT count(*) FROM temp.sync_paths), (SELECT max(path_id) FROM paths)", &e)};
        if (n.st && sqlite3_step(n.st) == SQLITE_ROW) touched = sqlite3_column_int64(n.st, 0), paths = ColInt(n.st, 1, 0);
        const bool indexed = s.extras.count("files_path") != 0;
        if (touched == 0) {
        } else if (indexed && touched * 5 < paths) {
            if (!db->Exec(kWinnersFor, &e)) return fail(e);
        } else if (!db->Exec(std::string("UPDATE files SET is_winner = 0 WHERE is_winner <> 0;") + kWinners, &e)) {
            return fail(e);
        }
        say("winners (%lld paths touched)", static_cast<long long>(touched));
    }

    // hkx_refs with a project: from the winners now.
    if (!BuildHkxRefs(*db, &e)) return fail(e);

    // skqe_meta: inputs and counts; skqe_version: who edited it last.
    {
        Stmt put{db->Prepare("INSERT OR REPLACE INTO skqe_meta VALUES(?,?)", &e)};
        if (!put.st) return fail(e);
        for (const auto& kv : InputMeta(opt, s)) put.Text(1, kv.first).Text(2, kv.second).Run();
        // Counts kept up to date as rows went and came (a count(*) of
        // everything would cost a second on a big database).
        put.Text(1, "count_files").Text(2, std::to_string(dbs.countFiles)).Run();
        put.Text(1, "count_paths").Text(2, std::to_string(dbs.countPaths)).Run();
        put.Text(1, "count_errors").Text(2, std::to_string(dbs.countErrors)).Run();
        Stmt v{db->Prepare("UPDATE skqe_version SET last_edited_by = ?, last_edited_at = ?", &e)};
        if (!v.st) return fail(e);
        v.Text(1, std::string("skqe ") + SKQE_VERSION + " assets sync").Text(2, NowIso()).Run();
    }
    if (!db->Exec("COMMIT;", &e)) return fail(e);
    say("committed: %s", nothing ? "no changes" : "synced");
    return 0;
}

}  // namespace skqe
