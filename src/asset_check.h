// skqe-w check-assets: asset files that Skyrim Special Edition cannot use, or may not, on four tiers (check_tiers.h).
// Meshes (.nif), Havok files (.hkx) and textures (.dds), loose or inside BSA archives. The facts come from
// beth-asset-metadata (headers; no asset body is decoded). Compiled scripts (.pex) are read with the Papyrus reader
// (skqe-papyrus-tools) for their Game.GetForm / Game.GetFormEx calls (AS-PEX-*). Everything is read only.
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
    const char* type;  // "nif", "hkx", "dds", "pex"
    const char* what;  // what is wrong, in a few words
    const char* why;   // why it has this tier, one line
};
const std::vector<AssetRule>& AssetRules();

struct AssetProblem {
    const AssetRule* rule = nullptr;
    std::string detail;
};

// The extensions that are checked: "nif", "hkx", "dds", "pex" (lower case).
bool IsCheckedAsset(const std::string& ext);
// How many bytes of a file the checks of this extension need (the whole file for nif, hkx and pex, the header for dds).
size_t AssetBytesNeeded(const std::string& ext);

// One Game.GetForm / Game.GetFormEx call site of a compiled script (what the Papyrus reader and build-assets' pex_form_refs hold).
struct ScriptFormCall {
    std::string callee;    // "Game.GetForm" (any spelling)
    std::string object, state, function;  // where the call is; function is "Prop.get" for an accessor
    uint32_t ip = 0;       // the instruction of the call
    std::string kind;      // literal | propagated | property_default | dynamic (a '-' for '_' is accepted)
    uint32_t rawId = 0;    // the integer the script holds; valid unless kind is dynamic
    std::string variable;  // the variable that holds the number (propagated, property_default); empty for a literal
};
// Game.GetForm takes a signed int: a FormID above this (as unsigned) cannot be passed to it and the call returns None.
// Game.GetFormEx is not affected.
constexpr uint32_t kGetFormMax = 0x7FFFFFFFu;  // a signed int: the last FormID Game.GetForm can take
// The AS-PEX-* problem of one call site: AS-PEX-001 (a literal with load-order byte 05-FD or FE, or FF), AS-PEX-002 (a computed
// FormID), AS-PEX-003 (a literal with byte 00-04), AS-PEX-004 (a Game.GetForm literal above kGetFormMax, i.e. 0x80000000 or more, in place of 001). False when the call is not Game.GetForm / Game.GetFormEx.
bool CheckScriptCall(const ScriptFormCall& call, AssetProblem* out);
// The AS-PEX-* problems of a compiled script (its whole bytes). A script the Papyrus reader refuses gives none and sets *unreadable
// (when not null) to the reader's status.
std::vector<AssetProblem> CheckScript(const uint8_t* d, size_t n, std::string* unreadable = nullptr);

// The checks of one file. `d`/`n` are its first bytes, `fileSize` its size: n must be min(fileSize,
// AssetBytesNeeded(ext)) or more. `path` is the file's path (a 24-bit texture is expected in a tint mask folder).
std::vector<AssetProblem> CheckAsset(const std::string& ext, const uint8_t* d, size_t n, uint64_t fileSize, const std::string& path = {});


// ---- Findings from the facts an assets database already holds (build-assets: nif, hkx and dds rows), no file bytes ----

struct AssetFacts {
    std::string ext;     // "nif", "hkx" or "dds"
    std::string path;    // the file's path (a tint mask folder is expected to hold 24-bit textures)
    uint64_t size = 0;   // the file's size (unpacked)
    bool haveRow = false;  // the type's row exists (the file was read)
    std::string error;     // files.error as build-assets wrote it ("nif body: truncated", "dds: truncated"); empty when the read was clean
    // nif
    std::string game;    // le | se | both | unknown
    bool skinStrips = false;
    // hkx
    int pointerSize = 0;
    bool valid = false;
    // dds
    uint32_t width = 0, height = 0, mips = 1, arraySize = 1;
    int64_t dxgi = -1;   // -1 when the header is not DX10
    std::string format;  // as the dds row holds it ("BC1 (DXT1)", "R8G8B8A8", a FourCC, "DXGI 87")
    bool dx10 = false, cubemap = false;
};

struct FactVerdict {
    std::vector<AssetProblem> problems;  // what the facts show (the same IDs and wording as CheckAsset)
    // The facts cannot settle it: only reading the file gives CheckAsset's answer (a flagged file, a header the facts
    // lack). `problems` is then a first guess.
    bool needsRead = false;
    // The facts show nothing, but a mesh the facts call "both" can still hold a skinned NiTriShape (AS-NIF-004): only
    // reading the file says. Callers read it when that check matters.
    bool mayHideMore = false;
};
FactVerdict CheckFromFacts(const AssetFacts& facts);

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
    uint64_t nif = 0, hkx = 0, dds = 0, pex = 0;  // files checked (pex: compiled scripts the Papyrus reader could read)
    uint64_t looseFiles = 0, archives = 0;
    std::vector<std::string> errors;     // something that could not be read (an archive, a folder, a file)
    std::vector<std::string> notes;      // e.g. a plugin with no assets of its own
};

// False with *error for an input that is not there or is not of a kind that can be checked (nothing is read then).
bool CheckAssets(const AssetCheckOptions& opt, AssetCheckReport* out, std::string* error);

}  // namespace assets
}  // namespace skqe
