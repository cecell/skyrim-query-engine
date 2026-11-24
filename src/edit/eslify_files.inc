// ESLification, the files outside the plugins. Included at the end of eslify.cpp (see eslify_files.h).

#include <shlobj.h>

#include <regex>
#include <sstream>
#include <set>

#include "edit/eslify_files.h"
#include "edit/document.h"
#include "edit/eslmap.h"
#include "edit/seq.h"
#include "nif/nif_lib.h"
#include "nif/nif_source.h"

namespace skqe::edit {

namespace eslfiles {

namespace fs = std::filesystem;

std::string ToLower(std::string s) {
    for (auto& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}

std::wstring WideOf(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string NarrowOf(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::string Backslashes(std::string s) {
    for (auto& c : s)
        if (c == '/') c = '\\';
    return s;
}

std::string Sha256Of(const uint8_t* d, size_t n) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return std::string();
    uint8_t h[32];
    const bool ok = BCryptHash(alg, nullptr, 0, const_cast<PUCHAR>(d), static_cast<ULONG>(n), h, 32) == 0;
    BCryptCloseAlgorithmProvider(alg, 0);
    if (!ok) return std::string();
    std::string out;
    char b[4];
    for (uint8_t x : h) {
        snprintf(b, sizeof b, "%02X", x);
        out += b;
    }
    return out;
}

std::string Sha256Of(const std::vector<uint8_t>& v) { return Sha256Of(v.data(), v.size()); }
std::string Sha256Of(const std::string& v) { return Sha256Of(reinterpret_cast<const uint8_t*>(v.data()), v.size()); }

// A path in the \\?\ form, so that names past 260 characters read and write. A path that cannot be made absolute stays as it is.
fs::path LongPath(const fs::path& p) {
    std::error_code ec;
    fs::path a = fs::absolute(p, ec);
    if (ec) return p;
    a = a.lexically_normal();
    a.make_preferred();
    const std::wstring w = a.wstring();
    if (w.rfind(L"\\\\?\\", 0) == 0) return a;
    if (w.rfind(L"\\\\", 0) == 0) return fs::path(L"\\\\?\\UNC\\" + w.substr(2));
    return fs::path(L"\\\\?\\" + w);
}

// Names inside archives and plugins.txt are in the system code page; everything here is UTF-8.
std::wstring AcpToWide(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_ACP, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return std::wstring();
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_ACP, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

bool ReadAll(const fs::path& p, std::vector<uint8_t>* out, std::string* error) {
    out->clear();
    std::ifstream in(LongPath(p), std::ios::binary);
    if (!in) {
        if (error) *error = "cannot open " + NarrowOf(p.wstring());
        return false;
    }
    in.seekg(0, std::ios::end);
    const std::streamoff n = in.tellg();
    in.seekg(0);
    out->resize(static_cast<size_t>(n < 0 ? 0 : n));
    if (n > 0) in.read(reinterpret_cast<char*>(out->data()), n);
    if (!in && n > 0) {
        if (error) *error = "cannot read " + NarrowOf(p.wstring());
        out->clear();
        return false;
    }
    return true;
}

bool WriteAll(const fs::path& p, const uint8_t* d, size_t n, std::string* error) {
    std::error_code ec;
    fs::create_directories(LongPath(p.parent_path()), ec);
    std::ofstream o(LongPath(p), std::ios::binary | std::ios::trunc);
    if (!o) {
        if (error) *error = "cannot write " + NarrowOf(p.wstring());
        return false;
    }
    if (n) o.write(reinterpret_cast<const char*>(d), static_cast<std::streamsize>(n));
    o.flush();
    if (!o) {
        if (error) *error = "cannot write " + NarrowOf(p.wstring());
        return false;
    }
    return true;
}

bool StartsWith(const std::string& s, const std::string& p) { return s.size() >= p.size() && s.compare(0, p.size(), p) == 0; }
bool EndsWith(const std::string& s, const std::string& p) { return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0; }

std::string Trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

// "a\b\" for a folder prefix: lower case, backslashes, no leading backslash, one trailing backslash unless empty.
std::string NormPrefix(const std::string& p) {
    std::string n = ToLower(Backslashes(p));
    while (!n.empty() && n[0] == '\\') n.erase(0, 1);
    if (!n.empty() && n.back() != '\\') n += '\\';
    return n;
}

// True when `inner` is `outer` or below it; `onError` when either cannot be resolved (true for a "not inside Data" guard,
// false for a "stays inside the staging folder" check).
bool Inside(const fs::path& inner, const fs::path& outer, bool onError = true) {
    std::error_code ec1, ec2;
    fs::path a = fs::weakly_canonical(inner, ec1), b = fs::weakly_canonical(outer, ec2);
    if (ec1 || ec2) return onError;
    std::string x = ToLower(NarrowOf(a.wstring())), y = ToLower(NarrowOf(b.wstring()));
    while (!y.empty() && (y.back() == '\\' || y.back() == '/')) y.pop_back();
    if (y.empty()) return true;
    return x == y || (StartsWith(x, y) && (x[y.size()] == '\\' || x[y.size()] == '/'));
}

// Every regular file below dir (or directly in it), as the path below `base` with the caller's `spell` in front.
void ListDisk(const std::wstring& root, const std::string& prefix, bool recursive, std::map<std::string, ListedFile>* out,
              DataSource::Kind kind) {
    if (root.empty()) return;
    std::error_code ec;
    fs::path dir = LongPath(fs::path(root) / WideOf(prefix));
    if (!fs::is_directory(LongPath(dir), ec)) return;
    const std::wstring base = dir.wstring();
    auto add = [&](const fs::path& p) {
        std::wstring w = p.wstring();
        if (w.size() <= base.size()) return;
        size_t cut = base.size();
        while (cut < w.size() && (w[cut] == L'\\' || w[cut] == L'/')) ++cut;
        std::string rel = prefix + Backslashes(NarrowOf(w.substr(cut)));
        ListedFile lf;
        lf.path = rel;
        lf.source.kind = kind;
        lf.source.path = w;
        (*out)[ToLower(rel)] = lf;
    };
    if (recursive) {
        for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code e2;
            if (it->is_regular_file(e2)) add(it->path());
        }
    } else {
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code e2;
            if (it->is_regular_file(e2)) add(it->path());
        }
    }
}

}  // namespace eslfiles

bool IsSafeDataPath(const std::string& rel) {
    const std::string n = eslfiles::Backslashes(rel);
    if (n.empty() || n.front() == '\\' || n.back() == '\\' || n.find(':') != std::string::npos) return false;
    size_t a = 0;
    while (a <= n.size()) {
        size_t b = n.find('\\', a);
        if (b == std::string::npos) b = n.size();
        const std::string part = n.substr(a, b - a);
        if (part.empty() || part == "." || part == "..") return false;
        a = b + 1;
    }
    return true;
}

const char* OutsideKindName(OutsideKind k) {
    switch (k) {
        case OutsideKind::Script: return "script";
        case OutsideKind::Config: return "config";
        case OutsideKind::FaceGen: return "facegen";
        case OutsideKind::Voice: return "voice";
        case OutsideKind::Seq: return "seq";
        case OutsideKind::Ledger: return "ledger";
    }
    return "";
}

std::string NormalizeDataPath(const std::string& p) {
    std::string n = eslfiles::ToLower(eslfiles::Backslashes(p));
    while (!n.empty() && n[0] == '\\') n.erase(0, 1);
    return n;
}

// ---- DataFiles --------------------------------------------------------------------------------------------------------

std::string DataSource::Label() const {
    switch (kind) {
        case Out: return "out";
        case Loose: return "loose";
        case Archive: return "archive:" + eslfiles::NarrowOf(archive);
        default: return std::string();
    }
}

struct DataFiles::Impl {
    std::vector<std::unique_ptr<nif::MeshArchive>> archives;  // only archives that hold something indexed
    std::vector<std::wstring> names, paths;
};

DataFiles::DataFiles() : impl_(new Impl) {}
DataFiles::~DataFiles() = default;

namespace eslfiles {

bool GlobMatch(const std::string& pat, size_t pi, const std::string& s, size_t si);

// A plugin the game loads before the others: named .esm or .esl, or with the ESM flag in its TES4 header (the copy in the out
// folder first: it is the one a mod manager deploys over Data's).
bool IsMasterPlugin(const fs::path& dataDir, const fs::path& outDir, const std::wstring& lowerName) {
    const size_t dot = lowerName.find_last_of(L'.');
    if (dot != std::wstring::npos) {
        const std::wstring ext = lowerName.substr(dot);
        if (ext == L".esm" || ext == L".esl") return true;
    }
    std::ifstream in;
    if (!outDir.empty()) in.open(LongPath(outDir / lowerName), std::ios::binary);
    if (!in.is_open()) {
        in.clear();
        in.open(LongPath(dataDir / lowerName), std::ios::binary);
    }
    if (!in) return false;
    uint8_t h[12];
    in.read(reinterpret_cast<char*>(h), 12);
    if (in.gcount() < 12 || memcmp(h, "TES4", 4) != 0) return false;
    return (h[8] & 1) != 0;
}

std::vector<std::wstring> SplitList(const std::string& value) {
    std::vector<std::wstring> out;
    size_t a = 0;
    while (a <= value.size()) {
        size_t b = value.find(',', a);
        if (b == std::string::npos) b = value.size();
        std::string part = Trim(value.substr(a, b - a));
        if (!part.empty()) out.push_back(AcpToWide(part));
        a = b + 1;
    }
    return out;
}

// The archive names the game's ini files list (sResourceArchiveList, sResourceArchiveList2), in list order. The first folder
// holding a Skyrim.ini or SkyrimCustom.ini is used, the Custom file overriding; a folder given first, then the game's folder
// under Documents\My Games. Only the keys of the [Archive] section count. A list the ini does not set keeps its default.
std::vector<std::wstring> IniArchiveLists(const std::wstring& iniDir) {
    std::vector<fs::path> dirs;
    if (!iniDir.empty()) {
        dirs.push_back(fs::path(iniDir));
    } else {
        PWSTR docs = nullptr;
        if (SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &docs) == S_OK && docs) {
            dirs.push_back(fs::path(docs) / L"My Games" / L"Skyrim Special Edition");
            CoTaskMemFree(docs);
        }
    }
    std::string list1, list2;
    bool set1 = false, set2 = false;
    for (const auto& d : dirs) {
        std::error_code ec;
        bool any = false;
        for (const wchar_t* name : {L"Skyrim.ini", L"SkyrimCustom.ini"}) {
            std::vector<uint8_t> raw;
            if (!fs::is_regular_file(LongPath(d / name), ec) || !ReadAll(d / name, &raw, nullptr)) continue;
            any = true;
            std::stringstream ss(std::string(raw.begin(), raw.end()));
            std::string line, section;
            while (std::getline(ss, line)) {
                const std::string t = Trim(line);
                if (!t.empty() && t[0] == '[') {
                    const size_t close = t.find(']');
                    section = close == std::string::npos ? std::string() : ToLower(Trim(t.substr(1, close - 1)));
                    continue;
                }
                if (section != "archive") continue;
                const size_t eq = line.find('=');
                if (eq == std::string::npos) continue;
                const std::string key = ToLower(Trim(line.substr(0, eq))), val = Trim(line.substr(eq + 1));
                if (key == "sresourcearchivelist") list1 = val, set1 = true;
                else if (key == "sresourcearchivelist2") list2 = val, set2 = true;
            }
        }
        if (any) break;
    }
    std::vector<std::wstring> out;
    const std::vector<std::wstring> default1 = {L"Skyrim - Misc.bsa", L"Skyrim - Shaders.bsa", L"Skyrim - Interface.bsa", L"Skyrim - Animations.bsa",
                                                L"Skyrim - Meshes0.bsa", L"Skyrim - Meshes1.bsa", L"Skyrim - Sounds.bsa"};
    const std::vector<std::wstring> default2 = {L"Skyrim - Voices_en0.bsa", L"Skyrim - Textures0.bsa", L"Skyrim - Textures1.bsa", L"Skyrim - Textures2.bsa",
                                                L"Skyrim - Textures3.bsa", L"Skyrim - Textures4.bsa", L"Skyrim - Textures5.bsa", L"Skyrim - Textures6.bsa",
                                                L"Skyrim - Textures7.bsa", L"Skyrim - Textures8.bsa", L"Skyrim - Patch.bsa"};
    for (const auto& n : set1 ? SplitList(list1) : default1) out.push_back(n);
    for (const auto& n : set2 ? SplitList(list2) : default2) out.push_back(n);
    return out;
}

std::wstring LowerW(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(towlower(c));
    return s;
}

// The archives that load, in load order (a later one wins), and the others present. The game's rule: the archives of the
// ini lists first, then for each plugin `<plugin>.bsa` and `<plugin> - Textures.bsa`, over the load order with every master
// (ESM flag, .esm, .esl) ahead of the other plugins wherever plugins.txt lists it. The load order is the five base
// masters, Skyrim.ccc, then plugins.txt (its active lines; every line with allPlugins). A plugin that is in neither Data nor the
// out folder loads no archive.
bool ArchiveLoadOrder(const DataFilesOptions& opt, std::vector<std::wstring>* order, std::vector<std::wstring>* unloaded, std::string* error,
                      std::vector<std::string>* notes) {
    std::error_code ec;
    std::map<std::wstring, std::wstring> present;
    for (fs::directory_iterator it(LongPath(opt.dataDir), ec), end; !ec && it != end; it.increment(ec))
        if (LowerW(it->path().extension().wstring()) == L".bsa") present[LowerW(it->path().filename().wstring())] = it->path().filename().wstring();
    std::set<std::wstring> used;
    order->clear();
    auto add = [&](const std::wstring& lowerName) {
        auto it = present.find(lowerName);
        if (it != present.end() && used.insert(lowerName).second) order->push_back(it->second);
    };
    for (const auto& n : IniArchiveLists(opt.iniDir)) add(LowerW(n));
    std::vector<std::wstring> plugins = {L"skyrim.esm", L"update.esm", L"dawnguard.esm", L"hearthfires.esm", L"dragonborn.esm"};
    auto lines = [&](const fs::path& p, bool must, std::vector<std::string>* out) {
        std::vector<uint8_t> raw;
        std::string why;
        if (!ReadAll(p, &raw, &why)) {
            if (must) {
                *error = "plugins.txt cannot be read: " + why;
                return false;
            }
            return true;
        }
        std::string text(raw.begin(), raw.end());
        if (StartsWith(text, "\xEF\xBB\xBF")) text.erase(0, 3);
        std::stringstream ss(text);
        std::string line;
        while (std::getline(ss, line)) {
            line = Trim(line);
            if (!line.empty() && line[0] != '#') out->push_back(line);
        }
        return true;
    };
    std::vector<std::string> ccc, listed;
    std::wstring dataTrim = opt.dataDir;
    while (dataTrim.size() > 1 && (dataTrim.back() == L'\\' || dataTrim.back() == L'/')) dataTrim.pop_back();
    const fs::path cccPath = fs::path(dataTrim).parent_path() / L"Skyrim.ccc";
    if (fs::is_regular_file(LongPath(cccPath), ec)) lines(cccPath, false, &ccc);
    else if (notes) notes->push_back("Skyrim.ccc not found next to the Data folder (" + NarrowOf(cccPath.wstring()) + "): the Creation Club archives are not counted");
    for (const auto& l : ccc) plugins.push_back(LowerW(AcpToWide(l)));
    if (!opt.loadOrder.empty() && !lines(fs::path(opt.loadOrder), true, &listed)) return false;
    for (const auto& l : listed) {
        const bool active = l[0] == '*';
        if (!active && !opt.allPlugins) continue;
        const std::string name = Trim(active ? l.substr(1) : l);
        if (!name.empty()) plugins.push_back(LowerW(AcpToWide(name)));
    }
    std::set<std::wstring> seen;
    std::vector<std::wstring> unique;
    for (const auto& p : plugins)
        if (seen.insert(p).second) unique.push_back(p);
    const fs::path data(dataTrim), outP(opt.outDir);
    std::stable_partition(unique.begin(), unique.end(), [&](const std::wstring& n) { return IsMasterPlugin(data, outP, n); });
    for (const auto& p : unique) {
        std::error_code e3;
        if (!fs::exists(LongPath(data / p), e3) && (opt.outDir.empty() || !fs::exists(LongPath(outP / p), e3))) continue;  // a plugin that is not there loads nothing
        const std::wstring stem = fs::path(p).stem().wstring();
        add(stem + L".bsa");
        add(stem + L" - textures.bsa");
    }
    unloaded->clear();
    for (const auto& kv : present)
        if (!used.count(kv.first)) unloaded->push_back(kv.second);
    return true;
}

}  // namespace eslfiles

bool DataFiles::Open(const DataFilesOptions& opt, std::string* error) {
    using namespace eslfiles;
    opt_ = opt;
    entries_.clear();
    warnings_.clear();
    notes_.clear();
    impl_.reset(new Impl);
    archivesLoaded_ = archivesOpened_ = 0;
    std::error_code ec;
    if (!fs::is_directory(LongPath(opt.dataDir), ec)) {
        if (error) *error = "the Data folder " + NarrowOf(opt.dataDir) + " does not exist";
        return false;
    }
    std::vector<std::wstring> order, unloaded;
    std::string why;
    if (!ArchiveLoadOrder(opt, &order, &unloaded, &why, &notes_)) {
        if (error) *error = why;
        return false;
    }
    archivesLoaded_ = order.size();
    std::vector<std::string> prefixes;
    for (const auto& p : opt.archivePrefixes) {
        std::string n = NormPrefix(p);
        if (!n.empty()) prefixes.push_back(n);
    }
    std::vector<std::string> globs;
    for (const auto& g : opt.archiveGlobs)
        if (!g.empty()) globs.push_back(NormalizeDataPath(g));
    if (prefixes.empty() && !opt.archiveRootFiles && globs.empty()) return true;
    for (size_t i = 0; i < order.size(); ++i) {
        auto a = std::make_unique<nif::MeshArchive>();
        std::string e;
        const std::wstring full = (fs::path(opt.dataDir) / order[i]).wstring();
        if (!a->Open(full, &e)) {
            warnings_.push_back(NarrowOf(order[i]) + ": cannot be read as an archive (" + e + "); left out");
            continue;
        }
        ++archivesOpened_;
        const uint32_t idx = static_cast<uint32_t>(impl_->archives.size());
        std::vector<std::pair<std::string, Entry>> hits;
        const uint32_t count = a->Count();
        size_t unsafe = 0;
        std::string example;
        for (uint32_t j = 0; j < count; ++j) {
            std::string raw;
            if (!a->Path(j, &raw)) continue;
            bool ascii = true;
            for (char c : raw)
                if (static_cast<unsigned char>(c) >= 0x80) ascii = false;
            const std::string p = Backslashes(ascii ? raw : NarrowOf(AcpToWide(raw)));
            if (!IsSafeDataPath(p)) {
                if (!unsafe++) example = p;
                continue;
            }
            std::string lp = ToLower(p);
            bool match = opt.archiveRootFiles && lp.find('\\') == std::string::npos;
            for (size_t k = 0; !match && k < prefixes.size(); ++k) match = StartsWith(lp, prefixes[k]);
            for (size_t k = 0; !match && k < globs.size(); ++k) match = GlobMatch(globs[k], 0, lp, 0);
            if (!match) continue;
            Entry en;
            en.path = p;
            en.archive = idx;
            en.entry = j;
            hits.push_back({lp, en});
        }
        if (unsafe)
            warnings_.push_back(NarrowOf(order[i]) + ": " + std::to_string(unsafe) + " entries have names that could leave the folder they are written to (e.g. '" + example + "'); left out");
        if (hits.empty()) continue;
        impl_->archives.push_back(std::move(a));
        impl_->names.push_back(order[i]);
        impl_->paths.push_back(full);
        for (auto& h : hits) entries_[h.first] = h.second;
    }
    return true;
}

bool DataFiles::Find(const std::string& rel, DataSource* source, bool skipOut) const {
    using namespace eslfiles;
    const std::string n = NormalizeDataPath(rel);
    if (!IsSafeDataPath(n)) return false;
    std::error_code ec;
    for (int pass = skipOut ? 1 : 0; pass < 2; ++pass) {
        const std::wstring& root = pass == 0 ? opt_.outDir : opt_.dataDir;
        if (root.empty()) continue;
        fs::path p = LongPath(fs::path(root) / WideOf(n));
        if (fs::is_regular_file(p, ec)) {
            if (source) {
                source->kind = pass == 0 ? DataSource::Out : DataSource::Loose;
                source->path = p.wstring();
            }
            return true;
        }
    }
    auto it = entries_.find(n);
    if (it == entries_.end()) return false;
    if (source) {
        source->kind = DataSource::Archive;
        source->path = impl_->paths[it->second.archive];
        source->archive = impl_->names[it->second.archive];
        source->entry = it->second.entry;
    }
    return true;
}

bool DataFiles::Read(const std::string& rel, std::vector<uint8_t>* bytes, DataSource* source, std::string* error, bool skipOut) const {
    using namespace eslfiles;
    bytes->clear();
    DataSource s;
    if (!Find(rel, &s, skipOut)) {
        if (error) *error = rel + " is in no source";
        return false;
    }
    if (source) *source = s;
    const std::string cacheKey = NormalizeDataPath(rel) + (skipOut ? "|d" : "");
    if (opt_.cacheReads) {
        auto c = cache_.find(cacheKey);
        if (c != cache_.end()) {
            *bytes = c->second;
            return true;
        }
    }
    if (s.kind == DataSource::Archive) {
        auto it = entries_.find(NormalizeDataPath(rel));
        std::string e;
        if (!impl_->archives[it->second.archive]->Read(it->second.entry, bytes, &e)) {
            if (error) *error = rel + " in " + NarrowOf(s.archive) + " cannot be read: " + e;
            return false;
        }
        if (opt_.cacheReads && bytes->size() <= (4u << 20)) cache_[cacheKey] = *bytes;
        return true;
    }
    if (!ReadAll(fs::path(s.path), bytes, error)) return false;
    if (opt_.cacheReads && bytes->size() <= (4u << 20)) cache_[cacheKey] = *bytes;
    return true;
}

std::vector<ListedFile> DataFiles::List(const std::string& prefix, bool recursive) const {
    using namespace eslfiles;
    const std::string pre = NormPrefix(prefix);
    std::map<std::string, ListedFile> all;
    // archives first (lowest priority), then loose, then the out folder
    for (auto it = entries_.lower_bound(pre); it != entries_.end() && StartsWith(it->first, pre); ++it) {
        if (!recursive && it->first.find('\\', pre.size()) != std::string::npos) continue;
        ListedFile lf;
        lf.path = it->second.path;
        lf.source.kind = DataSource::Archive;
        lf.source.path = impl_->paths[it->second.archive];
        lf.source.archive = impl_->names[it->second.archive];
        lf.source.entry = it->second.entry;
        all[it->first] = lf;
    }
    ListDisk(opt_.dataDir, pre, recursive, &all, DataSource::Loose);
    ListDisk(opt_.outDir, pre, recursive, &all, DataSource::Out);
    std::vector<ListedFile> out;
    out.reserve(all.size());
    for (auto& kv : all) out.push_back(std::move(kv.second));
    return out;
}

// ---- Config formats ---------------------------------------------------------------------------------------------------

const char* DefaultConfigFormatsText() {
    return
        "# Config formats: where runtime config files keep (plugin, FormID) pairs.\r\n"
        "#\r\n"
        "# Only the files a format's 'files' patterns match are read; the first format that matches a path is used. Its\r\n"
        "# templates find the pairs. A pair of the compacted plugin gets its new FormID; the plugin's name written outside\r\n"
        "# every entry is reported, not changed.\r\n"
        "#\r\n"
        "# One [section] per format. Keys ('files', 'entry' and 'regex' may repeat):\r\n"
        "#   name     a readable name\r\n"
        "#   files    paths relative to Data, any case, either slash. '*' = any characters but '\\', '**' = anything.\r\n"
        "#            ';' separates several patterns\r\n"
        "#   entry    a template for one pair; tried in order, and a later template never matches text an earlier one did\r\n"
        "#   regex    instead of a template: an ECMAScript regex with the groups (?P<plugin>..) and (?P<fid>..) (0x hex or\r\n"
        "#            decimal) or (?P<hfid>..) (always hex)\r\n"
        "#   fid      local (the number is the plugin's own object id, no load order byte); the only kind\r\n"
        "#   case     sensitive (default) | insensitive: the template's literal text\r\n"
        "#   prefix   words (';' separated) that may stand before a plugin name and are not part of it, besides NONE:\r\n"
        "#            \"NONE Target.esp\" is read as Target.esp (and reported); any other text before a name makes it another plugin\r\n"
        "#   comment  characters that start a comment line; such a line is never reported as not understood (a pair\r\n"
        "#            in it is still renumbered)\r\n"
        "#\r\n"
        "# Templates:\r\n"
        "#   {fid}     a FormID: 0x hex or decimal. Rewritten in the same style: prefix, letter case, zero padding\r\n"
        "#   {hex}     a FormID that is always hex, 0x optional\r\n"
        "#   {plugin}  a plugin name ending in .esp, .esm or .esl; never holds a quote, a line break or one of | = , ; ~ : < > * ? / \\\r\n"
        "#   {q}       a quote, \" or '\r\n"
        "#   {sep}     optional spaces, tabs, commas and line breaks\r\n"
        "#   {_}       optional spaces, tabs and line breaks\r\n"
        "#   a space   optional spaces and tabs\r\n"
        "#   anything else is literal text\r\n"
        "\r\n"
        "[Precision]\r\n"
        "name  = Precision (SKSE): tables { FormID = <id>, Plugin = \"<name>\" }\r\n"
        "files = SKSE\\Plugins\\Precision\\*.toml\r\n"
        "entry = FormID = {fid}{sep}Plugin = {q}{plugin}{q}\r\n"
        "entry = Plugin = {q}{plugin}{q}{sep}FormID = {fid}\r\n"
        "fid   = local\r\n"
        "comment = #\r\n"
        "\r\n"
        "[DSD]\r\n"
        "name  = Dynamic String Distributor (.json): \"form_id\": \"<id>|<plugin>\"\r\n"
        "files = SKSE\\Plugins\\DynamicStringDistributor\\**.json\r\n"
        "entry = \"form_id\"{_}:{_}\"{hex} | {plugin}\"\r\n"
        "\r\n"
        "[JSLOT]\r\n"
        "name  = RaceMenu presets (.jslot): \"<plugin>|<id>\"\r\n"
        "files = SKSE\\Plugins\\CharGen\\**.jslot\r\n"
        "entry = {q}{plugin} | {hex}{q}\r\n"
        "\r\n"
        "[SkyPatcher]\r\n"
        "name  = SkyPatcher (.ini): <plugin>|<id>\r\n"
        "files = SKSE\\Plugins\\SkyPatcher\\**.ini\r\n"
        "entry = {plugin} | {hex}\r\n"
        "comment = ; #\r\n"
        "\r\n"
        "[Tilde]\r\n"
        "name  = SPID-style \"~\" files in the Data root (_SWAP _DISTR _KID _DESC _FLM _MUS _CID _CRD): <id>~<plugin>\r\n"
        "files = *_SWAP.ini;*_DISTR.ini;*_KID.ini;*_DESC.ini;*_FLM.ini;*_MUS.ini;*_CID.ini;*_CRD.ini\r\n"
        "entry = {hex} ~ {plugin}\r\n"
        "comment = ; #\r\n"
        "\r\n"
        "[MCMHelper]\r\n"
        "name  = MCM Helper (config.json, keybinds.json): \"<plugin>|<id>\"\r\n"
        "files = MCM\\Config\\**.json\r\n"
        "entry = {q}{plugin} | {hex}{q}\r\n"
        "\r\n"
        "[OStimVoice]\r\n"
        "name  = OStim (.json): \"mod\": \"<plugin>\" with \"formid\": \"<id>\", either order\r\n"
        "files = SKSE\\Plugins\\OStim\\**.json\r\n"
        "entry = \"mod\"{_}:{_}\"{plugin}\"{sep}\"formid\"{_}:{_}\"{hex}\"\r\n"
        "entry = \"formid\"{_}:{_}\"{hex}\"{sep}\"mod\"{_}:{_}\"{plugin}\"\r\n"
        "case  = insensitive\r\n";
}

namespace eslfiles {

// A compiled template token.
struct Tok {
    enum K { Lit, Space, Sep, Under, Quote, Fid, Hex, Plugin } k = Lit;
    std::string text;
};

bool CompileTemplate(const std::string& src, std::vector<Tok>* out, std::string* error) {
    out->clear();
    std::string lit;
    auto flush = [&]() {
        if (!lit.empty()) {
            out->push_back({Tok::Lit, lit});
            lit.clear();
        }
    };
    for (size_t i = 0; i < src.size();) {
        char c = src[i];
        if (c == '{') {
            size_t e = src.find('}', i);
            if (e != std::string::npos) {
                const std::string name = src.substr(i + 1, e - i - 1);
                Tok::K k;
                bool known = true;
                if (name == "fid") k = Tok::Fid;
                else if (name == "hex") k = Tok::Hex;
                else if (name == "plugin") k = Tok::Plugin;
                else if (name == "q") k = Tok::Quote;
                else if (name == "sep") k = Tok::Sep;
                else if (name == "_") k = Tok::Under;
                else {
                    known = false;
                    k = Tok::Lit;
                }
                if (known) {
                    flush();
                    out->push_back({k, std::string()});
                    i = e + 1;
                    continue;
                }
            }
        }
        if (c == ' ') {
            flush();
            while (i < src.size() && src[i] == ' ') ++i;
            out->push_back({Tok::Space, std::string()});
            continue;
        }
        lit += c;
        ++i;
    }
    flush();
    int ids = 0, plugins = 0;
    for (const auto& t : *out) {
        if (t.k == Tok::Fid || t.k == Tok::Hex) ++ids;
        if (t.k == Tok::Plugin) ++plugins;
    }
    if (ids != 1 || plugins != 1) {
        if (error) *error = "template '" + src + "' needs exactly one {fid} or {hex} and one {plugin}";
        return false;
    }
    return true;
}

bool IsWord(char c) { return isalnum(static_cast<unsigned char>(c)) || c == '_'; }

// Where a plugin name may start: after a separator, not in the middle of a word.
bool PluginStartOk(char c) {
    return isspace(static_cast<unsigned char>(c)) || c == '"' || c == '\'' || c == '|' || c == '=' || c == ',' || c == ';' || c == '~' || c == ':' || c == '@' || c == '[' || c == '(' || c == '{' || c == '>';
}

bool PluginChar(char c) { return !(c == '"' || c == '\'' || c == '\r' || c == '\n' || c == '|' || c == '=' || c == ',' || c == ';' || c == '~' || c == ':' || c == '<' || c == '>' || c == '*' || c == '?' || c == '/' || c == '\\'); }

// One pair found in a file.
struct Pair {
    size_t start = 0, end = 0;      // the whole entry
    size_t idS = 0, idE = 0;        // the number's text
    size_t plS = 0, plE = 0;        // the plugin name's text (after a trimmed prefix token)
    size_t rawS = 0;                // where the text the template matched as the name starts (before the prefix token)
    bool trimmed = false;           // a prefix token ("NONE") was cut off the name
    bool hexOnly = false;           // {hex}, (?P<hfid>): always hexadecimal
    uint64_t value = 0;
    bool decimal = false;
};

struct Matcher {
    const std::vector<Tok>& t;
    const std::string& s;
    bool ci;
    Pair pr;
    std::string target;  // lower case; when the text before it is exactly a prefix token ("NONE Target.esp"), the name is the target alone
    std::vector<std::string> prefixTokens;  // lower case

