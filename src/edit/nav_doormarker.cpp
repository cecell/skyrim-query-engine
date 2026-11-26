// Door markers after a navmesh is dropped: see nav_doormarker.h.
#include "edit/nav_doormarker.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <set>
#include <unordered_map>

#include "edit/nav_integrity.h"
#include "nif/nif_lib.h"
#include "nif/nif_source.h"
#include "pattern_value.h"

namespace skqe::edit::navmark {

namespace {

// Two lengths closer than this are the same (touching is not intersecting).
constexpr double kEps = 1e-7;

double Hypot(double a, double b) { return std::sqrt(a * a + b * b); }

}  // namespace

// ============================================================================================================
// The landscape
// ============================================================================================================

bool DecodeVhgt(float offset, const uint8_t* deltas, size_t count, std::vector<float>* heights) {
    if (count < static_cast<size_t>(kLandVerts) * kLandVerts) return false;
    heights->assign(static_cast<size_t>(kLandVerts) * kLandVerts, 0.0f);
    double colRun = 0;  // the running sum down the first column
    for (int r = 0; r < kLandVerts; ++r) {
        double run = 0;
        for (int c = 0; c < kLandVerts; ++c) {
            const double d = static_cast<int8_t>(deltas[static_cast<size_t>(r) * kLandVerts + c]);
            if (c == 0) {
                colRun += d;
                run = colRun;
            } else {
                run += d;
            }
            (*heights)[static_cast<size_t>(r) * kLandVerts + c] = static_cast<float>((static_cast<double>(offset) + run) * 8.0);
        }
    }
    return true;
}

void HeightField::Add(int gx, int gy, std::vector<float> heights) {
    if (heights.size() != static_cast<size_t>(kLandVerts) * kLandVerts) return;
    cells_[{gx, gy}] = std::move(heights);
}

// A point's height is read from the triangle it lies in. Each 128 x 128 quad is cut along the diagonal from its
// south-west corner (c, r) to its north-east corner (c+1, r+1). (The cut direction is an assumption: the plugin
// data does not say, and the two readings differ by a few units on a steep quad.)
bool HeightField::HeightAt(double x, double y, double* z) const {
    if (!std::isfinite(x) || !std::isfinite(y)) return false;
    const int gx = static_cast<int>(std::floor(x / kLandCell)), gy = static_cast<int>(std::floor(y / kLandCell));
    auto it = cells_.find({gx, gy});
    if (it == cells_.end()) return false;
    const std::vector<float>& h = it->second;
    const double u = (x - gx * kLandCell) / kLandSpacing, v = (y - gy * kLandCell) / kLandSpacing;
    int c = static_cast<int>(std::floor(u)), r = static_cast<int>(std::floor(v));
    c = std::min(std::max(c, 0), kLandVerts - 2);
    r = std::min(std::max(r, 0), kLandVerts - 2);
    const double fu = u - c, fv = v - r;
    auto at = [&](int cc, int rr) { return static_cast<double>(h[static_cast<size_t>(rr) * kLandVerts + cc]); };
    const double h00 = at(c, r), h10 = at(c + 1, r), h01 = at(c, r + 1), h11 = at(c + 1, r + 1);
    if (fu >= fv)
        *z = h00 + fu * (h10 - h00) + fv * (h11 - h10);  // the south-east triangle
    else
        *z = h00 + fv * (h01 - h00) + fu * (h11 - h01);  // the north-west triangle
    return true;
}

// ============================================================================================================
// Oriented boxes
// ============================================================================================================

void Obb::Corners(double out[8][3]) const {
    for (int i = 0; i < 8; ++i)
        for (int a = 0; a < 3; ++a) {
            double v = c[a];
            for (int k = 0; k < 3; ++k) v += ax[k][a] * h[k] * (((i >> k) & 1) ? 1.0 : -1.0);
            out[i][a] = v;
        }
}

double Obb::MinZ() const { return c[2] - (std::fabs(ax[0][2]) * h[0] + std::fabs(ax[1][2]) * h[1] + std::fabs(ax[2][2]) * h[2]); }
double Obb::MaxZ() const { return c[2] + (std::fabs(ax[0][2]) * h[0] + std::fabs(ax[1][2]) * h[1] + std::fabs(ax[2][2]) * h[2]); }

// The game's angles turn clockwise seen from the tip of the axis (a heading of +90 degrees faces east, +x), so the
// matrices below are the right-handed ones of the negated angles. The order is x, then y, then z: m = Rz * Ry * Rx.
// Only the heading (z) is certain; a tilt about x or y with a heading as well follows the same order.
void RotationMatrix(V3 rot, double m[3][3]) {
    const double ax = -static_cast<double>(rot.x), ay = -static_cast<double>(rot.y), az = -static_cast<double>(rot.z);
    const double cx = std::cos(ax), sx = std::sin(ax), cy = std::cos(ay), sy = std::sin(ay), cz = std::cos(az), sz = std::sin(az);
    const double rx[3][3] = {{1, 0, 0}, {0, cx, -sx}, {0, sx, cx}};
    const double ry[3][3] = {{cy, 0, sy}, {0, 1, 0}, {-sy, 0, cy}};
    const double rz[3][3] = {{cz, -sz, 0}, {sz, cz, 0}, {0, 0, 1}};
    double t[3][3];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
            t[i][j] = 0;
            for (int k = 0; k < 3; ++k) t[i][j] += ry[i][k] * rx[k][j];
        }
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
            m[i][j] = 0;
            for (int k = 0; k < 3; ++k) m[i][j] += rz[i][k] * t[k][j];
        }
}

Obb MakeObb(const int16_t obnd[6], V3 pos, V3 rot, double scale, const std::string& ref) {
    const double box[6] = {static_cast<double>(obnd[0]), static_cast<double>(obnd[1]), static_cast<double>(obnd[2]),
                           static_cast<double>(obnd[3]), static_cast<double>(obnd[4]), static_cast<double>(obnd[5])};
    return MakeObbBox(box, pos, rot, scale, ref);
}

Obb MakeObbBox(const double box[6], V3 pos, V3 rot, double scale, const std::string& ref) {
    Obb b;
    b.ref = ref;
    double m[3][3];
    RotationMatrix(rot, m);
    double lc[3];
    for (int a = 0; a < 3; ++a) {
        const double lo = box[a], hi = box[a + 3];
        lc[a] = (lo + hi) * 0.5 * scale;
        b.h[a] = std::fabs(hi - lo) * 0.5 * std::fabs(scale);
    }
    const double p[3] = {pos.x, pos.y, pos.z};
    for (int a = 0; a < 3; ++a) {
        b.c[a] = p[a];
        for (int k = 0; k < 3; ++k) b.c[a] += m[a][k] * lc[k];
        for (int k = 0; k < 3; ++k) b.ax[k][a] = m[a][k];
    }
    return b;
}

namespace {

const int kEdges[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};

struct P2 {
    double x, y;
};

double Cross(const P2& o, const P2& a, const P2& b) { return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x); }

double DistToSegment(P2 p, P2 a, P2 b) {
    const double dx = b.x - a.x, dy = b.y - a.y;
    const double l2 = dx * dx + dy * dy;
    double t = l2 > 0 ? ((p.x - a.x) * dx + (p.y - a.y) * dy) / l2 : 0;
    t = std::min(std::max(t, 0.0), 1.0);
    return Hypot(p.x - (a.x + t * dx), p.y - (a.y + t * dy));
}

