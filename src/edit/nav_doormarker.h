// Door markers after a navmesh is dropped: where a load door's teleport marker goes when it no longer lies on any live
// navmesh. The marker is stored in the PARTNER door's XTEL; the "door" here is the load door the marker stands in
// front of. The procedure walks away from the door in 25-unit steps (at most 12: 300 units), perpendicular to the
// door's plane, and at each step asks: where is the lowest z above the landscape at which nothing placed intersects
// the marker (a vertical cylinder, radius 30, height 128); is there a live navmesh triangle under or over that point
// within 150 units; is the ground no more than 150 away from the previous step's; does the marker, put there, clear
// the placed objects (one raise of 50 allowed); and would finalize's door search (nav_finalize.h FindTriangleAt)
// register a triangle for it.
//
// Three layers:
//   1. Pure geometry on plain data: a landscape height field, placed objects as oriented boxes, cylinder against
//      box, the Highest Z Pos search.
//   2. The step procedure (PlaceDoorMarker), on those plus navfin::Nav navmeshes.
//   3. A gatherer (Gather, PlaceForDoor) that reads the winning LAND heights, placed references with their bases'
//      bounds, and navmeshes out of a load order's opened plugins.
//
// Conventions (all documented where they are decided, see the .cpp):
//   - Lengths are game units, angles radians, as plugins store them.
//   - Landscape heights: a cell is 4096 wide with 33 x 33 vertices 128 apart; a point's height is read from the
//     triangle it lies in, the quad's diagonal running from its south-west to its north-east corner.
//   - A placed object is the box OBND of its base, scaled by the reference's scale, turned by the reference's
//     rotation (x, then y, then z, each positive turn clockwise seen from the axis tip), and moved to its position.
//   - "Intersects" means the interiors overlap: touching is not intersecting (a marker standing exactly on a box top
//     does not intersect it).
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "edit/nav_finalize.h"
#include "plugin.h"

namespace skqe::edit::navmark {

using navfin::V3;

// The marker and the procedure's numbers.
struct Params {
    double radius = 30.0;           // the marker cylinder
    double height = 128.0;
    double step = 25.0;             // one move away from the door
    int maxSteps = 12;              // 12 x 25 = 300 units from the door
    double navDz = 150.0;           // step 2: the triangle's plane within this of the Highest Z Pos
    double jumpLimit = 150.0;       // step 3: Highest Z Pos against the previous one
    double raise = 50.0;            // step 5
    double interiorBelow = 150.0;   // no landscape: the search starts this far below the door's base z
    // The cylinder the Highest Z Pos search uses; negative: the marker's own (radius, height). A smaller one (a point)
    // is what makes step 5 able to fire: with the marker's own cylinder, the Highest Z Pos is by definition free of
    // objects, so nothing intersects at step 5.
    double searchRadius = -1.0;
    double searchHeight = -1.0;
    // Return at once (alreadyFine) when the existing marker already registers on a live navmesh.
    bool stopIfFine = true;
};

// --- the landscape ----------------------------------------------------------------------------------------------------

constexpr int kLandVerts = 33;          // per side of a cell
constexpr double kLandCell = 4096.0;
constexpr double kLandSpacing = 128.0;

// VHGT as the catalogue gives it (the offset float and 1089 signed delta bytes) -> 33 x 33 heights in world units,
// row-major (row = y, column = x, row 0 is the cell's south edge). Each row's first delta adds to the column above
// (the previous row's first value), the others add along the row; the height is (offset + running sum) * 8.
bool DecodeVhgt(float offset, const uint8_t* deltas, size_t count, std::vector<float>* heights);

class HeightField {
public:
    // The heights of the cell at grid position (gx, gy): 33 * 33 values as DecodeVhgt gives them.
    void Add(int gx, int gy, std::vector<float> heights);
    bool Has(int gx, int gy) const { return cells_.count({gx, gy}) != 0; }
    size_t size() const { return cells_.size(); }
    // The landscape's height at (x, y). False when the cell is not in the field.
    bool HeightAt(double x, double y, double* z) const;

private:
    std::map<std::pair<int, int>, std::vector<float>> cells_;
};

// --- placed objects ----------------------------------------------------------------------------------------------------

// An oriented box: centre, three unit axes (the box's local x, y, z in the world) and the half extents along them.
struct Obb {
    double c[3] = {0, 0, 0};
    double ax[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};  // ax[k] is the world direction of local axis k
    double h[3] = {0, 0, 0};
    std::string ref;  // the reference it came from (Owner.esm:XXXXXX), for reports

