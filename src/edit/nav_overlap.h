// How much one set of navmesh triangles lies on another, seen from above and in height: a quick screen by vertices and an
// exact area by clipping. Plain data; nav_integrity.h has the triangle grid and the plan-view helpers.
#pragma once

#include <cstdint>
#include <vector>

#include "edit/nav_integrity.h"

namespace skqe::edit::navint {

// Vertical distances that are counted: within 1, 2, 8, 16 and 64 units.
constexpr int kLevels = 5;
constexpr double kLevelUnits[kLevels] = {1, 2, 8, 16, 64};

// A screen of a's vertices (the ones the triangles `aTris` use) against b's surface: how many lie inside one of b's
// triangles seen from above (inXY), and how many of those are within N units of the plane of such a triangle (the closest
// one counts), for each level.
struct Screen {
    size_t vertices = 0, inXY = 0, within[kLevels] = {0, 0, 0, 0, 0};
};
Screen ScreenVertices(const Nav& a, const std::vector<uint32_t>& aTris, const Nav& b, const TriGrid& gridOfB);

// The exact overlap of a's triangles with b's: each of a's triangles is clipped against every triangle of b that meets it
// in plan view (convex clipping) and, for each level, the part where the two planes are within N units vertically is kept
// (the gap is linear over a clipped piece). A triangle of a counts at most its own plan area. Areas are plan areas.
struct Exact {
    double planArea = 0;  // a's triangles' plan area
    double xyArea = 0;    // the part of it under or over b's triangles, at any height
    double within[kLevels] = {0, 0, 0, 0, 0};
    double meanGap = 0, maxGap = 0;  // over the overlap: the area-weighted mean and the largest vertical distance
};
Exact ExactOverlap(const Nav& a, const std::vector<uint32_t>& aTris, const Nav& b, const TriGrid& gridOfB);

// Whether the used vertices of the two sets are the same points: every point of each has a point of the other within `tol`.
bool SameVertexSet(const Nav& a, const std::vector<uint32_t>& aTris, const Nav& b, const std::vector<uint32_t>& bTris, double tol = kTightTol);
// Whether any triangle of a overlaps one of b in plan view over an area (touching is not overlap). Catches crossing meshes that no vertex of either lies over.
bool PlanOverlap(const Nav& a, const std::vector<uint32_t>& aTris, const Nav& b, const TriGrid& gridOfB);
// The bounding box (x, y) of the triangles' vertices; false when none.
bool BoxXY(const Nav& n, const std::vector<uint32_t>& tris, double* x0, double* y0, double* x1, double* y1);

}  // namespace skqe::edit::navint
