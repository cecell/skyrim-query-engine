// skqe-w check-assets, database mode: which problem asset files the game PROVABLY loads. Reads a build-db / build-assets pair
// of one snapshot (read only), works out the forms the game uses (placed objects and the other roots, followed along every
// form reference of the winning records), the files they name (record fields, meshes naming textures, Havok files naming
// Havok files, folder conventions) and says for every problem file how it is reached: its level, one chain, the number of used
// records that reach it. The checks themselves are asset_check.h's (same IDs, same tiers).
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "asset_check.h"
#include "check_tiers.h"

namespace skqe {
namespace assets {

// How a problem file relates to the game's used forms, best first.
enum class Loaded {
    Proven,          // reached from a used record (or loaded by a folder convention the game follows)
    PossibleScript,  // reached only through forms a script may fetch with a lookup it cannot resolve
    UnusedRecords,   // named only by winning records nothing used reaches
    OverriddenOnly,  // named only by record versions another plugin overrides
    Unreferenced,    // a winning file no winning record names
    NotWinner,       // another copy of the path wins, or no loaded source holds it
    Unknown,         // file mode: there is no load order to ask
};
const char* LoadedName(Loaded l);
// The level a name stands for ("proven", "possible-script", ...); false when it is none.
bool ParseLoaded(const std::string& name, Loaded* out);

// What --loaded asks for.
enum class LoadedFilter { Proven, Possible, All };

struct LoadedOptions {
    std::wstring pluginDb, assetsDb;
    checks::TierSet tiers = checks::kDefaultTiers;
    LoadedFilter show = LoadedFilter::Proven;
    int threads = 0;  // re-reads of the files the facts cannot settle; 0 = one per core, at most 16
    // Where a progress line goes (null = nowhere).
    void (*progress)(const std::string&) = nullptr;
};

// One finding: a check, a file, and how the game reaches it.
struct LoadedFinding {
    const AssetRule* rule = nullptr;
    int tier = 0;            // after the level: proven and possible-script keep the check's tier, the others are tier 1
    std::string file;        // the loose file, or the archive
    std::string entry;       // the path inside the archive; empty for a loose file
    std::string path;        // the game path (meshes\x.nif)
    std::string detail;
    Loaded loaded = Loaded::Unreferenced;
    std::string via;         // one shortest chain from a root to the file; empty when not reached
    int64_t records = 0;     // used records that reach it (a count stops at a cap: recordsCapped)
    bool recordsCapped = false;
    bool shown = false;      // passes --loaded and --tier
};

struct LoadedReport {
    std::vector<LoadedFinding> findings;  // the findings --loaded and --tier ask for: highest tier first, then check, level, path
    std::vector<uint64_t> counts;         // per rule of AssetRules(): problem files, every level
    uint64_t perLevel[7] = {};            // problem findings per level (Loaded), every tier
    std::vector<std::array<uint64_t, 7>> byRuleLevel;  // per rule of AssetRules(), per level
    double peakMegabytes = 0;
    uint64_t checked[3] = {};             // nif, hkx, dds winners looked at
    uint64_t checkedScripts = 0;          // winning compiled scripts (their Game.GetForm / GetFormEx call sites are judged from pex_form_refs)
    uint64_t scriptCalls = 0;             // those call sites, every level
    uint64_t losersSkipped = 0;           // files whose copy does not win (counted, their facts read)
    uint64_t reread = 0;                  // files read again for bytes
    uint64_t usedForms = 0, winnerForms = 0, rootForms = 0, edges = 0;
    uint64_t scriptExact = 0, scriptPossibleRoots = 0, scriptUnresolved = 0;  // forms rooted by scripts, scripts we cannot place
    uint64_t fileNodes = 0, fileEdges = 0;
    uint64_t conventions[6] = {};  // files loaded by convention: [1] FaceGen, [2] voice, [3] terrain LOD, [4] interface, [5] DAR/OAR
    double secondsUsed = 0, secondsFiles = 0, secondsChecks = 0;
    std::vector<std::string> errors;      // something that could not be read
    std::vector<std::string> notes;       // what the user should know (computed lookups, scripts without an owner)
    std::string pluginDb, assetsDb, dataDir;
};

// Checks that the two databases are one snapshot this code reads: both exist, schema 20 and 7, built from the same Data
// folder and load order, asset_refs and the asset names built. False with *error (the way out included).
// The Data folder the pair recorded (skqe_meta data_dir of the plugin database, else of the assets database), "" when neither can be
// read. One meta read, nothing else: a caller uses it to refuse an output path inside Data before the run starts.
std::string PairDataDir(const std::wstring& pluginDb, const std::wstring& assetsDb);

bool CheckLoadedPair(const std::wstring& pluginDb, const std::wstring& assetsDb, std::string* error);

// The whole check. False with *error when the pair is refused or a database cannot be read.
bool CheckAssetsLoaded(const LoadedOptions& opt, LoadedReport* out, std::string* error);

}  // namespace assets
}  // namespace skqe
