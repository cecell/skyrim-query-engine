// skqe corpus add-files' rules that need no database: the Data path of a file in a mod archive, the content kind of
// some bytes, the extractor version (src/corpus_assets_pg.h). Built with or without PostgreSQL support (the tests check
// them either way).
#include "corpus_assets_pg.h"

#include <cstring>
#include <vector>

#include <asset/metadata.hpp>

#ifndef SKQE_BAM_COMMIT
#define SKQE_BAM_COMMIT "unknown"
#endif
#ifndef SKQE_BSA_READER_COMMIT
#define SKQE_BSA_READER_COMMIT "unknown"
#endif

namespace skqe {

namespace {

std::string LowerAscii(std::string s) {
    for (auto& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

std::string ExtOf(const std::string& name) {
    const size_t dot = name.find_last_of('.');
    return dot == std::string::npos || dot == 0 ? std::string() : LowerAscii(name.substr(dot + 1));
}

// The folders at the top of Data that mods ship: a folder that directly holds one of these is a data root.
const char* const kGameFolders[] = {
    "meshes", "textures", "sound", "music", "scripts", "interface", "strings", "seq", "skse", "shadersfx",
    "lodsettings", "grass", "video", "materials", "calientetools", "nemesis_engine", "pandora_engine", "source",
    "dialogueviews", "lightplacer", "dyndolod", "mcm", "netscriptframework", "seasons", "skyproc patchers"};
// The core folders: one of these directly under a game folder of another name (or of the same name) means that game
// folder was an installer folder (Sound/sound, DynDOLOD/meshes), except for the pairs in kNested.
const char* const kCoreFolders[] = {"meshes", "textures", "sound", "music", "scripts", "interface", "strings", "video", "seq", "skse"};
const char* const kNested[][2] = {{"scripts", "source"}, {"source", "scripts"}, {"textures", "interface"}, {"meshes", "interface"}};

// Files that sit at a data root themselves: plugins and archives; INIs only with a distributor's suffix (an INI at an
// archive's root is otherwise ENB, ReShade or a tool's).
const char* const kRootExts[] = {"esp", "esm", "esl", "bsa", "ba2"};
const char* const kIniSuffixes[] = {"_distr", "_kid", "_swap", "_flm", "_srd", "_desc", "_ipm", "_lid", "_seed", "_ostim"};

template <size_t N>
bool In(const std::string& lower, const char* const (&list)[N]) {
    for (const char* t : list)
        if (lower == t) return true;
    return false;
}

bool AtDataRoot(const std::string& fileName) {
    const std::string ext = ExtOf(fileName);
    if (In(ext, kRootExts)) return true;
    if (ext != "ini") return false;
    const std::string stem = LowerAscii(fileName.substr(0, fileName.size() - 4));
    for (const char* sfx : kIniSuffixes) {
        const size_t n = strlen(sfx);
        if (stem.size() > n && stem.compare(stem.size() - n, n, sfx) == 0) return true;
    }
    return false;
}

uint32_t Le32(const uint8_t* d) { return d[0] | d[1] << 8 | d[2] << 16 | static_cast<uint32_t>(d[3]) << 24; }

}  // namespace

std::string CorpusAssetExtractorVersion(int version) {
    return "assets " + std::to_string(version > 0 ? version : kAssetDecoderVersion);
}

std::string CorpusAssetReadersNote() {
    const std::string bam = SKQE_BAM_COMMIT, bsa = SKQE_BSA_READER_COMMIT;
    return "readers " + bam.substr(0, 12) + ", " + bsa.substr(0, 12);
}

int CorpusAssetVersionNumber(const std::string& version) {
    if (version.rfind("assets ", 0) != 0) return 0;
    int n = 0;
    for (size_t i = 7; i < version.size() && version[i] >= '0' && version[i] <= '9' && n < 100000; ++i) n = n * 10 + (version[i] - '0');
    return n;
}

const std::vector<CorpusAssetExtractor>& CorpusAssetExtractors() {
    static const std::vector<CorpusAssetExtractor> kAll = {
        {"asset-dds", {"dds"}, "{dds}", "{asset_dds}", 1},
        {"asset-nif", {"nif"}, "{nif}", "{asset_nif,asset_nif_texture,nif_ref,path}", 2},
        {"asset-hkx", {"hkx"}, "{hkx}", "{asset_hkx,asset_hkx_name,hkx_ref}", 2},
        {"asset-audio", {"fuz", "wav", "xwm"}, "{fuz,wav,xwm}", "{asset_audio}", 1},
        {"asset-lip", {"lip"}, "{lip}", "{asset_lip}", 1},
        {"asset-tri", {"tri"}, "{tri}", "{asset_tri,asset_tri_morph}", 1},
        {"asset-tga", {"tga"}, "{tga}", "{asset_tga}", 1},
        {"asset-pex", {"pex"}, "{pex}", "{asset_pex,pex_form_ref,pex_lookup}", 2},
        {"bsa-list", {"bsa", "ba2"}, "{bsa,ba2}", "{bsa,bsa_file,content,path}", 1},
    };
    return kAll;
}

bool CorpusDataPath(const std::string& relPath, const std::string& fileName, std::string* dataPath, std::string* option) {
    dataPath->clear();
    option->clear();
    std::vector<std::string> dirs;
    std::string cur;
    for (char c : relPath) {
        if (c == '/' || c == '\\') {
            if (!cur.empty()) dirs.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) dirs.push_back(cur);
    if (fileName.empty()) return false;
    std::vector<std::string> low;
    for (const auto& d : dirs) {
        low.push_back(LowerAscii(d));
        if (low.back() == "fomod" || low.back() == "__macosx") return false;
    }
    // The root: the folders [0, r). dirs[r] is the first game folder whose next folder does not say it was an installer
    // folder; or, for a root-level file, the file's own folder.
    size_t root = std::string::npos;
    for (size_t i = 0; i < dirs.size() && root == std::string::npos; ++i) {
        if (!In(low[i], kGameFolders)) continue;
        if (i + 1 < dirs.size()) {
            const std::string& next = low[i + 1];
            bool nested = false;
            for (const auto& pr : kNested) nested = nested || (low[i] == pr[0] && next == pr[1]);
            if (!nested && (next == low[i] || next == "data" || In(next, kCoreFolders))) continue;
        }
        root = i;
    }
    if (root == std::string::npos) {
        if (!AtDataRoot(fileName)) return false;
        root = dirs.size();
    }
    size_t optEnd = root;
    if (optEnd > 0 && low[optEnd - 1] == "data") --optEnd;
    auto join = [](const std::vector<std::string>& parts, size_t from, size_t to, char sep) {
        std::string s;
        for (size_t i = from; i < to; ++i) s += (i > from ? std::string(1, sep) : std::string()) + parts[i];
        return s;
    };
    *option = join(dirs, 0, optEnd, '/');
    std::vector<std::string> rest(dirs.begin() + static_cast<std::ptrdiff_t>(root), dirs.end());
    rest.push_back(fileName);
    *dataPath = join(rest, 0, rest.size(), '\\');
    return true;
}

std::string CorpusKindOfName(const std::string& fileName) {
    const std::string ext = ExtOf(fileName);
    for (const char* k : {"dds", "nif", "hkx", "bsa", "ba2", "fuz", "wav", "xwm", "lip", "pex", "psc", "tri", "tga"})
        if (ext == k) return ext;
    if (ext == "strings" || ext == "dlstrings" || ext == "ilstrings") return "strings";
    if (ext == "esp" || ext == "esm" || ext == "esl") return "plugin";
    return "other";
}

std::string CorpusContentKind(const uint8_t* d, size_t n, const std::string& fileName) {
    if (n == 0) return "empty";  // one content for every empty file: no name may decide its kind
    if (n >= 4) {
        if (memcmp(d, "DDS ", 4) == 0) return "dds";
        if (memcmp(d, "BSA\0", 4) == 0) return "bsa";
        if (memcmp(d, "BTDX", 4) == 0) return "ba2";
        if (d[0] == 0xFA && d[1] == 0x57 && d[2] == 0xC0 && d[3] == 0xDE) return "pex";
        if (memcmp(d, "PIRT", 4) == 0 || (n >= 5 && memcmp(d, "FRTRI", 5) == 0)) return "tri";
        if (memcmp(d, "TES4", 4) == 0) return "plugin";
    }
    if (n >= 8 && Le32(d) == 0x57E0E057 && Le32(d + 4) == 0x10C0C010) return "hkx";
    switch (asset::detect(d, n)) {
        case asset::Kind::Nif: return "nif";
        case asset::Kind::Fuz: return "fuz";
        case asset::Kind::Wav: return "wav";
        case asset::Kind::Xwm: return "xwm";
        case asset::Kind::Dds: return "dds";
        default: break;
    }
    return CorpusKindOfName(fileName);
}

}  // namespace skqe
