// ESLification, the files outside the plugins. Included at the end of eslify.cpp (see eslify_files.h).

#include <regex>
#include <sstream>
#include <set>

#include "edit/eslify_files.h"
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

bool ReadAll(const fs::path& p, std::vector<uint8_t>* out, std::string* error) {
    out->clear();
    std::ifstream in(p, std::ios::binary);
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
    fs::create_directories(p.parent_path(), ec);
    std::ofstream o(p, std::ios::binary | std::ios::trunc);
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

bool Inside(const fs::path& inner, const fs::path& outer) {
    std::error_code ec;
    fs::path a = fs::weakly_canonical(inner, ec), b = fs::weakly_canonical(outer, ec);
    std::string x = ToLower(NarrowOf(a.wstring())), y = ToLower(NarrowOf(b.wstring()));
    while (!y.empty() && (y.back() == '\\' || y.back() == '/')) y.pop_back();
    if (y.empty()) return false;
    return x == y || (StartsWith(x, y) && (x[y.size()] == '\\' || x[y.size()] == '/'));
}

// Every regular file below dir (or directly in it), as the path below `base` with the caller's `spell` in front.
void ListDisk(const std::wstring& root, const std::string& prefix, bool recursive, std::map<std::string, ListedFile>* out,
              DataSource::Kind kind) {
    if (root.empty()) return;
    std::error_code ec;
    fs::path dir = fs::path(root) / WideOf(prefix);
    if (!fs::is_directory(dir, ec)) return;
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

const char* OutsideKindName(OutsideKind k) {
    switch (k) {
        case OutsideKind::Script: return "script";
        case OutsideKind::Config: return "config";
        case OutsideKind::FaceGen: return "facegen";
        case OutsideKind::Voice: return "voice";
        case OutsideKind::Seq: return "seq";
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

bool DataFiles::Open(const DataFilesOptions& opt, std::string* error) {
    using namespace eslfiles;
    opt_ = opt;
    entries_.clear();
    warnings_.clear();
    impl_.reset(new Impl);
    archivesLoaded_ = archivesOpened_ = 0;
    std::error_code ec;
    if (!fs::is_directory(opt.dataDir, ec)) {
        if (error) *error = "the Data folder " + NarrowOf(opt.dataDir) + " does not exist";
        return false;
    }
    std::wstring lo = opt.loadOrder, tmpLo;
    if (opt.allPlugins && !lo.empty()) {
        std::vector<uint8_t> raw;
        if (ReadAll(fs::path(lo), &raw, nullptr)) {
            std::string text(raw.begin(), raw.end()), starred, line;
            std::stringstream ss(text);
            while (std::getline(ss, line)) {
                while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
                if (line.empty() || line[0] == '#') continue;
                starred += (line[0] == '*' ? line : "*" + line) + "\n";
            }
            tmpLo = (fs::temp_directory_path(ec) / (L"skqe_lo_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount64()) + L".txt")).wstring();
            if (WriteAll(fs::path(tmpLo), reinterpret_cast<const uint8_t*>(starred.data()), starred.size(), nullptr)) lo = tmpLo;
            else tmpLo.clear();
        }
    }
    std::vector<std::wstring> unloaded;
    std::vector<std::wstring> order = nif::GameArchiveOrder(opt.dataDir, lo, &unloaded);
    if (!tmpLo.empty()) fs::remove(fs::path(tmpLo), ec);
    const size_t loaded = order.size() >= unloaded.size() ? order.size() - unloaded.size() : 0;
    archivesLoaded_ = loaded;
    std::vector<std::string> prefixes;
    for (const auto& p : opt.archivePrefixes) {
        std::string n = NormPrefix(p);
        if (!n.empty()) prefixes.push_back(n);
    }
    if (prefixes.empty() && !opt.archiveRootFiles) return true;
    for (size_t i = 0; i < loaded; ++i) {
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
        for (uint32_t j = 0; j < count; ++j) {
            std::string p;
            if (!a->Path(j, &p)) continue;
            std::string lp = ToLower(Backslashes(p));
            bool match = opt.archiveRootFiles && lp.find('\\') == std::string::npos;
            for (size_t k = 0; !match && k < prefixes.size(); ++k) match = StartsWith(lp, prefixes[k]);
            if (!match) continue;
            Entry en;
            en.path = Backslashes(p);
            en.archive = idx;
            en.entry = j;
            hits.push_back({lp, en});
        }
        if (hits.empty()) continue;
        impl_->archives.push_back(std::move(a));
        impl_->names.push_back(order[i]);
        impl_->paths.push_back(full);
        for (auto& h : hits) entries_[h.first] = h.second;
    }
    return true;
}

bool DataFiles::Find(const std::string& rel, DataSource* source) const {
    using namespace eslfiles;
    const std::string n = NormalizeDataPath(rel);
    if (n.empty()) return false;
    std::error_code ec;
    for (int pass = 0; pass < 2; ++pass) {
        const std::wstring& root = pass == 0 ? opt_.outDir : opt_.dataDir;
        if (root.empty()) continue;
        fs::path p = fs::path(root) / WideOf(n);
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

bool DataFiles::Read(const std::string& rel, std::vector<uint8_t>* bytes, DataSource* source, std::string* error) const {
    using namespace eslfiles;
    bytes->clear();
    DataSource s;
    if (!Find(rel, &s)) {
        if (error) *error = rel + " is in no source";
        return false;
    }
    if (source) *source = s;
    if (s.kind == DataSource::Archive) {
        auto it = entries_.find(NormalizeDataPath(rel));
        std::string e;
        if (!impl_->archives[it->second.archive]->Read(it->second.entry, bytes, &e)) {
            if (error) *error = rel + " in " + NarrowOf(s.archive) + " cannot be read: " + e;
            return false;
        }
        return true;
    }
    return ReadAll(fs::path(s.path), bytes, error);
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

bool PluginChar(char c) { return !(c == '"' || c == '\'' || c == '\r' || c == '\n' || c == '|' || c == '=' || c == ',' || c == ';' || c == '~' || c == ':' || c == '<' || c == '>' || c == '*' || c == '?' || c == '/' || c == '\\'); }

// One pair found in a file.
struct Pair {
    size_t start = 0, end = 0;      // the whole entry
    size_t idS = 0, idE = 0;        // the number's text
    size_t plS = 0, plE = 0;        // the plugin name's text (untrimmed)
    bool hexOnly = false;           // {hex}, (?P<hfid>): always hexadecimal
    uint64_t value = 0;
    bool decimal = false;
};

struct Matcher {
    const std::vector<Tok>& t;
    const std::string& s;
    bool ci;
    Pair pr;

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
                            pr.plS = plS;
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
            Matcher m{toks, bytes, format.caseInsensitive, Pair()};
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

}  // namespace eslfiles

bool RewriteFaceGeom(const std::vector<uint8_t>& mesh, const std::string& plugin, uint32_t oldId, uint32_t newId, std::vector<uint8_t>* out,
                     size_t* tints, std::string* error) {
    using namespace eslfiles;
    if (tints) *tints = 0;
    std::vector<std::string> strings;
    if (!NifAllStrings(mesh, &strings, error)) return false;
    const std::string oldTail = TintTail(plugin, oldId), newTail = TintTail(plugin, newId);
    std::vector<std::pair<std::string, std::string>> map;
    std::set<std::string> seen;
    for (const auto& s : strings) {
        if (!NamesTint(s, oldTail) || !seen.insert(ToLower(s)).second) continue;
        std::string neu = s;
        const size_t at = s.size() - 4 - 8;
        neu.replace(at, 8, Id8(newId, HasLowerHex(s.substr(at, 8))));
        map.push_back({s, neu});
    }
    if (map.empty()) {
        *out = mesh;
        return true;
    }
    std::vector<uint8_t> result;
    nif::Error e = nif::NifReplaceStrings(mesh.data(), mesh.size(), map, &result, nullptr);
    if (!e.ok()) {
        if (error) *error = "the tint path cannot be rewritten: " + e.Describe();
        return false;
    }
    // read back: it parses, names the new tint, names no old one
    std::vector<std::string> back;
    std::string why;
    if (!NifAllStrings(result, &back, &why)) {
        if (error) *error = "the rewritten mesh does not read back: " + why;
        return false;
    }
    bool gotNew = false;
    for (const auto& s : back) {
        if (NamesTint(s, oldTail)) {
            if (error) *error = "the rewritten mesh still names the old tint " + s;
            return false;
        }
        if (NamesTint(s, newTail)) gotNew = true;
    }
    if (!gotNew) {
        if (error) *error = "the rewritten mesh does not name the new tint";
        return false;
    }
    *out = std::move(result);
    if (tints) *tints = map.size();
    return true;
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

// Runs a program with its output (both streams) in a file; the exit code. False with *error when it cannot start.
bool RunToFile(const std::wstring& exe, const std::vector<std::wstring>& args, const std::wstring& outFile, int* code, std::string* error) {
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
    BOOL ok = CreateProcessW(exe.c_str(), buf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    if (!ok) {
        const DWORD le = GetLastError();
        CloseHandle(h);
        if (error) *error = "cannot start " + NarrowOf(exe) + " (error " + std::to_string(le) + ")";
        return false;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD ec = 0;
    GetExitCodeProcess(pi.hProcess, &ec);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    CloseHandle(h);
    *code = static_cast<int>(ec);
    return true;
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
    fs::create_directories(scripts, ec);
    if (ec) {
        out->errors.push_back("cannot make the scratch folder " + NarrowOf(scratch.wstring()));
        return false;
    }
    struct Cleanup {
        fs::path a, b;
        ~Cleanup() {
            std::error_code e;
            fs::remove_all(a, e);
            fs::remove(b, e);
        }
    } cleanup{scratch, parent / (stem + L".stdout.txt")};
    // the overlay's scripts are the starting point
    std::map<std::string, std::string> before;  // lower name -> sha256
    if (!opt.overlayDir.empty()) {
        fs::path ov = fs::path(opt.overlayDir) / L"Scripts";
        if (fs::is_directory(ov, ec)) {
            for (fs::recursive_directory_iterator it(ov, ec), end; !ec && it != end; it.increment(ec)) {
                std::error_code e2;
                if (!it->is_regular_file(e2)) continue;
                std::wstring w = it->path().wstring();
                std::wstring rel = w.substr(ov.wstring().size());
                while (!rel.empty() && (rel[0] == L'\\' || rel[0] == L'/')) rel.erase(0, 1);
                fs::path dst = scripts / rel;
                fs::create_directories(dst.parent_path(), e2);
                fs::copy_file(it->path(), dst, fs::copy_options::overwrite_existing, e2);
                std::vector<uint8_t> b;
                if (!e2 && ReadAll(dst, &b, nullptr)) before[ToLower(Backslashes(NarrowOf(rel)))] = Sha256Of(b);
            }
        }
    }
    const std::wstring logPath = opt.logPath.empty() ? (scratch.wstring() + L".log") : opt.logPath;
    if (!opt.logPath.empty()) fs::create_directories(fs::path(opt.logPath).parent_path(), ec);
    const std::wstring stdoutFile = (parent / (stem + L".stdout.txt")).wstring();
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
    if (!RunToFile(opt.pexExe, args, stdoutFile, &code, &why)) {
        out->errors.push_back(why);
        return false;
    }
    out->ran = true;
    out->exitCode = code;
    out->findings.ran = true;
    out->findings.pexExitCode = code;
    std::vector<uint8_t> raw;
    std::string logText, outText;
    if (ReadAll(fs::path(logPath), &raw, nullptr)) logText.assign(raw.begin(), raw.end());
    if (ReadAll(fs::path(stdoutFile), &raw, nullptr)) outText.assign(raw.begin(), raw.end());
    if (!opt.logPath.empty() && !fs::exists(fs::path(opt.logPath), ec)) {
    }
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
    for (fs::recursive_directory_iterator it(scripts, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (!it->is_regular_file(e2)) continue;
        std::wstring w = it->path().wstring();
        std::wstring rel = w.substr(scripts.wstring().size());
        while (!rel.empty() && (rel[0] == L'\\' || rel[0] == L'/')) rel.erase(0, 1);
        const std::string name = Backslashes(NarrowOf(rel)), lower = ToLower(name);
        std::vector<uint8_t> b;
        if (!ReadAll(it->path(), &b, nullptr)) {
            out->errors.push_back("cannot read the patched script " + name);
            continue;
        }
        auto bf = before.find(lower);
        if (bf != before.end() && bf->second == Sha256Of(b)) continue;  // not changed
        PexFile f;
        f.path = ScriptPath(name);
        f.isNew = bf == before.end();
        f.source = label(lower);
        f.bytes = std::move(b);
        out->files.push_back(std::move(f));
    }
    std::sort(out->files.begin(), out->files.end(), [](const PexFile& a, const PexFile& b) { return ToLower(a.path) < ToLower(b.path); });
    return out->errors.empty();
}

// ---- SEQ --------------------------------------------------------------------------------------------------------------

std::string OutsideSeq(const DataFiles& files, const std::string& plugin, std::string* path) {
    // Not regenerated yet. To wire a generator in later: take the start-game quest FormIDs of the renumbered target plugin
    // and write them as the seq file into <staging>\seq\<plugin base>.seq (SeqEntriesOf on the renumbered document, then
    // WriteSeqFile), record it as an OutsideKind::Seq file, and drop the note and the pending entry. This is the one place
    // that knows a seq file is involved.
    const size_t dot = plugin.find_last_of('.');
    const std::string rel = "seq\\" + (dot == std::string::npos ? plugin : plugin.substr(0, dot)) + ".seq";
    DataSource s;
    if (!files.Find(rel, &s)) return std::string();
    if (path) {
        *path = rel;
        for (const auto& lf : files.List("seq\\", false))
            if (eslfiles::ToLower(lf.path) == eslfiles::ToLower(rel)) *path = lf.path;
    }
    return "SEQ: not regenerated (pending the SEQ generator)";
}

// ---- The pass ---------------------------------------------------------------------------------------------------------

namespace eslfiles {

struct Sink {
    const OutsideContext& ctx;
    OutsideResult* res;

    // Stages (or, in a dry run, lists) one file. `bytes` may be null when the bytes are not produced (dry run, voice).
    void Emit(OutsideKind kind, const std::string& path, const std::string& oldPath, const std::string& source, const std::vector<uint8_t>* bytes) {
        OutsideFile f;
        f.path = path;
        f.kind = kind;
        f.source = source;
        f.oldPath = oldPath;
        if (bytes) {
            f.size = bytes->size();
            f.sha256 = Sha256Of(*bytes);
            if (!ctx.dryRun) {
                std::string why;
                if (!WriteAll(fs::path(ctx.stagingDir) / WideOf(path), bytes->data(), bytes->size(), &why)) {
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
    if (!fs::is_directory(ctx.dataDir, ec)) return fail("the Data folder " + NarrowOf(ctx.dataDir) + " does not exist");
    if (!ctx.dryRun) {
        if (ctx.stagingDir.empty()) return fail("no staging folder given");
        if (Inside(fs::path(ctx.stagingDir), fs::path(ctx.dataDir))) return fail("the staging folder is inside the Data folder; Data is never written");
    }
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
    for (const auto& r : map.rows)
        if (r.placed && r.newId != r.oldId) anyMoved = true;
    std::wstring pex;
    if (!ctx.noScripts && anyMoved) {
        pex = FindPexExe(ctx.pexExe, ctx.exeDir);
        if (pex.empty()) return fail("pex.exe not found (give --pex, put it next to skqeedit.exe or on PATH), or run with --no-scripts");
        std::error_code e2;
        if (ctx.catalogMapPath.empty() || !fs::is_regular_file(ctx.catalogMapPath, e2)) return fail("the catalog map for pex is missing: " + NarrowOf(ctx.catalogMapPath));
    }
    ConfigFormats formats;
    {
        std::string why;
        if (!LoadConfigFormats(ctx.exeDir, &formats, &why)) return fail("config formats: " + why);
        out->notes.push_back("config formats: " + formats.origin);
    }
    // the archives' index: only what the pass looks for
    DataFilesOptions dfo;
    dfo.dataDir = ctx.dataDir;
    dfo.outDir = ctx.outDir;
    dfo.loadOrder = ctx.loadOrder;
    dfo.allPlugins = ctx.allPlugins;
    dfo.archivePrefixes = {"seq\\"};
    const std::string geomDir = "meshes\\actors\\character\\facegendata\\facegeom\\" + plugin + "\\";
    const std::string tintDir = "textures\\actors\\character\\facegendata\\facetint\\" + plugin + "\\";
    const std::string voiceDir = "sound\\voice\\" + plugin + "\\";
    dfo.archivePrefixes.push_back(geomDir);
    dfo.archivePrefixes.push_back(tintDir);
    dfo.archivePrefixes.push_back(voiceDir);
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
            if (c.folder.empty()) dfo.archiveRootFiles = true;
            else dfo.archivePrefixes.push_back(c.folder);
        }
    DataFiles files;
    {
        std::string why;
        if (!files.Open(dfo, &why)) return fail(why);
        for (const auto& w : files.Warnings()) out->warnings.push_back(w);
    }
    Sink sink{ctx, out};

    // -- scripts
    if (!ctx.noScripts && anyMoved) {
        PexOptions po;
        po.pexExe = pex;
        po.dataDir = ctx.dataDir;
        po.loadOrder = ctx.loadOrder;
        po.allPlugins = ctx.allPlugins;
        po.dryRun = ctx.dryRun;
        po.mapPath = ctx.catalogMapPath;
        po.overlayDir = ctx.outDir;
        if (!ctx.projectDir.empty()) po.logPath = (fs::path(ctx.projectDir) / L"pex_out.log").wstring();
        PexResult pr;
        RunPexPatch(po, &pr);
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
        std::set<std::string> seen;
        std::vector<std::string> lines;
        size_t filesRead = 0, changedFiles = 0;
        for (const auto& c : cands) {
            for (const auto& lf : files.List(c.folder, c.recursive)) {
                const std::string low = ToLower(lf.path);
                if (!seen.insert(low).second) continue;
                if (FormatFor(formats, lf.path) != c.f && !PathMatches(*c.f, lf.path)) continue;
                const ConfigFormat* fmt = FormatFor(formats, lf.path);
                if (!fmt) continue;
                std::vector<uint8_t> bytes;
                std::string why;
                DataSource src;
                if (!files.Read(lf.path, &bytes, &src, &why)) {
                    out->errors.push_back("config " + lf.path + ": " + why);
                    continue;
                }
                std::string text(bytes.begin(), bytes.end());
                if (ToLower(text).find(ToLower(plugin)) == std::string::npos) continue;
                ++filesRead;
                ConfigRemap r = RemapConfig(*fmt, text, plugin, map);
                lines.push_back("FILE|" + lf.path + "|" + fmt->name + "|" + src.Label() + "|" + std::to_string(r.pairs) + " pairs");
                for (const auto& f : r.findings) {
                    lines.push_back(f.tag + "|" + lf.path + "|" + std::to_string(f.line) + "|" + f.text);
                    if (f.tag == "WARN") out->warnings.push_back("config " + lf.path + ":" + std::to_string(f.line) + ": " + f.text);
                    if (f.tag == "GAP") out->warnings.push_back("config " + lf.path + ":" + std::to_string(f.line) + ": " + f.text);
                }
                if (r.changed) {
                    ++changedFiles;
                    std::vector<uint8_t> nb(r.bytes.begin(), r.bytes.end());
                    sink.Emit(OutsideKind::Config, lf.path, std::string(), src.Label(), &nb);
                }
            }
        }
        lines.push_back("SUM|" + std::to_string(filesRead) + " config files name " + plugin + ", " + std::to_string(changedFiles) + " changed");
        out->configLines = lines;
        if (!ctx.projectDir.empty()) {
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
            if (g != geom.end()) {
                std::vector<uint8_t> bytes, rewritten;
                std::string why;
                DataSource src;
                if (!files.Read(g->second.path, &bytes, &src, &why)) {
                    out->errors.push_back("FaceGeom " + g->second.path + ": " + why);
                } else {
                    size_t n = 0;
                    if (!RewriteFaceGeom(bytes, plugin, oldId, newId, &rewritten, &n, &why)) {
                        out->errors.push_back("FaceGeom " + g->second.path + ": " + why);
                    } else {
                        if (n == 0) out->notes.push_back("FaceGeom " + g->second.path + " names no tint of " + Id8(oldId, false) + "; renamed as it is");
                        sink.Emit(OutsideKind::FaceGen, newName(g->second, ".nif"), g->second.path, src.Label(), &rewritten);
                    }
                }
            }
            auto t = tint.find(Id8(oldId, true) + ".dds");
            if (t != tint.end()) {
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
    {
        std::string seqPath;
        const std::string note = OutsideSeq(files, plugin, &seqPath);
        if (!note.empty()) {
            out->notes.push_back(note + ": " + seqPath);
            out->pending.push_back(seqPath);
        }
    }
    return true;
}

}  // namespace skqe::edit