// The distance from p to the convex hull of the points (0 when p is inside).
double DistToHull(P2 p, std::vector<P2> pts) {
    if (pts.empty()) return INFINITY;
    std::sort(pts.begin(), pts.end(), [](const P2& a, const P2& b) { return a.x != b.x ? a.x < b.x : a.y < b.y; });
    pts.erase(std::unique(pts.begin(), pts.end(), [](const P2& a, const P2& b) { return a.x == b.x && a.y == b.y; }), pts.end());
    if (pts.size() == 1) return Hypot(p.x - pts[0].x, p.y - pts[0].y);
    std::vector<P2> hull(pts.size() * 2);
    size_t k = 0;
    for (size_t i = 0; i < pts.size(); ++i) {
        while (k >= 2 && Cross(hull[k - 2], hull[k - 1], pts[i]) <= 0) --k;
        hull[k++] = pts[i];
    }
    for (size_t i = pts.size() - 1, t = k + 1; i > 0; --i) {
        while (k >= t && Cross(hull[k - 2], hull[k - 1], pts[i - 1]) <= 0) --k;
        hull[k++] = pts[i - 1];
    }
    hull.resize(k - 1);
    if (hull.size() <= 1) return Hypot(p.x - pts[0].x, p.y - pts[0].y);
    if (hull.size() == 2) return DistToSegment(p, hull[0], hull[1]);
    bool inside = true;
    double best = INFINITY;
    for (size_t i = 0; i < hull.size(); ++i) {
        const P2& a = hull[i];
        const P2& b = hull[(i + 1) % hull.size()];
        if (Cross(a, b, p) < 0) inside = false;
        best = std::min(best, DistToSegment(p, a, b));
    }
    return inside ? 0.0 : best;
}

// The distance from (cx, cy) to the box's slice at height z (infinity when the plane misses the box).
double SliceDistance(const double corners[8][3], double cx, double cy, double z) {
    std::vector<P2> pts;
    for (const auto& e : kEdges) {
        const double* a = corners[e[0]];
        const double* b = corners[e[1]];
        const double da = a[2] - z, db = b[2] - z;
        if (da == 0 && db == 0) {
            pts.push_back({a[0], a[1]});
            pts.push_back({b[0], b[1]});
        } else if ((da <= 0 && db >= 0) || (da >= 0 && db <= 0)) {
            const double t = da / (da - db);
            pts.push_back({a[0] + t * (b[0] - a[0]), a[1] + t * (b[1] - a[1])});
        }
    }
    return DistToHull({cx, cy}, std::move(pts));
}

}  // namespace

// The slice's distance g(z) is convex in z (a distance to a convex set that varies linearly with z), so the z where it
// is smallest is found by a ternary search, and the two ends of the z range where g < r by a bisection each side.
bool ZRangeInPrism(const Obb& b, double cx, double cy, double r, double* lo, double* hi) {
    double corners[8][3];
    b.Corners(corners);
    double zmin = corners[0][2], zmax = corners[0][2];
    for (int i = 1; i < 8; ++i) {
        zmin = std::min(zmin, corners[i][2]);
        zmax = std::max(zmax, corners[i][2]);
    }
    auto g = [&](double z) { return SliceDistance(corners, cx, cy, z); };
    auto inside = [&](double z) { return g(z) < r - kEps; };
    double a = zmin, c = zmax;
    for (int i = 0; i < 100; ++i) {
        const double m1 = a + (c - a) / 3.0, m2 = c - (c - a) / 3.0;
        if (g(m1) <= g(m2))
            c = m2;
        else
            a = m1;
    }
    double zs = (a + c) * 0.5;
    // The ends of the range are the better of the search's point and the box's own ends.
    if (inside(zmin)) zs = zmin;
    else if (inside(zmax)) zs = zmax;
    if (!inside(zs)) return false;
    double l = zmin, h = zmax;
    if (!inside(zmin)) {
        double bad = zmin, good = zs;
        for (int i = 0; i < 100; ++i) {
            const double m = (bad + good) * 0.5;
            (inside(m) ? good : bad) = m;
        }
        l = good;
    }
    if (!inside(zmax)) {
        double bad = zmax, good = zs;
        for (int i = 0; i < 100; ++i) {
            const double m = (bad + good) * 0.5;
            (inside(m) ? good : bad) = m;
        }
        h = good;
    }
    *lo = l;
    *hi = h;
    return true;
}

bool CylinderIntersectsObb(double x, double y, double z, double radius, double height, const Obb& b) {
    double lo, hi;
    if (!ZRangeInPrism(b, x, y, radius, &lo, &hi)) return false;
    return z < hi - kEps && z + height > lo + kEps;
}

double LowestFreeZ(double x, double y, double start, double radius, double height, const std::vector<Obb>& objects) {
    // Each box that meets the cylinder's footprint forbids the open range (lo - height, hi) for the cylinder's bottom.
    std::vector<std::pair<double, double>> forbidden;
    for (const Obb& o : objects) {
        double lo, hi;
        if (!ZRangeInPrism(o, x, y, radius, &lo, &hi)) continue;
        forbidden.push_back({lo - height, hi});
    }
    std::sort(forbidden.begin(), forbidden.end());
    double z = start;
    for (const auto& f : forbidden)
        if (z > f.first + kEps && z < f.second - kEps) z = f.second;
    return z;
}

// The floor of an interior: from startZ going down, the first box met. A box is met going down when its top (over the
// probe column) is at or below startZ; the highest such top is the first one met. A box that spans startZ (a wall, a
// table taller than the start) has its top above it and is not a floor.
Floor FindFloor(const std::vector<Obb>& objects, double x, double y, double startZ, double probeRadius) {
    Floor f;
    for (const Obb& o : objects) {
        double lo, hi;
        if (!ZRangeInPrism(o, x, y, probeRadius, &lo, &hi)) continue;
        if (hi > startZ + kEps) continue;
        if (!f.found || hi > f.z) {
            f.found = true;
            f.z = hi;
            f.ref = o.ref;
            f.nifCollision = o.nifCollision;
        }
    }
    return f;
}

bool NavFloorAt(const std::vector<navfin::Nav>& navs, double x, double y, double refZ, double maxDist, double* z) {
    bool found = false;
    for (const navfin::Nav& n : navs)
        for (const navfin::Tri& tr : n.tris) {
            if (tr.v[0] >= n.verts.size() || tr.v[1] >= n.verts.size() || tr.v[2] >= n.verts.size()) continue;
            const V3 &a = n.verts[tr.v[0]], &b = n.verts[tr.v[1]], &c = n.verts[tr.v[2]];
            if (!navint::PointInTriangleXY(x, y, a, b, c)) continue;
            double pz;
            if (!navint::PlaneZ(a, b, c, x, y, &pz) || std::fabs(pz - refZ) > maxDist) continue;
            const double d = std::fabs(pz - refZ);
            if (!found || d < std::fabs(*z - refZ) - kEps || (d < std::fabs(*z - refZ) + kEps && pz < *z)) *z = pz;
            found = true;
        }
    return found;
}

// ============================================================================================================
// The procedure
// ============================================================================================================

