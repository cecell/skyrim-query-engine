// Navmesh finalize, as plain data and plain functions: a navmesh's NVNM read into vectors (and written back), the
// cell-border portals, the triangle grid, the door links, the save-time rules and the navmesh info entry of a cell.
// Nothing here reads a plugin or an op: a caller (ops_navfinalize.inc) builds a World from the plugins and writes
// the Outcome back. All arithmetic on coordinates is float32, one operation at a time.
//
// A navmesh, a cell and a door are named by a Handle (an index the caller hands out for a form; 0 is none), so the
// numbers in a navmesh do not depend on which plugin holds it.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace skqe::edit::navfin {

using Handle = uint32_t;
using Bytes = std::vector<uint8_t>;

constexpr uint32_t kDoorCrc = 3834344435u;  // the constant every door link holds

struct V3 {
    float x = 0, y = 0, z = 0;
};

struct Tri {
    uint16_t v[3] = {0, 0, 0};
    uint16_t slot[3] = {0xFFFF, 0xFFFF, 0xFFFF};  // edge e: v[e] to v[e+1]; a neighbour, 0xFFFF none, or an edge link when bit e of the word is set
    uint32_t word = 0;                            // flags in the low 16 bits, cover above
    bool Link(int e) const { return ((word >> e) & 1) != 0; }
    bool Open(int e) const { return !Link(e) && slot[e] == 0xFFFF; }
};

struct ELink {
    uint32_t type = 0;
    Handle nav = 0;
    uint16_t tri = 0;
    bool operator==(const ELink& o) const { return type == o.type && nav == o.nav && tri == o.tri; }
    bool operator<(const ELink& o) const { return type != o.type ? type < o.type : nav != o.nav ? nav < o.nav : tri < o.tri; }
};

struct DLink {
    uint16_t tri = 0;
    uint32_t crc = 0;
    Handle door = 0;
    bool operator==(const DLink& o) const { return tri == o.tri && crc == o.crc && door == o.door; }
    bool operator<(const DLink& o) const { return tri != o.tri ? tri < o.tri : crc != o.crc ? crc < o.crc : door < o.door; }
};

struct Nav {
    bool exterior = false;  // the pathing cell key holds a grid position
    int32_t gx = 0, gy = 0;
    uint32_t crc = 0;       // the key's crc, copied to the info entry
    std::vector<V3> verts;
    std::vector<Tri> tris;
    std::vector<ELink> links;
    std::vector<DLink> doors;
    std::vector<uint16_t> cover;
    uint32_t divisor = 0;
    float gsx = 0, gsy = 0;
    V3 bmin, bmax;
    std::vector<std::vector<uint16_t>> cells;
};

// The bytes of an NVNM: header (16 bytes: version, crc, parent world, then grid or parent cell), vertices, triangles,
// edge links, door links, cover list, grid. False with *why when they do not read exactly to their end.
// handleOf: a stored FormID (as the holding plugin has it) -> its Handle.
bool ParseNvnm(const uint8_t* d, size_t n, const std::function<Handle(uint32_t)>& handleOf, Nav* out, std::string* why);
// Writes `nav` with the 16 header bytes given. stored: a Handle -> the FormID as the writing plugin stores it.
bool SerializeNvnm(const Nav& nav, const uint8_t header[16], const std::function<bool(Handle, uint32_t*)>& stored, Bytes* out, std::string* why);

// Whether two navmeshes are the same data but for the order of their link tables (edge links and door links).
bool SameIgnoringTableOrder(const Nav& a, const Nav& b);

// --- the world finalize looks at ------------------------------------------------------------------------------------

struct CellInfo {
    Handle id = 0;
    bool exterior = false;
    Handle world = 0;
    int32_t gx = 0, gy = 0;
    std::vector<Handle> navs;  // live navmeshes in the cell's array order
};

struct DoorInfo {
    Handle id = 0;
    Handle cell = 0;          // the cell the door reference sits in
    bool hasMarker = false;   // it has XTEL, its partner resolves and has XTEL
    V3 marker;                // the partner's XTEL position
    bool hasXndp = false;
    Handle xndpNav = 0;
    uint16_t xndpTri = 0;
    uint32_t order = 0;       // where the walk puts it (file order of its first record)
};

struct World {
    std::map<Handle, Nav> navs;         // every live navmesh the run may touch
    std::map<Handle, CellInfo> cells;
    std::map<Handle, DoorInfo> doors;   // every door with XTEL (the ones whose marker may lie in the cell)
    std::vector<Handle> extraHolders;   // navmeshes known (by their info) to hold a portal into the cell's navmeshes
    std::set<Handle> deletable;         // navmeshes the output plugin holds (as overrides): the only ones an empty-navmesh delete may touch
    std::set<Handle> unread;            // navmeshes a portal names that no plugin read has: those portals are kept as they are
    std::map<Handle, V3> markers;       // the teleport marker of the doors the door links of the navmeshes name (where it is known)
    // The exterior cell at a grid position of a world (0: none).
    Handle CellAt(Handle world, int32_t gx, int32_t gy) const;
};

