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

// The folders at the top of Data that mods ship (a component of one of these names starts the Data path when no
// "Data" folder comes first).
const char* const kTopFolders[] = {
    "meshes",  "textures",  "scripts",   "sound",          "music",         "interface",  "strings",
    "seq",     "skse",      "shadersfx", "lodsettings",    "grass",         "calientetools", "dialogueviews",
    "video",   "source",    "lightplacer", "nemesis_engine", "pandora_engine", "dyndolod", "mcm",
    "netscriptframework", "seasons", "skyproc patchers"};

// Files that sit at the Data root itself: plugins, archives, and the INIs of SKSE distributors (_DISTR, _KID, _SWAP,
// _FLM, ...) and of the game.
const char* const kRootExts[] = {"esp", "esm", "esl", "bsa", "ba2", "ini"};

bool IsTopFolder(const std::string& lower) {
    for (const char* t : kTopFolders)
        if (lower == t) return true;
    return false;
}

uint32_t Le32(const uint8_t* d) { return d[0] | d[1] << 8 | d[2] << 16 | static_cast<uint32_t>(d[3]) << 24; }

}  // namespace

std::string CorpusAssetExtractorVersion(int version) {
    const std::string bam = SKQE_BAM_COMMIT, bsa = SKQE_BSA_READER_COMMIT;
    return "assets " + std::to_string(version > 0 ? version : kAssetDecoderVersion) + "; readers " + bam.substr(0, 12) + ", " +
           bsa.substr(0, 12);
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
    for (const auto& d : dirs) {
        const std::string l = LowerAscii(d);
        if (l == "fomod" || l == "__macosx") return false;
    }
    auto join = [](const std::vector<std::string>& parts, size_t from, size_t to, char sep) {
        std::string s;
        for (size_t i = from; i < to; ++i) s += (i > from ? std::string(1, sep) : std::string()) + parts[i];
        return s;
    };
    // The first folder that is either "Data" (dropped) or a top-level Data folder (kept): the installer folders are
    // the ones before it.
    for (size_t i = 0; i < dirs.size(); ++i) {
        const std::string l = LowerAscii(dirs[i]);
        if (l != "data" && !IsTopFolder(l)) continue;
        *option = join(dirs, 0, i, '/');
        std::vector<std::string> rest(dirs.begin() + static_cast<std::ptrdiff_t>(i + (l == "data" ? 1 : 0)), dirs.end());
        rest.push_back(fileName);
        *dataPath = join(rest, 0, rest.size(), '\\');
        return true;
    }
    const std::string ext = ExtOf(fileName);
    for (const char* e : kRootExts) {
        if (ext == e) {
            *option = join(dirs, 0, dirs.size(), '/');
            *dataPath = fileName;
            return true;
        }
    }
    return false;
}

std::string CorpusContentKind(const uint8_t* d, size_t n, const std::string& fileName) {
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
    const std::string ext = ExtOf(fileName);
    for (const char* k : {"dds", "nif", "hkx", "bsa", "ba2", "fuz", "wav", "xwm", "lip", "pex", "psc", "tri", "tga"})
        if (ext == k) return ext;
    if (ext == "strings" || ext == "dlstrings" || ext == "ilstrings") return "strings";
    if (ext == "esp" || ext == "esm" || ext == "esl") return "plugin";
    return "other";
}

}  // namespace skqe