DoorFrame ComputeDoorFrame(const Obb& door, const V3* existingMarker) {
    DoorFrame f;
    f.cx = door.c[0];
    f.cy = door.c[1];
    f.baseZ = door.MinZ();
    int axis = -1;
    // Local Y first: a door faces along its local Y, so when the extents tie (a base whose bounds are all zero has no thickness to compare) the plane normal is
    // local Y, not whichever axis comes first.
    for (int k : {1, 0, 2}) {
        if (Hypot(door.ax[k][0], door.ax[k][1]) < 0.5) continue;  // an axis that points mostly up or down is not a plane normal
        if (axis < 0 || door.h[k] < door.h[axis] - kEps) axis = k;
    }
    if (axis < 0) {
        f.why = "the door has no vertical plane (every local axis of its box points up or down)";
        return f;
    }
    double nx = door.ax[axis][0], ny = door.ax[axis][1];
    const double len = Hypot(nx, ny);
    nx /= len;
    ny /= len;
    double sign = 0;
    if (existingMarker) {
        const double d = (existingMarker->x - f.cx) * nx + (existingMarker->y - f.cy) * ny;
        if (std::fabs(d) > 1.0) {
            sign = d > 0 ? 1.0 : -1.0;
            f.sideFromMarker = true;
        }
    }
    if (sign == 0) {
        // The marker sits on the plane (or there is none): the side the door's local +Y points to; when the plane
        // normal is itself local x, the positive direction of that axis.
        double fx = door.ax[1][0], fy = door.ax[1][1];
        const double d = fx * nx + fy * ny;
        sign = d < -0.1 ? -1.0 : 1.0;
    }
    f.nx = nx * sign;
    f.ny = ny * sign;
    f.ok = true;
    return f;
}

bool RegistersOnLiveNav(const std::vector<navfin::Nav>& navs, V3 p) {
    const int32_t gx = static_cast<int32_t>(std::floor(p.x / 4096.0f)), gy = static_cast<int32_t>(std::floor(p.y / 4096.0f));
    for (const navfin::Nav& n0 : navs) {
        if (n0.exterior && (n0.gx != gx || n0.gy != gy)) continue;  // finalize looks at the navmeshes of the marker's cell
        navfin::Nav tmp;
        const navfin::Nav* n = &n0;
        if (n0.cells.empty() && !n0.tris.empty()) {
            tmp = n0;
            navfin::BuildGrid(&tmp, false);
            n = &tmp;
        }
        if (navfin::FindTriangleAt(*n, p) >= 0) return true;
    }
    return false;
}

std::string RangeText(const Params& pr) {
    char b[48];
    std::snprintf(b, sizeof(b), "%g", pr.step * pr.maxSteps);
    return b;
}

Result PlaceDoorMarker(const Obb& door, const V3* existingMarker, const Scene& scene, const std::vector<navfin::Nav>& navsIn, const Params& pr) {
    Result R;
    R.frame = ComputeDoorFrame(door, existingMarker);
    std::vector<navfin::Nav> navs = navsIn;
    for (navfin::Nav& n : navs)
        if (n.cells.empty() && !n.tris.empty()) navfin::BuildGrid(&n, false);
    if (pr.stopIfFine && existingMarker && RegistersOnLiveNav(navs, *existingMarker)) {
        R.alreadyFine = true;
        R.pos = *existingMarker;
        return R;
    }
    if (!R.frame.ok) {
        R.reason = "manual_door_plane";
        R.detail = R.frame.why;
        return R;
    }
    const DoorFrame& f = R.frame;
    double prevH = f.baseZ;
    for (int k = 1; k <= pr.maxSteps; ++k) {
        StepTrace t;
        t.step = k;
        t.x = f.cx + f.nx * pr.step * k;
        t.y = f.cy + f.ny * pr.step * k;
        // 1. The Highest Z Pos at the new position.
        double start;
        Floor floor;
        bool floorFromNav = false;
        if (scene.land) {
            if (!scene.land->HeightAt(t.x, t.y, &start)) {
                t.outcome = "no_land";
                R.trace.push_back(t);
                continue;
            }
        } else {
            // An interior: no landscape. From the door's z going down, the first placed reference with collision is the floor.
            const double doorZ = scene.hasDoorZ ? scene.doorZ : f.baseZ;
            floor = FindFloor(scene.objects, t.x, t.y, doorZ + pr.floorSearchUp, pr.floorProbeRadius);
            if (!floor.found) {
                // No collision box is met going down. A mesh whose one collision object holds floor and walls together (cave, mine and ruin
                // kit pieces) has a box that reaches over the room, so it is never "met": the live navmesh is the walkable surface there.
                double nz;
                if (NavFloorAt(navs, t.x, t.y, doorZ, pr.navDz, &nz)) {
                    floor.found = true;
                    floor.z = nz;
                    floorFromNav = true;
                }
            }
            if (!floor.found) {
                // A collision object whose footprint holds the point and reaches below the search's start (a kit piece: floor, walls and ceiling in one
                // object) is a floor there even though no box is "met" going down: the step has a floor and no live navmesh on it. Only a column with
                // nothing over it at all is "no_floor".
                bool covered = false;
                for (const Obb& o : scene.objects) {
                    double lo, hi;
                    if (ZRangeInPrism(o, t.x, t.y, pr.floorProbeRadius, &lo, &hi) && lo < doorZ + pr.floorSearchUp - kEps) {
                        covered = true;
                        break;
                    }
                }
                t.outcome = covered ? "no_navmesh" : "no_floor";
                R.trace.push_back(t);
                continue;
            }
            start = floor.z;
            t.floorRef = floor.ref;
            t.floorSource = floorFromNav ? "navmesh" : floor.nifCollision ? "nif" : "obnd";
        }
        // With the floor from the navmesh, a box that contains the floor surface (reaches below it and above it over the marker's
        // footprint) is the floor piece itself, one object for floor, walls and ceiling: it neither lifts the marker nor blocks it.
        const std::vector<Obb>* objs = &scene.objects;
        std::vector<Obb> others;
        if (floorFromNav) {
            for (const Obb& o : scene.objects) {
                double lo, hi;
                if (ZRangeInPrism(o, t.x, t.y, pr.radius, &lo, &hi) && lo < floor.z - 2.0 && hi > floor.z + kEps) continue;
                others.push_back(o);
            }
            objs = &others;
        }
        const double H = LowestFreeZ(t.x, t.y, start, pr.searchRadius >= 0 ? pr.searchRadius : pr.radius, pr.searchHeight >= 0 ? pr.searchHeight : pr.height, *objs);
        t.hasZ = true;
        t.highestZ = H;
        const double prev = prevH;
        prevH = H;
        // 2. A triangle of a live navmesh under or over the point, its plane within navDz of H.
        bool navOk = false;
        for (const navfin::Nav& n : navs) {
            for (const navfin::Tri& tr : n.tris) {
                if (tr.v[0] >= n.verts.size() || tr.v[1] >= n.verts.size() || tr.v[2] >= n.verts.size()) continue;
                const V3 &a = n.verts[tr.v[0]], &b = n.verts[tr.v[1]], &c = n.verts[tr.v[2]];
                if (!navint::PointInTriangleXY(t.x, t.y, a, b, c)) continue;
                double pz;
                if (!navint::PlaneZ(a, b, c, t.x, t.y, &pz)) continue;
                if (std::fabs(pz - H) <= pr.navDz) {
                    navOk = true;
                    break;
                }
            }
            if (navOk) break;
        }
        if (!navOk) {
            t.outcome = "no_navmesh";
            R.trace.push_back(t);
            continue;
        }
        // 3. The ground did not jump.
        if (std::fabs(H - prev) > pr.jumpLimit) {
            t.outcome = "jump";
            R.trace.push_back(t);
            continue;
        }
        // 4. The marker on top of the Highest Z Pos; 5. one raise when something intersects.
        double z = H;
        auto blocked = [&](double zz) {
            for (const Obb& o : *objs)
                if (CylinderIntersectsObb(t.x, t.y, zz, pr.radius, pr.height, o)) return true;
            return false;
        };
        if (blocked(z)) {
            z += pr.raise;
            if (blocked(z)) {
                t.outcome = "blocked";
                R.trace.push_back(t);
                continue;
            }
        }
        // 6. Finalize's door search must find a triangle for the marker as it will be stored (float32).
        const V3 at{static_cast<float>(t.x), static_cast<float>(t.y), static_cast<float>(z)};
        if (!RegistersOnLiveNav(navs, at)) {
            t.outcome = "no_door_triangle";
            R.trace.push_back(t);
            continue;
        }
        t.outcome = "placed";
        R.trace.push_back(t);
        R.placed = true;
        R.pos = at;
        R.floorRef = t.floorRef;
        R.floorSource = t.floorSource;
        R.rotZ = static_cast<float>(std::atan2(f.nx, f.ny));  // facing away from the door: heading 0 faces +y, +90 degrees faces +x
        R.steps = k;
        return R;
    }
    // The range is the search's own, step x maxSteps measured out from the door's front. Two refusals name it, and they differ in what was missing:
    //  - no_floor_in_range: not one step has a floor (no collision object over the point, no live navmesh surface at the door's height, outside no land);
    //  - no_live_navmesh_in_range: floors exist, but not one step has a live navmesh (the dropped one is not live) under the point at the floor's height.
    if (pr.maxSteps > 0 && static_cast<int>(R.trace.size()) == pr.maxSteps) {
        size_t noFloor = 0, noNav = 0;
        for (const StepTrace& t : R.trace) {
            if (t.outcome == "no_floor" || t.outcome == "no_land") ++noFloor;
            else if (t.outcome == "no_navmesh") ++noNav;
        }
        const std::string steps = std::to_string(pr.maxSteps) + " steps of " + std::to_string(static_cast<int>(pr.step)) + " units";
        if (noFloor == R.trace.size()) {
            R.reason = "no_floor_in_range";
            R.detail = "no floor within " + RangeText(pr) + " units in front of the door: no collision object over the point and no live navmesh surface at the door's height (outside, no land) in any of the " + steps +
                       ", so no marker is placed";
            return R;
        }
        if (noFloor + noNav == R.trace.size()) {
            R.reason = "no_live_navmesh_in_range";
            R.detail = "no live navmesh within " + RangeText(pr) + " units in front of the door: there is a floor, but in none of the " + steps + " does a live navmesh (not the dropped one) lie under the point at the floor's height, so no marker is placed";
            return R;
        }
    }
    R.reason = "no_step_qualified";
    R.detail = "none of the " + std::to_string(pr.maxSteps) + " steps (" + std::to_string(static_cast<int>(pr.step * pr.maxSteps)) + " units) qualified";
    return R;
}