    bool LitAt(size_t p, const std::string& lit) const {
        if (p + lit.size() > s.size()) return false;
        for (size_t i = 0; i < lit.size(); ++i) {
            char a = s[p + i], b = lit[i];
            if (ci) {
                a = static_cast<char>(tolower(static_cast<unsigned char>(a)));
                b = static_cast<char>(tolower(static_cast<unsigned char>(b)));
            }
            if (a != b) return false;
        }
        return true;
    }

    bool Number(size_t p, bool hexOnly, size_t* e) {
        const size_t n = s.size();
        if (p >= n || (p > 0 && IsWord(s[p - 1]))) return false;
        size_t q = p;
        bool prefix = false;
        if (q + 2 < n && s[q] == '0' && (s[q + 1] == 'x' || s[q + 1] == 'X') && isxdigit(static_cast<unsigned char>(s[q + 2]))) {
            prefix = true;
            q += 2;
        }
        const size_t ds = q;
        if (prefix || hexOnly) {
            while (q < n && isxdigit(static_cast<unsigned char>(s[q]))) ++q;
            if (q == ds || q - ds > 8) return false;
            pr.value = strtoull(s.substr(ds, q - ds).c_str(), nullptr, 16);
            pr.decimal = false;
        } else {
            while (q < n && isdigit(static_cast<unsigned char>(s[q]))) ++q;
            if (q == ds || q - ds > 10) return false;
            pr.value = strtoull(s.substr(ds, q - ds).c_str(), nullptr, 10);
            if (pr.value > 0xFFFFFFFFull) return false;
            pr.decimal = true;
        }
        if (q < n && IsWord(s[q])) return false;
        pr.idS = p;
        pr.idE = q;
        pr.hexOnly = hexOnly;
        *e = q;
        return true;
    }

