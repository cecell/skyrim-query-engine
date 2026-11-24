#include "edit/eslify.h"
#include "edit/eslify_outside.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>

#include "plugin.h"

namespace skqe::edit {
namespace {

std::string Lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string Hex8(uint32_t v) {
    char b[16];
    snprintf(b, sizeof b, "%08X", v);
    return b;
}

std::string Hex6(uint32_t v) {
    char b[16];
    snprintf(b, sizeof b, "%06X", v & 0xFFFFFF);
    return b;
}

std::wstring Wide(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n - 1 : 0), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

std::string Narrow(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n - 1 : 0), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    return s;
}

uint32_t Crc32Update(uint32_t c, const uint8_t* p, size_t n) {
    static uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t v = i;
            for (int k = 0; k < 8; ++k) v = v & 1 ? 0xEDB88320u ^ (v >> 1) : v >> 1;
            table[i] = v;
        }
        ready = true;
    }
    c = ~c;
    for (size_t i = 0; i < n; ++i) c = table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return ~c;
}

// A plugin's master names (UTF-8), index by index.
bool IsMaster(const std::vector<std::string>& masters, const std::string& name, int* index) {
    for (size_t i = 0; i < masters.size(); ++i)
        if (Lower(masters[i]) == Lower(name)) {
            *index = static_cast<int>(i);
            return true;
        }
    return false;
}

constexpr float kHedr171 = 1.709f;

// Walks a record's subrecords the way Fields does and pairs them with its fields by position; `cb(sig, data, len,
// decoded)` for each. Subrecords that are not decoded are the ones the pattern catalog has no layout for.
template <class F>
void WalkSubrecords(const Plugin& pl, const Record& r, const std::vector<Field>& fields, F cb) {
    std::vector<uint8_t> scratch;
    const uint8_t* body = nullptr;
    size_t size = 0;
    if (!pl.Body(r, &scratch, &body, &size)) return;
    uint32_t big = 0;
    bool haveBig = false;
    size_t fi = 0;
    for (size_t q = 0; q + 6 <= size;) {
        std::string sig(reinterpret_cast<const char*>(body + q), 4);
        size_t len = static_cast<uint16_t>(body[q + 4] | (body[q + 5] << 8));
        q += 6;
        if (haveBig) {
            len = big;
            haveBig = false;
        }
        if (q + len > size) break;
        const uint8_t* data = body + q;
        q += len;
        if (sig == "XXXX" && len >= 4) {
            memcpy(&big, data, 4);
            haveBig = true;
            continue;
        }
        const bool decoded = fi < fields.size() && fields[fi].sig == sig && fields[fi].decoded;
        ++fi;
        cb(sig, data, len, decoded);
    }
}

}  // namespace

bool FileSha256(const std::wstring& path, std::string* out) {
    FileStamp s;
    if (!StampFile(path, &s)) return false;
    *out = s.sha256;
    return true;
}

bool StampFile(const std::wstring& path, FileStamp* out) {
    std::ifstream in(LongPathOf(std::filesystem::path(path)), std::ios::binary);
    if (!in) return false;
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE h = nullptr;
    bool haveHash = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0 &&
                    BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0) == 0;
    uint32_t crc = 0;
    uint64_t size = 0;
    std::vector<char> buf(1 << 20);
    while (in) {
        in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const std::streamsize got = in.gcount();
        if (got <= 0) break;
        crc = Crc32Update(crc, reinterpret_cast<const uint8_t*>(buf.data()), static_cast<size_t>(got));
        if (haveHash) BCryptHashData(h, reinterpret_cast<PUCHAR>(buf.data()), static_cast<ULONG>(got), 0);
        size += static_cast<uint64_t>(got);
    }
    std::string sha;
    if (haveHash) {
        uint8_t d[32];
        if (BCryptFinishHash(h, d, 32, 0) == 0) {
            char two[4];
            for (uint8_t b : d) {
                snprintf(two, sizeof two, "%02X", b);
                sha += two;
            }
        }
    }
    if (h) BCryptDestroyHash(h);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    if (sha.empty()) return false;
    out->size = size;
    out->crc32 = Hex8(crc);
    out->sha256 = sha;
    return true;
}

bool OwnIdsOf(const std::wstring& path, const PatternCatalog& catalog, std::unordered_set<uint32_t>* own, size_t* badMasterIndex,
              std::string* error) {
    auto pl = Plugin::Open(path, catalog, error);
    if (!pl) return false;
    const uint32_t self = static_cast<uint32_t>(pl->masters().size());
    *badMasterIndex = 0;
    for (size_t i = 1; i < pl->records().size(); ++i) {
        const uint32_t f = pl->records()[i].formId;
        if ((f >> 24) > self) ++*badMasterIndex;
        else if ((f >> 24) == self) own->insert(f & 0xFFFFFF);
    }
    return true;
}

// The TES4 record is the first record of the file: "TES4", the data size, flags, FormID, version control and form
// version (24 bytes), then its subrecords. Only the MAST names are read, so a plugin that is damaged further down still
// tells whether it depends on the target.
bool ReadTes4Masters(const std::wstring& path, std::vector<std::string>* masters, std::string* error) {
    std::ifstream in(LongPathOf(std::filesystem::path(path)), std::ios::binary);
    if (!in) {
        *error = "cannot open the file";
        return false;
    }
    uint8_t head[24];
    in.read(reinterpret_cast<char*>(head), sizeof head);
    if (in.gcount() != static_cast<std::streamsize>(sizeof head) || memcmp(head, "TES4", 4) != 0) {
        *error = "it does not start with a TES4 header record";
        return false;
    }
    uint32_t size;
    memcpy(&size, head + 4, 4);
    if (size > (64u << 20)) {
        *error = "the TES4 header record is too large";
        return false;
    }
    std::vector<uint8_t> body(size);
    in.read(reinterpret_cast<char*>(body.data()), static_cast<std::streamsize>(size));
    if (static_cast<uint32_t>(in.gcount()) != size) {
        *error = "the TES4 header record is cut short";
        return false;
    }
    masters->clear();
    uint32_t big = 0;  // an XXXX subrecord gives the next subrecord's size (an ONAM list past 65535 bytes)
    bool haveBig = false;
    for (size_t q = 0; q + 6 <= body.size();) {
        size_t len = static_cast<uint16_t>(body[q + 4] | (body[q + 5] << 8));
        const bool mast = memcmp(&body[q], "MAST", 4) == 0;
        const bool xxxx = memcmp(&body[q], "XXXX", 4) == 0;
        q += 6;
        if (haveBig) {
            len = big;
            haveBig = false;
        }
        if (q + len > body.size()) {
            *error = "a subrecord of the TES4 header runs past its end";
            return false;
        }
        if (xxxx && len == 4) {
            memcpy(&big, &body[q], 4);
            haveBig = true;
            q += len;
            continue;
        }
        if (mast) {
            size_t n = 0;
            while (n < len && body[q + n]) ++n;
            // As the plugin stores it (Windows-1252 or UTF-8): names are compared case-insensitively as bytes.
            masters->push_back(std::string(reinterpret_cast<const char*>(&body[q]), n));
        }
        q += len;
    }
    return true;
}

