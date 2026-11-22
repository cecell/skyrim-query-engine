// Navmesh integrity checks on plain data: what is wrong inside one navmesh (its triangles, links and geometry) and between
// the navmeshes of one cell. Nothing here reads a plugin: nav_scan.h builds the navmeshes and the world around them.
//
// Every check names its rule (C-NAVM-nnn in validation_rules.csv) and the indices it is about: triangle, edge, and for a
// pair the other triangle and edge. Triangle edge e runs from vertex e to vertex (e + 1) % 3. A neighbour slot holds the
// neighbouring triangle, 0xFFFF for none, or (link bit e set) an index into the edge link table.
#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "edit/nav_finalize.h"

namespace skqe::edit::navint {

using navfin::Nav;
using navfin::Tri;
using navfin::V3;

// One finding inside a navmesh (or between two). Indices are -1 when they do not apply. kDuplicateVertex: edge is the
// vertex, edge2 the earlier vertex at its position (no triangle). kLinkNoBack / kSameTarget: tri2 is the neighbour named.
struct Issue {
    const char* rule = "";
    int64_t tri = -1, edge = -1;    // the triangle and its edge
    int64_t tri2 = -1, edge2 = -1;  // the other triangle and edge of a pair
    std::string what;
    uint64_t omitted = 0;  // a closing issue only: how many more findings of its rule were not listed (the cap lists, the counts stay exact)
    bool mirror = false;  // the same finding as an earlier issue seen from the other triangle (a log prints both)
};

inline constexpr const char* kDownfacing = "C-NAVM-018";
inline constexpr const char* kOppositeNormals = "C-NAVM-019";
inline constexpr const char* kLinkNoBack = "C-NAVM-020";
inline constexpr const char* kLinkVerticesDiffer = "C-NAVM-021";
inline constexpr const char* kShouldBeLinked = "C-NAVM-022";
inline constexpr const char* kBadEdgeLinkIndex = "C-NAVM-023";
inline constexpr const char* kSameTarget = "C-NAVM-037";
inline constexpr const char* kDoorLinkTriangle = "C-NAVM-038";
inline constexpr const char* kDoorTriFlag = "C-NAVM-041";
inline constexpr const char* kCoincidentTight = "C-NAVM-042";
inline constexpr const char* kCoincidentLoose = "C-NAVM-043";
inline constexpr const char* kCollinearOverlap = "C-NAVM-044";
inline constexpr const char* kDuplicateVertex = "C-NAVM-045";
inline constexpr const char* kFolded = "C-NAVM-046";
inline constexpr const char* kPlanFlat = "C-NAVM-047";
inline constexpr const char* kHugeVertex = "C-NAVM-048";        // a vertex beyond the bound that a triangle uses
inline constexpr const char* kHugeUnusedVertex = "C-NAVM-049";  // the same for a vertex no triangle uses (info)

// Coordinates beyond this are not a place in any world (a cell is 4096 units; the largest worlds are a few hundred thousand): a vertex
// outside it is reported (C-NAVM-048) and left out of every grid and area test.
constexpr double kSaneBound = 1.0e7;
inline bool SaneV(const V3& v) {
    return v.x >= -kSaneBound && v.x <= kSaneBound && v.y >= -kSaneBound && v.y <= kSaneBound && v.z >= -kSaneBound && v.z <= kSaneBound;  // false for NaN too
}

constexpr double kTightTol = 0.01;  // positions that count as one point
constexpr double kLooseTol = 1.0;   // positions that are almost one point

// The checks that need one navmesh only: downfacing normals, winding and link consistency, link tables, duplicate
// vertices, coincident open edges, folded and flat triangles. A triangle with a vertex index past the vertex table is
// skipped by the geometry checks (the index rules report it). Each pair is reported once, from the lower triangle.
void CheckMesh(const Nav& n, std::vector<Issue>* out);

// What saving a navmesh in the Creation Kit does to a triangle that winds clockwise: its first two vertices trade places,
// and so do its first two neighbour slots and the first two link bits (the neighbours' slots are not touched, so the
// neighbours' links to it then no longer match). Flips every such triangle, in index order; returns their indices.
// A prediction of the mesh the link tests see on a save, not an edit of data on disk.
std::vector<uint32_t> FlipDownfacing(Nav* n);

// Open edges of `a` that coincide with open edges of `b` by position (two navmeshes of one cell), reported as
// coincident (tight or loose) or collinear overlapping. tri is a's triangle and edge, tri2 b's.
void CheckBetween(const Nav& a, const Nav& b, std::vector<Issue>* out);

// A same-direction pair (kOppositeNormals) and a failed link test (kShouldBeLinked) are found from each of the two
// triangles: the second sighting has mirror set. A list of findings drops the mirrors; a comparison with a log that
// prints both keeps them.

// --- geometry shared with the report ----------------------------------------------------------------------------------

// A point in a triangle's x, y shadow (the border counts). False for a triangle with no area there.
bool PointInTriangleXY(double px, double py, const V3& a, const V3& b, const V3& c);
// The height of the triangle's plane at (x, y); false when the plane is vertical.
bool PlaneZ(const V3& a, const V3& b, const V3& c, double x, double y, double* z);
// The triangles that use each vertex (a vertex index past the table is ignored).
std::vector<std::vector<uint32_t>> TrianglesPerVertex(const Nav& n);
// Whether triangle t of n has three vertices that exist.
bool UsableTri(const Nav& n, size_t t);

// The triangles of a navmesh by their x, y shadow in a grid of square cells, for point queries.
class TriGrid {
public:
    // skipFlag20: leave out triangles with flag 0x20 (the game's grid does not hold them).
    explicit TriGrid(const Nav& n, bool skipFlag20 = false);
    // Only the triangles in `subset` (indices into n.tris).
    TriGrid(const Nav& n, const std::vector<uint32_t>& subset, bool skipFlag20 = false);
    // The triangles whose grid cells touch the box, each once (not yet tested), appended ascending.
    void NearBox(double x0, double y0, double x1, double y1, std::vector<uint32_t>* out) const;
    // The triangles whose shadow box touches the point's grid cell (not yet tested), appended.
    void Near(double x, double y, std::vector<uint32_t>* out) const;
    // The first triangle whose shadow holds the point; -1 when none.
    int64_t Find(double x, double y) const;
    bool empty() const { return cells_.empty(); }

private:
    const Nav& n_;
    void Add(uint32_t t, bool skipFlag20);
    std::unordered_map<int64_t, std::vector<uint32_t>> cells_;
    static int64_t Key(int64_t cx, int64_t cy) { return (cx << 32) ^ (cy & 0xFFFFFFFF); }
};

// The share of a's usable triangles whose centroid lies inside one of b's usable triangles in plan view (the border counts;
// b's triangles flagged 0x20 are left out).
double CentroidShare(const Nav& a, const Nav& b);
// The same against a grid built with TriGrid(b, true).
double CentroidShare(const Nav& a, const TriGrid& b);

}  // namespace skqe::edit::navint