    bool Run(size_t ti, size_t p, size_t* endp) {
        const size_t n = s.size();
        for (; ti < t.size(); ++ti) {
            const Tok& k = t[ti];
            switch (k.k) {
                case Tok::Lit:
                    if (!LitAt(p, k.text)) return false;
                    p += k.text.size();
                    break;
                case Tok::Space:
                    while (p < n && (s[p] == ' ' || s[p] == '\t')) ++p;
                    break;
                case Tok::Sep:
                    while (p < n && (s[p] == ' ' || s[p] == '\t' || s[p] == ',' || s[p] == '\r' || s[p] == '\n')) ++p;
                    break;
                case Tok::Under:
                    while (p < n && (s[p] == ' ' || s[p] == '\t' || s[p] == '\r' || s[p] == '\n')) ++p;
                    break;
                case Tok::Quote:
                    if (p < n && (s[p] == '"' || s[p] == '\'')) ++p;
                    else return false;
                    break;
                case Tok::Fid:
                case Tok::Hex: {
                    size_t e;
                    if (!Number(p, k.k == Tok::Hex, &e)) return false;
                    p = e;
                    break;
                }
                case Tok::Plugin: {
                    if (p == 0 && s.compare(0, 3, "\xEF\xBB\xBF") == 0) p = 3;  // a byte order mark starts the file; it is not part of the name
                    if (p > 0 && !PluginStartOk(s[p - 1]) && !(p == 3 && s.compare(0, 3, "\xEF\xBB\xBF") == 0)) return false;
                    while (p < n && (s[p] == '(' || s[p] == '[' || s[p] == '{')) ++p;  // an opening bracket before the name is not part of it
                    const size_t plS = p;
                    for (size_t j = p; j < n && j < p + 260; ++j) {
                        if (!PluginChar(s[j])) break;
                        const size_t e = j + 1;
                        if (e < plS + 5) continue;
                        if (s[e - 4] != '.') continue;
                        const char a = static_cast<char>(tolower(static_cast<unsigned char>(s[e - 3])));
                        const char b = static_cast<char>(tolower(static_cast<unsigned char>(s[e - 2])));
                        const char c = static_cast<char>(tolower(static_cast<unsigned char>(s[e - 1])));
                        if (!(a == 'e' && c == 'p' && b == 's') && !(a == 'e' && b == 's' && (c == 'm' || c == 'l'))) continue;
                        if (e < n && IsWord(s[e])) continue;
                        if (Run(ti + 1, e, endp)) {
                            size_t ps = plS;
                            pr.trimmed = false;
                            if (!target.empty() && e - plS > target.size()) {
                                const size_t ts = e - target.size();
                                bool same = true;
                                for (size_t q = 0; q < target.size() && same; ++q) same = tolower(static_cast<unsigned char>(s[ts + q])) == static_cast<unsigned char>(target[q]);
                                if (same && ts > plS && (s[ts - 1] == ' ' || s[ts - 1] == '\t')) {
                                    size_t pe = ts;
                                    while (pe > plS && (s[pe - 1] == ' ' || s[pe - 1] == '\t')) --pe;
                                    std::string pre = s.substr(plS, pe - plS);
                                    for (auto& ch : pre) ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
                                    if (std::find(prefixTokens.begin(), prefixTokens.end(), pre) != prefixTokens.end()) {
                                        ps = ts;
                                        pr.trimmed = true;
                                    }
                                }
                            }
                            pr.rawS = plS;
                            pr.plS = ps;
                            pr.plE = e;
                            return true;
                        }
                    }
                    return false;
                }
            }
        }
        *endp = p;
        return true;
    }
};

// The named groups of a raw regex turned into numbered ones: ECMAScript has no (?P<name>..). names[i] = group i+1's name.
bool ConvertRegex(const std::string& src, std::string* out, std::vector<std::string>* names, std::string* error) {
    out->clear();
    names->clear();
    bool inClass = false;
    for (size_t i = 0; i < src.size(); ++i) {
        char c = src[i];
        if (c == '\\' && i + 1 < src.size()) {
            *out += c;
            *out += src[++i];
            continue;
        }
        if (inClass) {
            if (c == ']') inClass = false;
            *out += c;
            continue;
        }
        if (c == '[') {
            inClass = true;
            *out += c;
            continue;
        }
        if (c == '(') {
            if (src.compare(i, 4, "(?P<") == 0) {
                size_t e = src.find('>', i);
                if (e == std::string::npos) {
                    *error = "unterminated group name in regex";
                    return false;
                }
                names->push_back(src.substr(i + 4, e - i - 4));
                *out += '(';
                i = e;
                continue;
            }
            if (i + 1 < src.size() && src[i + 1] == '?') {
                *out += c;
                continue;
            }
            names->push_back(std::string());
        }
        *out += c;
    }
    return true;
}

bool GlobMatch(const std::string& pat, size_t pi, const std::string& s, size_t si) {
    while (pi < pat.size()) {
        if (pat[pi] == '*') {
            const bool star2 = pi + 1 < pat.size() && pat[pi + 1] == '*';
            const size_t next = pi + (star2 ? 2 : 1);
            for (size_t k = si; k <= s.size(); ++k) {
                if (GlobMatch(pat, next, s, k)) return true;
                if (k < s.size() && !star2 && s[k] == '\\') break;
            }
            return false;
        }
        if (si >= s.size() || pat[pi] != s[si]) return false;
        ++pi;
        ++si;
    }
    return si == s.size();
}

bool PathMatches(const ConfigFormat& f, const std::string& rel) {
    const std::string n = NormalizeDataPath(rel);
    for (const auto& p : f.files)
        if (GlobMatch(NormalizeDataPath(p), 0, n, 0)) return true;
    return false;
}

}  // namespace eslfiles

bool ParseConfigFormats(const std::string& text, ConfigFormats* out, std::string* error) {
    using namespace eslfiles;
    out->formats.clear();
    std::stringstream ss(text);
    std::string line;
    size_t lineNo = 0;
    ConfigFormat cur;
    bool open = false;
    auto fail = [&](const std::string& why) {
        if (error) *error = "formats line " + std::to_string(lineNo) + ": " + why;
        return false;
    };
    auto finish = [&]() -> bool {
        if (!open) return true;
        open = false;
        if (cur.files.empty()) return fail("section [" + cur.name + "] has no files");
        if (cur.entries.empty() && cur.regexes.empty()) return fail("section [" + cur.name + "] has no entry or regex");
        for (const auto& e : cur.entries) {
            std::vector<Tok> t;
            std::string why;
            if (!CompileTemplate(e, &t, &why)) return fail(why);
        }
        for (const auto& r : cur.regexes) {
            std::string conv, why;
            std::vector<std::string> names;
            if (!ConvertRegex(r, &conv, &names, &why)) return fail(why);
            bool plugin = false, id = false;
            for (const auto& n : names) {
                if (n == "plugin") plugin = true;
                if (n == "fid" || n == "hfid") id = true;
            }
            if (!plugin || !id) return fail("regex needs the groups (?P<plugin>..) and (?P<fid>..) or (?P<hfid>..)");
            try {
                std::regex re(conv);
            } catch (const std::regex_error& e) {
                return fail(std::string("regex does not compile: ") + e.what());
            }
        }
        out->formats.push_back(cur);
        return true;
    };
    while (std::getline(ss, line)) {
        ++lineNo;
        std::string t = Trim(line);
        if (t.empty() || t[0] == '#') continue;
        if (t[0] == '[') {
            if (!finish()) return false;
            size_t e = t.find(']');
            if (e == std::string::npos) return fail("unterminated section name");
            cur = ConfigFormat();
            cur.name = t.substr(1, e - 1);
            open = true;
            continue;
        }
        size_t eq = t.find('=');
        if (eq == std::string::npos) return fail("expected key = value");
        if (!open) return fail("a key before any [section]");
        const std::string key = ToLower(Trim(t.substr(0, eq))), val = Trim(t.substr(eq + 1));
        if (key == "name") cur.name = val;
        else if (key == "files") {
            std::stringstream ps(val);
            std::string part;
            while (std::getline(ps, part, ';')) {
                part = Trim(part);
                if (!part.empty()) cur.files.push_back(part);
            }
        } else if (key == "entry") cur.entries.push_back(val);
        else if (key == "regex") cur.regexes.push_back(val);
        else if (key == "fid") {
            if (ToLower(val) != "local") return fail("fid must be 'local'");
        } else if (key == "case") {
            const std::string v = ToLower(val);
            if (v != "sensitive" && v != "insensitive") return fail("case must be sensitive or insensitive");
            cur.caseInsensitive = v == "insensitive";
        } else if (key == "prefix") {
            std::string part;
            for (char c : val + ";") {
                if (c == ';' || c == ',') {
                    part = ToLower(Trim(part));
                    if (!part.empty()) cur.prefixTokens.push_back(part);
                    part.clear();
                } else {
                    part += c;
                }
            }
        } else if (key == "comment") {
            for (char c : val)
                if (c != ' ' && c != '\t') cur.commentChars += c;
        } else {
            return fail("unknown key '" + key + "'");
        }
    }
    if (!finish()) return false;
    if (out->formats.empty()) {
        if (error) *error = "the formats file holds no format";
        return false;
    }
    out->origin = "text";
    return true;
}

bool LoadConfigFormats(const std::wstring& exeDir, ConfigFormats* out, std::string* error) {
    using namespace eslfiles;
    if (!exeDir.empty()) {
        fs::path p = fs::path(exeDir) / L"eslify_config_formats.txt";
        std::error_code ec;
        if (fs::is_regular_file(p, ec)) {
            std::vector<uint8_t> raw;
            if (!ReadAll(p, &raw, error)) return false;
            std::string text(raw.begin(), raw.end());
            if (StartsWith(text, "\xEF\xBB\xBF")) text.erase(0, 3);
            std::string why;
            if (!ParseConfigFormats(text, out, &why)) {
                if (error) *error = NarrowOf(p.wstring()) + ": " + why;
                return false;
            }
            out->origin = NarrowOf(p.wstring());
            return true;
        }
    }
    if (!ParseConfigFormats(DefaultConfigFormatsText(), out, error)) return false;
    out->origin = "built-in";
    return true;
}

const ConfigFormat* FormatFor(const ConfigFormats& f, const std::string& rel) {
    for (const auto& fm : f.formats)
        if (eslfiles::PathMatches(fm, rel)) return &fm;
    return nullptr;
}

// ---- Renumbering one config file --------------------------------------------------------------------------------------

namespace eslfiles {

std::string HexOf(uint32_t v, size_t width, bool lower) {
    char b[16];
    snprintf(b, sizeof b, lower ? "%0*x" : "%0*X", static_cast<int>(width), v);
    return b;
}

// The new number in the old one's style.
std::string StyledId(const std::string& oldTok, const Pair& p, uint32_t newId, bool hintLower) {
    if (p.decimal) {
        std::string d = std::to_string(newId);
        if (oldTok.size() > 1 && oldTok[0] == '0' && d.size() < oldTok.size()) d.insert(0, oldTok.size() - d.size(), '0');
        return d;
    }
    std::string prefix;
    std::string digits = oldTok;
    if (oldTok.size() > 2 && oldTok[0] == '0' && (oldTok[1] == 'x' || oldTok[1] == 'X')) {
        prefix = oldTok.substr(0, 2);
        digits = oldTok.substr(2);
    }
    bool lower = hintLower, any = false;
    for (char c : digits) {
        if (isalpha(static_cast<unsigned char>(c))) {
            lower = islower(static_cast<unsigned char>(c)) != 0;
            any = true;
            break;
        }
    }
    (void)any;
    const size_t width = digits.size() > 1 && digits[0] == '0' ? digits.size() : 0;
    std::string d = HexOf(newId, width, lower);
    // minimal digits when no padding: HexOf with width 0 prints the natural length
    return prefix + d;
}

}  // namespace eslfiles

ConfigRemap RemapConfig(const ConfigFormat& format, const std::string& bytes, const std::string& plugin, const MapDocument& map) {
    using namespace eslfiles;
    ConfigRemap res;
    res.bytes = bytes;
    const std::string target = ToLower(plugin);
    // line numbers
    std::vector<size_t> lineStarts{0};
    for (size_t i = 0; i < bytes.size(); ++i)
        if (bytes[i] == '\n') lineStarts.push_back(i + 1);
    auto lineOf = [&](size_t pos) {
        return static_cast<size_t>(std::upper_bound(lineStarts.begin(), lineStarts.end(), pos) - lineStarts.begin());
    };
    auto lineText = [&](size_t pos) {
        size_t a = lineStarts[lineOf(pos) - 1];
        size_t b = bytes.find_first_of("\r\n", a);
        std::string t = Trim(bytes.substr(a, (b == std::string::npos ? bytes.size() : b) - a));
        if (t.size() > 120) t = t.substr(0, 117) + "...";
        return t;
    };
    auto add = [&](const char* tag, size_t pos, const std::string& text) { res.findings.push_back({tag, lineOf(pos), text}); };
    if (bytes.size() >= 2 && ((uint8_t)bytes[0] == 0xFF && (uint8_t)bytes[1] == 0xFE || (uint8_t)bytes[0] == 0xFE && (uint8_t)bytes[1] == 0xFF)) {
        ++res.warned;
        res.findings.push_back({"WARN", 1, "the file is UTF-16: not read"});
        return res;
    }
    // the pairs: each template in turn, never over text an earlier one matched
    std::vector<char> used(bytes.size(), 0);
    std::vector<Pair> pairs;
    auto take = [&](const Pair& p) {
        for (size_t i = p.start; i < p.end; ++i)
            if (used[i]) return false;
        for (size_t i = p.start; i < p.end; ++i) used[i] = 1;
        pairs.push_back(p);
        return true;
    };
    for (const auto& src : format.entries) {
        std::vector<Tok> toks;
        std::string why;
        if (!CompileTemplate(src, &toks, &why)) continue;
        for (size_t pos = 0; pos < bytes.size();) {
            Matcher m{toks, bytes, format.caseInsensitive, Pair(), target, format.prefixTokens};
            size_t e = 0;
            if (m.Run(0, pos, &e) && e > pos) {
                m.pr.start = pos;
                m.pr.end = e;
                if (take(m.pr)) {
                    pos = e;
                    continue;
                }
            }
            ++pos;
        }
    }
    // Note: a format's `regex` lines (the built-in ones and any in a user's eslify_config_formats.txt) run on std::regex, which matches
    // recursively: over a large file a pattern with alternation or nested repeats can overflow the stack and end the process. Keep the
    // patterns simple, anchored on literal text, and avoid `(a|b)*` over whole lines.
    for (const auto& src : format.regexes) {
        std::string conv, why;
        std::vector<std::string> names;
        if (!ConvertRegex(src, &conv, &names, &why)) continue;
        try {
            std::regex re(conv, format.caseInsensitive ? std::regex::ECMAScript | std::regex::icase : std::regex::ECMAScript);
            for (std::sregex_iterator it(bytes.begin(), bytes.end(), re), end; it != end; ++it) {
                const std::smatch& m = *it;
                Pair p;
                p.start = static_cast<size_t>(m.position(0));
                p.end = p.start + static_cast<size_t>(m.length(0));
                bool gotPlugin = false, gotId = false;
                for (size_t g = 0; g < names.size() && g + 1 < m.size(); ++g) {
                    if (!m[g + 1].matched) continue;
                    const size_t gs = static_cast<size_t>(m.position(g + 1)), ge = gs + static_cast<size_t>(m.length(g + 1));
                    if (names[g] == "plugin") {
                        p.plS = gs, p.plE = ge, gotPlugin = true;
                    } else if (names[g] == "fid" || names[g] == "hfid") {
                        std::string tok = bytes.substr(gs, ge - gs);
                        p.idS = gs, p.idE = ge, p.hexOnly = names[g] == "hfid";
                        const bool pre = tok.size() > 2 && tok[0] == '0' && (tok[1] == 'x' || tok[1] == 'X');
                        p.decimal = !pre && !p.hexOnly;
                        const std::string d = pre ? tok.substr(2) : tok;
                        if (d.empty() || d.size() > 10) continue;
                        p.value = strtoull(d.c_str(), nullptr, p.decimal ? 10 : 16);
                        gotId = true;
                    }
                }
                if (gotPlugin && gotId) take(p);
            }
        } catch (const std::regex_error&) {
        }
    }
    std::sort(pairs.begin(), pairs.end(), [](const Pair& a, const Pair& b) { return a.start < b.start; });
    // a hint for the digit case of all-digit numbers: the first number of the plugin that has a letter
    bool hintLower = false;
    for (const auto& p : pairs) {
        if (ToLower(Trim(bytes.substr(p.plS, p.plE - p.plS))) != target) continue;
        const std::string tok = bytes.substr(p.idS, p.idE - p.idS);
        for (size_t i = (tok.size() > 2 && (tok[1] == 'x' || tok[1] == 'X')) ? 2 : 0; i < tok.size(); ++i)
            if (isalpha(static_cast<unsigned char>(tok[i]))) {
                hintLower = islower(static_cast<unsigned char>(tok[i])) != 0;
                goto hinted;
            }
    }
hinted:
    std::map<uint32_t, const MapRow*> rows;
    for (const auto& r : map.rows) rows[r.oldId & 0xFFFFFF] = &r;
    struct Edit {
        size_t s, e;
        std::string text;
    };
    std::vector<Edit> edits;
    for (const auto& p : pairs) {
        if (ToLower(Trim(bytes.substr(p.plS, p.plE - p.plS))) != target) continue;
        ++res.pairs;
        const std::string tok = bytes.substr(p.idS, p.idE - p.idS);
        if (p.trimmed) {
            ++res.warned;
            add("WARN", p.idS, "\"" + Trim(bytes.substr(p.rawS, p.plS - p.rawS)) + "\" before " + plugin + " is read as no part of the plugin name (a prefix word of the format)");
        }
        if (p.value > 0xFFFFFF) {
            ++res.warned;
            add("WARN", p.idS, tok + ": an id above 0xFFFFFF has a load order byte; left as it is");
            continue;
        }
        const uint32_t id = static_cast<uint32_t>(p.value);
        auto it = rows.find(id);
        if (it != rows.end() && it->second->placed && it->second->newId != id) {
            const std::string neu = StyledId(tok, p, it->second->newId & 0xFFFFFF, hintLower);
            edits.push_back({p.idS, p.idE, neu});
            ++res.mapped;
            add("MAP", p.idS, tok + " -> " + neu);
        } else if (it != rows.end() && !it->second->placed) {
            ++res.warned;
            add("WARN", p.idS, tok + ": the map lists it without a new id; left as it is");
        } else if (it == rows.end() && id > 0xFFF) {
            ++res.warned;
            add("WARN", p.idS, tok + ": not in the map and above 0xFFF; it will not resolve once the plugin is light");
        } else {
            ++res.kept;
            add("KEEP", p.idS, tok + " stays");
        }
    }
    // the plugin named where no entry matched
    {
        const std::string low = ToLower(bytes);
        for (size_t pos = low.find(target); !target.empty() && pos != std::string::npos; pos = low.find(target, pos + 1)) {
            const size_t end = pos + target.size();
            if (pos > 0 && IsWord(bytes[pos - 1])) continue;
            if (end < bytes.size() && IsWord(bytes[end])) continue;
            bool inside = false;
            for (const auto& p : pairs)
                if (pos >= p.start && end <= p.end) {
                    inside = true;
                    break;
                }
            if (inside) continue;
            const size_t ls = lineStarts[lineOf(pos) - 1];
            size_t k = ls;
            while (k < bytes.size() && (bytes[k] == ' ' || bytes[k] == '\t')) ++k;
            if (k < bytes.size() && format.commentChars.find(bytes[k]) != std::string::npos) continue;
            ++res.gaps;
            add("GAP", pos, "NOT UNDERSTOOD: " + plugin + " is named where no entry matched: " + lineText(pos));
        }
    }
    if (!edits.empty()) {
        std::sort(edits.begin(), edits.end(), [](const Edit& a, const Edit& b) { return a.s < b.s; });
        std::string out;
        size_t at = 0;
        for (const auto& e : edits) {
            out.append(bytes, at, e.s - at);
            out += e.text;
            at = e.e;
        }
        out.append(bytes, at, std::string::npos);
        res.bytes = out;
        res.changed = out != bytes;
    }
    return res;
}

// ---- FaceGen and voice ------------------------------------------------------------------------------------------------

bool NifAllStrings(const std::vector<uint8_t>& mesh, std::vector<std::string>* out, std::string* error) {
    out->clear();
    if (!nif::Built()) {
        if (error) *error = "NIF support not built";
        return false;
    }
    Value v;
    nif::Error e = nif::InspectValue(mesh.data(), mesh.size(), nif::kWhatStrings, &v);
    if (!e.ok()) {
        if (error) *error = e.Describe();
        return false;
    }
    const Value* s = v.Find("strings");
    if (!s) {
        if (error) *error = "the library returned no strings section";
        return false;
    }
    auto add = [&](const Value* val) {
        if (val && val->IsString() && !val->AsString().empty()) out->push_back(val->AsString());
    };
    if (const Value* h = s->Find("header"))
        for (const Value& e2 : h->Items()) add(e2.Find("value"));
    if (const Value* b = s->Find("blocks"))
        for (const Value& e2 : b->Items()) add(e2.Find("value"));
    return true;
}

namespace eslfiles {

std::string Id8(uint32_t id, bool lower) {
    char b[16];
    snprintf(b, sizeof b, lower ? "00%06x" : "00%06X", id & 0xFFFFFF);
    return b;
}

bool HasLowerHex(const std::string& s) {
    for (char c : s)
        if (c >= 'a' && c <= 'f') return true;
    return false;
}

// "facetint\<plugin>\<old8>.dds" in the form the strings are compared in (lower case, backslashes).
std::string TintTail(const std::string& plugin, uint32_t id) { return "facetint\\" + ToLower(plugin) + "\\" + Id8(id, true) + ".dds"; }

bool NamesTint(const std::string& s, const std::string& tail) {
    const std::string n = ToLower(Backslashes(s));
    if (!EndsWith(n, tail)) return false;
    return n.size() == tail.size() || n[n.size() - tail.size() - 1] == '\\';
}
// The tint a string names, when it is `...facetint\<plugin>\<8 hex>.dds` of the plugin with an id of the plugin ("00" and six
// digits): the object ID, else false.
bool TintIdOf(const std::string& s, const std::string& plugin, uint32_t* id) {
    const std::string n = ToLower(Backslashes(s));
    const std::string mid = "facetint\\" + ToLower(plugin) + "\\";
    if (n.size() < mid.size() + 12) return false;
    const size_t at = n.size() - 12 - mid.size();
    if (n.compare(at, mid.size(), mid) != 0) return false;
    if (at > 0 && n[at - 1] != '\\') return false;
    if (n.compare(n.size() - 4, 4, ".dds") != 0) return false;
    const std::string d = n.substr(n.size() - 12, 8);
    for (char c : d)
        if (!isxdigit(static_cast<unsigned char>(c))) return false;
    if (d[0] != '0' || d[1] != '0') return false;
    *id = static_cast<uint32_t>(strtoul(d.c_str(), nullptr, 16));
    return true;
}

}  // namespace eslfiles

bool RewriteFaceGeomAll(const std::vector<uint8_t>& mesh, const std::string& plugin, const std::map<uint32_t, uint32_t>& moved,
                        std::vector<uint8_t>* out, size_t* tints, std::string* error) {
    using namespace eslfiles;
    if (tints) *tints = 0;
    std::vector<std::string> strings;
    if (!NifAllStrings(mesh, &strings, error)) return false;
    std::vector<std::pair<std::string, std::string>> map;
    std::set<std::string> seen, oldLower, newLower;
    for (const auto& s : strings) {
        uint32_t id = 0;
        if (!TintIdOf(s, plugin, &id)) continue;
        auto it = moved.find(id);
        if (it == moved.end() || it->second == id || !seen.insert(ToLower(s)).second) continue;
        std::string neu = s;
        const size_t at = s.size() - 4 - 8;
        neu.replace(at, 8, Id8(it->second, HasLowerHex(s.substr(at, 8))));
        map.push_back({s, neu});
        oldLower.insert(ToLower(Backslashes(s)));
        newLower.insert(ToLower(Backslashes(neu)));
    }
    if (map.empty()) {
        *out = mesh;
        return true;
    }
    std::vector<uint8_t> result;
    nif::ReplaceReport rep;
    nif::Error e = nif::NifReplaceStrings(mesh.data(), mesh.size(), map, &result, &rep);
    if (!e.ok()) {
        if (error) *error = "the tint path cannot be rewritten: " + e.Describe();
        return false;
    }
    if (rep.refused > 0 || rep.skippedBlocks > 0) {
        if (error) *error = "the library refused " + std::to_string(rep.refused) + " tint paths and could not locate the strings of " + std::to_string(rep.skippedBlocks) + " blocks";
        return false;
    }
    // read back: it parses, every new tint is named, no old one is left (unless it is another's new name)
    std::vector<std::string> back;
    std::string why;
    if (!NifAllStrings(result, &back, &why)) {
        if (error) *error = "the rewritten mesh does not read back: " + why;
        return false;
    }
    std::set<std::string> found;
    for (const auto& s : back) {
        const std::string l = ToLower(Backslashes(s));
        if (newLower.count(l)) found.insert(l);
        else if (oldLower.count(l)) {
            if (error) *error = "the rewritten mesh still names the old tint " + s;
            return false;
        }
    }
    if (found.size() != newLower.size()) {
        if (error) *error = "the rewritten mesh does not name every new tint";
        return false;
    }
    *out = std::move(result);
    if (tints) *tints = map.size();
    return true;
}

bool RewriteFaceGeom(const std::vector<uint8_t>& mesh, const std::string& plugin, uint32_t oldId, uint32_t newId, std::vector<uint8_t>* out,
                     size_t* tints, std::string* error) {
    return RewriteFaceGeomAll(mesh, plugin, {{oldId, newId}}, out, tints, error);
}

std::string RenamedVoiceFile(const std::string& fileName, const std::map<uint32_t, uint32_t>& moved) {
    using namespace eslfiles;
    const size_t dot = fileName.find_last_of('.');
    if (dot == std::string::npos) return std::string();
    const std::string ext = ToLower(fileName.substr(dot + 1));
    if (ext != "fuz" && ext != "xwm" && ext != "wav" && ext != "lip") return std::string();
    const std::string stem = fileName.substr(0, dot);
    const size_t u2 = stem.rfind('_');
    if (u2 == std::string::npos || u2 == 0) return std::string();
    const std::string num = stem.substr(u2 + 1);
    if (num.empty() || num.find_first_not_of("0123456789") != std::string::npos) return std::string();
    const size_t u1 = u2 >= 1 ? stem.rfind('_', u2 - 1) : std::string::npos;
    if (u1 == std::string::npos || u1 == 0 || u2 - u1 - 1 != 8) return std::string();
    const std::string id8 = stem.substr(u1 + 1, 8);
    for (char c : id8)
        if (!isxdigit(static_cast<unsigned char>(c))) return std::string();
    if (id8[0] != '0' || id8[1] != '0') return std::string();
    auto it = moved.find(static_cast<uint32_t>(strtoul(id8.c_str(), nullptr, 16)));
    if (it == moved.end()) return std::string();
    return stem.substr(0, u1 + 1) + Id8(it->second, HasLowerHex(id8)) + stem.substr(u2) + fileName.substr(dot);
}

// ---- Scripts (pex) ----------------------------------------------------------------------------------------------------

std::wstring FindPexExe(const std::wstring& explicitPath, const std::wstring& exeDir) {
    std::error_code ec;
    if (!explicitPath.empty()) return std::filesystem::is_regular_file(explicitPath, ec) ? explicitPath : std::wstring();
    if (!exeDir.empty()) {
        std::filesystem::path p = std::filesystem::path(exeDir) / L"pex.exe";
        if (std::filesystem::is_regular_file(p, ec)) return p.wstring();
    }
    wchar_t buf[MAX_PATH * 2];
    DWORD n = SearchPathW(nullptr, L"pex.exe", nullptr, static_cast<DWORD>(sizeof(buf) / sizeof(buf[0])), buf, nullptr);
    if (n > 0 && n < sizeof(buf) / sizeof(buf[0])) return std::wstring(buf, n);
    return std::wstring();
}

bool ParsePexLog(const std::string& text, PexLog* out) {
    using namespace eslfiles;
    *out = PexLog();
    std::stringstream ss(text);
    std::string line, section;
    bool header = false;
    auto fields = [](const std::string& l) {
        std::vector<std::string> f;
        size_t a = 0;
        for (;;) {
            size_t b = l.find('|', a);
            if (b == std::string::npos) {
                f.push_back(l.substr(a));
                break;
            }
            f.push_back(l.substr(a, b - a));
            a = b + 1;
        }
        return f;
    };
    while (std::getline(ss, line)) {
        while (!line.empty() && (line.back() == '\r')) line.pop_back();
        if (!header) {
            if (line.rfind("pex patch output log", 0) != 0) return false;
            header = true;
            continue;
        }
        if (line.empty()) continue;
        if (line[0] == '[') {
            section = line;
            continue;
        }
        const auto f = fields(line);
        if (section == "[output]" && (f[0] == "patched" || f[0] == "would-patch") && f.size() >= 9) {
            PexLog::Patched p;
            p.script = f[1];
            p.edits = atoi(f[2].c_str());
            p.notInMap = atoi(f[5].c_str());
            p.dynamic = atoi(f[6].c_str());
            p.origin = f[7];
            p.source = f[8];
            if (f.size() > 9) p.written = f[9];
            out->patched.push_back(p);
        } else if (section == "[skipped]" && f[0] == "skipped" && f.size() >= 4) {
            PexLog::Skipped s;
            s.script = f[1];
            s.reason = f[2];
            s.source = f[3];
            if (f.size() > 4) {
                s.text = f[4];
                for (size_t i = 5; i < f.size(); ++i) s.text += "|" + f[i];
            }
            out->skipped.push_back(s);
        } else if (section == "[totals]" && f.size() >= 2) {
            out->totals[f[0]] = f[1];
        }
    }
    return header;
}

namespace eslfiles {

std::wstring QuoteArg(const std::wstring& a) {
    if (!a.empty() && a.find_first_of(L" \t\"") == std::wstring::npos) return a;
    std::wstring r = L"\"";
    size_t bs = 0;
    for (wchar_t c : a) {
        if (c == L'\\') {
            ++bs;
        } else if (c == L'"') {
            r.append(bs * 2 + 1, L'\\');
            r += L'"';
            bs = 0;
        } else {
            r.append(bs, L'\\');
            bs = 0;
            r += c;
        }
    }
    r.append(bs * 2, L'\\');
    return r + L"\"";
}

std::string ScriptPath(const std::string& name) { return "Scripts\\" + name; }

std::string SourceLabel(const std::string& origin, const std::string& source) {
    if (origin == "loose") return "loose";
    if (origin == "output") return "out";
    if (origin == "archive") {
        size_t c = source.find(".bsa:");
        if (c == std::string::npos) c = source.find(".BSA:");
        return "archive:" + (c == std::string::npos ? source : source.substr(0, c + 4));
    }
    return origin;
}

}  // namespace eslfiles

bool RunProgram(const std::wstring& exe, const std::vector<std::wstring>& args, const std::wstring& outFile, uint32_t timeoutMs, int* code,
                bool* timedOut, std::string* error) {
    using namespace eslfiles;
    if (timedOut) *timedOut = false;
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE h = CreateFileW(outFile.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (error) *error = "cannot create " + NarrowOf(outFile);
        return false;
    }
    std::wstring cmd = QuoteArg(exe);
    for (const auto& a : args) cmd += L" " + QuoteArg(a);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = h;
    si.hStdError = h;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(0);
    // A job object of our own, set to kill what is in it when closed: the program and whatever it starts end with this call, and
    // nothing else is touched. Started suspended so it is in the job before it runs.
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li)) {
            CloseHandle(job);
            job = nullptr;
        }
    }
    BOOL ok = CreateProcessW(exe.c_str(), buf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &si, &pi);
    if (!ok) {
        const DWORD le = GetLastError();
        CloseHandle(h);
        if (job) CloseHandle(job);
        if (error) *error = "cannot start " + NarrowOf(exe) + " (error " + std::to_string(le) + ")";
        return false;
    }
    if (job && !AssignProcessToJobObject(job, pi.hProcess)) {
        CloseHandle(job);
        job = nullptr;
    }
    ResumeThread(pi.hThread);
    auto stop = [&] {
        if (job) TerminateJobObject(job, 1);
        else TerminateProcess(pi.hProcess, 1);  // the process this call started, by its handle
        WaitForSingleObject(pi.hProcess, 10000);
    };
    const DWORD waited = WaitForSingleObject(pi.hProcess, timeoutMs);
    if (waited == WAIT_FAILED) {
        const DWORD le = GetLastError();
        stop();
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        CloseHandle(h);
        if (job) CloseHandle(job);
        if (error) *error = "waiting for " + NarrowOf(exe) + " failed (error " + std::to_string(le) + "); it was stopped";
        return false;
    }
    if (waited == WAIT_TIMEOUT) {
        stop();
        if (timedOut) *timedOut = true;
    }
    DWORD ec = 0;
    GetExitCodeProcess(pi.hProcess, &ec);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    CloseHandle(h);
    if (job) CloseHandle(job);  // kill-on-close: nothing the program left running outlives this call
    *code = static_cast<int>(ec);
    return true;
}