// ============================================================================================================
// Reading a load order
// ============================================================================================================

namespace {

std::string Lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

struct Key {
    std::string owner;  // lower case
    uint32_t obj = 0;
    bool ok = false;
};

Key ParseKey(const std::string& text) {
    Key k;
    const size_t colon = text.rfind(':');
    if (colon == std::string::npos || colon + 1 >= text.size()) return k;
    uint32_t v = 0;
    for (size_t i = colon + 1; i < text.size(); ++i) {
        const char c = text[i];
        int d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else return k;
        v = v * 16 + static_cast<uint32_t>(d);
    }
    k.owner = Lower(text.substr(0, colon));
    k.obj = v & 0x00FFFFFFu;
    k.ok = true;
    return k;
}

std::string KeyText(const Key& k) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "%06x", k.obj);
    return k.owner + ":" + buf;
}

struct PlugInfo {
    const Plugin* p = nullptr;
    std::string nameLow;
    std::vector<std::string> mastersLow;
    // The stored FormID of a key in this plugin (the master index in the high byte); false when the plugin cannot name its owner.
    bool Stored(const Key& k, uint32_t* out) const {
        if (k.owner == nameLow) {
            *out = (static_cast<uint32_t>(mastersLow.size()) << 24) | k.obj;
            return true;
        }
        for (size_t i = 0; i < mastersLow.size(); ++i)
            if (mastersLow[i] == k.owner) {
                *out = (static_cast<uint32_t>(i) << 24) | k.obj;
                return true;
            }
        return false;
    }
};

std::vector<PlugInfo> Infos(const std::vector<const Plugin*>& order) {
    std::vector<PlugInfo> v;
    for (const Plugin* p : order) {
        PlugInfo i;
        i.p = p;
        i.nameLow = Lower(p->nameUtf8());
        for (const std::string& m : p->mastersUtf8()) i.mastersLow.push_back(Lower(m));
        v.push_back(std::move(i));
    }
    return v;
}

struct Won {
    size_t plugin = 0;
    const Record* rec = nullptr;
};

// The last plugin of the order that holds the record (a deleted copy included: the caller looks at the flags).
bool Winner(const std::vector<PlugInfo>& infos, const Key& k, Won* out) {
    bool found = false;
    for (size_t i = 0; i < infos.size(); ++i) {
        uint32_t stored;
        if (!infos[i].Stored(k, &stored)) continue;
        const Record* r = infos[i].p->Find(stored);
        if (r) {
            out->plugin = i;
            out->rec = r;
            found = true;
        }
    }
    return found;
}

double Num(const Value* v, double dflt = 0) {
    if (!v) return dflt;
    if (v->kind() == Value::Kind::Float) return v->AsFloat();
    if (v->kind() == Value::Kind::Int) return static_cast<double>(v->AsInt());
    return dflt;
}

std::vector<Field> FieldsOf(const Plugin& p, const Record& r, std::initializer_list<const char*> sigs) {
    std::set<std::string> want;
    for (const char* s : sigs) want.insert(s);
    const Plugin::SigFilter filter = [&want](const std::string& s) { return want.count(s) != 0; };
    return p.Fields(r, nullptr, &filter);
}

const Value* FieldValue(const std::vector<Field>& fs, const char* sig) {
    for (const Field& f : fs)
        if (f.sig == sig) return &f.value;
    return nullptr;
}

bool HexBytes(const std::string& s, std::vector<uint8_t>* out) {
    size_t i = (!s.empty() && s[0] == '#') ? 1 : 0;
    if ((s.size() - i) % 2) return false;
    out->clear();
    auto hv = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
    for (; i < s.size(); i += 2) {
        const int a = hv(s[i]), b = hv(s[i + 1]);
        if (a < 0 || b < 0) return false;
        out->push_back(static_cast<uint8_t>(a * 16 + b));
    }
    return true;
}

// Base types whose references are solid things a marker can stand in.
bool SolidType(const std::string& t) {
    static const std::set<std::string> kSolid = {"STAT", "SCOL", "MSTT", "FURN", "CONT", "DOOR", "TREE", "ACTI", "ALCH", "AMMO", "ARMO",
                                                 "BOOK", "INGR", "KEYM", "MISC", "SCRL", "SLGM", "WEAP", "FLOR"};
    return kSolid.count(t) != 0;
}