// Every record of a plugin that the renumbering touches: overrides of renumbered records, records whose decoded
// FormIDs point at one, and, as a safety net for subrecords the decoder could not decode, records whose undecoded
// bytes hold an old FormID at any offset. `self`: the plugin is the target: "the master" is its own index, so its
// own records count as overrides and its references to its own records as references.
bool AnalyseDependent(const std::wstring& path, const std::string& name, const std::string& target,
                      const std::unordered_map<uint32_t, uint32_t>& oldToNew, const PatternCatalog& catalog, bool self,
                      const std::unordered_set<uint32_t>* masterOwn, DependentAnalysis* out, std::string* error,
                      const std::unordered_set<uint32_t>* catalogNew) {
    auto pl = Plugin::Open(path, catalog, error);
    if (!pl) return false;
    const std::vector<std::string> masters = pl->mastersUtf8();
    int idx = self ? static_cast<int>(masters.size()) : -1, skyrim = -1;
    if (!self) IsMaster(masters, target, &idx);
    IsMaster(masters, "Skyrim.esm", &skyrim);
    if (idx < 0) {
        *error = target + " is not a master of " + name;
        return false;
    }
    *out = DependentAnalysis{};
    out->plugin = name;
    out->masterIndex = idx;
    out->hedr = pl->info().version;
    // HEDR below 1.71: object IDs below 0x800 are Skyrim.esm's whatever the master index (never the target's).
    const bool oldHeader = !self && out->hedr < kHedr171;
    auto skyrimForm = [&](uint32_t hi, uint32_t obj) { return oldHeader && static_cast<int>(hi) == idx && obj < 0x800; };
    std::unordered_set<uint32_t> oldRaw;
    for (const auto& [o, n] : oldToNew) oldRaw.insert((static_cast<uint32_t>(idx) << 24) | o);

    // IDs this plugin defines under the target's index answer references to themselves.
    std::unordered_set<uint32_t> definedHere;
    for (size_t i = 1; i < pl->records().size(); ++i) {
        const Record& r = pl->records()[i];
        if (static_cast<int>(r.formId >> 24) != idx) continue;
        definedHere.insert(r.formId & 0xFFFFFF);
        if (!self && masterOwn && !masterOwn->count(r.formId & 0xFFFFFF) && !skyrimForm(r.formId >> 24, r.formId & 0xFFFFFF)) {
            ++out->injectedCount;
            if (out->injected.size() < 20) out->injected.push_back(r.type + " " + Hex6(r.formId));
        }
    }
    uint32_t currentForm = 0;
    int refs = 0;
    Plugin::FormIdMap cb = [&](uint32_t fid, const std::string& fieldPath) -> Value {
        const uint32_t hi = fid >> 24, obj = fid & 0xFFFFFF;
        if (static_cast<int>(hi) == idx && !skyrimForm(hi, obj)) {
            auto it = oldToNew.find(obj);
            if (it != oldToNew.end()) {
                ++refs;
                if (it->second < 0x800) ++out->lowWrites;
            } else if (masterOwn && !masterOwn->count(obj) && !definedHere.count(obj)) {
                ++out->missingRefs;
                if (catalogNew && catalogNew->count(obj)) ++out->missingFromCatalogNew;
                if (out->missingExamples.size() < 5) out->missingExamples.push_back(Hex8(currentForm) + " " + fieldPath + " = " + Hex8(fid));
            }
        }
        return Value();
    };
    const auto& recs = pl->records();
    for (size_t i = 1; i < recs.size(); ++i) {  // [0] = TES4
        const Record& r = recs[i];
        currentForm = r.formId;
        RecordVisit pr;
        pr.formId = r.formId;
        const uint32_t hi = r.formId >> 24, obj = r.formId & 0xFFFFFF;
        if (static_cast<int>(hi) == idx && !skyrimForm(hi, obj)) {
            auto it = oldToNew.find(obj);
            if (it != oldToNew.end()) {
                pr.isOverride = true;
                if (it->second < 0x800) ++out->lowWrites;
            }
        }
        refs = 0;
        std::vector<Field> fields = pl->Fields(r, &cb);
        pr.refs = refs;
        // Raw-byte hits count only inside subrecords the decoder could NOT decode: in a decoded one every FormID
        // field went through `cb`, so 4 bytes that merely look like an old FormID (navmesh triangles, cell data) are
        // a coincidence.
        int decodedHits = 0;
        WalkSubrecords(*pl, r, fields, [&](const std::string&, const uint8_t* data, size_t len, bool decoded) {
            for (size_t k = 0; k + 4 <= len; ++k) {
                uint32_t v;
                memcpy(&v, data + k, 4);
                if (!oldRaw.count(v)) continue;
                if (decoded) ++decodedHits;
                else ++pr.raw;
            }
        });
        if (decodedHits && !pr.isOverride && !pr.refs && !pr.raw) ++out->lookalikes;
        if (pr.isOverride || pr.refs || pr.raw) out->visit.push_back(pr);
    }
    for (const auto& r : out->visit) {
        out->expected += r.refs + (r.isOverride ? 1 : 0);
        out->overrides += r.isOverride;
        if (!r.isOverride && !r.refs) ++out->rawOnly;
    }
    return true;
}

// ---- the plan still describes Data -------------------------------------------------------------------------------

std::wstring PluginPathIn(const std::wstring& data, const std::wstring& overlay, const std::string& name) {
    std::error_code ec;
    if (!overlay.empty()) {
        const std::filesystem::path p = std::filesystem::path(overlay) / Wide(name);
        // The long-path form (a path over 260 characters). Only "not there" falls back to Data's copy; any other error
        // (the overlay's copy exists but cannot be examined) returns the overlay path, so reading it reports the problem.
        const auto st = std::filesystem::status(LongPathOf(p), ec);
        // A path near MAX_PATH or past it is returned in the long form, so that every caller can open it.
        auto result = [&] { return p.wstring().size() >= 240 ? LongPathOf(p).wstring() : p.wstring(); };
        if (!ec && std::filesystem::is_regular_file(st)) return result();
        if (ec && ec != std::errc::no_such_file_or_directory && ec != std::errc::not_a_directory) return result();
    }
    return (std::filesystem::path(data) / Wide(name)).wstring();
}

bool DataListing(const std::wstring& data, const std::wstring& overlay, std::string* text, std::string* sha256) {
    std::map<std::string, std::string> lines;  // lower name -> line
    auto add = [&](const std::wstring& folder, bool isOverlay) {
        std::error_code ec;
        if (folder.empty() || !std::filesystem::is_directory(std::filesystem::path(folder), ec)) return isOverlay;
        for (const auto& e : std::filesystem::directory_iterator(std::filesystem::path(folder), ec)) {
            std::error_code e2;
            if (!e.is_regular_file(e2)) continue;
            const std::string ext = Lower(Narrow(e.path().extension().wstring()));
            if (ext != ".esp" && ext != ".esm" && ext != ".esl") continue;
            const std::string name = Narrow(e.path().filename().wstring());
            const auto size = e.file_size(e2);
            const auto mtime = std::filesystem::last_write_time(e.path(), e2).time_since_epoch().count();
            lines[Lower(name)] = name + "|" + std::to_string(size) + "|" + std::to_string(static_cast<long long>(mtime)) + (isOverlay ? "|overlay" : "");
        }
        return !ec;
    };
    if (!add(data, false)) return false;
    add(overlay, true);
    text->clear();
    for (const auto& l : lines) *text += l.second + "\n";
    // SHA-256 of the text through a scratch stamp: hash it in memory.
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE h = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return false;
    uint8_t d[32];
    bool ok = BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0) == 0 &&
              BCryptHashData(h, reinterpret_cast<PUCHAR>(text->data()), static_cast<ULONG>(text->size()), 0) == 0 && BCryptFinishHash(h, d, 32, 0) == 0;
    if (h) BCryptDestroyHash(h);
    BCryptCloseAlgorithmProvider(alg, 0);
    if (!ok) return false;
    sha256->clear();
    char two[4];
    for (uint8_t b : d) {
        snprintf(two, sizeof two, "%02X", b);
        *sha256 += two;
    }
    return true;
}

