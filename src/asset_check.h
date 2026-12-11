// skqe-w check-assets: asset files that Skyrim Special Edition cannot use, or may not, on four tiers (check_tiers.h).
// Meshes (.nif), Havok files (.hkx) and textures (.dds), loose or inside BSA archives. The facts come from
// beth-asset-metadata (headers; no asset body is decoded). Everything is read only.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "check_tiers.h"

namespace skqe {
namespace assets {

// One check. Every check, with its tier and why, is in one table (asset_check.cpp: kRules).
struct AssetRule {
    const char* id;    // stable: AS-<TYPE>-<n>
    int tier;          // 1-4
    const char* type;  // "nif", "hkx", "dds"
    const char* what;  // what is wrong, in a few words
    const char* why;   // why it has this tier, one line
};
const std::vector<AssetRule>& AssetRules();

struct AssetProblem {
    const AssetRule* rule = nullptr;
    std::string detail;
};

// The extensions that are checked: "nif", "hkx", "dds" (lower case).
bool IsCheckedAsset(const std::string& ext);
// How many bytes of a file the checks of this extension need (the whole file for nif and hkx, the header for dds).
size_t AssetBytesNeeded(const std::string& ext);

// The checks of one file. `d`/`n` are its first bytes, `fileSize` its size: n must be min(fileSize,
// AssetBytesNeeded(ext)) or more. `path` is the file's path (a 24-bit texture is expected in a tint mask folder).
std::vector<AssetProblem> CheckAsset(const std::string& ext, const uint8_t* d, size_t n, uint64_t fileSize, const std::string& path = {});

struct AssetCheckOptions {
    // Folders (loose files and every .bsa under them), asset files, .bsa archives, plugins (their archives and their
    // FaceGen folders).
    std::vector<std::wstring> inputs;
    std::wstring data;  // where a plugin named without a folder is looked for
    checks::TierSet tiers = checks::kDefaultTiers;
    int threads = 0;  // 0 = one per logical core; at most 16
};

struct AssetFinding {
    const AssetRule* rule = nullptr;
    std::string file;   // the loose file, or the archive
    std::string entry;  // the path inside the archive; empty for a loose file
    std::string detail;
};

struct AssetCheckReport {
    std::vector<AssetFinding> findings;  // of the tiers asked for: highest tier first, then check, file, entry
    std::vector<uint64_t> counts;        // per rule of AssetRules(), every tier (the hidden ones too)
    uint64_t nif = 0, hkx = 0, dds = 0;  // files checked
    uint64_t looseFiles = 0, archives = 0;
    std::vector<std::string> errors;     // something that could not be read (an archive, a folder, a file)
    std::vector<std::string> notes;      // e.g. a plugin with no assets of its own
};

// False with *error for an input that is not there or is not of a kind that can be checked (nothing is read then).
bool CheckAssets(const AssetCheckOptions& opt, AssetCheckReport* out, std::string* error);

}  // namespace assets
}  // namespace skqe