struct Options {
    int split = 2;          // T-junction splits: 0 no, 1 yes, 2 ask (reported; the caller decides)
    bool safeGrid = false;  // grid: no height filter, touches count (a superset of the CK's grid)
    int clockwise = 0;      // clockwise triangles of a navmesh that is written: 0 report them, 1 turn over the ones the Creation Kit's observed case covers
    int emptyNavs = 2;      // navmeshes with no triangles: 0 keep them, 1 delete them (the Creation Kit saves them as deleted records and removes the links to them), 2 ask (reported; the caller decides)
};

struct SplitPoint {
    char side = 0;          // 'E', 'W', 'N', 'S': the border of the finalized cell
    Handle nav = 0;
    uint32_t tri = 0;       // the triangle at the time of the split
    int edge = 0;
    V3 a, b;                // the edge's ends before the split
    std::vector<V3> points; // where it was split, in order along the edge
};

struct OneWayLink {
    Handle holder = 0;
    uint32_t tri = 0;
    int edge = 0;
    bool hasTri = false;  // a triangle edge used the link entry (else tri and edge mean nothing)
    Handle target = 0;
    uint16_t targetTri = 0;
};

struct DoorWanted {
    Handle door = 0;
    bool has = false;       // false: no XNDP
    Handle nav = 0;
    uint16_t tri = 0;
    bool zeroPad = false;   // a door whose link stays in a navmesh that was split: written even when it names the place already, with the unused bytes of XNDP zeroed (the Creation Kit does)
};

// Whether the Creation Kit would split a navmesh's disconnected parts when it saves: only when every edge of the navmesh is consistent. One inconsistent edge anywhere
// and it writes the whole navmesh back as it is, disconnected parts kept. An edge (a to b of a triangle; an edge whose link bit is set is skipped) is inconsistent when
//   open_slot_shared_pair  its slot is open and another triangle has the same two vertex indices (either way round),
//   slot_without_pair      its slot names a triangle that does not have both vertex indices (or lies past the triangle count),
//   same_direction         another triangle runs the same edge in the same direction.
struct SplitBlocker {
    const char* kind = "";
    const char* rule = "";  // the navmesh integrity rule of the same finding
    uint32_t tri = 0;
    int edge = 0;
};
struct SplitGate {
    bool wouldSplit = true;
    uint64_t openSlotSharedPair = 0, slotWithoutPair = 0, sameDirection = 0;  // edges, each counted from the triangle it belongs to
    std::vector<SplitBlocker> first;                                           // the first few, in triangle order
};
SplitGate CheckSplitGate(const Nav& n);

// What the Creation Kit does with a navmesh that has several disconnected parts when it saves (if it splits at all, see SplitGate): the disconnected part holding triangle 0 stays,
// every other one becomes a new navmesh (in the order of its lowest triangle). Nothing is split here; this says what would be.
struct PartsReport {
    Handle nav = 0;
    SplitGate gate;
    // pieces[0] holds triangle 0 and stays (its triangles in the order the navmesh has after the others are taken out). Each other piece is a new navmesh: its triangles in the order
    // a depth-first walk from its lowest triangle reaches them (neighbour slots in edge order).
    std::vector<std::vector<uint32_t>> pieces;
    // Per disconnected part the vertices (original indices) of the navmesh it becomes: for the one that stays the used ones, the unused ones taken out (see the cpp),
    // for a new one in order of first use by its triangles.
    std::vector<std::vector<uint32_t>> vertices;
};

// The disconnected parts of a navmesh and what the Creation Kit makes of them when it saves: false when there is one. Does not look at the gate.
bool MakePartsReport(Handle h, const Nav& n, PartsReport* out);

// Removes edge link `idx` from a navmesh: the triangle edges that name it lose the link bit and are open, the last entry of the table moves into the
// hole (the triangles that named it follow). The rule every link removal in the tools follows.
void RemoveEdgeLink(Nav& n, size_t idx);

// What the Creation Kit does to a clockwise triangle when it saves, to one triangle: swaps entries 0 and 1 (the first two vertices, the first two
// neighbour slots with their link bits, the cover fields of edges 0 and 1, each turned by TurnedCover); slot 2, link bit 2 and the other bits stay.
void TurnTriangleCk(Tri& t);
// A 6-bit edge cover field as the Creation Kit rewrites it when the edge's direction turns: a nibble N (bits 0-3) that stays and a 2-bit S (bits 4-5) whose
// values 1 and 2 trade places, cleared when N is 0 or 1.
uint32_t TurnedCover(uint32_t field);

