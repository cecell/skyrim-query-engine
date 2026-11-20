// Navmesh geometry (NAVM NVNM) as plain numbers: the decoded subrecord read into vertices, triangles, edge links,
// door links and the grid facts, and the questions the geometry ops and the validation rules ask of it. Nothing here
// reads bytes: the catalogue decodes, this reads the decoded value.
#pragma once

#include <cstdint>
#include <set>
#include <string>
#include <vector>

#include "pattern_value.h"

namespace skqe::edit {

struct NavVertex {
    float x = 0, y = 0, z = 0;
};

struct NavTriangle {
    uint32_t v[3] = {0, 0, 0};                    // vertex indices
    uint32_t slot[3] = {0xFFFF, 0xFFFF, 0xFFFF};  // edge e (vertex e to vertex e+1): a neighbour triangle, 0xFFFF none, or an edge link when flag bit e is set
    uint32_t flags = 0;                           // 16 bits
    bool EdgeIsLink(int e) const { return ((flags >> e) & 1) != 0; }
    // An edge with no neighbour and no link.
    bool EdgeIsOpen(int e) const { return !EdgeIsLink(e) && slot[e] == 0xFFFF; }
};

struct NavEdgeLink {
    uint32_t type = 0, navmesh = 0, triangle = 0;  // navmesh: the stored FormID
};

struct NavDoorLink {
    uint32_t triangle = 0, crc = 0, door = 0;  // door: the stored FormID
};

struct NavMesh {
    bool exterior = false;  // the pathing cell key holds a grid position (else a cell)
    int32_t gridX = 0, gridY = 0;
    std::vector<NavVertex> vertices;
    std::vector<NavTriangle> triangles;
    std::vector<NavEdgeLink> edgeLinks;
    std::vector<NavDoorLink> doorLinks;
    std::vector<uint32_t> cover;
    int64_t divisor = 0;
    size_t cellCount = 0;  // grid cells present
    float gridSize[2] = {0, 0};
    float boundsMin[3] = {0, 0, 0}, boundsMax[3] = {0, 0, 0};
};

// The decoded NVNM (the catalogue's value) read into a NavMesh. False with *why when a part is missing.
bool NavMeshFromValue(const Value& nvnm, NavMesh* out, std::string* why);

// Whether a vertex has no NaN or infinite coordinate.
bool NavFinite(const NavVertex& v);
// A triangle with no area worth the name: its three points lie on one line or one point (the cross product of two
// edges shorter than 0.01). A triangle with a non-finite point is not judged flat.
bool NavFlat(const NavVertex& a, const NavVertex& b, const NavVertex& c);
// A triangle with no area seen from above: twice its x, y area under 0.01.
bool NavPlanFlat(const NavVertex& a, const NavVertex& b, const NavVertex& c);
// The sign of the triangle's area in x and y: 1 counter-clockwise, -1 clockwise, 0 none.
int NavWinding(const NavVertex& a, const NavVertex& b, const NavVertex& c);
// The triangles that use any of the vertices, ascending.
std::vector<size_t> NavTrianglesUsing(const NavMesh& m, const std::set<uint32_t>& vertices);
// The cell an exterior navmesh sits in, as a range per axis (a cell is 4096 units wide). Interior: false.
bool NavCellRange(const NavMesh& m, double* xLo, double* xHi, double* yLo, double* yHi);
// An exterior navmesh's vertex lies in its cell (the border counts as inside). Interior: always true.
bool NavInCell(const NavMesh& m, const NavVertex& v);
// The bounds of the vertices triangles use (the grid's bounds); false when no triangle.
bool NavUsedBounds(const NavMesh& m, float lo[3], float hi[3]);

}  // namespace skqe::edit