    void Corners(double out[8][3]) const;
    double MinZ() const;
    double MaxZ() const;
};

// The rotation matrix of a reference: m[row][col], the world vector of a local one is m * v.
void RotationMatrix(V3 rot, double m[3][3]);
// OBND is {x1, y1, z1, x2, y2, z2}. The box scaled by `scale`, turned by `rot`, moved to `pos`.
Obb MakeObb(const int16_t obnd[6], V3 pos, V3 rot, double scale, const std::string& ref = std::string());

// The z range over which the box meets the infinite vertical cylinder of radius r around (cx, cy): lo..hi, the box's
// z extent inside the cylinder's footprint. False when they do not meet (touching is not meeting).
bool ZRangeInPrism(const Obb& b, double cx, double cy, double r, double* lo, double* hi);
// The vertical cylinder standing on (x, y, z) of the given radius and height against the box.
bool CylinderIntersectsObb(double x, double y, double z, double radius, double height, const Obb& b);

// The lowest z at or above `start` where the cylinder at (x, y) intersects none of the boxes.
double LowestFreeZ(double x, double y, double start, double radius, double height, const std::vector<Obb>& objects);

// --- the scene and the procedure --------------------------------------------------------------------------------------

struct Scene {
    const HeightField* land = nullptr;  // null: an interior (no landscape)
    std::vector<Obb> objects;           // placed objects near the door (not the door itself, no markers)
};

// The door: which way it faces and where it stands.
struct DoorFrame {
    bool ok = false;
    std::string why;            // when not ok
    double cx = 0, cy = 0;      // the horizontal centre of the door's box
    double baseZ = 0;           // its lowest z
    double nx = 0, ny = 0;      // unit horizontal direction away from the door's visible side
    bool sideFromMarker = false;  // the side came from the existing marker (else from the door's local +Y)
};
// The plane normal is the door's horizontal local axis with the smallest extent; the visible side is the one the
// existing marker is on (the door's local +Y when the marker sits on the plane or there is none).
DoorFrame ComputeDoorFrame(const Obb& door, const V3* existingMarker);

struct StepTrace {
    int step = 0;
    double x = 0, y = 0;
    bool hasZ = false;
    double highestZ = 0;
    std::string outcome;  // no_land, no_navmesh, jump, blocked, no_door_triangle, placed
};

struct Result {
    bool placed = false;
    V3 pos;                   // the new marker position
    float rotZ = 0;           // its heading: facing away from the door
    int steps = 0;            // the step that placed it (1..maxSteps)
    bool alreadyFine = false; // the existing marker already registers on a live navmesh: nothing to do (pos is it)
    // Not placed: why (manual_door_plane, no_step_qualified).
    std::string reason, detail;
    DoorFrame frame;
    std::vector<StepTrace> trace;
};

// Whether finalize's door search (the marker's cell's navmeshes, the grid, -64 < dz <= 180) would register a triangle
// for a marker at p. navs: the live navmeshes (not the dropped one).
bool RegistersOnLiveNav(const std::vector<navfin::Nav>& navs, V3 p);

// The procedure. navs: the live navmeshes around the door other than the dropped one (their grids are built here when
// they have none). existingMarker may be null.
Result PlaceDoorMarker(const Obb& door, const V3* existingMarker, const Scene& scene, const std::vector<navfin::Nav>& navs,
                       const Params& params = Params());

// --- reading a load order ---------------------------------------------------------------------------------------------

struct GatherArea {
    bool interior = false;
    std::string worldKey;       // exterior: the WRLD, Owner.esm:XXXXXX (any case)
    std::string cellKey;        // interior: the CELL
    double x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // the rectangle that matters (objects whose box reaches it are kept)
};

struct GatherOptions {
    std::string ignoreRef;                  // a reference left out (the door itself), Owner.esm:XXXXXX
    std::vector<std::string> excludeNavs;   // navmeshes left out (the dropped one), Owner.esm:XXXXXX
    // A box whose half extent in x or y exceeds this is left out (0: none left out). An OBND says nothing about what is solid inside it: a building's box
    // covers its porch and a cliff's box the air in front of it. Off by default.
    double ignoreBoxHalfOver = 0;
    // Navmeshes: the winner among these plugins only (names, any case); empty: among all. What a patch's finalize can link to is
    // the scoped plugins' navmeshes, which can be fewer than the load order's. Land and placed objects always read the whole order.
    std::vector<std::string> navPlugins;
    bool wantNavs = true;
    bool wantLand = true;
};

struct GatheredNav {
    std::string key;    // Owner.esm:XXXXXX as the load order's winning copy
    std::string plugin; // the plugin of the winning copy
    navfin::Nav nav;
};

struct GatherStats {
    uint64_t refsSeen = 0;          // winning references of the cells read
    uint64_t objects = 0;           // kept
    uint64_t outsideArea = 0;       // box does not reach the area
    uint64_t noBase = 0;            // base record not found
    uint64_t noObnd = 0;            // base without OBND, or a zero box
    uint64_t markers = 0;           // marker bases (XMarker, furniture and door markers, ...)
    uint64_t notSolid = 0;          // base types that are not solid (lights, sounds, ...)
    uint64_t disabledOrDeleted = 0; // initially disabled or deleted
    uint64_t bigBoxes = 0;          // left out by ignoreBoxHalfOver
    uint64_t primitives = 0;        // trigger and collision volumes (XPRM)
    uint64_t landCells = 0;         // read
    uint64_t landWanted = 0;        // cells of the area (the rest have no LAND record or none that reads)
    uint64_t navmeshes = 0;
    uint64_t cellsRead = 0;
};

struct Gathered {
    HeightField land;
    std::vector<Obb> objects;
    std::vector<GatheredNav> navs;
    GatherStats stats;
    std::vector<std::string> problems;
};

// order: the opened plugins, earlier first, the whole load order the answer should hold for. The winners (last plugin
// holding a record) decide every record. Shapes: OBND only (the NIF library is not used).
bool Gather(const std::vector<const Plugin*>& order, const GatherArea& area, const GatherOptions& opt, Gathered* out, std::string* err);

// A load door by its reference (Owner.esm:XXXXXX): the door's box, its cell and world, the existing marker (the XTEL
// of its partner, the door its own XTEL names), and then Gather around it and PlaceDoorMarker.
struct DoorPlacement {
    bool found = false;       // the door and its facts were read
    std::string why;          // when not found
    std::string door, partner;
    std::string cell, world;  // world empty: interior
    V3 doorPos, doorRot;
    bool hasMarker = false;
    V3 marker;                // the existing marker
    Result result;
    GatherStats stats;
    size_t navsConsidered = 0;
    std::vector<std::string> problems;
};
DoorPlacement PlaceForDoor(const std::vector<const Plugin*>& order, const std::string& doorRef, const std::vector<std::string>& droppedNavs,
                           const Params& params = Params(), double ignoreBoxHalfOver = 0, const std::vector<std::string>& navPlugins = {});

}  // namespace skqe::edit::navmark
