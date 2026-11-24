// Primitive navmesh edits on a navmesh read into plain data (navfin::Nav): triangles added and removed, a triangle turned over,
// a whole geometry built from numbers, the header of a new navmesh, and a navmesh split into its disconnected parts.
// Nothing here reads a plugin or an op: ops_navprims.inc reads the NVNM, calls these and writes the bytes back.
//
// A navmesh, a cell and a door are named by a navfin::Handle, as in nav_finalize.h.
#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "edit/nav_finalize.h"

namespace skqe::edit::navprims {

using navfin::Handle;
using navfin::Nav;
using navfin::Tri;
using navfin::V3;

constexpr uint32_t kOpen = 0xFFFF;  // an open slot

// A triangle as a caller gives it. Indices are checked against the navmesh before they are narrowed to 16 bits.
struct NewTriangle {
    uint32_t v[3] = {0, 0, 0};
    uint32_t slot[3] = {kOpen, kOpen, kOpen};  // neighbour triangle (an index in the finished navmesh), kOpen, or an edge link index when flags bit e is set
    uint32_t flags = 0;                        // 16 bits; bits 0 to 2 say that slot e is an edge link index
    uint32_t cover = 0;                        // 16 bits
};

// --- add-triangles ------------------------------------------------------------------------------------------------------

// Appends vertices, then triangles. Indices may name existing or new vertices; a slot may name a triangle of the finished navmesh (an
// existing one or a new one). *firstTriangle: the index of the first new triangle. False with *why (nothing changed) on an index out of range, a
// value over 16 bits, a navmesh over 65535 vertices or triangles, or a link bit whose index is not in the link table.
bool AddTriangles(Nav* n, const std::vector<V3>& vertices, const std::vector<NewTriangle>& triangles, size_t* firstTriangle, std::string* why);

// --- remove-triangles ---------------------------------------------------------------------------------------------------

struct RemovedLink {
    uint32_t tri = 0;
    int edge = 0;
    uint32_t type = 0;
    Handle nav = 0;
    uint16_t targetTri = 0;
};

struct RemoveReport {
    std::vector<uint32_t> removed;            // the triangles taken out, ascending (original indices)
    std::vector<int64_t> triMap;              // original triangle -> its index now, -1 for a removed one
    std::vector<int64_t> vertMap;             // original vertex -> its index now, -1 for a removed one (all kept without prune)
    std::vector<RemovedLink> links;           // edge links taken out with their triangles
    std::vector<navfin::DLink> doors;         // door links taken out with their triangles (triangle: the original index)
    size_t renumberedTriangles = 0;           // triangles that kept existing and got another index
    size_t renumberedDoorLinks = 0;
    size_t slotsOpened = 0;                   // neighbour slots of kept triangles that named a removed one
    size_t verticesRemoved = 0;
    bool coverChanged = false, gridChanged = false;
    std::vector<std::pair<uint32_t, int>> keptLinksOpened;  // kept triangles (original index) and edges whose link entry was shared with a removed triangle: the link is gone from them too
};

// Takes the triangles out (a set of original indices; a duplicate or an index past the end is refused). The rest keep their order and are
// renumbered down. A neighbour slot that named a removed triangle is open, the others follow the renumbering. The edge links of a removed triangle go
// (the table keeps no gap: the last entry takes the place, see navfin::RemoveEdgeLink), its door links go, the other door links follow the
// renumbering. The cover list and the grid keep only what they still name, renumbered; they are not rebuilt. With prune, the vertices no triangle uses go
// too, the others renumbered down in order. Nothing changes when false is returned.
bool RemoveTriangles(Nav* n, const std::vector<uint32_t>& which, bool pruneVertices, RemoveReport* report, std::string* why);

// --- flip-triangle ------------------------------------------------------------------------------------------------------

struct FlipReport {
    bool coverLost = false;  // full: the cover field of edge 1 had no edge to go to and was cleared
    bool wasClockwise = false;
};

// Turns one triangle over. ck: what the Creation Kit does when it saves a clockwise triangle (navfin::TurnTriangleCk: entries 0 and 1 trade places, the
// other slot stays, so the neighbours no longer sit on their edges). Otherwise (full): the winding is reversed and every slot, link bit and cover
// field stays on its own edge: vertices (v1, v0, v2), slots (s0, s2, s1), link bits likewise, the cover field of edge 0 turned (TurnedCover), the field
// of edge 1 cleared (the new edge 1 is the old edge 2, which has no field; the old edge 1's field has no place to go: coverLost is set when it was not
// empty). Neighbours' slots naming this triangle need nothing: they name the triangle, not an edge.
bool FlipTriangle(Nav* n, size_t tri, bool full, FlipReport* report, std::string* why);

// --- set-navmesh-geometry -----------------------------------------------------------------------------------------------

// What happens to the grid: build it (the Creation Kit's rule), write an empty one (divisor 12, the cell's bounds for an exterior navmesh, the used bounds for
// an interior one: what a navmesh the Creation Kit has not saved yet looks like), or keep the one the navmesh has (set-navmesh-geometry only).
enum class GridMode { Build, Empty, Keep };

struct GeometrySpec {
    std::vector<V3> vertices;
    std::vector<NewTriangle> triangles;
    std::vector<navfin::ELink> edgeLinks;
    std::vector<navfin::DLink> doorLinks;
    bool hasCover = false;
    std::vector<uint16_t> cover;  // triangle indices, ascending; when hasCover
    GridMode grid = GridMode::Build;
};

// Puts the geometry into *n (vertices, triangles, edge links, door links), makes the grid as g.grid says (Build: navfin::BuildGrid, the Creation Kit's rule,
// safeGrid: the superset; Empty; Keep: the grid *n has, as it is) and the cover list: the one given, else rebuilt (Build, Keep) or empty (Empty). The parts of *n that are not geometry (the key's crc, the grid position) stay. False with *why
// when an index is out of range (vertex, neighbour slot, edge link index of a flagged edge, door link triangle), a count is past 65535, or a given cover triangle is
// not a triangle.
bool SetGeometry(Nav* n, const GeometrySpec& g, bool safeGrid, std::string* why);

// --- a new navmesh ------------------------------------------------------------------------------------------------------

// The 16 header bytes of a navmesh's NVNM: version 12, the key's crc, the parent world (stored FormID; 0 for an interior cell), then for a world the grid
// position (y then x, 16 bits each) or for an interior cell its stored FormID.
void NvnmHeader(uint32_t crc, uint32_t world, int16_t gx, int16_t gy, uint32_t cell, uint8_t out[16]);

// --- splitting ----------------------------------------------------------------------------------------------------------

// What a split makes of one navmesh with several disconnected parts: parts[0] is the navmesh that stays (the part with triangle 0), the others are the new
// navmeshes in the order of their lowest triangle. tris and verts are the original indices of the triangles and vertices each holds, in the
// order they have there (navfin::MakePartsReport).
struct SplitPart {
    Nav nav;
    std::vector<uint32_t> tris, verts;
    std::vector<int64_t> triMap;  // original triangle -> its index here, -1 when it is not in this part
};

// Builds the parts from the report: every triangle of every part gets flag 0x800 (the Creation Kit sets it on all triangles of a navmesh it splits), vertices and triangles renumbered, neighbour slots followed (a slot to a triangle of another part cannot be told what to
// become: it is open), the edge links and door links of the triangles carried over (the staying navmesh keeps the order of its tables with the links of the
// moved triangles taken out by the removal rule; a new navmesh lists its links in the order of its triangles and edges, its door links in the order the
// original had them), the cover list and grid rebuilt for each (BuildGrid, CoverList). Handle of every Nav: the caller's.
bool SplitParts(const Nav& n, const navfin::PartsReport& report, std::vector<SplitPart>* out, std::string* why);

struct PortalFix {
    size_t removed = 0;     // portals taken out
    size_t renumbered = 0;  // of those, the ones into a triangle that stays in the navmesh but has another index now (the others name a triangle that moved out)
};
// After a split: the portals (type 0 edge links) of `other` into `target`. Every one whose target triangle is not at the same index in the navmesh that stays
// (stayMap[t] != t: it moved out, or it stays under another index) is removed, as the Creation Kit does; none is retargeted. They are taken out in the order of
// `other`'s triangles (ascending, edges 0 to 2), each with the removal rule of navfin::RemoveEdgeLink; entries no triangle edge names follow, in table order.
PortalFix FixPortalsAfterSplit(Nav* other, Handle target, const std::vector<int64_t>& stayMap);

}  // namespace skqe::edit::navprims