// Marker bases: the editor's helper objects. Their boxes are not shapes. By editor id (lower case): the known
// prefixes, and any name ending in "marker".
bool MarkerEdid(const std::string& edidLow) {
    static const char* const kPrefix[] = {"xmarker", "cocmarker", "furnituremarker", "animinteractionmarker", "critterlandingmarker", "donotplace", "mapmarker"};
    for (const char* p : kPrefix)
        if (edidLow.compare(0, std::strlen(p), p) == 0) return true;
    const std::string tail = "marker";
    return edidLow.size() >= tail.size() && edidLow.compare(edidLow.size() - tail.size(), tail.size(), tail) == 0;
}

struct BaseFacts {
    bool found = false, solid = false, marker = false, zeroBox = false;
    int16_t obnd[6] = {0, 0, 0, 0, 0, 0};
    std::string model;  // MODL: relative to Meshes
};

// The landscape of the cells gx0..gx1 x gy0..gy1 of a world into out->land. A cell the world has no LAND for takes the
// parent world's, when the world says it uses its land data (a city worldspace over the open world).
void ReadLand(const std::vector<PlugInfo>& infos, const Key& world, int gx0, int gx1, int gy0, int gy1, int depth, Gathered* out) {
    struct CellFacts {
        bool grid = false;
        int gx = 0, gy = 0;
    };
    std::map<std::string, CellFacts> cells;
    std::set<std::string> wanted;
    for (const PlugInfo& pi : infos) {
        uint32_t worldStored;
        if (!pi.Stored(world, &worldStored)) continue;
        for (const Record& r : pi.p->records()) {
            if (r.type != "CELL" || r.parent != worldStored || (r.flags & (0x20 | 0x400))) continue;
            const std::string key = Lower(pi.p->FormKey(r.formId));
            CellFacts& cf = cells[key];
            const std::vector<Field> fs = FieldsOf(*pi.p, r, {"XCLC"});
            const Value* x = FieldValue(fs, "XCLC");
            if (x && x->kind() == Value::Kind::Map && x->Find("x") && x->Find("y")) {
                cf.grid = true;
                cf.gx = static_cast<int>(Num(x->Find("x")));
                cf.gy = static_cast<int>(Num(x->Find("y")));
            }
        }
    }
    for (const auto& [key, cf] : cells)
        if (cf.grid && cf.gx >= gx0 && cf.gx <= gx1 && cf.gy >= gy0 && cf.gy <= gy1) wanted.insert(key);
    out->stats.landWanted += wanted.size();
    std::vector<std::set<uint32_t>> sets(infos.size());
    for (size_t i = 0; i < infos.size(); ++i)
        for (const std::string& k : wanted) {
            const Key kk = ParseKey(k);
            uint32_t st;
            if (kk.ok && infos[i].Stored(kk, &st)) sets[i].insert(st);
        }
    std::map<std::string, std::vector<Won>> land;  // cell key -> every plugin's LAND, in load order
    for (size_t i = 0; i < infos.size(); ++i) {
        if (sets[i].empty()) continue;
        for (const Record& r : infos[i].p->records()) {
            if (r.type != "LAND" || !sets[i].count(r.parent)) continue;
            land[Lower(infos[i].p->FormKey(r.parent))].push_back({i, &r});
        }
    }
    // The last copy that has a height map: a later copy that only changes other subrecords (normals, colours) does not
    // flatten the cell.
    for (const auto& [ck, copies] : land) {
        const CellFacts& cf = cells[ck];
        if (out->land.Has(cf.gx, cf.gy)) continue;
        for (size_t k = copies.size(); k-- > 0;) {
            const Won& w = copies[k];
            if (w.rec->flags & 0x20) break;
            const std::vector<Field> fs = FieldsOf(*infos[w.plugin].p, *w.rec, {"VHGT"});
            const Value* v = FieldValue(fs, "VHGT");
            const Value* anchor = v && v->kind() == Value::Kind::Map ? v->Find("anchor") : nullptr;
            const Value* deltas = v && v->kind() == Value::Kind::Map ? v->Find("deltas") : nullptr;
            std::vector<uint8_t> bytes;
            std::vector<float> heights;
            if (!anchor || !deltas || !deltas->IsString() || !HexBytes(deltas->AsString(), &bytes) ||
                !DecodeVhgt(static_cast<float>(Num(anchor)), bytes.data(), bytes.size(), &heights))
                continue;
            out->land.Add(cf.gx, cf.gy, std::move(heights));
            ++out->stats.landCells;
            break;
        }
    }
    // Positions of the range still without land: the parent world, when this one uses its land.
    bool missing = false;
    for (int y = gy0; y <= gy1 && !missing; ++y)
        for (int x = gx0; x <= gx1; ++x)
            if (!out->land.Has(x, y)) {
                missing = true;
                break;
            }
    if (!missing || depth >= 3) return;
    Won ww;
    if (!Winner(infos, world, &ww) || (ww.rec->flags & 0x20)) return;
    const std::vector<Field> fs = FieldsOf(*infos[ww.plugin].p, *ww.rec, {"WNAM", "PNAM"});
    const Value* wnam = FieldValue(fs, "WNAM");
    const Value* pnam = FieldValue(fs, "PNAM");
    if (!wnam || !wnam->IsString() || !pnam || pnam->kind() != Value::Kind::List) return;
    bool useLand = false;
    for (const Value& f : pnam->Items())
        if (f.IsString() && f.AsString() == "Use Land Data") useLand = true;
    const Key parent = ParseKey(wnam->AsString());
    if (useLand && parent.ok) ReadLand(infos, parent, gx0, gx1, gy0, gy1, depth + 1, out);
}

}  // namespace