struct Outcome {
    bool noNavmeshes = false;           // the cell has none: nothing was done
    std::map<Handle, Nav> navs;         // the navmeshes as they are now (every one in play)
    std::set<Handle> changed;           // those that differ from the input
    std::set<Handle> cellNavs;          // those of the finalized cell
    std::set<Handle> infoRebuild;       // those whose info entry is rebuilt: the cell's, those that lost or gained a portal, the changed
    std::vector<DoorWanted> doors;      // the XNDP each door in play should end with
    std::vector<SplitPoint> splits;     // T-junction splits found (done when Options::split != 0)
    std::vector<OneWayLink> oneWay;     // stale portals that had no partner on the other side
    std::vector<Handle> markerOnNoNav;  // doors whose marker lies on no navmesh of the cell
    std::vector<PartsReport> parts; // navmeshes with more than one disconnected part (triangles joined by shared vertex pairs)
    std::vector<Handle> emptyElsewhere; // navmeshes with no triangles that the output plugin does not hold: left alone
    std::vector<Handle> emptied;        // navmeshes with no triangles (of the cell and its neighbours): with emptyNavs != 0 they are deleted and no navmesh links to them
    std::vector<std::pair<Handle, uint32_t>> clockwise;      // clockwise triangles (navmesh, index) of the navmeshes written
    std::vector<std::pair<Handle, uint32_t>> clockwiseTurned;  // those among them that were turned over (clockwise = 1 and the observed case)
    std::vector<Handle> restoredOrder;  // navmeshes whose link tables only came out in another order: kept as they were
    std::vector<std::string> notes;
};

// Finalizes one cell: strip, portals, grid, doors, save-time rules.
Outcome FinalizeCell(const World& w, Handle cell, const Options& opt);

// --- the triangle grid and what is read from it ----------------------------------------------------------------------

// Rebuilds a navmesh's grid (bounds, divisor, size, cells). Zero triangles: no grid (divisor 0, empty bounds).
void BuildGrid(Nav* n, bool safe);
// The cover list: ascending triangle indices not flagged 0x20 with a cover bit other than the lowest of each cover value.
std::vector<uint16_t> CoverList(const Nav& n);
// The triangle a point lies on (a door marker), by the grid: the grid cell of the point, triangles not flagged 0x20
// that contain it in x, y with the point at most 180 above and 64 below the surface; the smallest height difference,
// the first one with -40 < dz <= 40 at once (the window is -64 < dz <= 180). -1: none.
int FindTriangleAt(const Nav& n, V3 p);
// The disconnected parts of a navmesh: triangles joined through a shared pair of vertex indices (neighbour slots and edge links play no part).
// Ordered by lowest triangle index, so the first holds triangle 0.
std::vector<std::vector<uint32_t>> DisconnectedParts(const Nav& n);

// --- the navmesh info map (NAVI.NVMI) --------------------------------------------------------------------------------

struct Nvmi {
    Handle nav = 0;
    uint32_t flags = 0;  // 0x08 no triangles, 0x20 has bounds, 0x40 road marker
    float approx[3] = {0, 0, 0};
    float pct = 0;
    std::vector<Handle> edge, prefEdge;
    std::vector<std::pair<uint32_t, Handle>> doors;  // crc, door
    bool hasIsland = false;
    Bytes island;  // when hasIsland: min xyz, max xyz, triangle count, triangles, vertex count, vertices (as stored)
    uint32_t crc = 0;
    Handle world = 0;  // 0: an interior cell (cell below)
    Handle cell = 0;
    int16_t gy = 0, gx = 0;
    bool operator==(const Nvmi& o) const;
};

// What an info entry's links and bounds need to know about the rest of the world.
struct NviContext {
    std::function<bool(Handle)> hasInfo;  // a navmesh that is live and has an info of its own
};

// The indexes of a navmesh that name nothing (a vertex, a neighbour triangle, an edge link or a door link triangle past its table), as text.
std::vector<std::string> IndexProblems(const Nav& n);

// Builds the entry (without bounds: hasIsland is false; the caller sets it from ComputeBounds). The flags carry the
// road marker bit 0x40 of `oldFlags`.
Nvmi BuildNvmi(Handle id, const Nav& n, uint32_t oldFlags, float oldPct, const NviContext& ctx);

bool ParseNvmi(const uint8_t* d, size_t n, const std::function<Handle(uint32_t)>& handleOf, Nvmi* out, std::string* why);
bool SerializeNvmi(const Nvmi& e, const std::function<bool(Handle, uint32_t*)>& stored, Bytes* out, std::string* why);

// Island bounds of the navmeshes of one cell, in array order.
struct BoundsResult {
    enum Kind { None, Box, Overlap } kind = None;  // Overlap: the navmeshes overlap: the island outline is not computed
    V3 lo, hi;
};
std::vector<BoundsResult> ComputeBounds(const std::vector<const Nav*>& cellNavs);
// A box-only island section (min, max, no triangles, no vertices).
Bytes BoxIsland(V3 lo, V3 hi);

}  // namespace skqe::edit::navfin