bool DataListing(const std::wstring& data, std::string* text, std::string* sha256) { return DataListing(data, std::wstring(), text, sha256); }

namespace {

std::string StrOf(const Value& v, const char* key) {
    const Value* x = v.Find(key);
    return x && x->kind() == Value::Kind::String ? x->AsString() : std::string();
}

int64_t IntOf(const Value& v, const char* key, int64_t dflt = 0) {
    const Value* x = v.Find(key);
    int64_t n = 0;
    return x && x->ToInt(&n) ? n : dflt;
}

bool BoolOfKey(const Value& v, const char* key, bool dflt) {
    const Value* x = v.Find(key);
    return x && x->kind() == Value::Kind::Bool ? x->AsBool() : dflt;
}

uint32_t ParseHex(const std::string& s) { return static_cast<uint32_t>(strtoul(s.c_str(), nullptr, 16)); }

std::vector<std::string> LinesOf(const std::string& text) {
    std::vector<std::string> out;
    size_t p = 0;
    while (p < text.size()) {
        size_t e = text.find('\n', p);
        out.push_back(text.substr(p, e == std::string::npos ? std::string::npos : e - p));
        p = e == std::string::npos ? text.size() : e + 1;
    }
    return out;
}

// The same file by its resolved path (case-insensitive, junctions and links followed; the file need not exist).
bool SamePathLoose(const std::wstring& a, const std::wstring& b) {
    auto parts = [](const std::wstring& p) {
        std::error_code ec;
        std::filesystem::path c = std::filesystem::weakly_canonical(std::filesystem::path(p), ec);
        if (ec) c = std::filesystem::absolute(std::filesystem::path(p), ec);
        std::vector<std::wstring> v;
        for (const auto& x : c) {
            std::wstring w = x.wstring();
            while (!w.empty() && (w.back() == L'\\' || w.back() == L'/')) w.pop_back();
            if (w.empty()) continue;
            for (auto& ch : w) ch = static_cast<wchar_t>(towlower(ch));
            v.push_back(w);
        }
        return v;
    };
    return parts(a) == parts(b);
}

bool ReadText(const std::filesystem::path& p, std::string* out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out->assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

}  // namespace

namespace {
// A plugin name that goes into a path: a file name, nothing more (no folders, no drive, no "..").
bool SafePluginName(const std::string& n) { return !n.empty() && n != "." && n != ".." && n.find_first_of("\\/:") == std::string::npos; }
}  // namespace

bool PlanCheck(const Value& plan, const std::wstring& planDir, const std::wstring& exePath, const std::wstring& patternsPath,
               std::vector<std::string>* problems, std::vector<std::string>* notes) {
    const size_t before = problems->size();
    // Names read from plan.json become paths: refused before any is built.
    {
        std::vector<std::string> names{StrOf(plan, "plugin")};
        if (const Value* dl = plan.Find("dependents"))
            for (const Value& d : dl->Items()) names.push_back(StrOf(d, "plugin"));
        if (const Value* st = plan.Find("stamps"))
            for (const Value& d : st->Items()) names.push_back(StrOf(d, "plugin"));
        for (const auto& n : names)
            if (!SafePluginName(n)) problems->push_back("the plan names a plugin that is not a plain file name (\"" + n + "\"): it would leave its folder; the plan is refused");
        if (problems->size() != before) return false;
    }
    const std::wstring data = Wide(StrOf(plan, "data"));
    const std::wstring overlay = Wide(StrOf(plan, "overlay"));
    if (StrOf(plan, "format") != "skqeedit-eslify-plan") problems->push_back("it is not an eslify plan");
    // plan.json itself: what verify reads from it (the records, order_free_lists, known_lookalikes) is as the tool wrote it.
    {
        std::string now, want;
        if (!FileSha256(planDir + L"\\plan.json", &now)) {
            problems->push_back("cannot read plan.json in " + Narrow(planDir));
        } else if (!ReadText(std::filesystem::path(planDir) / L"plan.sha256", &want)) {
            problems->push_back("plan.sha256 (the stamp of plan.json) is missing: the plan cannot be trusted");
        } else {
            while (!want.empty() && (want.back() == '\n' || want.back() == '\r' || want.back() == ' ')) want.pop_back();
            if (Lower(want) != Lower(now)) problems->push_back("plan.json changed since the plan was made (it does not match plan.sha256)");
        }
    }
    // Every plugin the plan read.
    std::set<std::string> stamped, badStamp;
    if (const Value* st = plan.Find("stamps")) {
        for (const Value& s : st->Items()) {
            const std::string name = StrOf(s, "plugin");
            stamped.insert(Lower(name));
            FileStamp now;
            const std::string stampPath = StrOf(s, "path");
            const std::string where = stampPath.empty() ? std::string("in Data") : "(" + stampPath + ")";
            // The plan must have read the copy that wins now: a newer copy in the out folder (an earlier run wrote it) would be
            // missed by a plan that read Data's.
            {
                const std::wstring expected = PluginPathIn(data, overlay, name);
                if (!SamePathLoose(stampPath.empty() ? data + L"\\" + Wide(name) : Wide(stampPath), expected)) {
                    problems->push_back(name + ": the plan read " + (stampPath.empty() ? "Data's copy" : stampPath) + ", but the file it would read now is " + Narrow(expected) +
                                        " (a newer copy)");
                    badStamp.insert(Lower(name));
                    continue;
                }
            }
            if (!StampFile(stampPath.empty() ? data + L"\\" + Wide(name) : Wide(stampPath), &now)) {
                problems->push_back(name + ": cannot read the original " + where + " (it was there when the plan was made)");
                badStamp.insert(Lower(name));
            } else if (now.size != static_cast<uint64_t>(IntOf(s, "size")) || now.crc32 != StrOf(s, "crc32") || now.sha256 != StrOf(s, "sha256")) {
                problems->push_back(name + ": the original " + where + " changed since the plan was made (size, CRC32 or SHA-256 differ from the stamp)");
                badStamp.insert(Lower(name));
            }
        }
    }
    const Value* inputs = plan.Find("inputs");
    if (!inputs) {
        problems->push_back("the plan has no inputs section (stamps of the exe, patterns.json, plugins.txt, its map files and Data's listing)");
        return problems->size() == before;
    }
    auto hashIs = [&](const std::wstring& path, const std::string& want, const std::string& what) {
        std::string now;
        if (!FileSha256(path, &now)) problems->push_back(what + ": cannot read " + Narrow(path));
        else if (now != want) problems->push_back(what + " changed since the plan was made");
    };
    if (!exePath.empty()) hashIs(exePath, StrOf(*inputs, "exe_sha256"), "skqeedit itself (the record lists depend on it)");
    if (!patternsPath.empty()) hashIs(patternsPath, StrOf(*inputs, "patterns_sha256"), "patterns.json");
    if (const Value* pt = inputs->Find("plugins_txt")) hashIs(Wide(StrOf(*pt, "path")), StrOf(*pt, "sha256"), "plugins.txt (" + StrOf(*pt, "path") + ")");
    if (const Value* files = inputs->Find("files"))
        for (const Value& f : files->Items()) hashIs(planDir + L"\\" + Wide(StrOf(f, "file")), StrOf(f, "sha256"), "the plan's file " + StrOf(f, "file"));
    // The catalog map and map document in the out folder: as the plan saw them (a file placed there after a dry run would be replaced
    // by the run unread; an empty hash is "was not there").
    if (const Value* oc = inputs->Find("out_catalog_files"))
        for (const Value& f : oc->Items()) {
            const std::string want = StrOf(f, "sha256"), path = StrOf(f, "path");
            std::string now;
            const bool there = FileSha256(Wide(path), &now);
            if (want.empty() && there) problems->push_back(path + " was not in the out folder when the plan was made and is now: plan again");
            else if (!want.empty() && !there) problems->push_back(path + " was in the out folder when the plan was made and is gone: plan again");
            else if (!want.empty() && Lower(now) != Lower(want)) problems->push_back(path + " changed since the plan was made: plan again");
        }
    // Data's plugin listing (name, size, time). A plugin added or removed, a stamped one whose bytes changed (the stamps
    // above), or an unstamped one that now names the target as a master refuses the plan; a plugin merely touched (a
    // redeploy rewrites times) does not.
    std::string text, sha;
    if (!DataListing(data, overlay, &text, &sha)) {
        problems->push_back("cannot list the plugins of " + Narrow(data));
    } else if (sha != StrOf(*inputs, "data_listing_sha256")) {
        std::string was;
        if (!ReadText(std::filesystem::path(planDir) / L"data_listing.txt", &was)) {
            problems->push_back("data_listing.txt of the plan cannot be read");
        } else {
            auto parse = [](const std::string& t) {
                std::map<std::string, std::pair<std::string, std::string>> m;  // lower name -> (name, size|time)
                for (const auto& l : LinesOf(t)) {
                    const size_t bar = l.find('|');
                    if (bar == std::string::npos) continue;
                    m[Lower(l.substr(0, bar))] = {l.substr(0, bar), l.substr(bar + 1)};
                }
                return m;
            };
            const auto a = parse(was), b = parse(text);
            const std::string targetName = StrOf(plan, "plugin");
            std::vector<std::string> shown;
            for (const auto& [low, nl] : b) {
                auto it = a.find(low);
                if (it == a.end()) {
                    shown.push_back(nl.first + " (added)");
                } else if (it->second.second != nl.second) {
                    if (stamped.count(low)) {
                        if (!badStamp.count(low) && notes) notes->push_back(nl.first + ": its size or modified time changed since the plan, its bytes did not");
                        continue;
                    }
                    std::vector<std::string> masters;
                    std::string why;
                    if (!ReadTes4Masters(PluginPathIn(data, overlay, nl.first), &masters, &why)) {
                        shown.push_back(nl.first + " (changed, and it does not read)");
                        continue;
                    }
                    bool names = false;
                    for (const auto& m : masters) names = names || Lower(m) == Lower(targetName);
                    if (names) shown.push_back(nl.first + " (changed, and now names " + targetName + " as a master)");
                    else if (notes) notes->push_back(nl.first + ": its size or modified time changed since the plan; it does not name " + targetName + ", so it does not matter");
                }
            }
            for (const auto& [low, nl] : a)
                if (!b.count(low)) shown.push_back(nl.first + " (removed)");
            if (!shown.empty()) {
                std::string detail;
                for (size_t i = 0; i < shown.size() && i < 8; ++i) detail += (detail.empty() ? ": " : ", ") + shown[i];
                if (shown.size() > 8) detail += ", ... (" + std::to_string(shown.size()) + " in all)";
                problems->push_back(std::string(overlay.empty() ? "the plugins in Data" : "the plugins in Data or the out folder") + " changed since the plan was made" + detail +
                                    "; a plugin added, removed or replaced may name the target as a master, so plan again");
            }
        }
    }
    return problems->size() == before;
}

// ---- verify -------------------------------------------------------------------------------------------------------

namespace {

// Lists inside a value compared as sets: only for the signatures the plan names (none by default).
void Canon(Value* v) {
    if (v->kind() == Value::Kind::List) {
        for (auto& it : v->Items()) Canon(&it);
        std::sort(v->Items().begin(), v->Items().end(), [](const Value& a, const Value& b) {
            std::string x, y;
            WriteJson(a, &x);
            WriteJson(b, &y);
            return x < y;
        });
    } else if (v->kind() == Value::Kind::Map) {
        for (auto& m : const_cast<std::vector<Value::Member>&>(v->Members())) Canon(&m.second);
    }
}

// The record's fields as "SIG=json" strings IN FILE ORDER (a reordered subrecord is a different record: the OR flag of
// a condition chains to the next one); FormIDs pointing at the target (index idx) shown as M:<object>, old objects
// mapped to new when `mapOld` (the original). Only the signatures in `orderFree` have their list values sorted.
std::vector<std::string> Shape(const Plugin& pl, const Record& r, int idx, const std::unordered_map<uint32_t, uint32_t>& oldToNew, bool mapOld,
                               const std::set<std::string>& orderFree, std::map<std::string, int>* relaxed = nullptr) {
    Plugin::FormIdMap cb = [&](uint32_t fid, const std::string&) -> Value {
        const uint32_t hi = fid >> 24;
        uint32_t obj = fid & 0xFFFFFF;
        if (static_cast<int>(hi) == idx) {
            if (mapOld) {
                auto it = oldToNew.find(obj);
                if (it != oldToNew.end()) obj = it->second;
            }
            return Value::Str("M:" + Hex6(obj));
        }
        return Value::Str(Hex8(fid));
    };
    std::vector<std::string> out;
    for (auto& f : pl.Fields(r, &cb)) {
        if (orderFree.count(f.sig)) {
            Canon(&f.value);
            if (relaxed) ++(*relaxed)[f.sig];
        }
        std::string j;
        WriteJson(f.value, &j);
        out.push_back(f.sig + "=" + j);
    }
    return out;
}

// Every byte that differs between the original `o` and the compacted `s` lies in a 4-byte window where the original
// holds an old FormID and the compacted copy its new one (same length): a FormID renumbered in a field the decoder
// reads as plain data. Any other change is rejected.
bool OnlyFormIdSwaps(const uint8_t* o, size_t on, const uint8_t* s, size_t sn, const std::unordered_map<uint32_t, uint32_t>& rawMap) {
    if (on != sn) return false;
    size_t i = 0;
    while (i < on) {
        if (o[i] == s[i]) {
            ++i;
            continue;
        }
        bool ok = false;
        for (size_t j = i >= 3 ? i - 3 : 0; j <= i && j + 4 <= on && !ok; ++j) {
            uint32_t a, b;
            memcpy(&a, o + j, 4);
            memcpy(&b, s + j, 4);
            auto it = rawMap.find(a);
            if (it != rawMap.end() && it->second == b) {
                ok = true;
                i = j + 4;
            }
        }
        if (!ok) return false;
    }
    return true;
}

// The record header besides its size and FormID: flags (the compressed bit aside: the body's bytes decide), version
// control, form version. Deleted, Initially Disabled, Persistent and the rest are part of the record.
bool SameHeader(const Plugin& a, const Record& ra, const Plugin& b, const Record& rb, std::string* what = nullptr) {
    if (ra.offset + 24 > a.size() || rb.offset + 24 > b.size()) return false;
    const uint8_t* pa = a.bytes() + ra.offset;
    const uint8_t* pb = b.bytes() + rb.offset;
    uint32_t fa, fb;
    memcpy(&fa, pa + 8, 4);
    memcpy(&fb, pb + 8, 4);
    if ((fa & ~0x40000u) != (fb & ~0x40000u)) {
        if (what) {
            char buf[64];
            snprintf(buf, sizeof buf, "record flags 0x%X -> 0x%X", fa & ~0x40000u, fb & ~0x40000u);
            *what = buf;
        }
        return false;
    }
    if (memcmp(pa + 16, pb + 16, 8) != 0) {
        if (what) *what = "version control info or form version";
        return false;
    }
    return true;
}

bool SameBytes(const Plugin& a, const Record& ra, const Plugin& b, const Record& rb) {
    if (!SameHeader(a, ra, b, rb)) return false;
    std::vector<uint8_t> sa, sb;
    const uint8_t *pa = nullptr, *pb = nullptr;
    size_t na = 0, nb = 0;
    if (!a.Body(ra, &sa, &pa, &na) || !b.Body(rb, &sb, &pb, &nb)) return false;
    return na == nb && (na == 0 || memcmp(pa, pb, na) == 0);
}

// The groups around each record, outermost first: (group type, label). Index = the record's index in records().
using Chain = std::vector<std::pair<uint32_t, uint32_t>>;
std::vector<Chain> ChainsOf(const Plugin& pl) {
    std::vector<Chain> out(pl.records().size());
    Chain stack;
    for (const FileNode& n : pl.nodes()) {
        if (n.isGroup) {
            if (n.offset + 24 > pl.size()) continue;
            uint32_t label, type;
            memcpy(&label, pl.bytes() + n.offset + 8, 4);
            memcpy(&type, pl.bytes() + n.offset + 12, 4);
            stack.resize(std::min<size_t>(stack.size(), static_cast<size_t>(n.depth)));
            stack.emplace_back(type, label);
        } else if (n.recordIndex >= 0 && static_cast<size_t>(n.recordIndex) < out.size()) {
            Chain c(stack.begin(), stack.begin() + std::min<size_t>(stack.size(), static_cast<size_t>(n.depth)));
            out[static_cast<size_t>(n.recordIndex)] = std::move(c);
        }
    }
    return out;
}

// Groups with nothing in them. Renumbering can drop an emptied block, never add an empty group.
size_t EmptyGroups(const Plugin& pl) {
    const auto& nodes = pl.nodes();
    size_t n = 0;
    for (size_t i = 0; i < nodes.size(); ++i)
        if (nodes[i].isGroup && (i + 1 >= nodes.size() || nodes[i + 1].depth <= nodes[i].depth)) ++n;
    return n;
}

// Group types whose label is a FormID (a world, a cell, a topic): renumbered with the record.
bool LabelIsFormId(uint32_t type) { return type == 1 || type == 6 || type == 7 || type == 8 || type == 9 || type == 10; }

std::string ChainText(const Chain& c) {
    std::string s;
    for (const auto& [t, l] : c)
        s += (s.empty() ? "" : "/") + std::to_string(t) + ":" + (LabelIsFormId(t) ? Hex8(l) : t == 0 ? std::string(reinterpret_cast<const char*>(&l), 4) : std::to_string(l));
    return s.empty() ? "top level" : s;
}

// A plugin read without its string tables (both sides of a localized plugin: the text is not what is compared, the
// tables are compared as files).
std::unique_ptr<Plugin> OpenNoStrings(const std::wstring& path, const PatternCatalog& catalog, std::string* err) {
    std::ifstream f(std::filesystem::path(path), std::ios::binary);
    if (!f) {
        *err = "cannot read " + Narrow(path);
        return nullptr;
    }
    std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return Plugin::FromMemory(b.data(), b.size(), Narrow(std::filesystem::path(path).filename().wstring()), catalog, err);
}

}  // namespace

VerifyReport VerifyCompacted(const Value& plan, const MapDocument& map, const std::wstring& compactedDir, const PatternCatalog& catalog) {
    VerifyReport rep;
    auto FAIL = [&](const std::string& s) { rep.lines.push_back("FAIL  " + s); ++rep.fails; };
    auto WARN = [&](const std::string& s) { rep.lines.push_back("WARN  " + s); ++rep.warns; };
    auto OK = [&](const std::string& s) { rep.lines.push_back("ok    " + s); };
    auto NOTE = [&](const std::string& s) { rep.lines.push_back("note  " + s); };

    const std::wstring data = Wide(StrOf(plan, "data"));
    const std::filesystem::path compacted = LongPathOf(std::filesystem::path(compactedDir));
    if (!BoolOfKey(plan, "eligible", false)) {
        FAIL("the plan says the plugin is not eligible: there is nothing to verify");
        return rep;
    }
    std::unordered_map<uint32_t, uint32_t> oldToNew;
    for (const auto& r : map.rows)
        if (r.placed && r.oldId != r.newId) oldToNew[r.oldId] = r.newId;  // the records that move
    std::unordered_map<uint32_t, uint32_t> newToOld;
    for (const auto& [o, n] : oldToNew) newToOld[n] = o;
    std::set<std::string> orderFree, lookalikes;
    if (const Value* l = plan.Find("order_free_lists"))
        for (const Value& x : l->Items()) orderFree.insert(x.AsString());
    if (const Value* l = plan.Find("known_lookalikes"))
        for (const Value& x : l->Items()) lookalikes.insert(Lower(x.AsString()));

    std::map<std::string, const Value*> stampOf;
    if (const Value* st = plan.Find("stamps"))
        for (const Value& s : st->Items()) stampOf[Lower(StrOf(s, "plugin"))] = &s;

    struct Item {
        std::string name;
        int masterIndex;
        bool isTarget, active;
        const Value* records;
    };
    std::vector<Item> items;
    std::set<std::string> planned;  // lower-case names of every plugin the plan accounts for
    std::vector<std::pair<std::string, std::string>> untouched;  // plugins that must be byte-identical when present: name, why
    const Value* target = plan.Find("target");
    const std::string targetName = target ? StrOf(*target, "plugin") : std::string();
    // patch_only: a plan made for a patch (eslify patch): no target, the dependents listed are compared.
    const bool patchOnly = BoolOfKey(plan, "patch_only", false);
    if (!patchOnly) {
        if (!target || targetName.empty()) {
            FAIL("the plan has no target");
            return rep;
        }
        items.push_back({targetName, static_cast<int>(IntOf(*target, "own_index")), true, true, target->Find("records")});
        planned.insert(Lower(targetName));
    }
    if (const Value* deps = plan.Find("dependents"))
        for (const Value& d : deps->Items()) {
            const std::string status = StrOf(d, "status"), name = StrOf(d, "plugin");
            planned.insert(Lower(name));
            if (status == "update") items.push_back({name, static_cast<int>(IntOf(d, "master_index")), false, BoolOfKey(d, "active", true), d.Find("records")});
            else untouched.emplace_back(name, status == "anomalous" ? "an anomalous patch, left as it is" : "it needs no change");
        }

    // Every plugin in the folder is accounted for.
    {
        std::error_code ec;
        for (const auto& e : std::filesystem::directory_iterator(compacted, ec)) {
            std::error_code e2;
            if (!e.is_regular_file(e2)) continue;
            const std::string ext = Lower(Narrow(e.path().extension().wstring()));
            if (ext != ".esp" && ext != ".esm" && ext != ".esl") continue;
            const std::string name = Narrow(e.path().filename().wstring());
            if (!planned.count(Lower(name))) FAIL(name + ": a plugin in the compacted folder that the plan does not name (neither the target nor one of its dependents)");
        }
    }
    // Files that are not plugins or Strings: not accounted for here (outside files are phase 4's); the folder is what gets shipped.
    {
        std::vector<std::string> other;
        std::error_code ec;
        for (auto it = std::filesystem::recursive_directory_iterator(compacted, ec); !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
            std::error_code e2;
            if (!it->is_regular_file(e2)) continue;
            const std::filesystem::path rel = std::filesystem::relative(it->path(), compacted, e2);
            const std::string top = Lower(Narrow(*rel.begin()));
            if (top == "strings" || top == "skqe-eslification") continue;
            const std::string ext = Lower(Narrow(it->path().extension().wstring()));
            if (rel.has_parent_path() == false && (ext == ".esp" || ext == ".esm" || ext == ".esl")) continue;  // plugins: above
            other.push_back(Narrow(rel.wstring()));
        }
        if (!other.empty()) {
            std::string list;
            for (size_t i = 0; i < other.size() && i < 20; ++i) list += (list.empty() ? "" : ", ") + other[i];
            if (other.size() > 20) list += ", ... (" + std::to_string(other.size()) + " in all)";
            WARN(std::to_string(other.size()) + " file(s) in the compacted folder that verify does not account for (not plugins, not Strings): " + list);
        }
    }
    std::map<std::string, int> relaxedLists;       // order_free_lists signatures actually applied
    std::set<std::string> usedLookalikes;          // known_lookalikes spots actually accepted
    // Plugins that need no change are byte-identical to the original when they are in the folder.
    for (const auto& [name, why] : untouched) {
        const std::filesystem::path p = compacted / Wide(name);
        std::error_code ec;
        if (!std::filesystem::exists(p, ec)) continue;
        std::string now;
        auto st = stampOf.find(Lower(name));
        if (!FileSha256(p.wstring(), &now)) FAIL(name + ": cannot read it in the compacted folder");
        else if (st == stampOf.end()) WARN(name + ": in the compacted folder (" + why + ") and the plan holds no stamp for it");
        else if (now != StrOf(*st->second, "sha256")) FAIL(name + ": changed in the compacted folder, but " + why + ": it must be byte-identical to the original");
        else OK(name + ": byte-identical to the original (" + why + ")");
    }
    // String tables: renumbering never changes text, so a Strings file in the folder must be Data's.
    {
        std::error_code ec;
        const std::filesystem::path strings = compacted / L"Strings";
        if (std::filesystem::is_directory(strings, ec))
            for (const auto& e : std::filesystem::directory_iterator(strings, ec)) {
                if (!e.is_regular_file(ec)) continue;
                const std::string n = Narrow(e.path().filename().wstring());
                const std::filesystem::path orig = std::filesystem::path(data) / L"Strings" / e.path().filename();
                std::string a, b;
                if (!FileSha256(orig.wstring(), &a)) FAIL("Strings\\" + n + ": there is no such file in Data's Strings: the compacted folder holds a table of its own");
                else if (!FileSha256(e.path().wstring(), &b) || a != b) FAIL("Strings\\" + n + ": differs from Data's (renumbering never changes text)");
                else OK("Strings\\" + n + ": identical to Data's");
            }
    }

    for (const Item& it : items) {
        const std::string& name = it.name;
        const std::filesystem::path savedPath = compacted / Wide(name);
        std::error_code ec;
        if (!std::filesystem::exists(savedPath, ec)) {
            if (it.active) FAIL(name + ": not in the compacted folder");
            else WARN(name + ": not in the compacted folder (not active in the load order, so a run with it may have left it out)");
            continue;
        }
        std::string err;
        auto saved = Plugin::Open(savedPath.wstring(), catalog, &err);
        const std::wstring origPath = [&] {
            auto st = stampOf.find(Lower(name));
            const std::string sp = st == stampOf.end() ? std::string() : StrOf(*st->second, "path");
            return sp.empty() ? data + L"\\" + Wide(name) : Wide(sp);
        }();
        auto orig = Plugin::Open(origPath, catalog, &err);
        if (!saved || !orig) {
            FAIL(name + ": cannot open (" + err + ")");
            continue;
        }
        if (orig->localized()) {
            // Text must not enter the comparison: both sides read as IDs.
            saved = OpenNoStrings(savedPath.wstring(), catalog, &err);
            orig = OpenNoStrings(origPath, catalog, &err);
            if (!saved || !orig) {
                FAIL(name + ": cannot open (" + err + ")");
                continue;
            }
        }
        const int before = rep.fails;
        const int idx = it.masterIndex;
        int shown = 0;
        auto fail = [&](const std::string& s) {
            if (shown++ < 25) FAIL(s);
            else ++rep.fails;
        };
        if (saved->masters() != orig->masters()) fail(name + ": its master list changed");
        if (EmptyGroups(*saved) > EmptyGroups(*orig))
            fail(name + ": the compacted plugin has " + std::to_string(EmptyGroups(*saved)) + " empty group(s), the original " + std::to_string(EmptyGroups(*orig)) +
                 " (renumbering never adds a group with nothing in it)");

        // ---- TES4, subrecord by subrecord
        {
            const Record& ho = orig->header();
            const Record& hs = saved->header();
            std::vector<Plugin::RawSub> so, ss;
            if (!orig->RawSubrecords(ho, &so) || !saved->RawSubrecords(hs, &ss)) {
                fail(name + ": cannot read the TES4 header subrecords");
            } else {
                uint32_t fo, fs;
                memcpy(&fo, orig->bytes() + ho.offset + 8, 4);
                memcpy(&fs, saved->bytes() + hs.offset + 8, 4);
                const uint32_t mask = it.isTarget ? ~0x200u : ~0u;
                if ((fo & mask) != (fs & mask)) fail(name + ": the TES4 flags changed (0x" + Hex8(fo) + " -> 0x" + Hex8(fs) + ")" + (it.isTarget ? " besides the ESL flag" : ""));
                if (it.isTarget) {
                    const bool wantEsl = BoolOfKey(*target, "esl_flag", false);
                    if (wantEsl && !(fs & 0x200)) fail(name + ": the ESL flag is not set");
                    if (!wantEsl && (fs & 0x200)) fail(name + ": the ESL flag is set, the plan did not set it (.esl file)");
                }
                if (memcmp(orig->bytes() + ho.offset + 16, saved->bytes() + hs.offset + 16, 8) != 0) fail(name + ": the TES4 form version or version control info changed");
                if (so.size() != ss.size()) {
                    fail(name + ": the TES4 header has " + std::to_string(ss.size()) + " subrecords, the original " + std::to_string(so.size()));
                } else {
                    for (size_t i = 0; i < so.size(); ++i) {
                        if (so[i].sig != ss[i].sig) {
                            fail(name + ": TES4 subrecord " + std::to_string(i) + " is " + ss[i].sig + ", the original's " + so[i].sig);
                            continue;
                        }
                        const std::string& sig = so[i].sig;
                        if (sig == "HEDR") {
                            if (so[i].bytes.size() < 12 || ss[i].bytes.size() < 12) {
                                fail(name + ": HEDR is shorter than 12 bytes");
                                continue;
                            }
                            if (memcmp(so[i].bytes.data(), ss[i].bytes.data(), 4) != 0) fail(name + ": its HEDR version changed");
                            // The count of records and groups follows the structure: what the file gained or lost.
                            uint32_t co, cs, no, ns;
                            memcpy(&co, so[i].bytes.data() + 4, 4);
                            memcpy(&cs, ss[i].bytes.data() + 4, 4);
                            memcpy(&no, so[i].bytes.data() + 8, 4);
                            memcpy(&ns, ss[i].bytes.data() + 8, 4);
                            const long long delta = static_cast<long long>(saved->nodes().size()) - static_cast<long long>(orig->nodes().size());
                            // (or the true count: a refresh of the header corrects a count the original had wrong.)
                            const long long actual = static_cast<long long>(saved->nodes().size()) - 1;
                            if (static_cast<long long>(cs) - static_cast<long long>(co) != delta && static_cast<long long>(cs) != actual)
                                fail(name + ": HEDR's record count is " + std::to_string(cs) + " (original " + std::to_string(co) + "), but the file holds " +
                                     std::to_string(delta) + " more records and groups than the original");
                            if (it.isTarget) {
                                const uint32_t want = ParseHex(StrOf(*target, "next_object_id"));
                                if ((ns & 0xFFFFFF) != want) fail(name + ": next object ID is " + Hex6(ns) + ", planned " + Hex6(want));
                                if ((no >> 24) != (ns >> 24)) fail(name + ": the top byte of the next object ID changed");
                            } else if (no != ns) {
                                fail(name + ": its next object ID changed (" + Hex6(no) + " -> " + Hex6(ns) + ")");
                            }
                        } else if (sig == "ONAM") {
                            // The overrides' FormIDs: the target's renumbered ones follow the map, in order.
                            const auto& a = so[i].bytes;
                            const auto& b = ss[i].bytes;
                            bool same = a.size() == b.size();
                            for (size_t k = 0; same && k + 4 <= a.size(); k += 4) {
                                uint32_t x, y;
                                memcpy(&x, a.data() + k, 4);
                                memcpy(&y, b.data() + k, 4);
                                if (static_cast<int>(x >> 24) == idx) {
                                    auto m = oldToNew.find(x & 0xFFFFFF);
                                    if (m != oldToNew.end()) x = (x & 0xFF000000u) | m->second;
                                }
                                same = x == y;
                            }
                            if (!same) fail(name + ": ONAM (the list of overridden records) is not the original's with the renumbered IDs mapped");
                        } else if (so[i].bytes != ss[i].bytes) {
                            fail(name + ": the TES4 subrecord " + sig + " changed");
                        }
                    }
                }
            }
        }

        // ---- records
        std::unordered_map<uint32_t, const Record*> origBy;
        std::unordered_map<uint32_t, std::vector<const Record*>> savedBy;
        {
            std::unordered_set<uint32_t> dupO;
            for (size_t i = 1; i < orig->records().size(); ++i)
                if (!origBy.emplace(orig->records()[i].formId, &orig->records()[i]).second && dupO.insert(orig->records()[i].formId).second)
                    fail(name + ": the original holds record " + Hex8(orig->records()[i].formId) + " more than once (the plan should not have been made)");
            for (size_t i = 1; i < saved->records().size(); ++i) savedBy[saved->records()[i].formId].push_back(&saved->records()[i]);
            for (const auto& [fid, v] : savedBy)
                if (v.size() > 1) fail(name + ": record " + Hex8(fid) + " (" + v[0]->type + ") is in the compacted plugin " + std::to_string(v.size()) + " times");
        }
        std::unordered_map<uint32_t, const Value*> plannedRec;  // raw FormID -> [form, override, refs, raw]
        if (it.records)
            for (const Value& r : it.records->Items())
                if (r.kind() == Value::Kind::List && !r.Items().empty()) plannedRec[ParseHex(r.Items()[0].AsString())] = &r;
        std::unordered_set<uint32_t> oldRaw, newRaw;
        std::unordered_map<uint32_t, uint32_t> rawMap;
        for (const auto& [o, n] : oldToNew) {
            oldRaw.insert((static_cast<uint32_t>(idx) << 24) | o);
            newRaw.insert((static_cast<uint32_t>(idx) << 24) | n);
            rawMap[(static_cast<uint32_t>(idx) << 24) | o] = (static_cast<uint32_t>(idx) << 24) | n;
        }
        const std::vector<Chain> chainO = ChainsOf(*orig), chainS = ChainsOf(*saved);
        size_t unchanged = 0, renumbered = 0, listed = 0;
        std::unordered_set<uint32_t> matched;
        std::vector<uint8_t> scratch;
        for (size_t i = 1; i < orig->records().size(); ++i) {
            const Record& o = orig->records()[i];
            auto pit = plannedRec.find(o.formId);
            uint32_t want = o.formId;
            const bool isOverride = pit != plannedRec.end() && pit->second->Items().size() > 1 && pit->second->Items()[1].AsInt() != 0;
            if (isOverride) {
                auto m = oldToNew.find(o.formId & 0xFFFFFF);
                if (m != oldToNew.end()) want = (o.formId & 0xFF000000u) | m->second;
            }
            auto sit = savedBy.find(want);
            if (sit == savedBy.end()) {
                fail(name + ": record " + Hex8(o.formId) + " (" + o.type + ") is missing" + (want != o.formId ? " (expected at " + Hex8(want) + ")" : ""));
                continue;
            }
            matched.insert(want);
            const Record& s = *sit->second.front();
            if (s.type != o.type) {
                fail(name + ": record " + Hex8(o.formId) + " is a " + o.type + ", at " + Hex8(want) + " there is a " + s.type);
                continue;
            }
            // The WRLD / CELL / DIAL it sits in: the original parent, renumbered when it is an old ID.
            uint32_t wantParent = o.parent;
            if (static_cast<int>(o.parent >> 24) == idx) {
                auto m = oldToNew.find(o.parent & 0xFFFFFF);
                if (m != oldToNew.end()) wantParent = (o.parent & 0xFF000000u) | m->second;
            }
            if (s.parent != wantParent) {
                fail(name + ": record " + Hex8(o.formId) + " (" + o.type + ") sits under " + Hex8(s.parent) + ", expected " + Hex8(wantParent));
                continue;
            }
            // The groups around it: the same kinds (temporary or persistent children, block, sub-block...) with the
            // labels that are FormIDs renumbered; an interior cell's block and sub-block follow its own object ID.
            {
                const size_t si = static_cast<size_t>(&s - &saved->records()[0]);
                const Chain& co = chainO[i];
                const Chain& cs = chainS[si];
                bool same = co.size() == cs.size();
                for (size_t k = 0; same && k < co.size(); ++k) {
                    if (co[k].first != cs[k].first) same = false;
                    else if (co[k].first == 2 || co[k].first == 3) continue;  // checked against the cell's own ID below
                    else if (LabelIsFormId(co[k].first)) {
                        uint32_t l = co[k].second;
                        if (static_cast<int>(l >> 24) == idx) {
                            auto m = oldToNew.find(l & 0xFFFFFF);
                            if (m != oldToNew.end()) l = (l & 0xFF000000u) | m->second;
                        }
                        same = l == cs[k].second;
                    } else {
                        same = co[k].second == cs[k].second;
                    }
                }
                if (same && o.type == "CELL" && cs.size() >= 3 && cs[1].first == 2 && cs[2].first == 3) {
                    const uint32_t id = s.formId & 0xFFFFFF;
                    same = cs[1].second == id % 10 && cs[2].second == (id / 10) % 10;
                }
                if (!same) {
                    fail(name + ": record " + Hex8(o.formId) + " (" + o.type + ") sits in groups " + ChainText(cs) + ", expected " + ChainText(co));
                    continue;
                }
            }
            if (pit == plannedRec.end()) {
                if (SameBytes(*orig, o, *saved, s)) ++unchanged;
                else fail(name + ": record " + Hex8(o.formId) + " (" + o.type + ") changed but the plan did not list it");
                continue;
            }
            ++listed;
            if (want != o.formId) ++renumbered;
            const std::string rec = name + ": record " + Hex8(o.formId) + " (" + o.type + ")";
            std::string what;
            if (!SameHeader(*orig, o, *saved, s, &what)) {
                fail(rec + ": the record header changed (" + what + ")");
                continue;
            }
            const uint8_t *ob = nullptr, *body = nullptr;
            size_t on = 0, n = 0;
            std::vector<uint8_t> scratchO;
            const bool haveO = orig->Body(o, &scratchO, &ob, &on);
            const bool haveS = saved->Body(s, &scratch, &body, &n);
            // A decoded FormID field still pointing at an old ID is never accepted.
            int decodedLeft = 0;
            Plugin::FormIdMap leftCb = [&](uint32_t fid, const std::string&) -> Value {
                const uint32_t obj = fid & 0xFFFFFF;
                if (static_cast<int>(fid >> 24) == idx && oldToNew.count(obj) && !newToOld.count(obj)) ++decodedLeft;
                return Value();
            };
            const std::vector<Field> savedFields = saved->Fields(s, &leftCb);
            // Old-looking bytes: in a subrecord the decoder reads (data that merely looks like an old ID: expected), or in
            // one it cannot read (never accepted, unless the plan lists that exact spot as not a FormID).
            int decodedHits = 0;
            std::vector<std::string> undecodedHits;
            if (haveS) {
                size_t subNo = 0;
                (void)subNo;
                WalkSubrecords(*saved, s, savedFields, [&](const std::string& sig, const uint8_t* data, size_t len, bool decoded) {
                    for (size_t k = 0; k + 4 <= len; ++k) {
                        uint32_t v;
                        memcpy(&v, data + k, 4);
                        if (!oldRaw.count(v) || newRaw.count(v)) continue;
                        if (decoded) {
                            ++decodedHits;
                        } else {
                            const std::string spot = name + "|" + Hex8(s.formId) + "|" + sig + "@" + std::to_string(k);
                            if (!lookalikes.count(Lower(spot))) undecodedHits.push_back(sig + "@" + std::to_string(k));
                            else usedLookalikes.insert(Lower(spot));
                        }
                    }
                });
            }
            if (decodedLeft) {
                fail(rec + ": " + std::to_string(decodedLeft) + " FormID field(s) still point at an old ID");
            } else if (!undecodedHits.empty()) {
                std::string spots;
                for (size_t k = 0; k < undecodedHits.size() && k < 3; ++k) spots += (spots.empty() ? "" : ", ") + undecodedHits[k];
                fail(rec + ": " + std::to_string(undecodedHits.size()) + " old FormID(s) left in a subrecord the decoder cannot read (" + spots +
                     "): not accepted unless the plan lists that spot as not a FormID");
            } else if (Shape(*orig, o, idx, oldToNew, true, orderFree, &relaxedLists) == Shape(*saved, s, idx, oldToNew, false, orderFree)) {
                if (decodedHits)
                    WARN(rec + ": " + std::to_string(decodedHits) + " value(s) that look like an old FormID are left in data the decoder reads as non-FormID "
                         "(a coincidence in e.g. navmesh triangles): expected");
            } else if (haveO && haveS && OnlyFormIdSwaps(ob, on, body, n, rawMap)) {
                WARN(rec + ": renumbered value(s) in a field the decoder reads as plain data: accepted, every changed byte is an old->new FormID swap");
            } else {
                fail(rec + " does not decode to the planned values (old IDs mapped to new, subrecords in the original's order)");
            }
        }
        for (const auto& [fid, v] : savedBy)
            if (!matched.count(fid)) fail(name + ": record " + Hex8(fid) + " (" + v[0]->type + ") was added");
        if (shown > 25) FAIL(name + ": " + std::to_string(shown - 25) + " more problem(s) not listed");
        if (rep.fails == before)
            OK(name + ": " + std::to_string(listed) + " listed record(s) correct (" + std::to_string(renumbered) + " renumbered), " +
               std::to_string(unchanged) + " other record(s) untouched" +
               (it.isTarget ? ", ESL flag " + std::string(BoolOfKey(*target, "esl_flag", false) ? "set" : "not set (.esl)") + ", next object ID " + StrOf(*target, "next_object_id") : std::string()));
    }
    (void)NOTE;
    // Every relaxation the plan carries and verify applied is said, even when the plan is genuine.
    for (const std::string& sig : orderFree)
        WARN("plan.json's order_free_lists names " + sig + ": the list values of " + sig + " were compared as sets in " + std::to_string(relaxedLists[sig]) +
             " listed record(s) (their order is not checked)");
    for (const std::string& spot : lookalikes)
        WARN("plan.json's known_lookalikes lists " + spot + ": " + (usedLookalikes.count(spot) ? "old-looking bytes there were accepted as not a FormID" : "not met in the compacted plugins"));
    return rep;
}

// ---- JSON ---------------------------------------------------------------------------------------------------------

std::string PrettyJson(const Value& v) {
    std::string out;
    if (v.kind() != Value::Kind::Map) {
        WriteJson(v, &out);
        return out + "\n";
    }
    out = "{\n";
    const auto& members = v.Members();
    for (size_t i = 0; i < members.size(); ++i) {
        std::string key;
        WriteJson(Value::Str(members[i].first), &key);
        out += "  " + key + ": ";
        const Value& m = members[i].second;
        if (m.kind() == Value::Kind::List && !m.Items().empty()) {
            out += "[\n";
            for (size_t k = 0; k < m.Items().size(); ++k) {
                std::string item;
                WriteJson(m.Items()[k], &item);
                out += "    " + item + (k + 1 < m.Items().size() ? ",\n" : "\n");
            }
            out += "  ]";
        } else {
            WriteJson(m, &out);
        }
        out += i + 1 < members.size() ? ",\n" : "\n";
    }
    out += "}\n";
    return out;
}

}  // namespace skqe::edit

#include "edit/eslify_headers.inc"
#include "edit/eslify_catalog.inc"
#include "eslify_files.inc"