bool Gather(const std::vector<const Plugin*>& order, const GatherArea& area, const GatherOptions& opt, Gathered* out, std::string* err) {
    const std::vector<PlugInfo> infos = Infos(order);
    const Key world = ParseKey(area.worldKey);
    const Key interiorCell = ParseKey(area.cellKey);
    if (area.interior ? !interiorCell.ok : !world.ok) {
        if (err) *err = area.interior ? "gather: the interior needs cellKey (Owner.esm:XXXXXX)" : "gather: the exterior needs worldKey (Owner.esm:XXXXXX)";
        return false;
    }
    const Key ignore = ParseKey(opt.ignoreRef);
    std::set<std::string> excludedNavs;
    for (const std::string& s : opt.excludeNavs) {
        const Key k = ParseKey(s);
        if (k.ok) excludedNavs.insert(KeyText(k));
    }

    // --- the cells --------------------------------------------------------------------------------------------------
    struct CellFacts {
        bool grid = false, persistent = false;
        int gx = 0, gy = 0;
    };
    std::map<std::string, CellFacts> cells;  // exterior cells of the world, by lower key
    std::set<std::string> objectCells, landCells;
    const double kObjectMargin = 4096.0;
    int ox0 = 0, ox1 = -1, oy0 = 0, oy1 = -1, lx0 = 0, lx1 = -1, ly0 = 0, ly1 = -1;
    if (!area.interior) {
        auto cellOf = [](double v) { return static_cast<int>(std::floor(v / kLandCell)); };
        lx0 = cellOf(area.x0), lx1 = cellOf(area.x1), ly0 = cellOf(area.y0), ly1 = cellOf(area.y1);
        ox0 = cellOf(area.x0 - kObjectMargin), ox1 = cellOf(area.x1 + kObjectMargin);
        oy0 = cellOf(area.y0 - kObjectMargin), oy1 = cellOf(area.y1 + kObjectMargin);
        for (const PlugInfo& pi : infos) {
            uint32_t worldStored;
            if (!pi.Stored(world, &worldStored)) continue;
            for (const Record& r : pi.p->records()) {
                if (r.type != "CELL" || r.parent != worldStored) continue;
                const std::string key = Lower(pi.p->FormKey(r.formId));
                CellFacts& cf = cells[key];
                if (r.flags & 0x400) cf.persistent = true;
                if (r.flags & 0x20) continue;
                const std::vector<Field> fs = FieldsOf(*pi.p, r, {"XCLC"});
                const Value* x = FieldValue(fs, "XCLC");
                if (x && x->kind() == Value::Kind::Map && x->Find("x") && x->Find("y")) {
                    cf.grid = true;
                    cf.gx = static_cast<int>(Num(x->Find("x")));
                    cf.gy = static_cast<int>(Num(x->Find("y")));
                }
            }
        }
        for (const auto& [key, cf] : cells) {
            if (cf.persistent) {
                objectCells.insert(key);
                continue;
            }
            if (!cf.grid) continue;
            if (cf.gx >= ox0 && cf.gx <= ox1 && cf.gy >= oy0 && cf.gy <= oy1) objectCells.insert(key);
            if (cf.gx >= lx0 && cf.gx <= lx1 && cf.gy >= ly0 && cf.gy <= ly1) landCells.insert(key);
        }
    } else {
        objectCells.insert(KeyText(interiorCell));
    }
    out->stats.cellsRead = objectCells.size();

    // The stored parent FormIDs of a set of cells, per plugin.
    auto parentSets = [&](const std::set<std::string>& keys) {
        std::vector<std::set<uint32_t>> sets(infos.size());
        for (size_t i = 0; i < infos.size(); ++i)
            for (const std::string& k : keys) {
                const Key kk = ParseKey(k);
                uint32_t st;
                if (kk.ok && infos[i].Stored(kk, &st)) sets[i].insert(st);
            }
        return sets;
    };

    // --- the landscape ----------------------------------------------------------------------------------------------
    if (!area.interior && opt.wantLand) {
        const int gx0 = lx0, gx1 = lx1, gy0 = ly0, gy1 = ly1;
        ReadLand(infos, world, gx0, gx1, gy0, gy1, 0, out);
    }

    // --- the placed objects -----------------------------------------------------------------------------------------
    {
        const std::vector<std::set<uint32_t>> sets = parentSets(objectCells);
        std::map<std::string, Won> refs;  // reference key -> the last plugin's copy
        for (size_t i = 0; i < infos.size(); ++i) {
            if (sets[i].empty()) continue;
            for (const Record& r : infos[i].p->records()) {
                if (r.type != "REFR" || !sets[i].count(r.parent)) continue;
                refs[Lower(infos[i].p->FormKey(r.formId))] = {i, &r};
            }
        }
        std::unordered_map<std::string, BaseFacts> bases;
        auto baseOf = [&](const std::string& key) -> const BaseFacts& {
            auto it = bases.find(key);
            if (it != bases.end()) return it->second;
            BaseFacts bf;
            Won w;
            const Key k = ParseKey(key);
            if (k.ok && Winner(infos, k, &w) && !(w.rec->flags & 0x20)) {
                bf.found = true;
                bf.solid = SolidType(w.rec->type);
                const std::vector<Field> fs = FieldsOf(*infos[w.plugin].p, *w.rec, {"EDID", "OBND", "MODL"});
                const Value* e = FieldValue(fs, "EDID");
                if (const Value* ml = FieldValue(fs, "MODL")) bf.model = ml->IsString() ? ml->AsString() : std::string();
                bf.marker = e && e->IsString() && MarkerEdid(Lower(e->AsString()));
                const Value* ob = FieldValue(fs, "OBND");
                bool zero = true;
                if (ob && ob->kind() == Value::Kind::List && ob->Items().size() >= 6) {
                    for (int a = 0; a < 6; ++a) {
                        bf.obnd[a] = static_cast<int16_t>(Num(&ob->Items()[a]));
                        if (bf.obnd[a] != 0) zero = false;
                    }
                    bf.zeroBox = zero;
                } else {
                    bf.zeroBox = true;  // no OBND
                }
            }
            return bases.emplace(key, bf).first->second;
        };
        for (const auto& [key, w] : refs) {
            ++out->stats.refsSeen;
            if (ignore.ok && key == KeyText(ignore)) continue;
            if (w.rec->flags & (0x20 | 0x800)) {
                ++out->stats.disabledOrDeleted;
                continue;
            }
            const std::vector<Field> fs = FieldsOf(*infos[w.plugin].p, *w.rec, {"NAME", "DATA", "XSCL", "XPRM"});
            const Value* name = FieldValue(fs, "NAME");
            const Value* data = FieldValue(fs, "DATA");
            if (!name || !name->IsString() || !data || data->kind() != Value::Kind::Map) continue;
            if (FieldValue(fs, "XPRM")) {
                ++out->stats.primitives;
                continue;
            }
            const BaseFacts& bf = baseOf(Lower(name->AsString()));
            if (!bf.found) {
                ++out->stats.noBase;
                continue;
            }
            if (bf.marker) {
                ++out->stats.markers;
                continue;
            }
            if (!bf.solid) {
                ++out->stats.notSolid;
                continue;
            }
            // The shapes: the mesh's solid collision objects where a mesh reader is given, else (or when the mesh cannot be
            // read) the base's OBND box.
            std::vector<std::array<double, 6>> shapes;
            bool fromNif = false;
            if (opt.collision) {
                if (bf.model.empty()) {
                    ++out->stats.noCollision;
                    ++out->stats.noCollisionModels[""];
                    continue;
                }
                const MeshCollision mc = opt.collision(bf.model);
                if (mc.status == MeshCollision::NoCollision) {
                    ++out->stats.noCollision;
                    ++out->stats.noCollisionModels[bf.model];
                    continue;
                }
                if (mc.status == MeshCollision::Boxes) {
                    shapes = mc.boxes;
                    fromNif = true;
                } else {
                    ++out->stats.meshesUnreadable;
                }
            }
            if (!fromNif) {
                if (bf.zeroBox) {
                    ++out->stats.noObnd;
                    continue;
                }
                shapes.push_back({static_cast<double>(bf.obnd[0]), static_cast<double>(bf.obnd[1]), static_cast<double>(bf.obnd[2]),
                                  static_cast<double>(bf.obnd[3]), static_cast<double>(bf.obnd[4]), static_cast<double>(bf.obnd[5])});
            }
            const V3 pos{static_cast<float>(Num(data->Find("pos_x"))), static_cast<float>(Num(data->Find("pos_y"))), static_cast<float>(Num(data->Find("pos_z")))};
            const V3 rot{static_cast<float>(Num(data->Find("rot_x"))), static_cast<float>(Num(data->Find("rot_y"))), static_cast<float>(Num(data->Find("rot_z")))};
            const Value* xs = FieldValue(fs, "XSCL");
            double scale = xs ? Num(xs, 1.0) : 1.0;
            if (!(scale > 0)) scale = 1.0;
            const std::string refKey = infos[w.plugin].p->FormKey(w.rec->formId);
            for (const std::array<double, 6>& sh : shapes) {
                Obb box = MakeObbBox(sh.data(), pos, rot, scale, refKey);
                box.nifCollision = fromNif;
                // Keep a box that reaches the area (its x, y bounds).
                const double ex = std::fabs(box.ax[0][0]) * box.h[0] + std::fabs(box.ax[1][0]) * box.h[1] + std::fabs(box.ax[2][0]) * box.h[2];
                const double ey = std::fabs(box.ax[0][1]) * box.h[0] + std::fabs(box.ax[1][1]) * box.h[1] + std::fabs(box.ax[2][1]) * box.h[2];
                if (box.c[0] + ex < area.x0 || box.c[0] - ex > area.x1 || box.c[1] + ey < area.y0 || box.c[1] - ey > area.y1) {
                    ++out->stats.outsideArea;
                    continue;
                }
                if (opt.ignoreBoxHalfOver > 0 && (std::max(ex, ey) > opt.ignoreBoxHalfOver)) {
                    ++out->stats.bigBoxes;
                    continue;
                }
                out->objects.push_back(std::move(box));
                ++out->stats.objects;
                ++(fromNif ? out->stats.nifBoxes : out->stats.obndBoxes);
            }
        }
    }

    // --- the navmeshes ----------------------------------------------------------------------------------------------
    if (opt.wantNavs) {
        std::set<std::string> navCells = area.interior ? objectCells : landCells;
        if (!area.interior) {
            // A cell of the world, persistent or not, that the area touches; and a margin of one cell for navmeshes that reach over.
            navCells.clear();
            for (const auto& [key, cf] : cells)
                if (cf.grid && cf.gx >= lx0 - 1 && cf.gx <= lx1 + 1 && cf.gy >= ly0 - 1 && cf.gy <= ly1 + 1) navCells.insert(key);
        }
        const std::vector<std::set<uint32_t>> sets = parentSets(navCells);
        std::set<std::string> navAllowed;
        for (const std::string& n : opt.navPlugins) navAllowed.insert(Lower(n));
        std::map<std::string, Won> navs;
        for (size_t i = 0; i < infos.size(); ++i) {
            if (sets[i].empty()) continue;
            if (!navAllowed.empty() && !navAllowed.count(infos[i].nameLow)) continue;
            for (const Record& r : infos[i].p->records()) {
                if (r.type != "NAVM" || !sets[i].count(r.parent)) continue;
                navs[Lower(infos[i].p->FormKey(r.formId))] = {i, &r};
            }
        }
        for (const auto& [key, w] : navs) {
            if (w.rec->flags & 0x20) continue;
            if (excludedNavs.count(key)) continue;
            std::vector<Plugin::RawSub> subs;
            if (!infos[w.plugin].p->RawSubrecords(*w.rec, &subs)) continue;
            for (const Plugin::RawSub& s : subs) {
                if (s.sig != "NVNM") continue;
                GatheredNav gn;
                gn.key = infos[w.plugin].p->FormKey(w.rec->formId);
                gn.plugin = infos[w.plugin].p->name();
                std::string why;
                const std::function<navfin::Handle(uint32_t)> handleOf = [](uint32_t st) { return static_cast<navfin::Handle>(st); };
                if (!navfin::ParseNvnm(s.bytes.data(), s.bytes.size(), handleOf, &gn.nav, &why)) {
                    out->problems.push_back("the navmesh " + gn.key + " does not read (" + why + "): left out");
                    break;
                }
                out->navs.push_back(std::move(gn));
                ++out->stats.navmeshes;
                break;
            }
        }
    }
    return true;
}