void CheckPexOutputs(const PexLog& log, const std::vector<std::string>& producedLower, std::vector<std::string>* keepLower,
                     std::vector<std::string>* errors, const std::vector<std::string>& unchangedLower, std::vector<std::string>* warnings) {
    using namespace eslfiles;
    std::set<std::string> patched, got;
    const std::set<std::string> same(unchangedLower.begin(), unchangedLower.end());
    for (const auto& p : log.patched) patched.insert(ToLower(p.script));
    for (const auto& n : producedLower) {
        got.insert(n);
        if (EndsWith(n, ".pex") && patched.count(n)) keepLower->push_back(n);
        else if (warnings) warnings->push_back("pex changed " + n + " in its output folder but its log does not list it as patched: not kept");
    }
    for (const auto& p : log.patched) {
        const std::string low = ToLower(p.script);
        if (!got.count(low) && !same.count(low)) errors->push_back("pex reports " + p.script + " as patched but wrote no file for it");
    }
}

bool RunPexPatch(const PexOptions& opt, PexResult* out) {
    using namespace eslfiles;
    namespace fs = std::filesystem;
    *out = PexResult();
    std::error_code ec;
    if (opt.pexExe.empty() || !fs::is_regular_file(opt.pexExe, ec)) {
        out->errors.push_back("pex.exe not found");
        return false;
    }
    fs::path parent = opt.tempParent.empty() ? fs::temp_directory_path(ec) : fs::path(opt.tempParent);
    static unsigned counter = 0;
    const std::wstring stem = L"skqe_pex_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount64()) + L"_" + std::to_wstring(++counter);
    fs::path scratch = parent / stem;
    fs::path scripts = scratch / L"scripts";
    const fs::path scratchState = parent / (stem + L".pexpatch.state"), stdoutPath = parent / (stem + L".stdout.txt"), tmpLog = parent / (stem + L".log");
    struct Cleanup {
        std::vector<fs::path> paths;
        ~Cleanup() {
            std::error_code e;
            for (const auto& p : paths) fs::remove_all(p, e);
        }
    } cleanup{{scratch, scratchState, stdoutPath, tmpLog}};
    fs::create_directories(scripts, ec);
    if (ec) {
        out->errors.push_back("cannot make the scratch folder " + NarrowOf(scratch.wstring()));
        return false;
    }
    // the overlay's scripts are the starting point
    std::map<std::string, std::string> before;  // lower name -> sha256
    if (!opt.overlayDir.empty()) {
        fs::path ov = fs::path(opt.overlayDir) / L"Scripts";
        if (fs::is_directory(LongPath(ov), ec)) {
            for (fs::recursive_directory_iterator it(LongPath(ov), ec), end; !ec && it != end; it.increment(ec)) {
                std::error_code e2;
                if (!it->is_regular_file(e2)) continue;
                const std::wstring base = LongPath(ov).wstring();
                std::wstring rel = it->path().wstring().substr(base.size());
                while (!rel.empty() && (rel[0] == L'\\' || rel[0] == L'/')) rel.erase(0, 1);
                fs::path dst = scripts / rel;
                fs::create_directories(LongPath(dst.parent_path()), e2);
                if (!e2) fs::copy_file(it->path(), LongPath(dst), fs::copy_options::overwrite_existing, e2);
                std::vector<uint8_t> b;
                if (e2 || !ReadAll(dst, &b, nullptr)) {
                    out->errors.push_back("cannot copy " + NarrowOf(it->path().wstring()) + " into the scratch folder: " + (e2 ? e2.message() : std::string("it cannot be read back")));
                    return false;
                }
                before[ToLower(Backslashes(NarrowOf(rel)))] = Sha256Of(b);
            }
            if (ec) {
                out->errors.push_back("the out folder's Scripts cannot be listed: " + ec.message());
                return false;
            }
        }
    }
    // pex's record of what it already did to the copies in the out folder
    if (!opt.stateIn.empty() && fs::is_regular_file(LongPath(opt.stateIn), ec)) {
        fs::copy_file(LongPath(opt.stateIn), LongPath(scratchState), fs::copy_options::overwrite_existing, ec);
        if (ec) {
            out->errors.push_back("cannot copy pex's state file " + NarrowOf(opt.stateIn) + ": " + ec.message());
            return false;
        }
    }
    const std::wstring logPath = opt.logPath.empty() ? tmpLog.wstring() : opt.logPath;
    if (!opt.logPath.empty()) fs::create_directories(LongPath(fs::path(opt.logPath).parent_path()), ec);
    std::vector<std::wstring> args = {L"patch", L"--out", scratch.wstring(), L"--map", opt.mapPath, opt.dataDir};
    if (!opt.loadOrder.empty()) {
        args.push_back(L"--load-order");
        args.push_back(opt.loadOrder);
    }
    if (opt.allPlugins) args.push_back(L"--all-plugins");
    if (opt.dryRun) args.push_back(L"--dry-run");
    args.push_back(L"--log");
    args.push_back(logPath);
    std::string why;
    int code = 0;
    bool timedOut = false;
    if (!RunProgram(opt.pexExe, args, stdoutPath.wstring(), opt.timeoutMs, &code, &timedOut, &why)) {
        out->errors.push_back(why);
        return false;
    }
    out->ran = true;
    out->exitCode = code;
    out->findings.ran = true;
    out->findings.pexExitCode = code;
    if (timedOut) {
        out->errors.push_back("pex did not finish within " + std::to_string(opt.timeoutMs / 60000) + " minutes and was stopped");
        return false;
    }
    std::vector<uint8_t> raw;
    std::string logText, outText;
    if (ReadAll(fs::path(logPath), &raw, nullptr)) logText.assign(raw.begin(), raw.end());
    if (ReadAll(stdoutPath, &raw, nullptr)) outText.assign(raw.begin(), raw.end());
    PexLog log;
    const bool haveLog = ParsePexLog(logText, &log);
    // stdout: only the ERR lines matter (it lists every script)
    std::vector<std::string> errLines;
    {
        std::stringstream ss(outText);
        std::string l;
        while (std::getline(ss, l)) {
            while (!l.empty() && (l.back() == '\r' || l.back() == '\n')) l.pop_back();
            if (l.rfind("ERR|", 0) == 0) errLines.push_back(l);
        }
    }
    if (!haveLog) {
        std::string msg = "pex produced no readable log (exit code " + std::to_string(code) + ")";
        for (size_t i = 0; i < errLines.size() && i < 3; ++i) msg += "; " + errLines[i];
        if (errLines.empty()) {
            std::stringstream ss(outText);
            std::string l;
            for (int i = 0; i < 3 && std::getline(ss, l); ++i) msg += "; " + Trim(l);
        }
        out->errors.push_back(msg);
        return false;
    }
    std::set<std::string> unreadableSources;
    for (const auto& s : log.skipped) {
        if (s.reason == "unreadable") {
            unreadableSources.insert(s.source);
            const std::string w = s.script + " (" + s.source + "): unreadable, not checked for FormIDs: " + s.text;
            out->findings.unreadable.push_back(w);
            out->warnings.push_back("script " + w);
        } else if (s.reason == "no-edit") {
            int notIn = 0, dyn = 0;
            sscanf(s.text.c_str(), "%d not in map, %d dynamic", &notIn, &dyn);
            if (notIn > 0) out->findings.notInMap.push_back(s.script + ": " + std::to_string(notIn) + " literals naming the plugin are not in the map");
            if (dyn > 0) out->findings.computed.push_back(s.script + ": " + std::to_string(dyn) + " FormIDs computed at run time (cannot be patched)");
        } else if (s.reason == "not-byte-exact" || s.reason == "failed" || s.reason == "already-patched") {
            out->errors.push_back("script " + s.script + " (" + s.source + "): " + s.reason + ": " + s.text);
        }
    }
    for (const auto& p : log.patched) {
        out->findings.patched.push_back(p.script + ": " + std::to_string(p.edits) + " edits");
        if (p.notInMap > 0) out->findings.notInMap.push_back(p.script + ": " + std::to_string(p.notInMap) + " literals naming the plugin are not in the map");
        if (p.dynamic > 0) out->findings.computed.push_back(p.script + ": " + std::to_string(p.dynamic) + " FormIDs computed at run time (cannot be patched)");
    }
    for (const auto& w : out->findings.notInMap) out->warnings.push_back("script " + w);
    for (const auto& w : out->findings.computed) out->warnings.push_back("script " + w);
    if (code != 0) {
        bool unexplained = false;
        for (const auto& l : errLines) {
            bool covered = false;
            for (const auto& u : unreadableSources)
                if (l.find("|" + u + "|") != std::string::npos) covered = true;
            if (!covered) {
                out->errors.push_back("pex: " + l);
                unexplained = true;
            }
        }
        if (!unexplained && unreadableSources.empty() && out->errors.empty()) out->errors.push_back("pex exited with code " + std::to_string(code));
    }
    // the files: new or changed in the scratch folder, or (dry run) the scripts pex says it would patch
    std::map<std::string, const PexLog::Patched*> bySource;
    for (const auto& p : log.patched) bySource[ToLower(p.script)] = &p;
    auto label = [&](const std::string& lowerName) {
        if (before.count(lowerName)) return std::string("out");
        auto it = bySource.find(lowerName);
        return it == bySource.end() ? std::string() : SourceLabel(it->second->origin, it->second->source);
    };
    if (opt.dryRun) {
        for (const auto& p : log.patched) {
            PexFile f;
            f.path = ScriptPath(p.script);
            f.isNew = !before.count(ToLower(p.script));
            f.source = label(ToLower(p.script));
            out->files.push_back(f);
        }
        return out->errors.empty();
    }
    struct Found {
        std::string name, lower;
        std::vector<uint8_t> bytes;
        bool isNew;
    };
    std::vector<Found> found;
    std::vector<std::string> produced, unchangedNames;
    for (fs::recursive_directory_iterator it(scripts, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (!it->is_regular_file(e2)) continue;
        std::wstring rel = it->path().wstring().substr(scripts.wstring().size());
        while (!rel.empty() && (rel[0] == L'\\' || rel[0] == L'/')) rel.erase(0, 1);
        Found f;
        f.name = Backslashes(NarrowOf(rel));
        f.lower = ToLower(f.name);
        if (!ReadAll(it->path(), &f.bytes, nullptr)) {
            out->errors.push_back("cannot read the patched script " + f.name);
            continue;
        }
        auto bf = before.find(f.lower);
        if (bf != before.end() && bf->second == Sha256Of(f.bytes)) {  // not changed
            unchangedNames.push_back(f.lower);
            continue;
        }
        f.isNew = bf == before.end();
        produced.push_back(f.lower);
        found.push_back(std::move(f));
    }
    if (ec) out->errors.push_back("the scratch folder cannot be listed: " + ec.message());
    std::vector<std::string> keep;
    CheckPexOutputs(log, produced, &keep, &out->errors, unchangedNames, &out->warnings);
    const std::set<std::string> keepSet(keep.begin(), keep.end());
    for (auto& f : found) {
        if (!keepSet.count(f.lower)) continue;
        PexFile pf;
        pf.path = ScriptPath(f.name);
        pf.isNew = f.isNew;
        pf.source = label(f.lower);
        pf.bytes = std::move(f.bytes);
        out->files.push_back(std::move(pf));
    }
    std::sort(out->files.begin(), out->files.end(), [](const PexFile& a, const PexFile& b) { return ToLower(a.path) < ToLower(b.path); });
    if (out->errors.empty() && !opt.stateOut.empty() && fs::is_regular_file(LongPath(scratchState), ec)) {
        fs::create_directories(LongPath(fs::path(opt.stateOut).parent_path()), ec);
        fs::copy_file(LongPath(scratchState), LongPath(opt.stateOut), fs::copy_options::overwrite_existing, ec);
        if (ec) out->errors.push_back("cannot keep pex's state file at " + NarrowOf(opt.stateOut) + ": " + ec.message());
        else out->statePath = opt.stateOut;
    }
    return out->errors.empty();
}

// ---- SEQ --------------------------------------------------------------------------------------------------------------

std::string SeqRelPath(const std::string& plugin) {
    return "seq\\" + eslfiles::NarrowOf(SeqFileNameOf(eslfiles::WideOf(plugin)));
}

std::vector<std::string> SeqDifferences(const std::vector<uint8_t>& oldFile, const std::vector<uint32_t>& newEntries, const MapDocument& map, uint32_t ownIndex) {
    std::vector<std::string> out;
    auto hex8 = [](uint32_t v) { return eslfiles::HexOf(v, 8, false); };
    std::map<uint32_t, uint32_t> toNew;
    for (const auto& r : map.rows)
        if (r.placed) toNew[r.oldId & 0xFFFFFF] = r.newId & 0xFFFFFF;
    std::set<uint32_t> newSet(newEntries.begin(), newEntries.end()), mappedOld;
    if (oldFile.size() % 4 != 0) out.push_back("the old seq file's size (" + std::to_string(oldFile.size()) + " bytes) is not a multiple of 4: its last bytes are ignored");
    for (size_t i = 0; i + 4 <= oldFile.size(); i += 4) {
        const uint32_t e = oldFile[i] | oldFile[i + 1] << 8 | oldFile[i + 2] << 16 | static_cast<uint32_t>(oldFile[i + 3]) << 24;
        if ((e >> 24) != ownIndex) {
            out.push_back("the old seq file lists " + hex8(e) + ", which does not start with the plugin's own index (" + eslfiles::HexOf(ownIndex, 2, false) + "): it is not renumbered");
            continue;
        }
        auto m = toNew.find(e & 0xFFFFFF);
        const uint32_t now = (ownIndex << 24) | (m == toNew.end() ? (e & 0xFFFFFF) : m->second);
        mappedOld.insert(now);
        if (!newSet.count(now)) out.push_back("the old seq file lists " + hex8(e) + " (" + hex8(now) + " after the renumbering), which is not a start-game quest of the plugin now");
    }
    for (uint32_t e : newEntries)
        if (!mappedOld.count(e)) out.push_back("the new seq file lists " + hex8(e) + ", which the old file did not have (once renumbered)");
    return out;
}

namespace {

// The seq notes and file of the pass.
void RunSeq(const OutsideContext& ctx, const DataFiles& files, OutsideResult* out) {
    using namespace eslfiles;
    // A rewritten plugin whose own seq file names the target's index: out of scope, said.
    for (const auto& [dep, index] : ctx.seqDependents) {
        const std::string rel = SeqRelPath(dep);
        DataSource src;
        std::vector<uint8_t> bytes;
        std::string why;
        if (!files.Find(rel, &src) || !files.Read(rel, &bytes, &src, &why)) continue;
        size_t n = 0;
        for (size_t i = 0; i + 4 <= bytes.size(); i += 4)
            if (bytes[i + 3] == (index & 0xFF)) ++n;
        if (n) out->notes.push_back("SEQ: " + rel + " (" + src.Label() + ") of " + dep + " has " + std::to_string(n) + " entr" + (n == 1 ? "y" : "ies") + " that start with " + HexOf(index, 2, false) +
                                    ", the index of " + ctx.targetPlugin + " in " + dep + ": a dependent's own seq file for the target's quests is not regenerated here; check it");
    }
    if (ctx.seqPluginPath.empty()) return;
    const std::string plugin = ctx.targetPlugin;
    const std::string rel = SeqRelPath(plugin);
    std::string why;
    std::unique_ptr<Document> doc = Document::Open(LongPath(fs::path(ctx.seqPluginPath)).wstring(), &why);
    if (!doc) {
        out->errors.push_back("SEQ: cannot read " + plugin + " (" + NarrowOf(ctx.seqPluginPath) + "): " + why);
        return;
    }
    std::vector<uint32_t> entries;
    if (!SeqEntriesOf(*doc, &entries, &why)) {
        out->errors.push_back("SEQ: " + plugin + ": " + why);
        return;
    }
    DataSource oldSrc;
    std::vector<uint8_t> oldBytes;
    bool haveOld = files.Find(rel, &oldSrc);
    if (haveOld) {
        haveOld = files.Read(rel, &oldBytes, &oldSrc, &why);
        if (!haveOld) out->warnings.push_back("SEQ: the old " + rel + " cannot be read (" + why + "): it is not compared");
    }
    if (entries.empty()) {
        if (haveOld)
            out->warnings.push_back("SEQ: " + rel + " (" + oldSrc.Label() + ") exists, but " + plugin + " has no start-game quest: no seq file is written; the old file lists quests that no longer need it");
        return;
    }
    if (haveOld && !ctx.dryRun && ctx.map) {
        const auto diff = SeqDifferences(oldBytes, entries, *ctx.map, ctx.ownIndex);
        for (size_t i = 0; i < diff.size() && i < 20; ++i) out->warnings.push_back("SEQ: " + diff[i]);
        if (diff.size() > 20) out->warnings.push_back("SEQ: " + std::to_string(diff.size() - 20) + " more differences between the old and the new seq file");
    }
    const Bytes bytes = SeqBytes(entries);
    OutsideFile f;
    f.path = rel;
    f.kind = OutsideKind::Seq;
    f.source = "generated";
    if (!ctx.dryRun) {
        const fs::path target = fs::path(ctx.stagingDir) / WideOf(rel);
        std::string err;
        if (!IsSafeDataPath(rel) || !Inside(target, fs::path(ctx.stagingDir), false)) {
            out->errors.push_back("refusing to write " + rel + ": it would not stay inside the staging folder");
            return;
        }
        if (!WriteSeqFile(target.wstring(), entries, true, &err, {ctx.seqPluginPath})) {
            out->errors.push_back("SEQ: " + err);
            return;
        }
        f.size = bytes.size();
        f.sha256 = Sha256Of(bytes);
    }
    out->files.push_back(f);
    ++out->counts[static_cast<size_t>(OutsideKind::Seq)];
}

}  // namespace

// ---- The pass ---------------------------------------------------------------------------------------------------------

namespace eslfiles {

struct Sink {
    const OutsideContext& ctx;
    OutsideResult* res;

    // Stages (or, in a dry run, lists) one file. `bytes` may be null when the bytes are not produced (dry run, voice).
    void Emit(OutsideKind kind, const std::string& path, const std::string& oldPath, const std::string& source, const std::vector<uint8_t>* bytes, bool namedOldTint = false) {
        OutsideFile f;
        f.namedOldTint = namedOldTint;
        f.path = path;
        f.kind = kind;
        f.source = source;
        f.oldPath = oldPath;
        if (bytes) {
            f.size = bytes->size();
            f.sha256 = Sha256Of(*bytes);
            if (!ctx.dryRun) {
                std::string why;
                const fs::path target = fs::path(ctx.stagingDir) / WideOf(path);
                if (!IsSafeDataPath(path) || !Inside(target, fs::path(ctx.stagingDir), false)) {
                    res->errors.push_back("refusing to write " + path + ": it would not stay inside the staging folder");
                    return;
                }
                if (!WriteAll(target, bytes->data(), bytes->size(), &why)) {
                    res->errors.push_back(why);
                    return;
                }
            }
        }
        res->files.push_back(f);
        ++res->counts[static_cast<size_t>(kind)];
    }
};

std::string DirOf(const std::string& path) {
    size_t c = path.find_last_of('\\');
    return c == std::string::npos ? std::string() : path.substr(0, c + 1);
}

std::string FileOf(const std::string& path) {
    size_t c = path.find_last_of('\\');
    return c == std::string::npos ? path : path.substr(c + 1);
}

// The patterns' folder: what is before the first wildcard, up to its last backslash. Recursive when the pattern goes
// deeper than that folder.
void PatternFolder(const std::string& pattern, std::string* folder, bool* recursive) {
    const std::string p = Backslashes(pattern);
    const size_t star = p.find('*');
    const std::string head = star == std::string::npos ? p : p.substr(0, star);
    const size_t cut = head.find_last_of('\\');
    *folder = cut == std::string::npos ? std::string() : head.substr(0, cut + 1);
    *recursive = star != std::string::npos && p.find('\\', star) != std::string::npos;
    if (p.find("**") != std::string::npos) *recursive = true;
}

}  // namespace eslfiles

void AddArchivePrefixes(const std::string& plugin, const ConfigFormats& formats, DataFilesOptions* dfo, std::vector<std::string>* warnings) {
    using namespace eslfiles;
    dfo->archivePrefixes.push_back("seq\\");
    dfo->archivePrefixes.push_back("meshes\\actors\\character\\facegendata\\facegeom\\" + plugin + "\\");
    dfo->archivePrefixes.push_back("textures\\actors\\character\\facegendata\\facetint\\" + plugin + "\\");
    dfo->archivePrefixes.push_back("sound\\voice\\" + plugin + "\\");
    for (const auto& fm : formats.formats)
        for (const auto& pat : fm.files) {
            std::string folder;
            bool recursive = false;
            PatternFolder(pat, &folder, &recursive);
            if (folder.empty() && recursive) {  // a pattern over the whole Data tree: loose files and archive entries alike
                if (std::find(dfo->archiveGlobs.begin(), dfo->archiveGlobs.end(), pat) == dfo->archiveGlobs.end()) {
                    dfo->archiveGlobs.push_back(pat);
                    if (warnings) warnings->push_back("config format [" + fm.name + "]: the pattern '" + pat + "' searches the whole Data tree; every archive entry is checked against it");
                }
            } else if (folder.empty()) {
                dfo->archiveRootFiles = true;
            } else {
                dfo->archivePrefixes.push_back(folder);
            }
        }
}

bool RunOutsideFiles(const OutsideContext& ctx, OutsideResult* out) {
    using namespace eslfiles;
    *out = OutsideResult();
    std::error_code ec;
    auto fail = [&](const std::string& why) {
        out->errors.push_back(why);
        return false;
    };
    if (!ctx.map) return fail("no map document given");
    if (ctx.targetPlugin.empty()) return fail("no target plugin given");
    if (!fs::is_directory(LongPath(ctx.dataDir), ec)) return fail("the Data folder " + NarrowOf(ctx.dataDir) + " does not exist");
    if (!ctx.dryRun) {
        if (ctx.stagingDir.empty()) return fail("no staging folder given");
        if (Inside(fs::path(ctx.stagingDir), fs::path(ctx.dataDir))) return fail("the staging folder is inside the Data folder; Data is never written");
    }
    if (!ctx.projectDir.empty() && Inside(fs::path(ctx.projectDir), fs::path(ctx.dataDir))) return fail("the project folder is inside the Data folder; Data is never written");
    const MapDocument& map = *ctx.map;
    const std::string plugin = ctx.targetPlugin;
    // what moved
    std::map<uint32_t, uint32_t> movedNpc, movedInfo;
    for (const auto& r : map.rows) {
        if (!r.placed || r.newId == r.oldId) continue;
        if (r.type == "NPC_") movedNpc[r.oldId & 0xFFFFFF] = r.newId & 0xFFFFFF;
        else if (r.type == "INFO") movedInfo[r.oldId & 0xFFFFFF] = r.newId & 0xFFFFFF;
    }
    bool anyMoved = false;
    size_t unplacedShown = 0, unplaced = 0;
    for (const auto& r : map.rows) {
        if (r.placed && r.newId != r.oldId) anyMoved = true;
        if (!r.placed && (r.type == "NPC_" || r.type == "INFO")) {
            ++unplaced;
            if (unplacedShown < 20) {
                ++unplacedShown;
                out->warnings.push_back(r.type + " " + Hex6Id(r.oldId) + " is not placed (it has no new ID): its " + (r.type == "NPC_" ? "FaceGen" : "voice") + " files, if any, cannot be renamed");
            }
        }
    }
    if (unplaced > unplacedShown) out->warnings.push_back(std::to_string(unplaced - unplacedShown) + " more NPC_ / INFO records are not placed");
    std::wstring pex;
    bool scriptsOn = !ctx.noScripts && anyMoved;
    if (scriptsOn) {
        pex = FindPexExe(ctx.pexExe, ctx.exeDir);
        std::error_code e2;
        if (pex.empty()) {
            if (!ctx.scanMode) return fail("pex.exe not found (give --pex, put it next to skqeedit.exe or on PATH), or run with --no-scripts");
            out->notes.push_back("scripts: not checked (pex.exe not found: give --pex, or --no-scripts)");
            scriptsOn = false;
        } else if (ctx.catalogMapPath.empty() || !fs::is_regular_file(LongPathOf(fs::path(ctx.catalogMapPath)), e2)) {
            if (!ctx.scanMode) return fail("the catalog map for pex is missing: " + NarrowOf(ctx.catalogMapPath));
            out->notes.push_back("scripts: not checked (the catalog map for pex is missing)");
            scriptsOn = false;
        }
    }
    ConfigFormats formats;
    {
        std::string why;
        if (!LoadConfigFormats(ctx.exeDir, &formats, &why)) return fail("config formats: " + why);
        out->notes.push_back("config formats: " + formats.origin);
    }
    // the archives' index: only what the pass looks for
    const std::string geomDir = "meshes\\actors\\character\\facegendata\\facegeom\\" + plugin + "\\";
    const std::string tintDir = "textures\\actors\\character\\facegendata\\facetint\\" + plugin + "\\";
    const std::string voiceDir = "sound\\voice\\" + plugin + "\\";
    struct Cand {
        const ConfigFormat* f;
        std::string folder;
        bool recursive;
    };
    std::vector<Cand> cands;
    for (const auto& fm : formats.formats)
        for (const auto& pat : fm.files) {
            Cand c{&fm, std::string(), false};
            PatternFolder(pat, &c.folder, &c.recursive);
            cands.push_back(c);
        }
    DataFiles ownFiles;
    if (!ctx.sharedFiles) {
        DataFilesOptions dfo;
        dfo.dataDir = ctx.dataDir;
        dfo.outDir = ctx.outDir;
        dfo.loadOrder = ctx.loadOrder;
        dfo.allPlugins = ctx.allPlugins;
        AddArchivePrefixes(plugin, formats, &dfo, &out->warnings);
        std::string why;
        if (!ownFiles.Open(dfo, &why)) return fail(why);
        for (const auto& w : ownFiles.Warnings()) out->warnings.push_back(w);
        for (const auto& n : ownFiles.Notes()) out->notes.push_back(n);
    }
    const DataFiles& files = ctx.sharedFiles ? *ctx.sharedFiles : ownFiles;
    Sink sink{ctx, out};

    // -- scripts
    if (scriptsOn) {
        PexOptions po;
        po.pexExe = pex;
        po.dataDir = ctx.dataDir;
        po.loadOrder = ctx.loadOrder;
        po.allPlugins = ctx.allPlugins;
        po.dryRun = ctx.dryRun;
        po.mapPath = ctx.catalogMapPath;
        po.overlayDir = ctx.outDir;
        if (!ctx.projectDir.empty() && !ctx.dryRun) po.logPath = (fs::path(ctx.projectDir) / L"pex_out.log").wstring();
        if (!ctx.outDir.empty()) {
            std::wstring o = ctx.outDir;
            while (!o.empty() && (o.back() == L'\\' || o.back() == L'/')) o.pop_back();
            po.stateIn = o + L".pexpatch.state";
        }
        if (!ctx.dryRun && !ctx.stagingDir.empty()) {
            std::wstring s = ctx.stagingDir;
            while (!s.empty() && (s.back() == L'\\' || s.back() == L'/')) s.pop_back();
            po.stateOut = s + L".pexpatch.state";
        }
        PexResult pr;
        RunPexPatch(po, &pr);
        out->pexState = pr.statePath;
        out->scripts = pr.findings;
        for (const auto& w : pr.warnings) out->warnings.push_back(w);
        for (const auto& n : pr.notes) out->notes.push_back(n);
        for (const auto& e : pr.errors) out->errors.push_back(e);
        for (const auto& f : pr.files) sink.Emit(OutsideKind::Script, f.path, std::string(), f.source, ctx.dryRun ? nullptr : &f.bytes);
    } else if (ctx.noScripts) {
        out->notes.push_back("scripts: not checked (--no-scripts)");
    }

    // -- configs
    {
        // every file any format's folder lists, once: the formats decide which of them are read
        std::map<std::string, ListedFile> all;
        for (const auto& c : cands)
            for (auto& lf : files.List(c.folder, c.recursive)) {
                const std::string low = ToLower(lf.path);
                if (StartsWith(low, "eslification\\")) continue;  // the catalog is not a config
                all.emplace(low, lf);
            }
        // What an earlier run recorded, one line per file it wrote: "<file>\t<ids>\t<input SHA>\t<output SHA>". <ids> hashes the
        // old -> new pairs of the map only (no own index, no types), so the same renumbering under another MASTERBYTE is the same
        // map. An out copy is found by its file and output SHA, whatever map made it.
        std::string idText;
        {
            std::vector<std::pair<uint32_t, uint32_t>> pairsOfMap;
            for (const auto& r : map.rows)
                if (r.placed && r.newId != r.oldId) pairsOfMap.push_back({r.oldId & 0xFFFFFF, r.newId & 0xFFFFFF});
            std::sort(pairsOfMap.begin(), pairsOfMap.end());
            char b[32];
            for (const auto& x : pairsOfMap) {
                snprintf(b, sizeof b, "%06X>%06X\n", x.first, x.second);
                idText += b;
            }
        }
        const std::string idsSha = Sha256Of(reinterpret_cast<const uint8_t*>(idText.data()), idText.size());
        const std::string ledgerRel = "ESLification\\" + plugin + "_config_ledger.txt";
        struct Led {
            std::string line, file, ids, in, out;
        };
        std::vector<Led> ledger;
        if (!ctx.outDir.empty()) {
            std::vector<uint8_t> raw;
            if (ReadAll(fs::path(ctx.outDir) / WideOf(ledgerRel), &raw, nullptr)) {
                std::stringstream ss(std::string(raw.begin(), raw.end()));
                std::string l;
                while (std::getline(ss, l)) {
                    while (!l.empty() && (l.back() == '\r' || l.back() == '\n')) l.pop_back();
                    if (l.empty() || l[0] == '#') continue;
                    std::vector<std::string> f;
                    size_t a0 = 0;
                    for (;;) {
                        const size_t t = l.find('\t', a0);
                        if (t == std::string::npos) {
                            f.push_back(l.substr(a0));
                            break;
                        }
                        f.push_back(l.substr(a0, t - a0));
                        a0 = t + 1;
                    }
                    if (f.size() == 4) ledger.push_back({l, f[0], f[1], f[2], f[3]});
                }
            }
        }
        std::vector<std::string> lines, newLedger;
        std::set<std::string> superseded;  // ledger lines whose output this run replaces
        size_t filesRead = 0, changedFiles = 0;
        for (const auto& kv : all) {
            const ListedFile& lf = kv.second;
            const ConfigFormat* fmt = FormatFor(formats, lf.path);
            if (!fmt) continue;
            std::vector<uint8_t> bytes;
            std::string why;
            DataSource src;
            if (!files.Read(lf.path, &bytes, &src, &why)) {
                out->errors.push_back("config " + lf.path + ": " + why);
                continue;
            }
            std::string inSha = Sha256Of(bytes);
            // an out copy that is a recorded output is never renumbered itself: its original is
            const Led* hit = nullptr;
            if (src.kind == DataSource::Out)
                for (const auto& l : ledger)
                    if (l.file == kv.first && l.out == inSha) {
                        hit = &l;
                        break;
                    }
            bool usedLower = false;
            if (hit) {
                std::vector<uint8_t> lower;
                DataSource lowerSrc;
                std::string lowerWhy;
                const bool haveLower = files.Read(lf.path, &lower, &lowerSrc, &lowerWhy, true);
                const std::string lowerSha = haveLower ? Sha256Of(lower) : std::string();
                if (hit->ids == idsSha) {
                    if (!haveLower || lowerSha == hit->in) {
                        out->notes.push_back("config " + lf.path + ": already renumbered by this map (it is a recorded output); left as it is");
                        lines.push_back("KEEP|" + lf.path + "|0|already renumbered by this map");
                        continue;
                    }
                    out->warnings.push_back("config " + lf.path + ": the original changed since the copy in the out folder was made (a mod update?); renumbering the new original");
                    lines.push_back("WARN|" + lf.path + "|0|the original changed since the out copy was made; the new original is renumbered");
                } else if (!haveLower || lowerSha != hit->in) {
                    out->errors.push_back("config " + lf.path + ": the copy in the out folder was made under another map, and the original it was made from " +
                                          (haveLower ? "has changed" : "is not there") + ": it cannot be renumbered again without renumbering its own output");
                    continue;
                }
                bytes = lower;
                src = lowerSrc;
                inSha = lowerSha;
                usedLower = true;
                superseded.insert(hit->line);
            }
            if (bytes.size() >= 2 && ((bytes[0] == 0xFF && bytes[1] == 0xFE) || (bytes[0] == 0xFE && bytes[1] == 0xFF))) {
                const std::string w = "config " + lf.path + ": the file is UTF-16 and is not read; it may name " + plugin;
                out->warnings.push_back(w);
                lines.push_back("WARN|" + lf.path + "|1|the file is UTF-16 and is not read");
                continue;
            }
            std::string text(bytes.begin(), bytes.end());
            if (!usedLower && ToLower(text).find(ToLower(plugin)) == std::string::npos) continue;
            ++filesRead;
            ConfigRemap r = RemapConfig(*fmt, text, plugin, map);
            lines.push_back("FILE|" + lf.path + "|" + fmt->name + "|" + src.Label() + "|" + std::to_string(r.pairs) + " pairs");
            for (const auto& f : r.findings) {
                lines.push_back(f.tag + "|" + lf.path + "|" + std::to_string(f.line) + "|" + f.text);
                if (f.tag == "WARN" || f.tag == "GAP") out->warnings.push_back("config " + lf.path + ":" + std::to_string(f.line) + ": " + f.text);
            }
            if (r.changed || usedLower) {  // a lower copy replaces the stale out copy even when it needs no change
                if (r.changed) ++changedFiles;
                std::vector<uint8_t> nb(r.bytes.begin(), r.bytes.end());
                sink.Emit(OutsideKind::Config, lf.path, std::string(), src.Label(), &nb);
                newLedger.push_back(kv.first + "\t" + idsSha + "\t" + inSha + "\t" + Sha256Of(nb));
            }
        }
        lines.push_back("SUM|" + std::to_string(filesRead) + " config files name " + plugin + ", " + std::to_string(changedFiles) + " changed");
        if (!newLedger.empty() && !ctx.scanMode) {
            std::string text = "# config ledger: file, SHA-256 of the map's id pairs, SHA-256 of the input, SHA-256 of what was written (tab separated)\r\n";
            std::set<std::string> written;
            for (const auto& l : ledger)
                if (!superseded.count(l.line) && written.insert(l.line).second) text += l.line + "\r\n";
            for (const auto& l : newLedger)
                if (written.insert(l).second) text += l + "\r\n";
            std::vector<uint8_t> lb(text.begin(), text.end());
            sink.Emit(OutsideKind::Ledger, ledgerRel, std::string(), "generated", &lb);
        }
        out->configLines = lines;
        if (!ctx.projectDir.empty() && !ctx.dryRun) {
            std::string text;
            for (const auto& l : lines) text += l + "\r\n";
            std::string why;
            if (!WriteAll(fs::path(ctx.projectDir) / L"configs.txt", reinterpret_cast<const uint8_t*>(text.data()), text.size(), &why))
                out->errors.push_back(why);
        }
    }

    // -- FaceGen
    if (!movedNpc.empty()) {
        std::map<std::string, ListedFile> geom, tint;
        for (auto& lf : files.List(geomDir, false)) geom[ToLower(FileOf(lf.path))] = lf;
        for (auto& lf : files.List(tintDir, false)) tint[ToLower(FileOf(lf.path))] = lf;
        for (const auto& kv : movedNpc) {
            const uint32_t oldId = kv.first, newId = kv.second;
            auto newName = [&](const ListedFile& lf, const std::string& ext) {
                const std::string old = FileOf(lf.path);
                const std::string stem = old.substr(0, old.size() - ext.size());
                return DirOf(lf.path) + Id8(newId, HasLowerHex(stem)) + old.substr(old.size() - ext.size());
            };
            auto g = geom.find(Id8(oldId, true) + ".nif");
            if (g != geom.end() && ctx.scanMode) {
                const std::string np = newName(g->second, ".nif");
                if (!files.Find(np, nullptr)) sink.Emit(OutsideKind::FaceGen, np, g->second.path, g->second.source.Label(), nullptr);
            } else if (g != geom.end()) {
                std::vector<uint8_t> bytes, rewritten;
                std::string why;
                DataSource src;
                if (!files.Read(g->second.path, &bytes, &src, &why)) {
                    out->errors.push_back("FaceGeom " + g->second.path + ": " + why);
                } else {
                    size_t n = 0;
                    // Does the mesh name its OWN NPC's old tint? (a face copied from another NPC names that NPC's tint, not this one's)
                    bool ownTint = false;
                    {
                        std::vector<std::string> strs;
                        std::string w2;
                        if (NifAllStrings(bytes, &strs, &w2))
                            for (const auto& s : strs) {
                                uint32_t tid = 0;
                                if (TintIdOf(s, plugin, &tid) && tid == oldId) ownTint = true;
                            }
                    }
                    if (!RewriteFaceGeomAll(bytes, plugin, movedNpc, &rewritten, &n, &why)) {
                        out->errors.push_back("FaceGeom " + g->second.path + ": " + why);
                    } else {
                        if (!ownTint) out->notes.push_back("FaceGeom " + g->second.path + " names no tint of " + Id8(oldId, false) + (n > 0 ? " (it names the tint of another moved NPC, renumbered)" : "") + "; renamed as it is");
                        sink.Emit(OutsideKind::FaceGen, newName(g->second, ".nif"), g->second.path, src.Label(), &rewritten, ownTint);
                    }
                }
            }
            auto t = tint.find(Id8(oldId, true) + ".dds");
            if (t != tint.end() && ctx.scanMode) {
                const std::string np = newName(t->second, ".dds");
                if (!files.Find(np, nullptr)) sink.Emit(OutsideKind::FaceGen, np, t->second.path, t->second.source.Label(), nullptr);
            } else if (t != tint.end()) {
                std::vector<uint8_t> bytes;
                std::string why;
                DataSource src;
                if (!files.Read(t->second.path, &bytes, &src, &why)) out->errors.push_back("FaceTint " + t->second.path + ": " + why);
                else sink.Emit(OutsideKind::FaceGen, newName(t->second, ".dds"), t->second.path, src.Label(), &bytes);
            }
        }
    }

    // -- voice
    if (!movedInfo.empty()) {
        for (const auto& lf : files.List(voiceDir, true)) {
            const std::string neu = RenamedVoiceFile(FileOf(lf.path), movedInfo);
            if (neu.empty()) continue;
            const std::string np = DirOf(lf.path) + neu;
            if (ctx.scanMode && files.Find(np, nullptr)) continue;  // the original mod keeps supplying the old-named file, unused: the new-named twin is there
            if (ctx.dryRun) {
                sink.Emit(OutsideKind::Voice, np, lf.path, lf.source.Label(), nullptr);
                continue;
            }
            std::vector<uint8_t> bytes;
            std::string why;
            DataSource src;
            if (!files.Read(lf.path, &bytes, &src, &why)) {
                out->errors.push_back("voice " + lf.path + ": " + why);
                continue;
            }
            sink.Emit(OutsideKind::Voice, np, lf.path, src.Label(), &bytes);
        }
    }

    // -- SEQ
    RunSeq(ctx, files, out);
    return true;
}


std::filesystem::path LongPathOf(const std::filesystem::path& p) { return eslfiles::LongPath(p); }

}  // namespace skqe::edit
