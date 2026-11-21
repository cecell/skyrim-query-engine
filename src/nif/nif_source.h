// Mesh bytes for the NIF library: from a loose file, or from a BSA through
// bsa-reader. A mesh is identified by the path it was read from; a name that
// could mean two files is refused, not guessed.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace skqe {
namespace nif {

// The most a mesh may be (loose file or archive entry).
constexpr uint64_t kMaxMeshBytes = uint64_t{64} << 20;

enum class FindStatus { Found, NotFound, Error };

// A BSA opened for reading its meshes. After Open, every const call may run
// on several threads at once (bsa-reader's rule).
class MeshArchive {
public:
    MeshArchive();
    ~MeshArchive();
    MeshArchive(const MeshArchive&) = delete;
    MeshArchive& operator=(const MeshArchive&) = delete;

    bool Open(const std::wstring& path, std::string* error);
    uint32_t Count() const;
    // The path of entry i as stored, folder and name joined by a backslash.
    bool Path(uint32_t i, std::string* path) const;
    // Entry i, decompressed. *out is empty on failure.
    bool Read(uint32_t i, std::vector<uint8_t>* out, std::string* error) const;
    // A file by path ("meshes\x\y.nif"). NotFound is only "not in the archive";
    // an entry that is there but cannot be read is Error with the reason. *out is
    // empty unless Found.
    FindStatus Find(const std::string& path, std::vector<uint8_t>* out, std::string* error = nullptr) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// "Data\Meshes/x\y.nif", ".\meshes\x.nif", "\meshes\x.nif" -> "meshes\x\y.nif": lower case, backslashes, no
// leading ".\", "\" or "data\".
std::string NormalizeMeshPath(const std::string& utf8);

// The order the game loads archives in: the ones its ini lists (Skyrim's own), then those named after a plugin
// (X.bsa and X - Textures.bsa) in load order: the five masters, the Creation Club list (Skyrim.ccc next to the
// game's exe), then `loadOrder` (a plugins.txt; may be empty). A later archive wins over an earlier one. Only
// archives that exist in `dataDir` are returned (file names, in that order); archives that nothing loads by name
// are put last and listed in *unloaded when given.
std::vector<std::wstring> GameArchiveOrder(const std::wstring& dataDir, const std::wstring& loadOrder,
                                           std::vector<std::wstring>* unloaded = nullptr);

enum class ReadStatus { Ok, NotFound, Ambiguous, ReadError };

struct ReadOptions {
    std::wstring dataDir;
    std::wstring loadOrder;   // plugins.txt, for the archive order
    bool gameWinner = false;  // several archives hold it: take the one the game loads last, instead of refusing
};

// A mesh named the way `skqeedit nif inspect` takes it:
//   <archive>.bsa:<path in the archive>   the archive named (under dataDir or a full path)
//   <file>                                a file; a relative one is looked for under the current folder and
//                                         under dataDir: both having it is Ambiguous
//   meshes\x\y.nif                        under dataDir: the loose file, else the archive of the Data folder
//                                         that holds it. Several holding it: Ambiguous, unless gameWinner.
// *where is what was read ("path" or "archive:path"); *error says why not. On Ambiguous *candidates lists the
// choices, in game order for archives.
ReadStatus ReadMesh(const ReadOptions& opt, const std::wstring& spec, std::vector<uint8_t>* out, std::string* where,
                    std::string* error, std::vector<std::string>* candidates = nullptr);

// A whole file, refused above kMaxMeshBytes. False with *error.
bool ReadWholeFile(const std::wstring& path, std::vector<uint8_t>* out, std::string* error = nullptr);

}  // namespace nif
}  // namespace skqe