MeshCollision CollisionFromInspect(const Value& inspect) {
    MeshCollision mc;
    mc.status = MeshCollision::NoCollision;
    const Value* sec = inspect.kind() == Value::Kind::Map ? inspect.Find("collision") : nullptr;
    if (!sec) sec = &inspect;
    const Value* objs = sec->kind() == Value::Kind::Map ? sec->Find("objects") : nullptr;
    if (!objs || objs->kind() != Value::Kind::List) return mc;
    for (const Value& o : objs->Items()) {
        if (o.kind() != Value::Kind::Map) continue;
        const Value* solid = o.Find("solid");
        if (!solid || solid->kind() != Value::Kind::Bool || !solid->AsBool()) continue;
        nif::Box b;
        if (!nif::BoxFromJson(o.Find("aabb"), &b)) continue;
        mc.boxes.push_back({b.min[0], b.min[1], b.min[2], b.max[0], b.max[1], b.max[2]});
    }
    if (!mc.boxes.empty()) mc.status = MeshCollision::Boxes;
    return mc;
}

namespace {

// The meshes of a Data folder, read the way the game would: the loose file, else the archive the game loads last that holds it.
// The archives are opened once (their indexes are large), on the first mesh asked for.
struct MeshReader {
    std::wstring dataDir, loadOrder;
    bool opened = false;
    std::vector<std::unique_ptr<nif::MeshArchive>> loaded;    // game order, earliest first
    std::vector<std::unique_ptr<nif::MeshArchive>> unloaded;  // archives nothing loads by name: last resort
    std::unordered_map<std::string, MeshCollision> cache;

    void Open() {
        opened = true;
        std::vector<std::wstring> unloadedNames;
        const std::vector<std::wstring> order = nif::GameArchiveOrder(dataDir, loadOrder, &unloadedNames);
        const std::set<std::wstring> un(unloadedNames.begin(), unloadedNames.end());
        auto open = [&](const std::wstring& name, std::vector<std::unique_ptr<nif::MeshArchive>>* into) {
            auto a = std::make_unique<nif::MeshArchive>();
            std::string err;
            if (a->Open(dataDir + L"\\" + name, &err)) into->push_back(std::move(a));
        };
        for (const std::wstring& n : order)
            if (!un.count(n)) open(n, &loaded);
        for (const std::wstring& n : unloadedNames) open(n, &unloaded);
    }

    bool Read(const std::string& inner, std::vector<uint8_t>* bytes) {
        std::wstring loose = dataDir + L"\\";
        for (unsigned char c : inner) loose.push_back(static_cast<wchar_t>(c));
        std::string err;
        if (nif::ReadWholeFile(loose, bytes, &err)) return true;
        if (!opened) Open();
        for (size_t k = loaded.size(); k-- > 0;)
            if (loaded[k]->Find(inner, bytes, &err) == nif::FindStatus::Found) return true;
        for (size_t k = unloaded.size(); k-- > 0;)
            if (unloaded[k]->Find(inner, bytes, &err) == nif::FindStatus::Found) return true;
        return false;
    }

    MeshCollision Collision(const std::string& model) {
        const std::string key = nif::NormalizeMeshPath("meshes\\" + model);
        auto it = cache.find(key);
        if (it != cache.end()) return it->second;
        MeshCollision mc;  // Unavailable until a read and parse succeed
        std::vector<uint8_t> bytes;
        if (Read(key, &bytes)) {
            Value v;
            const nif::Error e = nif::InspectValue(bytes.data(), bytes.size(), nif::kWhatCollision, &v);
            if (e.ok()) mc = CollisionFromInspect(v);
        }
        cache.emplace(key, mc);
        return mc;
    }
};

}  // namespace

CollisionProvider MakeNifCollisionProvider(const std::wstring& dataDir, const std::wstring& loadOrder) {
    if (!nif::Built()) return CollisionProvider();
    auto reader = std::make_shared<MeshReader>();
    reader->dataDir = dataDir;
    reader->loadOrder = loadOrder;
    return [reader](const std::string& model) { return reader->Collision(model); };
}

