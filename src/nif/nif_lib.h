// The NIF library (nif-ffi): facts from Skyrim meshes and byte-exact string
// replacement, behind a small C++ interface.
//
// The library is a Rust static library with a C ABI, built from a pinned
// source checkout (see CMakeLists.txt, SKQE_NIF_FFI_DIR). When that checkout
// is not there the project still builds: Built() is false and every call
// returns the error "NIF support not built".
//
// Every call takes the mesh as bytes in memory (loose file or extracted from a
// BSA, see nif_source.h), owns the buffers the library hands back, and is safe
// to call from several threads at once.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "pattern_value.h"

namespace skqe {
namespace nif {

// ---- What this build has ----

// True when the library is linked in.
bool Built();
// The commit of the nif-ffi source this build pins ("" when not built).
const char* PinnedCommit();
// nif_version() of the linked library, "nif-ffi 1.5.0" ("" when not built).
std::string LibraryVersion();
// One line for `skqeedit --version`.
std::string VersionLine();

// ---- Errors ----

// The library's return codes, plus NotBuilt.
enum Code : int {
    kOk = 0,
    kInvalidArg = 1,
    kParse = 2,
    kUnsupportedFormat = 3,
    kPanic = 4,
    kTooLarge = 5,
    kUnsupportedFlags = 6,
    kRefused = 7,
    kNotRepresentable = 8,
    kInvalidMap = 9,
    kInvalidOptions = 10,
    kNotBuilt = -1,
    kBadResult = -2,  // the library returned JSON this wrapper cannot read
};

struct Error {
    int code = kOk;
    std::string message;  // the library's text (or ours for kNotBuilt / kBadResult)
    bool ok() const { return code == kOk; }
    // "unsupported_format"; "ok" for kOk.
    const char* CodeName() const;
    // "unsupported_format: NIF 20.0.0.5 ..." (the message alone for kNotBuilt).
    std::string Describe() const;
};

// ---- Sections of nif_inspect ----

constexpr uint32_t kWhatHeader = 0x01;
constexpr uint32_t kWhatBounds = 0x02;
constexpr uint32_t kWhatTextures = 0x04;
constexpr uint32_t kWhatStrings = 0x08;
constexpr uint32_t kWhatSkin = 0x10;
constexpr uint32_t kWhatExtraData = 0x20;
constexpr uint32_t kWhatCollision = 0x40;
constexpr uint32_t kWhatAll = 0x7f;

// "header,bounds,textures" (or "all") -> flags. False with *error on an unknown name.
bool ParseWhat(const std::string& list, uint32_t* flags, std::string* error);

// The JSON text the library returns for the sections in `what`.
Error Inspect(const uint8_t* d, size_t n, uint32_t what, std::string* json);
inline Error Inspect(const std::vector<uint8_t>& b, uint32_t what, std::string* json) {
    return Inspect(b.data(), b.size(), what, json);
}
// The same, parsed.
Error InspectValue(const uint8_t* d, size_t n, uint32_t what, Value* out);

// ---- Bounds ----

// An axis-aligned box in the mesh's own space, raw f32 (no rounding).
struct Box {
    bool valid = false;
    float min[3] = {0, 0, 0};
    float max[3] = {0, 0, 0};
};

// A {"min":[x,y,z],"max":[x,y,z]} object of the library's JSON. False (and an invalid box) when it is null or malformed.
bool BoxFromJson(const Value* v, Box* out);

struct ShapeBox {
    int64_t block = -1;
    std::string name, type, placement;
    bool hidden = false, skinned = false;
    bool activeBranch = true;  // not under a switch or LOD node's inactive child (1.5.0; true when the library does not say)
    int64_t vertices = 0;
    Box box;
};

struct Bounds {
    // The renderable geometry with every node transform applied except the
    // root node's own (what a placed reference sees).
    Box aabb;
    Box visibleOnly;       // the same without hidden shapes
    Box rootApplied;       // the root node's own transform applied too
    Box activeBranchOnly;  // only the child a switch node shows (1.5.0; the same as aabb without switch nodes)
    int64_t switchNodes = 0;  // switch and LOD nodes (1.5.0)
    std::vector<ShapeBox> shapes;
    std::vector<std::string> skipped;  // "<name> (<type>): <reason>"
};

Error NifBounds(const uint8_t* d, size_t n, Bounds* out);
inline Error NifBounds(const std::vector<uint8_t>& b, Bounds* out) { return NifBounds(b.data(), b.size(), out); }

// ---- Textures ----

// What one shape names, in the order the file lists it. Not de-duplicated.
struct ShapeTextures {
    int64_t shapeBlock = -1;
    std::string shapeName, shapeType;
    std::string shaderType;           // "BSLightingShaderProperty", "BSEffectShaderProperty" or ""
    std::string materialPath;         // a .bgsm / .bgem the shader names, "" when none
    std::vector<std::pair<int, std::string>> slots;  // texture set: slot index and path (empty slots too)
    std::string effectSource;         // an effect shader's source texture, "" when none
    std::string effectGreyscale;      // an effect shader's greyscale texture, "" when none
};

Error NifTextures(const uint8_t* d, size_t n, std::vector<ShapeTextures>* out);
inline Error NifTextures(const std::vector<uint8_t>& b, std::vector<ShapeTextures>* out) {
    return NifTextures(b.data(), b.size(), out);
}

// ---- Replacing strings ----

struct ReplaceReport {
    int64_t replaced = 0;
    int64_t refused = 0;        // matches the library would not rewrite
    int64_t skippedBlocks = 0;  // blocks whose strings it could not locate
    std::string json;           // the library's report
};

// Whole-string, ASCII case-insensitive replacement ("old" -> "new", the new
// string keeps its own case) in the header string table and the texture paths
// and other strings inside blocks. Every other byte stays as it is. The
// library refuses (with an error and no output) rather than hand back a file
// that does not read back.
Error NifReplaceStrings(const uint8_t* d, size_t n, const std::vector<std::pair<std::string, std::string>>& map,
                        std::vector<uint8_t>* out, ReplaceReport* report = nullptr);
// The same with the map as the library takes it: a JSON object of strings.
Error NifReplaceStringsJson(const uint8_t* d, size_t n, const std::string& mapJson, std::vector<uint8_t>* out,
                            ReplaceReport* report = nullptr);

}  // namespace nif
}  // namespace skqe