bool IsPortalDoorBase(uint32_t fnamFlags, const std::string& model) {
    if (fnamFlags & 0x02u) return true;  // the "Automatic Door" flag
    std::string base = model;
    const size_t cut = base.find_last_of(std::string(1, static_cast<char>(92)) + "/");
    if (cut != std::string::npos) base = base.substr(cut + 1);
    for (char& c : base) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return base.rfind("autoloadmarker", 0) == 0;
}

DoorPlacement PlaceForDoor(const std::vector<const Plugin*>& order, const std::string& doorRef, const std::vector<std::string>& droppedNavs, const Params& params, double ignoreBoxHalfOver,
                           const std::vector<std::string>& navPlugins, const CollisionProvider& collision) {
    DoorPlacement dp;
    const std::vector<PlugInfo> infos = Infos(order);
    const Key dk = ParseKey(doorRef);
    Won dw;
    if (!dk.ok || !Winner(infos, dk, &dw) || (dw.rec->flags & 0x20) || dw.rec->type != "REFR") {
        dp.why = doorRef + " is not a live reference of this load order";
        return dp;
    }
    dp.door = infos[dw.plugin].p->FormKey(dw.rec->formId);
    const Plugin& dpl = *infos[dw.plugin].p;
    const std::vector<Field> fs = FieldsOf(dpl, *dw.rec, {"NAME", "DATA", "XSCL", "XTEL"});
    const Value* name = FieldValue(fs, "NAME");
    const Value* data = FieldValue(fs, "DATA");
    const Value* xtel = FieldValue(fs, "XTEL");
    if (!name || !name->IsString() || !data || data->kind() != Value::Kind::Map) {
        dp.why = dp.door + " has no base or position";
        return dp;
    }
    dp.doorPos = {static_cast<float>(Num(data->Find("pos_x"))), static_cast<float>(Num(data->Find("pos_y"))), static_cast<float>(Num(data->Find("pos_z")))};
    dp.doorRot = {static_cast<float>(Num(data->Find("rot_x"))), static_cast<float>(Num(data->Find("rot_y"))), static_cast<float>(Num(data->Find("rot_z")))};
    const Value* xs = FieldValue(fs, "XSCL");
    double scale = xs ? Num(xs, 1.0) : 1.0;
    if (!(scale > 0)) scale = 1.0;
    // The door's base box.
    int16_t obnd[6] = {0, 0, 0, 0, 0, 0};
    bool portal = false;
    uint32_t portalFlags = 0;
    std::string portalBase, portalModel;
    {
        Won bw;
        const Key bk = ParseKey(name->AsString());
        if (!bk.ok || !Winner(infos, bk, &bw)) {
            dp.why = "the base of " + dp.door + " (" + name->AsString() + ") is not in the load order";
            return dp;
        }
        const std::vector<Field> bf = FieldsOf(*infos[bw.plugin].p, *bw.rec, {"OBND", "FNAM", "MODL"});
        {
            const Value* fn = FieldValue(bf, "FNAM");
            const Value* ml = FieldValue(bf, "MODL");
            const Value* fl = fn && fn->kind() == Value::Kind::Map ? fn->Find("flags") : nullptr;
            const uint32_t flags = fl ? static_cast<uint32_t>(Num(fl)) : 0u;
            portal = IsPortalDoorBase(flags, ml && ml->IsString() ? ml->AsString() : std::string());
            portalBase = infos[bw.plugin].p->FormKey(bw.rec->formId);
            portalFlags = flags;
            portalModel = ml && ml->IsString() ? ml->AsString() : std::string();
        }
        const Value* ob = FieldValue(bf, "OBND");
        if (!ob || ob->kind() != Value::Kind::List || ob->Items().size() < 6) {
            dp.why = "the base of " + dp.door + " has no OBND";
            return dp;
        }
        for (int a = 0; a < 6; ++a) obnd[a] = static_cast<int16_t>(Num(&ob->Items()[a]));
    }
    // The cell and its world.
    {
        const std::string cellKey = dpl.FormKey(dw.rec->parent);
        dp.cell = cellKey;
        Won cw;
        const Key ck = ParseKey(cellKey);
        if (ck.ok && Winner(infos, ck, &cw) && cw.rec->parent) dp.world = infos[cw.plugin].p->FormKey(cw.rec->parent);
    }
    // The existing marker: the XTEL of the partner (the door this door's own XTEL names).
    if (xtel && xtel->kind() == Value::Kind::Map && xtel->Find("door") && xtel->Find("door")->IsString()) {
        const Key pk = ParseKey(xtel->Find("door")->AsString());
        Won pw;
        if (pk.ok && Winner(infos, pk, &pw) && !(pw.rec->flags & 0x20)) {
            dp.partner = infos[pw.plugin].p->FormKey(pw.rec->formId);
            const std::vector<Field> pf = FieldsOf(*infos[pw.plugin].p, *pw.rec, {"XTEL"});
            const Value* px = FieldValue(pf, "XTEL");
            if (px && px->kind() == Value::Kind::Map) {
                dp.hasMarker = true;
                dp.marker = {static_cast<float>(Num(px->Find("pos_x"))), static_cast<float>(Num(px->Find("pos_y"))), static_cast<float>(Num(px->Find("pos_z")))};
            }
        }
    }
    dp.found = true;
    if (portal) {
        // Not placed: the rule for this class of door is not known yet (the user has not given it): the door is reported for manual handling.
        dp.result.placed = false;
        dp.result.reason = "portal_door";
        dp.result.detail = "a walk-into load door (base " + portalBase + ", " + (portalModel.empty() ? std::string("no model") : portalModel) + ", flags " + std::to_string(portalFlags) +
                           "): its marker does not follow the rule of an ordinary load door, and the rule for this class is not decided yet";
        return dp;
    }

    const Obb door = MakeObb(obnd, dp.doorPos, dp.doorRot, scale, dp.door);
    const double reach = params.step * params.maxSteps + params.radius + params.height + 100.0;
    GatherArea ga;
    ga.interior = dp.world.empty();
    ga.worldKey = dp.world;
    ga.cellKey = dp.cell;
    ga.x0 = door.c[0] - reach;
    ga.x1 = door.c[0] + reach;
    ga.y0 = door.c[1] - reach;
    ga.y1 = door.c[1] + reach;
    GatherOptions go;
    go.ignoreRef = dp.door;
    go.excludeNavs = droppedNavs;
    go.ignoreBoxHalfOver = ignoreBoxHalfOver;
    go.navPlugins = navPlugins;
    if (ga.interior || params.meshCollisionExterior) go.collision = collision;
    Gathered g;
    std::string err;
    if (!Gather(order, ga, go, &g, &err)) {
        dp.found = false;
        dp.why = err;
        return dp;
    }
    dp.stats = g.stats;
    dp.problems = g.problems;
    std::vector<navfin::Nav> navs;
    for (GatheredNav& n : g.navs) navs.push_back(std::move(n.nav));
    dp.navsConsidered = navs.size();
    Scene scene;
    if (!ga.interior) scene.land = &g.land;
    scene.doorZ = dp.doorPos.z;
    scene.hasDoorZ = true;
    scene.objects = std::move(g.objects);
    dp.result = PlaceDoorMarker(door, dp.hasMarker ? &dp.marker : nullptr, scene, navs, params);
    return dp;
}

}  // namespace skqe::edit::navmark
