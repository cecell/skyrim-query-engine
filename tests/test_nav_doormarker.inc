// Door marker placement after a navmesh drop (edit/nav_doormarker.h): the landscape height field, oriented boxes, the
// cylinder against a box, the Highest Z Pos search, each step of the procedure, the reader of a load order (synthetic
// plugins, winners and the ignore rules), and a check against the real Skyrim.esm (skipped when it is not found).
// The expected numbers are worked out by hand in the comments.

#include <cmath>
#include <cstdio>

namespace navmark_tests {

using namespace navgeom_tests;
using namespace navfin_tests;
namespace nm = skqe::edit::navmark;
using nm::V3;

bool Near(double a, double b, double tol = 1e-4) { return std::fabs(a - b) <= tol; }

// --- the landscape ---------------------------------------------------------------------------------------------------

void TestVhgtAndHeights() {
    // offset 1, first delta 2 (row 0, column 0), then +1 along row 0; row 1 starts with -1 (so its column-0 value
    // is the running first-column sum 2 - 1 = 1) and then 0s.
    std::vector<uint8_t> d(33 * 33, 0);
    d[0] = 2;
    for (int c = 1; c < 33; ++c) d[c] = 1;
    d[33] = 0xFF;  // -1
    std::vector<float> h;
    CHECK(nm::DecodeVhgt(1.0f, d.data(), d.size(), &h) && h.size() == 33 * 33);
    CHECK(Near(h[0], (1 + 2) * 8));        // 24
    CHECK(Near(h[1], (1 + 2 + 1) * 8));    // 32
    CHECK(Near(h[32], (1 + 2 + 32) * 8));  // 280
    CHECK(Near(h[33], (1 + 1) * 8));       // row 1, column 0: 16
    CHECK(Near(h[33 + 32], (1 + 1) * 8));  // the rest of row 1 adds nothing: 16
    CHECK(Near(h[66], (1 + 1) * 8));       // row 2 column 0 adds 0 to the column sum
    CHECK(!nm::DecodeVhgt(1.0f, d.data(), 100, &h));

    // A plane: h(c, r) = 8 c + 16 r, so z = x / 16 + y / 8 anywhere (both triangles agree on a plane).
    std::vector<float> plane(33 * 33);
    for (int r = 0; r < 33; ++r)
        for (int c = 0; c < 33; ++c) plane[r * 33 + c] = static_cast<float>(8 * c + 16 * r);
    nm::HeightField hf;
    hf.Add(0, 0, plane);
    double z = -1;
    CHECK(hf.HeightAt(100, 200, &z) && Near(z, 100.0 / 16 + 200.0 / 8));  // 31.25
    CHECK(hf.HeightAt(0, 0, &z) && Near(z, 0));
    CHECK(hf.HeightAt(4096, 4096, &z) == false);  // the next cell is not there
    CHECK(hf.HeightAt(4095.9, 4095.9, &z) && Near(z, 4095.9 / 16 + 4095.9 / 8, 1e-2));
    CHECK(!hf.HeightAt(-1, 0, &z));

    // A bent quad: h00 = 0, h10 = 128, h01 = 0, h11 = 64 (quad (0,0), corners at 0 and 128 units).
    std::vector<float> bent(33 * 33, 0.0f);
    bent[0 * 33 + 1] = 128;
    bent[1 * 33 + 1] = 64;
    nm::HeightField hb;
    hb.Add(0, 0, bent);
    // Point fu = 0.5, fv = 0.25 (x = 64, y = 32) lies in the south-east triangle (00, 10, 11):
    //   z = 0 + 0.5 * 128 + 0.25 * (64 - 128) = 48 (a bilinear reading would give 0.5*0.75*128 + 0.5*0.25*64 = 56).
    CHECK(hb.HeightAt(64, 32, &z) && Near(z, 48));
    // fu = 0.25, fv = 0.5 (x = 32, y = 64): the north-west triangle (00, 01, 11): z = 0 + 0.5 * 0 + 0.25 * (64 - 0) = 16.
    CHECK(hb.HeightAt(32, 64, &z) && Near(z, 16));
    // On the diagonal both agree: fu = fv = 0.5: 0.5 * 128 + 0.5 * (64 - 128) = 32.
    CHECK(hb.HeightAt(64, 64, &z) && Near(z, 32));

    // A negative cell: grid (-1, -1) holds x, y in [-4096, 0). A constant 80 field.
    nm::HeightField hn;
    hn.Add(-1, -1, std::vector<float>(33 * 33, 80.0f));
    CHECK(hn.HeightAt(-10, -4000, &z) && Near(z, 80));
    CHECK(!hn.HeightAt(10, -4000, &z));
}

// --- boxes -----------------------------------------------------------------------------------------------------------

nm::Obb Box(double x0, double y0, double z0, double x1, double y1, double z1) {
    const int16_t ob[6] = {static_cast<int16_t>(-(x1 - x0) / 2), static_cast<int16_t>(-(y1 - y0) / 2), static_cast<int16_t>(-(z1 - z0) / 2),
                           static_cast<int16_t>((x1 - x0) / 2), static_cast<int16_t>((y1 - y0) / 2), static_cast<int16_t>((z1 - z0) / 2)};
    return nm::MakeObb(ob, {static_cast<float>((x0 + x1) / 2), static_cast<float>((y0 + y1) / 2), static_cast<float>((z0 + z1) / 2)}, {0, 0, 0}, 1.0);
}

void TestBoxes() {
    const double pi = 3.14159265358979323846;
    // OBND (-10, -20, 0, 10, 20, 30), scale 2, at (100, 200, 50), heading +90 degrees (faces +x).
    const int16_t ob[6] = {-10, -20, 0, 10, 20, 30};
    nm::Obb b = nm::MakeObb(ob, {100, 200, 50}, {0, 0, static_cast<float>(pi / 2)}, 2.0, "Test.esm:000001");
    // Half extents (20, 40, 30); local centre (0, 0, 15) * 2 = (0, 0, 30): world centre (100, 200, 80).
    CHECK(Near(b.h[0], 20) && Near(b.h[1], 40) && Near(b.h[2], 30));
    CHECK(Near(b.c[0], 100) && Near(b.c[1], 200) && Near(b.c[2], 80));
    // Local +y (forward) faces east: (1, 0, 0); local +x turns to the south: (0, -1, 0); up stays up.
    CHECK(Near(b.ax[1][0], 1) && Near(b.ax[1][1], 0));
    CHECK(Near(b.ax[0][0], 0) && Near(b.ax[0][1], -1));
    CHECK(Near(b.ax[2][2], 1));
    CHECK(b.ref == "Test.esm:000001");
    // The world's x extent is the local y half extent: 40; its y extent the local x one: 20.
    double corners[8][3];
    b.Corners(corners);
    double minx = 1e9, maxx = -1e9, miny = 1e9, maxy = -1e9;
    for (auto& c : corners) minx = std::min(minx, c[0]), maxx = std::max(maxx, c[0]), miny = std::min(miny, c[1]), maxy = std::max(maxy, c[1]);
    CHECK(Near(minx, 60) && Near(maxx, 140) && Near(miny, 180) && Near(maxy, 220));
    CHECK(Near(b.MinZ(), 50) && Near(b.MaxZ(), 110));

    // A turn about x by +90 degrees (clockwise seen from +x): local up goes to +y.
    nm::Obb t = nm::MakeObb(ob, {0, 0, 0}, {static_cast<float>(pi / 2), 0, 0}, 1.0);
    CHECK(Near(t.ax[2][1], 1) && Near(t.ax[2][2], 0));
    // A turn about y by +90 degrees: local +x goes up (the rotation is clockwise seen from +y, as the others).
    nm::Obb u = nm::MakeObb(ob, {0, 0, 0}, {0, static_cast<float>(pi / 2), 0}, 1.0);
    CHECK(Near(u.ax[0][2], 1) && Near(u.ax[0][0], 0));
    // Order x then y then z: turn x by 90 (up -> +y) then z by 90 (the +y -> east): local up ends facing east.
    nm::Obb o = nm::MakeObb(ob, {0, 0, 0}, {static_cast<float>(pi / 2), 0, static_cast<float>(pi / 2)}, 1.0);
    CHECK(Near(o.ax[2][0], 1) && Near(o.ax[2][1], 0) && Near(o.ax[2][2], 0));
}

void TestIntersection() {
    // A box (0..100, 0..100, 0..50). The cylinder has radius 30, height 128 unless said.
    const nm::Obb box = Box(0, 0, 0, 100, 100, 50);
    double lo, hi;
    CHECK(nm::ZRangeInPrism(box, 50, 50, 10, &lo, &hi) && Near(lo, 0) && Near(hi, 50));
    CHECK(!nm::ZRangeInPrism(box, -30, 50, 30, &lo, &hi));      // touching the side: not meeting
    CHECK(nm::ZRangeInPrism(box, -29.9, 50, 30, &lo, &hi));
    CHECK(nm::CylinderIntersectsObb(-29.9, 50, 0, 30, 128, box));
    CHECK(!nm::CylinderIntersectsObb(-30, 50, 0, 30, 128, box));
    CHECK(!nm::CylinderIntersectsObb(50, 50, 50, 30, 128, box));   // the bottom on the top: standing on it
    CHECK(nm::CylinderIntersectsObb(50, 50, 49.9, 30, 128, box));
    CHECK(!nm::CylinderIntersectsObb(50, 50, -128, 30, 128, box)); // the top on the bottom
    CHECK(nm::CylinderIntersectsObb(50, 50, -127.9, 30, 128, box));
    // A corner: the cylinder centre 20, 20 off the corner (0, 0) is 28.28 away: inside 30; 22, 22 is 31.1: outside.
    CHECK(nm::CylinderIntersectsObb(-20, -20, 0, 30, 128, box));
    CHECK(!nm::CylinderIntersectsObb(-22, -22, 0, 30, 128, box));
    // Exactly the edge of a corner: radius 30 at distance 30 along the diagonal is touching.
    const double d = 30.0 / std::sqrt(2.0);
    CHECK(!nm::CylinderIntersectsObb(-d, -d, 0, 30, 128, box));
    // The cylinder inside the box's footprint, above it, below it.
    CHECK(nm::CylinderIntersectsObb(50, 50, 20, 30, 128, box));
    CHECK(!nm::CylinderIntersectsObb(50, 50, 60, 30, 128, box));

    // A square turned 45 degrees (half 50): vertices at (+-70.71, 0), (0, +-70.71). A cylinder at x = 100: the
    // nearest vertex is 29.29 away (< 30): meets; at x = 101: 30.29: does not.
    const int16_t ob[6] = {-50, -50, 0, 50, 50, 50};
    const nm::Obb dia = nm::MakeObb(ob, {0, 0, 0}, {0, 0, static_cast<float>(3.14159265358979323846 / 4)}, 1.0);
    CHECK(nm::CylinderIntersectsObb(100, 0, 10, 30, 128, dia));
    CHECK(!nm::CylinderIntersectsObb(101, 0, 10, 30, 128, dia));
    // Off the vertex's axis: at (80, 60) the nearest point of the edge x + y = 70.71 is |80 + 60 - 70.71| / sqrt2 = 49.2: no.
    CHECK(!nm::CylinderIntersectsObb(80, 60, 10, 30, 128, dia));
    // At (60, 40): |100 - 70.71| / sqrt2 = 20.7 < 30: yes.
    CHECK(nm::CylinderIntersectsObb(60, 40, 10, 30, 128, dia));

    // A ramp: a slab (local x -100..100, local z -1..1) rising at 45 degrees along +x (turn about y by +45: local +x goes up).
    // At the origin with r = 30 the z range inside the footprint is -30 - sqrt2 .. 30 + sqrt2 = -31.4142 .. 31.4142.
    const int16_t rb[6] = {-100, -50, -1, 100, 50, 1};
    const nm::Obb ramp = nm::MakeObb(rb, {0, 0, 0}, {0, static_cast<float>(3.14159265358979323846 / 4), 0}, 1.0);
    CHECK(nm::ZRangeInPrism(ramp, 0, 0, 30, &lo, &hi) && Near(lo, -31.41421, 1e-3) && Near(hi, 31.41421, 1e-3));
    // The search from 0 on it: forbidden (lo - 128, hi): lands on hi.
    CHECK(Near(nm::LowestFreeZ(0, 0, 0, 30, 128, {ramp}), 31.41421, 1e-3));
}

void TestLowestFreeZ() {
    const nm::Obb a = Box(-50, -50, 0, 50, 50, 50);       // top 50
    const nm::Obb b = Box(-50, -50, 100, 50, 50, 120);    // 50 above a: a gap of 50 (< 128)
    const nm::Obb c = Box(-50, -50, 200, 50, 50, 220);
    CHECK(Near(nm::LowestFreeZ(0, 0, 0, 30, 128, {}), 0));                // nothing: the start
    CHECK(Near(nm::LowestFreeZ(0, 0, 0, 30, 128, {a}), 50));
    CHECK(Near(nm::LowestFreeZ(0, 0, 0, 30, 128, {a, b}), 120));          // the gap is too small: over b
    CHECK(Near(nm::LowestFreeZ(0, 0, 0, 30, 128, {b, a}), 120));          // order does not matter
    // a (top 50) and c (bottom 200): the gap is 150 >= 128: the cylinder fits on a (50..178 < 200).
    CHECK(Near(nm::LowestFreeZ(0, 0, 0, 30, 128, {a, c}), 50));
    // Exactly 128 of room: a top 50, b' bottom 178: fits (touching).
    const nm::Obb e = Box(-50, -50, 178, 50, 50, 190);
    CHECK(Near(nm::LowestFreeZ(0, 0, 0, 30, 128, {a, e}), 50));
    const nm::Obb f = Box(-50, -50, 176, 50, 50, 190);   // two short
    CHECK(Near(nm::LowestFreeZ(0, 0, 0, 30, 128, {a, f}), 190));
    // Beside: a box 40 away is out of the footprint (touching at 30 is not meeting).
    const nm::Obb side = Box(30, -50, 0, 130, 50, 500);
    CHECK(Near(nm::LowestFreeZ(0, 0, 0, 30, 128, {side}), 0));
    CHECK(Near(nm::LowestFreeZ(1, 0, 0, 30, 128, {side}), 500));
    // Start inside the box under the start: the start is above the landscape, here below the box top: lifted.
    CHECK(Near(nm::LowestFreeZ(0, 0, 25, 30, 128, {a}), 50));
}

// --- the door frame ---------------------------------------------------------------------------------------------------

void TestDoorFrame() {
    const double pi = 3.14159265358979323846;
    // A door like the game's: thin along local x (-5..5), 100 wide along y, 200 tall, base at z 0.
    const int16_t ob[6] = {-5, -50, 0, 5, 50, 200};
    nm::Obb d0 = nm::MakeObb(ob, {1000, 1000, 10}, {0, 0, 0}, 1.0);
    V3 mEast{1100, 1000, 10}, mWest{900, 1000, 10}, mOn{1000, 1000, 10};
    nm::DoorFrame f = nm::ComputeDoorFrame(d0, &mEast);
    CHECK(f.ok && f.sideFromMarker && Near(f.nx, 1) && Near(f.ny, 0) && Near(f.cx, 1000) && Near(f.cy, 1000) && Near(f.baseZ, 10));
    f = nm::ComputeDoorFrame(d0, &mWest);
    CHECK(f.ok && Near(f.nx, -1) && Near(f.ny, 0));
    // The marker sits on the plane (or none): the positive direction of the normal axis (local +x here: east).
    f = nm::ComputeDoorFrame(d0, &mOn);
    CHECK(f.ok && !f.sideFromMarker && Near(f.nx, 1) && Near(f.ny, 0));
    f = nm::ComputeDoorFrame(d0, nullptr);
    CHECK(f.ok && !f.sideFromMarker && Near(f.nx, 1));
    // Turned 90 degrees (local +x goes south): the normal is along y.
    nm::Obb d90 = nm::MakeObb(ob, {1000, 1000, 10}, {0, 0, static_cast<float>(pi / 2)}, 1.0);
    V3 mSouth{1000, 900, 10}, mNorth{1000, 1100, 10};
    f = nm::ComputeDoorFrame(d90, &mSouth);
    CHECK(f.ok && Near(f.nx, 0) && Near(f.ny, -1));
    f = nm::ComputeDoorFrame(d90, &mNorth);
    CHECK(f.ok && Near(f.nx, 0) && Near(f.ny, 1));
    // The door's origin is not its centre: OBND (-5, -50, -76, 34, 56, 101) at z 100: base z = 24; centre offset by 14.5, 3.
    const int16_t ob2[6] = {-5, -50, -76, 34, 56, 101};
    nm::Obb d2 = nm::MakeObb(ob2, {1000, 1000, 100}, {0, 0, 0}, 1.0);
    f = nm::ComputeDoorFrame(d2, nullptr);
    CHECK(f.ok && Near(f.cx, 1014.5) && Near(f.cy, 1003) && Near(f.baseZ, 24));
    // A base with all-zero bounds has no thickness: the extents tie and local Y (the way the door faces) is the plane normal, not local x. Heading 4.82 (the
    // Update.esm:002FC9 case): local Y points (sin, cos) = about (-0.99, 0.10); with a marker 40 units along it the walk goes that way, not sideways.
    {
        const int16_t zero[6] = {0, 0, 0, 0, 0, 0};
        nm::Obb dz = nm::MakeObb(zero, {2199.77f, -5316.39f, 13.37f}, {0, 0, 4.81966f}, 1.0);
        V3 mk{2160, -5312, 16};
        f = nm::ComputeDoorFrame(dz, &mk);
        CHECK(f.ok && f.sideFromMarker && Near(f.nx, std::sin(4.81966)) && Near(f.ny, std::cos(4.81966)));
        f = nm::ComputeDoorFrame(dz, nullptr);
        CHECK(f.ok && !f.sideFromMarker && Near(f.nx, std::sin(4.81966)) && Near(f.ny, std::cos(4.81966)));
        // Unturned: local Y is +y.
        nm::Obb dz0 = nm::MakeObb(zero, {0, 0, 0}, {0, 0, 0}, 1.0);
        f = nm::ComputeDoorFrame(dz0, nullptr);
        CHECK(f.ok && Near(f.nx, 0) && Near(f.ny, 1));
    }
    // A door of scale 2 doubles every extent.
    nm::Obb d3 = nm::MakeObb(ob, {1000, 1000, 10}, {0, 0, 0}, 2.0);
    CHECK(Near(d3.h[0], 10) && Near(d3.h[1], 100) && Near(d3.MaxZ(), 410));
}

// --- the procedure ----------------------------------------------------------------------------------------------------

navfin::Nav MakeNav(float x0, float y0, float x1, float y1, float z, bool exterior = true, int gx = 0, int gy = 0) {
    navfin::Nav n;
    n.exterior = exterior;
    n.gx = gx;
    n.gy = gy;
    n.verts = {{x0, y0, z}, {x1, y0, z}, {x1, y1, z}, {x0, y1, z}};
    navfin::Tri t0, t1;
    t0.v[0] = 0, t0.v[1] = 1, t0.v[2] = 2;
    t1.v[0] = 0, t1.v[1] = 2, t1.v[2] = 3;
    n.tris = {t0, t1};
    navfin::BuildGrid(&n, false);
    return n;
}

nm::HeightField Flat(float z, int gx = 0, int gy = 0) {
    nm::HeightField h;
    h.Add(gx, gy, std::vector<float>(33 * 33, z));
    return h;
}

const int16_t kDoorBox[6] = {-5, -50, 0, 5, 50, 200};

// A door at (1000, 1000) facing east (the marker was east of it), base z 0, on flat land at z 0.
struct Env {
    nm::HeightField land = Flat(0);
    nm::Scene scene;
    nm::Obb door = nm::MakeObb(kDoorBox, {1000, 1000, 0}, {0, 0, 0}, 1.0, "Skyrim.esm:000A00");
    V3 marker{1100, 1000, 0};
    nm::Params params;
    Env() { scene.land = &land; }
    nm::Result Run(const std::vector<navfin::Nav>& navs) { return nm::PlaceDoorMarker(door, &marker, scene, navs, params); }
};

void TestProcedure() {
    const double pi = 3.14159265358979323846;
    // Nothing in the way, a navmesh everywhere at z 0: the first step (25 units east) is it.
    {
        Env e;
        nm::Result r = e.Run({MakeNav(500, 500, 2000, 1500, 0)});
        e.params.stopIfFine = false;
        r = e.Run({MakeNav(500, 500, 2000, 1500, 0)});
        CHECK(r.placed && r.steps == 1 && Near(r.pos.x, 1025) && Near(r.pos.y, 1000) && Near(r.pos.z, 0));
        CHECK(Near(r.rotZ, pi / 2));  // facing east, away from the door
        CHECK(r.trace.size() == 1 && r.trace[0].outcome == "placed");
    }
    // The existing marker already registers (it is on this navmesh): nothing to do.
    {
        Env e;
        nm::Result r = e.Run({MakeNav(500, 500, 2000, 1500, 0)});
        CHECK(r.alreadyFine && !r.placed && Near(r.pos.x, 1100) && r.trace.empty());
    }
    // The navmesh starts at x = 1080 only: steps 1..3 (1025, 1050, 1075) have no triangle, step 4 (1100) is on it.
    {
        Env e;
        e.marker = {1500, 1000, 0};   // not on it (the navmesh is dropped elsewhere: the live one is small)
        nm::Result r = e.Run({MakeNav(1080, 900, 1200, 1100, 0)});
        CHECK(r.placed && r.steps == 4 && Near(r.pos.x, 1100));
        CHECK(r.trace.size() == 4 && r.trace[0].outcome == "no_navmesh" && r.trace[2].outcome == "no_navmesh" && r.trace[3].outcome == "placed");
    }
    // The 300 limit: a navmesh that starts at 1301 is never reached (12 steps: 1025 .. 1300).
    {
        Env e;
        e.marker = {1600, 1000, 0};
        nm::Result r = e.Run({MakeNav(1301, 900, 1500, 1100, 0)});
        CHECK(!r.placed && r.reason == "no_live_navmesh_in_range" && r.trace.size() == 12 && Near(r.trace.back().x, 1300));
        // ... and at 1300 exactly it is the 12th step.
        r = e.Run({MakeNav(1300, 900, 1500, 1100, 0)});
        CHECK(r.placed && r.steps == 12 && Near(r.pos.x, 1300));
        // No navmesh at all.
        r = e.Run({});
        CHECK(!r.placed && r.reason == "no_live_navmesh_in_range" && r.detail.find("no live navmesh within 300 units in front of the door") != std::string::npos);
    }
    // Step 2: the triangle's plane within 150 of the Highest Z Pos. A navmesh at 150 passes step 2 (and fails the
    // finalize window: the marker is 150 above it? no: 150 below it, dz = -150 <= -64); at 60 it passes both.
    {
        Env e;
        e.params.stopIfFine = false;
        nm::Result r = e.Run({MakeNav(500, 500, 2000, 1500, 60)});
        CHECK(r.placed && r.steps == 1 && Near(r.pos.z, 0));   // dz = 0 - 60 = -60 > -64: found
        r = e.Run({MakeNav(500, 500, 2000, 1500, 70)});        // dz = -70 <= -64: no door triangle
        CHECK(!r.placed && r.trace[0].outcome == "no_door_triangle");
        r = e.Run({MakeNav(500, 500, 2000, 1500, 150)});
        CHECK(!r.placed && r.trace[0].outcome == "no_door_triangle");    // 150 apart: passes step 2, fails step 6
        r = e.Run({MakeNav(500, 500, 2000, 1500, 151)});
        CHECK(!r.placed && r.trace[0].outcome == "no_navmesh");           // 151 apart: fails step 2
        r = e.Run({MakeNav(500, 500, 2000, 1500, -150)});                 // 150 below: step 2 passes; dz = +150 <= 180: found
        CHECK(r.placed && Near(r.pos.z, 0));
        r = e.Run({MakeNav(500, 500, 2000, 1500, -151)});
        CHECK(!r.placed && r.trace[0].outcome == "no_navmesh");
    }
    // Step 3: the ground against the previous Highest Z Pos, which starts at the door's base z (0). Land at 400:
    // step 1 jumps (400 > 150), step 2 does not (400 against 400): placed at step 2.
    {
        Env e;
        nm::HeightField hill = Flat(400);
        e.scene.land = &hill;
        e.params.stopIfFine = false;
        nm::Result r = e.Run({MakeNav(500, 500, 2000, 1500, 400)});
        CHECK(r.placed && r.steps == 2 && Near(r.pos.x, 1050) && Near(r.pos.z, 400));
        CHECK(r.trace.size() == 2 && r.trace[0].outcome == "jump" && Near(r.trace[0].highestZ, 400));
        // A jump of exactly 150 passes: land at 150.
        nm::HeightField h150 = Flat(150);
        e.scene.land = &h150;
        r = e.Run({MakeNav(500, 500, 2000, 1500, 150)});
        CHECK(r.placed && r.steps == 1);
        nm::HeightField h151 = Flat(151);
        e.scene.land = &h151;
        r = e.Run({MakeNav(500, 500, 2000, 1500, 151)});
        CHECK(r.placed && r.steps == 2);
    }
    // The Highest Z Pos lifts over an object: a crate (top 40) under step 1.
    {
        Env e;
        e.params.stopIfFine = false;
        e.scene.objects.push_back(Box(1010, 990, -20, 1040, 1010, 40));
        nm::Result r = e.Run({MakeNav(500, 500, 2000, 1500, 0)});
        CHECK(r.placed && r.steps == 1 && Near(r.pos.z, 40) && Near(r.trace[0].highestZ, 40));   // dz = 40: inside the window
        // A crate whose top is 200 above the ground: step 1's Highest Z Pos is 200 (navmesh 200 away: fails step 2).
        e.scene.objects.clear();
        e.scene.objects.push_back(Box(1010, 990, -20, 1040, 1010, 200));
        r = e.Run({MakeNav(500, 500, 2000, 1500, 0)});
        CHECK(r.trace[0].outcome == "no_navmesh" && Near(r.trace[0].highestZ, 200));
        // Step 2 (x = 1050) is still within 30 of the crate (to 1040): 200 again. Step 3 (1075) is clear of it: the ground is
        // 0, a drop of 200 from the previous step: a jump. Step 4 (1100) compares with 0: placed.
        CHECK(r.trace.size() >= 4 && Near(r.trace[1].highestZ, 200) && r.trace[1].outcome == "no_navmesh");
        CHECK(Near(r.trace[2].highestZ, 0) && r.trace[2].outcome == "jump");
        CHECK(r.placed && r.steps == 4 && Near(r.pos.x, 1100));
    }
}

void TestProcedureJumpAndRaise() {
    // The jump test compares with the previous step's Highest Z Pos: a wall 300 high across steps 1-2, then the ground.
    {
        Env e;
        e.params.stopIfFine = false;
        // The wall x 1010..1060 (steps 1 and 2 at 1025, 1050 are inside the footprint: 1025 +-30 = 995..1055; 1050: 1020..1080).
        e.scene.objects.push_back(Box(1010, 800, -10, 1060, 1200, 300));
        nm::Result r = e.Run({MakeNav(500, 500, 2000, 1500, 0)});
        // Steps 1, 2: Highest Z Pos = 300 (no navmesh within 150): no_navmesh. Step 3 (1075): the footprint 1045..1105 meets the wall
        // (to 1060): 300 still. Step 4 (1100): 1070..1130: free: Highest Z Pos 0: the navmesh is there, but |0 - 300| > 150: a jump.
        CHECK(r.trace.size() >= 5);
        CHECK(r.trace[0].outcome == "no_navmesh" && r.trace[2].outcome == "no_navmesh");
        CHECK(Near(r.trace[2].highestZ, 300) && Near(r.trace[3].highestZ, 0) && r.trace[3].outcome == "jump");
        // Step 5 (1125) compares with step 4's 0: placed there.
        CHECK(r.placed && r.steps == 5 && Near(r.pos.x, 1125) && Near(r.pos.z, 0));
    }
    // Step 5: the raise. The search cylinder is a point (radius 1, height 1), the marker's is 30 x 128: a low beam
    // beside the point, within the marker's reach, intersects the marker at the Highest Z Pos.
    {
        Env e;
        e.params.stopIfFine = false;
        e.params.searchRadius = 1;
        e.params.searchHeight = 1;
        e.scene.objects.push_back(Box(1000, 1010, 0, 1100, 1060, 40));    // y 1010..1060: 10 from the marker's centre (y 1000): inside r 30; outside r 1
        nm::Result r = e.Run({MakeNav(500, 500, 2000, 1500, 0)});
        // Highest Z Pos 0; the beam (0..40) intersects the marker at 0; raised by 50 to 50: free: dz = 50 above the navmesh: found.
        CHECK(r.placed && r.steps == 1 && Near(r.pos.z, 50));
        // A beam 80 high is still in the way at 50: blocked, the walk goes on; the same beam reaches only to x 1100, so
        // step 4 (x = 1100, footprint to 1130) still meets it and step 5 (1125, reaching from 1095) as well; step 6 (1150: 1120..1180) is free.
        e.scene.objects.clear();
        e.scene.objects.push_back(Box(1000, 1010, 0, 1100, 1060, 80));
        r = e.Run({MakeNav(500, 500, 2000, 1500, 0)});
        CHECK(!r.trace.empty() && r.trace[0].outcome == "blocked");
        CHECK(r.placed && r.steps == 6 && Near(r.pos.x, 1150) && Near(r.pos.z, 0));
        // The raise must leave the finalize window: the navmesh 140 below the Highest Z Pos (step 2 passes); at the raised z = 50
        // the marker is 190 above it (> 180): no door triangle.
        e.scene.objects.clear();
        e.scene.objects.push_back(Box(1000, 1010, 0, 1100, 1060, 40));
        r = e.Run({MakeNav(500, 500, 2000, 1500, -140)});
        CHECK(!r.trace.empty() && r.trace[0].outcome == "no_door_triangle");
        // ... and 130 below: 180 exactly: found.
        r = e.Run({MakeNav(500, 500, 2000, 1500, -130)});
        CHECK(r.placed && r.steps == 1 && Near(r.pos.z, 50));
    }
}

void TestProcedureCellAndInterior() {
    // Exterior: finalize looks at the navmeshes of the marker's cell. A navmesh of the neighbouring cell (gx 1) counts for
    // step 2 but not for the door search of a marker in cell 0.
    {
        Env e;
        e.params.stopIfFine = false;
        e.marker = {1500, 1000, 0};
        nm::Result r = e.Run({MakeNav(500, 500, 2000, 1500, 0, true, 1, 0)});
        CHECK(!r.placed && r.trace[0].outcome == "no_door_triangle");
        r = e.Run({MakeNav(500, 500, 2000, 1500, 0, true, 0, 0)});
        CHECK(r.placed);
    }
    // The walk can leave the cell: a door at x 4090: step 1 is at 4115, in cell 1. A cell 1 navmesh registers there.
    {
        Env e;
        nm::HeightField land;
        land.Add(0, 0, std::vector<float>(33 * 33, 0.0f));
        land.Add(1, 0, std::vector<float>(33 * 33, 0.0f));
        e.scene.land = &land;
        e.door = nm::MakeObb(kDoorBox, {4090, 1000, 0}, {0, 0, 0}, 1.0);
        e.marker = {4200, 1000, 0};
        e.params.stopIfFine = false;
        nm::Result r = e.Run({MakeNav(4000, 500, 5000, 1500, 0, true, 1, 0), MakeNav(3000, 500, 4096, 1500, 0, true, 0, 0)});
        CHECK(r.placed && r.steps == 1 && Near(r.pos.x, 4115));
        // Only cell 0's navmesh: step 1 at 4115 is on no navmesh of its cell... and not under any triangle (it ends at 4096).
        r = e.Run({MakeNav(3000, 500, 4096, 1500, 0, true, 0, 0)});
        CHECK(!r.placed);
    }
    // No land cell under a step: reported, the walk goes on.
    {
        Env e;
        nm::HeightField land;   // empty
        e.scene.land = &land;
        e.params.stopIfFine = false;
        nm::Result r = e.Run({MakeNav(500, 500, 2000, 1500, 0)});
        CHECK(!r.placed && r.trace.size() == 12 && r.trace[0].outcome == "no_land");
    }
    // Interior: no landscape. The floor is the first box met going down from the door's z (here its base z, 0): a slab -200 .. 0.
    {
        Env e;
        e.scene.land = nullptr;
        e.params.stopIfFine = false;
        e.scene.objects.push_back(Box(500, 500, -200, 2000, 1500, 0));
        nm::Result r = e.Run({MakeNav(500, 500, 2000, 1500, 0, false)});
        CHECK(r.placed && r.steps == 1 && Near(r.pos.z, 0) && Near(r.trace[0].highestZ, 0));
        // Without any floor box the live navmesh under the step is the floor (kit pieces whose one collision object holds floor and walls).
        e.scene.objects.clear();
        r = e.Run({MakeNav(500, 500, 2000, 1500, 0, false)});
        CHECK(r.placed && r.steps == 1 && Near(r.pos.z, 0) && r.floorSource == "navmesh" && r.floorRef.empty());
        // With nothing below the start at all (the navmesh lies above the door) there is no floor (the old "150 below the door" is gone): every step says no_floor.
        r = e.Run({MakeNav(500, 500, 2000, 1500, 300, false)});
        CHECK(!r.placed && r.trace.size() == 12 && r.trace[0].outcome == "no_floor" && r.reason == "no_floor_in_range" && r.detail.find("no floor within 300 units in front of the door") != std::string::npos);
        // The range is the search's own, step x maxSteps, computed from Params (not a separate number): 10 x 5 names 50.
        e.params.step = 10;
        e.params.maxSteps = 5;
        r = e.Run({MakeNav(500, 500, 2000, 1500, 300, false)});
        CHECK(!r.placed && r.trace.size() == 5 && r.reason == "no_floor_in_range" && r.detail.find("no floor within 50 units in front of the door") != std::string::npos);
        CHECK(nm::RangeText(e.params) == "50");
        // A floor on one step only (a navmesh under the last step) is not "no floor": that step is judged and the others do not make the reason.
        e.params = nm::Params();
        e.params.stopIfFine = false;
        r = e.Run({MakeNav(1290, 500, 2000, 1500, 0, false)});
        CHECK(r.reason != "no_floor_in_range");
    }
    // A door whose own plane is unclear is the one case with a reason of its own: here a marker present and a navmesh
    // that registers it: nothing to do and no frame needed.
    {
        Env e;
        nm::Result r = e.Run({MakeNav(500, 500, 2000, 1500, 0)});
        CHECK(r.alreadyFine);
    }
    // The heading faces away from the door whatever the side: a door facing west gets heading -90 degrees.
    {
        Env e;
        e.marker = {900, 1000, 0};
        e.params.stopIfFine = false;
        nm::Result r = e.Run({MakeNav(500, 500, 2000, 1500, 0)});
        CHECK(r.placed && Near(r.pos.x, 975) && Near(r.rotZ, -3.14159265358979323846 / 2));
    }
}

// --- reading a load order ----------------------------------------------------------------------------------------------

Mesh QuadMesh(float x0, float y0, float x1, float y1, float z) {
    Mesh m;
    m.world = kWorldId, m.gx = 0, m.gy = 0;
    m.verts = {{x0, y0, z}, {x1, y0, z}, {x1, y1, z}, {x0, y1, z}};
    m.tris = {{{0, 1, 2}, {kNone, kNone, 1}, 0}, {{0, 2, 3}, {0, kNone, kNone}, 0}};
    Regrid(m);
    return m;
}

Bytes Obnd(int x1, int y1, int z1, int x2, int y2, int z2) {
    Bytes b;
    for (int v : {x1, y1, z1, x2, y2, z2}) U16(&b, static_cast<uint16_t>(static_cast<int16_t>(v)));
    return b;
}

Bytes StatB(uint32_t id, const char* edid, const Bytes& obnd, const char* type = "STAT") {
    Bytes body = Sub("EDID", Str(edid));
    if (!obnd.empty()) body = Join({body, Sub("OBND", obnd)});
    return Rec(type, 0, id, body);
}

Bytes RefrB(uint32_t id, uint32_t base, float x, float y, float z, float rotZ = 0, float scale = 0, uint32_t flags = 0, bool xprm = false) {
    Bytes name;
    U32(&name, base);
    Bytes data;
    for (float f : {x, y, z, 0.0f, 0.0f, rotZ}) F32(&data, f);
    Bytes body = Join({Sub("NAME", name), Sub("DATA", data)});
    if (xprm) body = Join({body, Sub("XPRM", Bytes(32, 0))});
    if (scale != 0) {
        Bytes s;
        F32(&s, scale);
        body = Join({body, Sub("XSCL", s)});
    }
    return Rec("REFR", flags, id, body);
}

Bytes LandB(uint32_t id, float offset, int8_t first = 0) {
    Bytes v;
    F32(&v, offset);
    Bytes d(33 * 33 + 3, 0);
    d[0] = static_cast<uint8_t>(first);
    v.insert(v.end(), d.begin(), d.end());
    return Rec("LAND", 0, id, Sub("VHGT", v));
}

Bytes PluginBytes(const char* master, const Bytes& groups) {
    Bytes tes4 = Sub("HEDR", Hedr(1.71f, 0, 0x900));
    if (master) tes4 = Join({tes4, Sub("MAST", Str(master)), Sub("DATA", Bytes(8, 0))});
    return Join({Rec("TES4", master ? 0 : 1, 0, tes4), groups});
}

std::unique_ptr<Plugin> Open(const Bytes& b, const char* name) {
    std::string err;
    auto p = Plugin::FromMemory(b.data(), b.size(), name, g_catalog, &err);
    if (!p) printf("  open %s: %s\n", name, err.c_str());
    return p;
}

void TestGather() {
    Mesh nav = QuadMesh(500, 500, 2500, 2500, 0);
    // Skyrim.esm: a world with a cell (0, 0) holding the land, references and a navmesh; a persistent reference.
    //   bases: 000900 a wall 200 x 200 x 100, 000901 XMarker (box), 000902 a statue without OBND, 000903 a light, 000904 a zero box,
    //   000905 a stone ("TestMarkerStone": not a marker by name).
    CellDef c;
    c.id = 0x000100, c.x = 0, c.y = 0;
    c.navs = {{0x000800, nav}};
    c.refs = Join({LandB(0x000150, 0.0f),
                   RefrB(0x000A01, 0x900, 1000, 1000, 0),                    // kept
                   RefrB(0x000A02, 0x901, 1000, 1200, 0),                    // XMarker
                   RefrB(0x000A03, 0x902, 1000, 1400, 0),                    // no OBND
                   RefrB(0x000A04, 0x903, 1000, 1600, 0),                    // light
                   RefrB(0x000A05, 0x904, 1000, 1800, 0),                    // zero box
                   RefrB(0x000A06, 0x905, 1600, 1000, 0, 0, 2.0f),           // the stone, scale 2: kept
                   RefrB(0x000A07, 0x900, 3900, 3900, 0),                    // far outside
                   RefrB(0x000A08, 0x900, 1200, 1200, 0, 0, 0, 0x800),       // initially disabled
                   RefrB(0x000A09, 0x900, 1800, 1800, 0, 0, 0, 0, true),     // a primitive volume
                   RefrB(0x000A0A, 0x900, 2000, 2000, 0),                    // the door itself (ignored)
                   RefrB(0x000A0B, 0x900, 1400, 1400, 0)});                  // moved by the patch
    Bytes persist = Join({RefrB(0x000B01, 0x900, 1500, 1500, 0), RefrB(0x000B02, 0x900, 9000, 9000, 0)});
    Bytes bases = Group(Label("STAT"), 0,
                        Join({StatB(0x000900, "TestWall", Obnd(-100, -100, 0, 100, 100, 100)), StatB(0x000901, "XMarker", Obnd(-18, -20, 0, 18, 18, 16)),
                              StatB(0x000902, "TestStatue", {}), StatB(0x000904, "TestZero", Obnd(0, 0, 0, 0, 0, 0)),
                              StatB(0x000905, "TestMarkerStone", Obnd(-10, -10, 0, 10, 10, 20))}));
    Bytes lights = Group(Label("LIGH"), 0, StatB(0x000903, "TestLight", Obnd(-10, -10, 0, 10, 10, 10), "LIGH"));
    auto sky = Open(PluginBytes(nullptr, Join({bases, lights, Wrld({c}, persist)})), "Skyrim.esm");
    CHECK(sky != nullptr);
    if (!sky) return;

    // Patch.esp (master Skyrim.esm): the land at 10 (80 units), A0B moved, the navmesh deleted, a new wall.
    CellDef pc;
    pc.id = 0x000100, pc.x = 0, pc.y = 0;
    pc.refs = Join({LandB(0x000150, 10.0f), RefrB(0x000A0B, 0x900, 1800, 1000, 0), Rec("NAVM", 0x20, 0x000800, Bytes{}),
                    RefrB(0x01000A01, 0x900, 700, 700, 0)});   // a new reference of the patch, base from Skyrim.esm
    auto patch = Open(PluginBytes("Skyrim.esm", Wrld({pc})), "Patch.esp");
    CHECK(patch != nullptr);
    if (!patch) return;

    nm::GatherArea area;
    area.worldKey = "Skyrim.esm:00003C";
    area.x0 = 500, area.y0 = 500, area.x1 = 2500, area.y1 = 2500;
    nm::GatherOptions opt;
    opt.ignoreRef = "skyrim.esm:000a0a";
    nm::Gathered g;
    std::string err;
    CHECK(nm::Gather({sky.get()}, area, opt, &g, &err));
    // Kept: A01 (1000,1000), A06 the stone (1600,1000), A0B (1400,1400), the persistent B01 (1500,1500).
    // The persistent B02 at 9000, 9000 and A07 at 3900, 3900 lie outside.
    CHECK(g.stats.objects == 4);
    CHECK(g.stats.markers == 1 && g.stats.noObnd == 2 && g.stats.notSolid == 1 && g.stats.disabledOrDeleted == 1 && g.stats.primitives == 1);
    CHECK(g.stats.outsideArea == 2);
    CHECK(g.land.size() == 1 && g.stats.landCells == 1);
    double z = -1;
    CHECK(g.land.HeightAt(1000, 1000, &z) && Near(z, 0));
    CHECK(g.navs.size() == 1 && g.navs[0].key == "Skyrim.esm:000800" && g.navs[0].nav.tris.size() == 2 && g.navs[0].nav.exterior);
    bool stone = false;
    for (const nm::Obb& o : g.objects)
        if (o.ref == "Skyrim.esm:000A06") stone = Near(o.h[0], 20) && Near(o.h[2], 20) && Near(o.c[2], 20);   // OBND (-10..10, 0..20) at scale 2
    CHECK(stone);

    // The excluded navmesh is left out.
    nm::GatherOptions ex = opt;
    ex.excludeNavs = {"Skyrim.esm:000800"};
    nm::Gathered g2;
    CHECK(nm::Gather({sky.get()}, area, ex, &g2, &err) && g2.navs.empty());

    // With the patch: the last copy wins. The land is 80; A0B moved to x 1800; the navmesh is deleted; the patch's own wall is in.
    nm::Gathered g3;
    CHECK(nm::Gather({sky.get(), patch.get()}, area, opt, &g3, &err));
    CHECK(g3.land.HeightAt(1000, 1000, &z) && Near(z, 80));
    CHECK(g3.navs.empty());
    bool moved = false, fresh = false;
    for (const nm::Obb& o : g3.objects) {
        if (o.ref == "Skyrim.esm:000A0B") moved = Near(o.c[0], 1800);
        if (o.ref == "Patch.esp:000A01" || o.ref == "Patch.esp:01000A01") fresh = true;
    }
    CHECK(moved);
    CHECK(g3.stats.objects == 5);
    (void)fresh;

    // A smaller area keeps fewer: x 900..1100, y 900..1100 reaches A01 (box to 900..1100 +- 100) and not the stone.
    nm::GatherArea small = area;
    small.x0 = 950, small.x1 = 1050, small.y0 = 950, small.y1 = 1050;
    nm::Gathered g4;
    CHECK(nm::Gather({sky.get()}, small, opt, &g4, &err) && g4.objects.size() == 1 && g4.objects[0].ref == "Skyrim.esm:000A01");

    // The wrong key is an error, not an empty answer.
    nm::GatherArea bad = area;
    bad.worldKey = "nonsense";
    CHECK(!nm::Gather({sky.get()}, bad, opt, &g4, &err) && !err.empty());
}

// An interior cell: the references of that cell only.
void TestGatherInterior() {
    Bytes bases = Group(Label("STAT"), 0, StatB(0x000900, "TestWall", Obnd(-50, -50, 0, 50, 50, 100)));
    Bytes cellBody = Join({Sub("EDID", Str("Inn")), Sub("DATA", Bytes{1, 0})});
    Bytes temp = Join({RefrB(0x000A01, 0x900, 100, 100, 0), RefrB(0x000A02, 0x900, 5000, 5000, 0)});
    Bytes cell = Rec("CELL", 0, 0x000801, cellBody);
    Bytes interior = Group(Label("CELL"), 0, Group(1, 2, Group(0, 3, Join({cell, Group(0x000801, 6, Group(0x000801, 9, temp))}))));
    // An exterior cell with a reference at the same x, y: not this cell's.
    CellDef c;
    c.id = 0x000100, c.x = 0, c.y = 0;
    c.refs = RefrB(0x000A03, 0x900, 120, 120, 0);
    auto sky = Open(PluginBytes(nullptr, Join({bases, Wrld({c}), interior})), "Skyrim.esm");
    CHECK(sky != nullptr);
    if (!sky) return;
    nm::GatherArea a;
    a.interior = true;
    a.cellKey = "Skyrim.esm:000801";
    a.x0 = -500, a.y0 = -500, a.x1 = 500, a.y1 = 500;
    nm::Gathered g;
    std::string err;
    CHECK(nm::Gather({sky.get()}, a, nm::GatherOptions(), &g, &err));
    CHECK(g.objects.size() == 1 && g.objects[0].ref == "Skyrim.esm:000A01" && g.stats.outsideArea == 1 && g.land.size() == 0);
    a.cellKey = "";
    CHECK(!nm::Gather({sky.get()}, a, nm::GatherOptions(), &g, &err));
}

// The door as a reference: the door's box, its partner's marker, the objects round it, the navmeshes, the result.
void TestPlaceForDoorSynthetic() {
    // A door base 000900 (OBND -5 -50 0 5 50 200) at (1000, 1000) facing east in the persistent cell; its partner (an interior door
    // 000B01) with XTEL to it and the marker at (1100, 1000, 0). The live navmesh covers x 1200..2000 only (the drop removed the
    // one under the door), so the marker moves east until the navmesh: step 8 (x = 1200).
    Bytes xtelFor;
    {
        Bytes x;
        U32(&x, 0x000A01);
        F32(&x, 1100), F32(&x, 1000), F32(&x, 0);
        for (int i = 0; i < 3; ++i) F32(&x, 0);
        U32(&x, 0);
        xtelFor = x;
    }
    Bytes doorRef;
    {
        Bytes name, data, x;
        U32(&name, 0x000900);
        for (float f : {1000.0f, 1000.0f, 0.0f, 0.0f, 0.0f, 0.0f}) F32(&data, f);
        U32(&x, 0x000B01);   // its partner
        for (float f : {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f}) F32(&x, f);
        U32(&x, 0);
        doorRef = Rec("REFR", 0, 0x000A01, Join({Sub("NAME", name), Sub("XTEL", x), Sub("DATA", data)}));
    }
    // The interior partner: XTEL names the exterior door and holds the marker position (in the exterior cell).
    Bytes partner;
    {
        Bytes name, data;
        U32(&name, 0x000900);
        for (float f : {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f}) F32(&data, f);
        partner = Rec("REFR", 0, 0x000B01, Join({Sub("NAME", name), Sub("XTEL", xtelFor), Sub("DATA", data)}));
    }
    CellDef c;
    c.id = 0x000100, c.x = 0, c.y = 0;
    c.navs = {{0x000800, QuadMesh(500, 500, 2500, 2500, 0)}, {0x000801, QuadMesh(1200, 500, 2000, 1500, 0)}};
    c.refs = LandB(0x000150, 0.0f);
    Bytes bases = Group(Label("DOOR"), 0, StatB(0x000900, "TestDoor", Obnd(-5, -50, 0, 5, 50, 200), "DOOR"));
    Bytes cellBody = Join({Sub("EDID", Str("Inn")), Sub("DATA", Bytes{1, 0})});
    Bytes interior = Group(Label("CELL"), 0, Group(1, 2, Group(0, 3, Join({Rec("CELL", 0, 0x000801, cellBody), Group(0x000801, 6, Group(0x000801, 9, partner))}))));
    auto sky = Open(PluginBytes(nullptr, Join({bases, Wrld({c}, doorRef), interior})), "Skyrim.esm");
    CHECK(sky != nullptr);
    if (!sky) return;
    // Drop 000800 (the big navmesh): 000801 (x 1200..2000) stays live.
    nm::DoorPlacement dp = nm::PlaceForDoor({sky.get()}, "Skyrim.esm:000A01", {"Skyrim.esm:000800"});
    if (!dp.found || dp.partner != "Skyrim.esm:000B01") printf("  dbg: found %d why %s partner %s world %s cell %s hasMarker %d\n", dp.found, dp.why.c_str(), dp.partner.c_str(), dp.world.c_str(), dp.cell.c_str(), dp.hasMarker);
    CHECK(dp.found && dp.partner == "Skyrim.esm:000B01" && dp.hasMarker && Near(dp.marker.x, 1100) && dp.world == "Skyrim.esm:00003C");
    CHECK(dp.navsConsidered == 1);
    CHECK(dp.result.placed && dp.result.steps == 8 && Near(dp.result.pos.x, 1200) && Near(dp.result.pos.y, 1000) && Near(dp.result.rotZ, 3.14159265358979323846 / 2));
    // With 000800 live the existing marker is on a navmesh already.
    dp = nm::PlaceForDoor({sky.get()}, "Skyrim.esm:000A01", {});
    CHECK(dp.found && dp.result.alreadyFine);
    // A reference that is not there.
    dp = nm::PlaceForDoor({sky.get()}, "Skyrim.esm:000FFF", {});
    CHECK(!dp.found && !dp.why.empty());
}

// --- interiors: the floor by collision, the side by the marker ----------------------------------------------------------

nm::Obb Solid(double x0, double y0, double z0, double x1, double y1, double z1, const char* ref, bool nif = true) {
    nm::Obb b = Box(x0, y0, z0, x1, y1, z1);
    b.ref = ref;
    b.nifCollision = nif;
    return b;
}

// An interior door at (1000, 1000) facing east (marker at 1100), its origin at z `doorZ`, the walk starting at doorZ going down.
struct InEnv {
    nm::Scene scene;
    nm::Obb door;
    V3 marker;
    nm::Params params;
    InEnv(double doorZ = 0) {
        door = nm::MakeObb(kDoorBox, {1000, 1000, static_cast<float>(doorZ)}, {0, 0, 0}, 1.0, "Skyrim.esm:000A00");
        marker = {1100, 1000, static_cast<float>(doorZ)};
        scene.hasDoorZ = true;
        scene.doorZ = doorZ;
        params.stopIfFine = false;
    }
    nm::Result Run(const std::vector<navfin::Nav>& navs) { return nm::PlaceDoorMarker(door, &marker, scene, navs, params); }
};

void TestInteriorFloor() {
    // A floor static under the door: its top (z 0) is the floor, the marker stands on it, and the report names it.
    {
        InEnv e;
        e.scene.objects = {Solid(500, 500, -30, 2000, 1500, 0, "Skyrim.esm:000F01")};
        nm::Result r = e.Run({MakeNav(500, 500, 2000, 1500, 0, false)});
        CHECK(r.placed && r.steps == 1 && Near(r.pos.x, 1025) && Near(r.pos.z, 0));
        CHECK(r.floorRef == "Skyrim.esm:000F01" && r.floorSource == "nif" && r.trace[0].floorRef == "Skyrim.esm:000F01");
        // The same slab with an OBND box says so.
        e.scene.objects = {Solid(500, 500, -30, 2000, 1500, 0, "Skyrim.esm:000F01", false)};
        r = e.Run({MakeNav(500, 500, 2000, 1500, 0, false)});
        CHECK(r.placed && r.floorSource == "obnd");
    }
    // Nothing to stand on (no box, and the navmesh is far above the door): no_floor at every step.
    {
        InEnv e;
        nm::Result r = e.Run({MakeNav(500, 500, 2000, 1500, 300, false)});
        CHECK(!r.placed && r.trace.size() == 12);
        for (const nm::StepTrace& t : r.trace) CHECK(t.outcome == "no_floor");
    }
    // A mesh whose one collision object holds floor, walls and ceiling (cave and mine kit pieces): its box reaches from below the floor to the
    // ceiling, so no box is "met going down"; the live navmesh's surface under the step is the floor, and that piece does not block or lift the marker.
    {
        InEnv e;
        e.scene.objects = {Solid(500, 500, -30, 2000, 1500, 400, "Skyrim.esm:000F20")};
        nm::Result r = e.Run({MakeNav(500, 500, 2000, 1500, 0, false)});
        CHECK(r.placed && r.steps == 1 && Near(r.pos.x, 1025) && Near(r.pos.z, 0));
        CHECK(r.floorSource == "navmesh" && r.floorRef.empty() && r.trace[0].floorSource == "navmesh");
        // A prop standing on that floor (a pillar over step 1) still counts: step 1 fails, step 2 (clear of it) places the marker.
        e.scene.objects.push_back(Solid(1000, 990, 0, 1040, 1010, 300, "Skyrim.esm:000F21"));
        r = e.Run({MakeNav(500, 500, 2000, 1500, 0, false)});
        CHECK(r.placed && r.steps > 1 && r.floorSource == "navmesh");
        // No navmesh under the step: the kit piece is a floor there, with no live navmesh on it. That is "no_navmesh", not "no_floor", and the refusal says which: a floor
        // exists in the range, a live navmesh does not.
        e.scene.objects = {Solid(500, 500, -30, 2000, 1500, 400, "Skyrim.esm:000F20")};
        r = e.Run({MakeNav(500, 500, 1010, 1500, 0, false)});
        CHECK(!r.placed && r.trace[0].outcome == "no_navmesh" && r.reason == "no_live_navmesh_in_range");
        CHECK(r.detail.find("no live navmesh within 300 units in front of the door: there is a floor") != std::string::npos);
        // With nothing over the column at all (the piece ends before the first step) the step is "no_floor" and the whole range "no_floor_in_range".
        e.scene.objects = {Solid(500, 500, -30, 1010, 1500, 400, "Skyrim.esm:000F20")};
        r = e.Run({MakeNav(500, 500, 1010, 1500, 0, false)});
        CHECK(!r.placed && r.trace[0].outcome == "no_floor" && r.reason == "no_floor_in_range");
    }
    // NavFloorAt: the plane nearest the reference z within maxDist (above or below).
    {
        double z = 0;
        CHECK(nm::NavFloorAt({MakeNav(0, 0, 100, 100, 0, false), MakeNav(0, 0, 100, 100, 300, false), MakeNav(0, 0, 100, 100, -300, false)}, 50, 50, 10, 150, &z) && Near(z, 0));
        CHECK(nm::NavFloorAt({MakeNav(0, 0, 100, 100, 60, false), MakeNav(0, 0, 100, 100, -100, false)}, 50, 50, 10, 150, &z) && Near(z, 60));  // a door below its floor
        CHECK(!nm::NavFloorAt({MakeNav(0, 0, 100, 100, 300, false)}, 50, 50, 10, 150, &z));
        CHECK(!nm::NavFloorAt({MakeNav(0, 0, 100, 100, 0, false)}, 500, 500, 10, 150, &z));
    }
    // The search goes DOWN from the door's z: a floor above it (a ceiling slab at 280..300, a mezzanine at 40..60) is not a floor.
    {
        InEnv e;
        e.scene.objects = {Solid(500, 500, 280, 2000, 1500, 300, "Skyrim.esm:000F02"), Solid(500, 500, 40, 2000, 1500, 60, "Skyrim.esm:000F03")};
        nm::Result r = e.Run({MakeNav(500, 500, 2000, 1500, 300, false)});
        CHECK(!r.placed && r.trace[0].outcome == "no_floor");
    }
    // Stacked floors: the first one met going down wins. Door at z 0: the slab with top 0 beats the one with top -300.
    {
        InEnv e;
        e.scene.objects = {Solid(500, 500, -330, 2000, 1500, -300, "Skyrim.esm:000F04"), Solid(500, 500, -20, 2000, 1500, 0, "Skyrim.esm:000F05")};
        nm::Result r = e.Run({MakeNav(500, 500, 2000, 1500, 0, false), MakeNav(500, 500, 2000, 1500, -300, false)});
        CHECK(r.placed && Near(r.pos.z, 0) && r.floorRef == "Skyrim.esm:000F05");
    }
    // The door on the upper of two floors (z 300): the upper slab (top 300) is met first, the lower (top 0) is not.
    {
        InEnv e(300);
        e.scene.objects = {Solid(500, 500, -30, 2000, 1500, 0, "Skyrim.esm:000F06"), Solid(500, 500, 280, 2000, 1500, 300, "Skyrim.esm:000F07")};
        nm::Result r = e.Run({MakeNav(500, 500, 2000, 1500, 300, false), MakeNav(500, 500, 2000, 1500, 0, false)});
        CHECK(r.placed && Near(r.pos.z, 300) && r.floorRef == "Skyrim.esm:000F07");
    }
    // The search starts exactly at the door's z (the rule as stated): a floor whose top is above it is not met going down. The start can be
    // raised (floorSearchUp, 0 by default): with 20 a floor 8 above the door's origin counts, one 40 above still does not.
    {
        InEnv e;
        e.scene.objects = {Solid(500, 500, -30, 2000, 1500, 8, "Skyrim.esm:000F08")};
        nm::Result r = e.Run({MakeNav(500, 500, 2000, 1500, 8, false)});
        CHECK(r.placed && r.trace[0].floorSource == "navmesh" && Near(r.pos.z, 8));  // the box is not met going down: the navmesh is the floor
        r = e.Run({MakeNav(500, 500, 2000, 1500, 300, false)});
        CHECK(!r.placed && r.trace[0].outcome == "no_navmesh");  // the piece is over the column (a floor there), the navmesh is 300 up: no live navmesh at the floor
        e.params.floorSearchUp = 20.0;
        r = e.Run({MakeNav(500, 500, 2000, 1500, 8, false)});
        CHECK(r.placed && r.trace[0].floorSource == "nif" && Near(r.pos.z, 8));
        e.scene.objects = {Solid(500, 500, -30, 2000, 1500, 40, "Skyrim.esm:000F08")};
        r = e.Run({MakeNav(500, 500, 2000, 1500, 40, false)});
        CHECK(r.trace[0].floorSource == "navmesh");  // 40 above is not met going down from 20
    }
    // A table between: the first reference met going down from the door's z is the floor. A table whose top is above that (16, 80) is not
    // met going down: the slab below is the floor and the table is an obstacle the marker is lifted over, as an exterior's objects are.
    {
        InEnv e;
        e.scene.objects = {Solid(500, 500, -30, 2000, 1500, 0, "Skyrim.esm:000F01"), Solid(1015, 985, 0, 1035, 1015, 16, "Skyrim.esm:000F09")};
        nm::Result r = e.Run({MakeNav(500, 500, 2000, 1500, 0, false)});
        CHECK(r.placed && r.steps == 1 && Near(r.pos.z, 16) && r.floorRef == "Skyrim.esm:000F01");
        e.scene.objects = {Solid(500, 500, -30, 2000, 1500, 0, "Skyrim.esm:000F01"), Solid(1015, 985, 0, 1035, 1015, 80, "Skyrim.esm:000F0A")};
        r = e.Run({MakeNav(500, 500, 2000, 1500, 0, false)});
        CHECK(r.trace[0].floorRef == "Skyrim.esm:000F01" && Near(r.trace[0].highestZ, 80));
    }
    // The free-space check is relative to the floor: a pillar over the floor at step 1 (0..300) makes the free z 300 there, a jump over
    // 150 from the previous (0), so step 1 fails and step 2, clear of it, places the marker.
    {
        InEnv e;
        e.scene.objects = {Solid(500, 500, -30, 2000, 1500, 0, "Skyrim.esm:000F01"), Solid(1000, 990, 0, 1040, 1010, 300, "Skyrim.esm:000F0B")};
        nm::Result r = e.Run({MakeNav(500, 500, 2000, 1500, 0, false)});
        CHECK(!r.trace.empty() && r.trace[0].outcome != "placed");
    }
    // A ramp piece rising to 12 at the column is above the start (the door's z): not a floor, an obstacle the marker is lifted over.
    {
        InEnv e;
        e.scene.objects = {Solid(500, 500, -30, 2000, 1500, 0, "Skyrim.esm:000F01"), Solid(1000, 990, 0, 1100, 1010, 12, "Skyrim.esm:000F0C")};
        nm::Result r = e.Run({MakeNav(500, 500, 2000, 1500, 0, false)});
        CHECK(r.placed && r.floorRef == "Skyrim.esm:000F01" && Near(r.pos.z, 12));
    }
    // FindFloor on its own.
    {
        std::vector<nm::Obb> o = {Solid(0, 0, -50, 100, 100, -10, "A"), Solid(0, 0, -10, 100, 100, 6, "B"), Solid(0, 0, 100, 100, 100, 120, "C")};
        nm::Floor f = nm::FindFloor(o, 50, 50, 20, 2);
        CHECK(f.found && f.ref == "B" && Near(f.z, 6));
        f = nm::FindFloor(o, 50, 50, 0, 2);
        CHECK(f.found && f.ref == "A" && Near(f.z, -10));   // B's top (6) is above the start 0
        f = nm::FindFloor(o, 500, 50, 20, 2);
        CHECK(!f.found);
    }
}

// The side the door shows is the side the existing marker is on; only a marker on the plane (or none) leaves it to the door's own axis.
void TestVisibleSide() {
    const double pi = 3.14159265358979323846;
    // A door turned half way round: its local +x points west.
    nm::Obb dw = nm::MakeObb(kDoorBox, {1000, 1000, 0}, {0, 0, static_cast<float>(pi)}, 1.0);
    V3 east{1100, 1000, 0}, west{900, 1000, 0}, nearEast{1001.5f, 1000, 0}, onPlane{1000.5f, 1000, 0};
    nm::DoorFrame f = nm::ComputeDoorFrame(dw, &east);
    CHECK(f.ok && f.sideFromMarker && Near(f.nx, 1));            // the marker wins over the local axis (which points west)
    f = nm::ComputeDoorFrame(dw, &west);
    CHECK(f.ok && f.sideFromMarker && Near(f.nx, -1));
    f = nm::ComputeDoorFrame(dw, &nearEast);                     // 1.5 off the plane is a side
    CHECK(f.ok && f.sideFromMarker && Near(f.nx, 1));
    f = nm::ComputeDoorFrame(dw, &onPlane);                      // 0.5 off the plane: the fallback, the local axis (west)
    CHECK(f.ok && !f.sideFromMarker && Near(f.nx, -1));
    f = nm::ComputeDoorFrame(dw, nullptr);
    CHECK(f.ok && !f.sideFromMarker && Near(f.nx, -1));
    // The marker's side rules the walk and the heading: a door whose axis points west, its marker east: the marker walks east.
    {
        InEnv e;
        e.door = dw;
        e.marker = east;
        e.scene.objects = {Solid(500, 500, -30, 2000, 1500, 0, "Skyrim.esm:000F01")};
        nm::Result r = e.Run({MakeNav(500, 500, 2000, 1500, 0, false)});
        CHECK(r.placed && Near(r.pos.x, 1025) && Near(r.rotZ, pi / 2));
        e.marker = west;
        r = e.Run({MakeNav(500, 500, 2000, 1500, 0, false)});
        CHECK(r.placed && Near(r.pos.x, 975) && Near(r.rotZ, -pi / 2));
    }
    // A door at 45 degrees: the side is still the marker's (the normal is the local x axis turned 45 degrees).
    {
        nm::Obb d45 = nm::MakeObb(kDoorBox, {1000, 1000, 0}, {0, 0, static_cast<float>(-pi / 4)}, 1.0);  // local +x toward north-east
        V3 sw{930, 930, 0}, ne{1070, 1070, 0};
        f = nm::ComputeDoorFrame(d45, &sw);
        CHECK(f.ok && f.sideFromMarker && f.nx < 0 && f.ny < 0);
        f = nm::ComputeDoorFrame(d45, &ne);
        CHECK(f.ok && f.sideFromMarker && f.nx > 0 && f.ny > 0);
    }
}

// The collision section of the NIF library's JSON: the solid objects' bounds, nothing else.
void TestCollisionFromInspect() {
    Value v;
    std::string err;
    const char* js = R"({"collision":{"objects":[
        {"solid":true,"aabb":{"min":[-10,-20,0],"max":[10,20,60]}},
        {"solid":false,"aabb":{"min":[-100,-100,-100],"max":[100,100,100]}},
        {"solid":true,"aabb":null},
        {"solid":true,"aabb":{"min":[0,0,0],"max":[5,5,5]}}]}})";
    CHECK(ParseJson(js, &v, &err));
    nm::MeshCollision mc = nm::CollisionFromInspect(v);
    CHECK(mc.status == nm::MeshCollision::Boxes && mc.boxes.size() == 2);
    if (mc.boxes.size() == 2) CHECK(Near(mc.boxes[0][1], -20) && Near(mc.boxes[0][5], 60) && Near(mc.boxes[1][3], 5));
    // No solid object (only a trigger-like one), or no objects: the mesh has no collision.
    Value v2;
    CHECK(ParseJson(R"({"collision":{"objects":[{"solid":false,"aabb":{"min":[0,0,0],"max":[1,1,1]}}]}})", &v2, &err));
    CHECK(nm::CollisionFromInspect(v2).status == nm::MeshCollision::NoCollision);
    Value v3;
    CHECK(ParseJson(R"({"collision":{"objects":[]}})", &v3, &err));
    CHECK(nm::CollisionFromInspect(v3).status == nm::MeshCollision::NoCollision);
    // The section on its own works too.
    Value v4;
    CHECK(ParseJson(R"({"objects":[{"solid":true,"aabb":{"min":[0,0,0],"max":[5,5,5]}}]})", &v4, &err));
    CHECK(nm::CollisionFromInspect(v4).status == nm::MeshCollision::Boxes);
}

Bytes StatM(uint32_t id, const char* edid, const Bytes& obnd, const char* model, const char* type = "STAT") {
    Bytes body = Sub("EDID", Str(edid));
    if (!obnd.empty()) body = Join({body, Sub("OBND", obnd)});
    if (model) body = Join({body, Sub("MODL", Str(model))});
    return Rec(type, 0, id, body);
}

// An interior of a synthetic plugin: a door, a floor, a table, a decoration without collision, a thing whose mesh cannot be read.
void TestInteriorGather() {
    // Bases and what their meshes say (the provider stands in for the NIF library). Every OBND is wrong on purpose.
    //   floor.nif: one solid object, x 500..1500 y 500..1500 z -10..0   (OBND says -400..400)
    //   table.nif: one solid object, 40 x 40 x 80                       (OBND says 0..200)
    //   decor.nif: no solid collision                                   (OBND says 100 x 100 x 100)
    //   odd.nif:   unreadable: the OBND box (-10..10, 0..30) stands in
    Bytes bases = Join({Group(Label("STAT"), 0, Join({StatM(0x000910, "TestFloor", Obnd(-500, -500, -400, 500, 500, 400), "floor.nif"), StatM(0x000911, "TestTable", Obnd(-20, -20, 0, 20, 20, 200), "table.nif"),
                                                    StatM(0x000912, "TestDecor", Obnd(-50, -50, 0, 50, 50, 100), "decor.nif"), StatM(0x000913, "TestOdd", Obnd(-10, -10, 0, 10, 10, 30), "odd.nif"),
                                                    StatM(0x000914, "TestNoModel", Obnd(-10, -10, 0, 10, 10, 30), nullptr)})),
                        Group(Label("DOOR"), 0, StatM(0x000900, "TestDoor", Obnd(-5, -50, 0, 5, 50, 200), "door.nif", "DOOR"))});
    auto provider = [](const std::string& model) {
        nm::MeshCollision mc;
        if (model == "floor.nif") mc.status = nm::MeshCollision::Boxes, mc.boxes = {{-500, -500, -10, 500, 500, 0}};
        else if (model == "table.nif") mc.status = nm::MeshCollision::Boxes, mc.boxes = {{-20, -20, 0, 20, 20, 80}};
        else if (model == "decor.nif" || model == "door.nif") mc.status = nm::MeshCollision::NoCollision;
        return mc;   // odd.nif: Unavailable
    };
    // The interior 0x801: the door D (A01) at (1000,1000), the floor centred on (1000,1000), a table at 1200, the decoration at 1025,
    // the odd thing and the no-model thing at 1300.
    Bytes xtelD, xtelP;
    for (int w = 0; w < 2; ++w) {
        Bytes& x = w ? xtelP : xtelD;
        U32(&x, w ? 0x000A01 : 0x000B01);
        for (float f : {w ? 1100.0f : 0.0f, w ? 1000.0f : 0.0f, 0.0f, 0.0f, 0.0f, 0.0f}) F32(&x, f);
        U32(&x, 0);
    }
    Bytes doorRef, partner;
    {
        Bytes name, data;
        U32(&name, 0x000900);
        for (float f : {1000.0f, 1000.0f, 0.0f, 0.0f, 0.0f, 0.0f}) F32(&data, f);
        doorRef = Rec("REFR", 0, 0x000A01, Join({Sub("NAME", name), Sub("XTEL", xtelD), Sub("DATA", data)}));
        Bytes data2;
        for (float f : {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f}) F32(&data2, f);
        partner = Rec("REFR", 0, 0x000B01, Join({Sub("NAME", name), Sub("XTEL", xtelP), Sub("DATA", data2)}));
    }
    Mesh nav = QuadMesh(900, 900, 1600, 1100, 0);
    nav.world = 0;
    nav.cell = 0x000801;
    Bytes refs = Join({doorRef, RefrB(0x000A02, 0x910, 1000, 1000, 0), RefrB(0x000A03, 0x911, 1200, 1000, 0), RefrB(0x000A04, 0x912, 1025, 1000, 0),
                       RefrB(0x000A05, 0x913, 1300, 1000, 0), RefrB(0x000A06, 0x914, 1300, 1050, 0)});
    Bytes interior = IntCell(0x000801, {{0x000800, nav}}, refs);
    CellDef ext;   // the exterior side: the partner door, persistent
    ext.id = 0x000100, ext.x = 0, ext.y = 0;
    auto sky = Open(PluginBytes(nullptr, Join({bases, Wrld({ext}, partner), interior})), "Skyrim.esm");
    CHECK(sky != nullptr);
    if (!sky) return;

    nm::GatherArea a;
    a.interior = true;
    a.cellKey = "Skyrim.esm:000801";
    a.x0 = 0, a.y0 = 0, a.x1 = 2000, a.y1 = 2000;
    nm::GatherOptions opt;
    opt.ignoreRef = "Skyrim.esm:000A01";
    opt.collision = provider;
    nm::Gathered g;
    std::string err;
    CHECK(nm::Gather({sky.get()}, a, opt, &g, &err));
    // Floor and table from their meshes; the decoration (no collision) and the no-model thing do not count; the unreadable one
    // falls back to its OBND box.
    CHECK(g.stats.nifBoxes == 2 && g.stats.obndBoxes == 1 && g.stats.noCollision == 2 && g.stats.meshesUnreadable == 1 && g.stats.objects == 3);
    for (const nm::Obb& o : g.objects) {
        if (o.ref == "Skyrim.esm:000A02") CHECK(o.nifCollision && Near(o.MaxZ(), 0) && Near(o.MinZ(), -10) && Near(o.h[0], 500));
        if (o.ref == "Skyrim.esm:000A03") CHECK(o.nifCollision && Near(o.MaxZ(), 80) && Near(o.c[0], 1200));
        if (o.ref == "Skyrim.esm:000A05") CHECK(!o.nifCollision && Near(o.MaxZ(), 30));
        CHECK(o.ref != "Skyrim.esm:000A04" && o.ref != "Skyrim.esm:000A06");
    }
    // Without a reader: OBND only (the previous behaviour): the five boxes, the floor's OBND reaching 400 up.
    nm::GatherOptions plain = opt;
    plain.collision = nullptr;
    nm::Gathered g2;
    CHECK(nm::Gather({sky.get()}, a, plain, &g2, &err) && g2.stats.nifBoxes == 0 && g2.stats.obndBoxes == 5 && g2.stats.noCollision == 0);

    // The whole procedure on the door: the marker (1100, 1000) is east, the floor top 0 (nif) is met going down, the decoration at
    // 1025 does not block step 1 (its OBND would), the navmesh covers it: placed at step 1 on the floor.
    nm::DoorPlacement dp = nm::PlaceForDoor({sky.get()}, "Skyrim.esm:000A01", {}, nm::Params(), 0, {}, provider);
    if (!dp.found) printf("  dbg: found %d (%s) placed %d reason %s\n", dp.found, dp.why.c_str(), dp.result.placed, dp.result.reason.c_str());
    CHECK(dp.found && dp.world.empty() && dp.hasMarker);
    CHECK(dp.result.placed || dp.result.alreadyFine);
    nm::Params force;
    force.stopIfFine = false;
    dp = nm::PlaceForDoor({sky.get()}, "Skyrim.esm:000A01", {}, force, 0, {}, provider);
    CHECK(dp.found && dp.result.placed && dp.result.steps == 1 && Near(dp.result.pos.x, 1025) && Near(dp.result.pos.z, 0));
    CHECK(dp.result.floorRef == "Skyrim.esm:000A02" && dp.result.floorSource == "nif");
    CHECK(dp.stats.nifBoxes == 2 && dp.stats.noCollision == 2);
    // With OBND only the floor box (top 400) is not met going down from a door at z 0: the live navmesh is the floor (it is the floor piece's own box
    // that reaches over the room, so it does not count as an obstacle), and the decoration's box lifts the marker.
    dp = nm::PlaceForDoor({sky.get()}, "Skyrim.esm:000A01", {}, force);
    CHECK(dp.found && dp.result.trace[0].floorSource == "navmesh");
    if (getenv("SKQE_DM_VERBOSE")) printf("  obnd-only trace: %s placed %d z %.1f\n", dp.result.trace.empty() ? "" : dp.result.trace[0].outcome.c_str(), dp.result.placed, dp.result.pos.z);
}

// --- the real data -----------------------------------------------------------------------------------------------------

std::wstring MarkMasters() {
    std::wstring m = FinEnv(L"SKQE_FIN_MASTERS");
    if (!m.empty()) return m;
    return L"C:\\dbwork\\qs_corpus\\";   // the 80 Bethesda plugins
}

// A vanilla exterior load door with its vanilla navmesh kept live: the procedure's placement is compared with the marker
// the game has (the partner's XTEL). The distance is printed; the check is that it is found within the 300 limit and
// near the vanilla marker.
// Boxes with a half extent over 700 in x or y are left out (a building's box covers its porch): see GatherOptions::ignoreBoxHalfOver.
// With none left out the Whiterun doors all fail (a big box tops every step). Measured: 4 of 6 placed, 27.9 .. 91.9 units from the vanilla marker.
double g_dmBig = 700;
void TestRealDoors() {
    const std::wstring dir = MarkMasters();
    if (!FinExists(dir + L"Skyrim.esm")) {
        printf("  (door marker real data skipped: %ls not found)\n", dir.c_str());
        return;
    }
    std::vector<std::unique_ptr<Plugin>> owned;
    std::vector<const Plugin*> order;
    for (const wchar_t* name : {L"Skyrim.esm", L"Update.esm", L"Dawnguard.esm", L"HearthFires.esm", L"Dragonborn.esm"}) {
        std::string err;
        auto p = Plugin::Open(dir + name, g_catalog, &err);
        if (!p) {
            printf("  (door marker real data skipped: %ls: %s)\n", name, err.c_str());
            return;
        }
        order.push_back(p.get());
        owned.push_back(std::move(p));
    }
    // Whiterun: Dragonsreach's door, the Whiterun Drunken Huntsman and others, by their references (partner-door markers
    // lie within ~120 units of the door in the vanilla data).
    const char* const kDoors[] = {"Skyrim.esm:01A6FF", "Skyrim.esm:0506F9", "Skyrim.esm:01B1F1", "Skyrim.esm:01A6F7", "Skyrim.esm:0252CB", "Skyrim.esm:01DB52"};
    int placed = 0, near60 = 0, total = 0;
    double worst = 0;
    for (const char* ref : kDoors) {
        nm::Params prm;
        prm.stopIfFine = false;   // the vanilla navmesh is live: run the walk anyway, to see where it would put the marker
        nm::DoorPlacement dp = nm::PlaceForDoor(order, ref, {}, prm, g_dmBig);
        ++total;
        if (!dp.found) {
            printf("  door %s: %s\n", ref, dp.why.c_str());
            continue;
        }
        const double dist = dp.result.placed ? std::hypot(dp.result.pos.x - dp.marker.x, dp.result.pos.y - dp.marker.y) : -1.0;
        printf("  door %s: vanilla marker (%.0f, %.0f, %.0f); %s", ref, dp.marker.x, dp.marker.y, dp.marker.z,
               dp.result.placed ? "" : (dp.result.reason + " ").c_str());
        if (dp.result.placed) printf("placed at step %d (%.1f, %.1f, %.1f) heading %.3f, %.1f units from the vanilla marker", dp.result.steps, dp.result.pos.x, dp.result.pos.y, dp.result.pos.z, dp.result.rotZ, dist);
        printf("; objects %llu land cells %llu of %llu navmeshes %zu\n", U64c(dp.stats.objects), U64c(dp.stats.landCells), U64c(dp.stats.landWanted), dp.navsConsidered);
        if (dp.result.placed) {
            ++placed;
            worst = std::max(worst, dist);
            if (dist <= 60) ++near60;
        }
        for (const nm::StepTrace& st : dp.result.trace) printf("    step %d (%.0f, %.0f) z %.1f %s\n", st.step, st.x, st.y, st.highestZ, st.outcome.c_str());
        for (const std::string& pr2 : dp.problems) printf("    problem: %s\n", pr2.c_str());
        CHECK(dp.stats.landCells >= 1 && dp.navsConsidered >= 1);
    }
    printf("  door markers: %d of %d placed, %d within 60 units of the vanilla marker, worst %.1f\n", placed, total, near60, worst);
    CHECK(placed >= 3);
    CHECK(worst <= 120);
}

// Interior load doors of the vanilla game, the vanilla navmesh kept live: where the procedure (floor by collision, side by the existing
// marker) puts the marker against where the game has it. Needs SKQE_GAME_DATA (the Data folder, with the NIF library built in).
void TestRealInteriorDoors() {
    if (kFinGameData.empty() || !FinExists(kFinGameData + L"\\Skyrim.esm")) {
        printf("  (door marker interiors skipped: SKQE_GAME_DATA not set)\n");
        return;
    }
    std::vector<std::unique_ptr<Plugin>> owned;
    std::vector<const Plugin*> order;
    for (const wchar_t* name : {L"Skyrim.esm", L"Update.esm", L"Dawnguard.esm", L"HearthFires.esm", L"Dragonborn.esm"}) {
        std::string err;
        auto p = Plugin::Open(kFinGameData + L"\\" + name, g_catalog, &err);
        if (!p) {
            printf("  (door marker interiors skipped: %ls: %s)\n", name, err.c_str());
            return;
        }
        order.push_back(p.get());
        owned.push_back(std::move(p));
    }
    // Further plugins after the masters, for the real-data check of one door against a bigger load order: SKQE_DM_EXTRA is either file names of the Data folder
    // separated by ';', or '@' and the path of a list file with one plugin path per line (the five masters in it are skipped). Update.esm:002FC9 leads to a
    // Creation Club test cell (ccEEJSSE003-Hollow.esl).
    if (const wchar_t* ex = _wgetenv(L"SKQE_DM_EXTRA")) {
        std::wstring all = ex;
        std::vector<std::wstring> paths;
        if (!all.empty() && all[0] == L'@') {
            std::ifstream in(std::filesystem::path(all.substr(1)));
            std::string line;
            while (std::getline(in, line)) {
                while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
                if (!line.empty()) paths.push_back(std::filesystem::u8path(line).wstring());
            }
        } else {
            for (size_t at = 0; at < all.size();) {
                size_t semi = all.find(L';', at);
                if (semi == std::wstring::npos) semi = all.size();
                if (semi > at) paths.push_back(kFinGameData + L"\\" + all.substr(at, semi - at));
                at = semi + 1;
            }
        }
        for (const std::wstring& path : paths) {
            const std::wstring base = std::filesystem::path(path).filename().wstring();
            bool isMaster = false;
            for (const wchar_t* name : {L"Skyrim.esm", L"Update.esm", L"Dawnguard.esm", L"HearthFires.esm", L"Dragonborn.esm"}) isMaster = isMaster || _wcsicmp(base.c_str(), name) == 0;
            if (isMaster) continue;
            std::string err;
            auto p = Plugin::Open(path, g_catalog, &err);
            if (!p) {
                printf("  (extra plugin %ls: %s)\n", path.c_str(), err.c_str());
                continue;
            }
            order.push_back(p.get());
            owned.push_back(std::move(p));
        }
    }
    nm::CollisionProvider provider = nm::MakeNifCollisionProvider(kFinGameData, std::wstring());
    if (!provider) {
        printf("  (door marker interiors skipped: no NIF support in this build)\n");
        return;
    }
    // The load doors whose markers lie in the cell Skyrim.esm:03B698 (the navmesh 0A3DBF's cell).
    const char* const kDoors[] = {"Skyrim.esm:0A1E20", "Skyrim.esm:0A3DE1", "Skyrim.esm:105CE4", "Update.esm:002FC9",
                                  // the inside doors of the Whiterun doors used above: floors are separate statics there
                                  "Skyrim.esm:016617", "Skyrim.esm:056F98", "Skyrim.esm:0165C7", "Skyrim.esm:02E712", "Skyrim.esm:01DB63"};
    int placed = 0, near100 = 0, total = 0, housePlaced = 0, houseNear = 0;
    double worst = 0, houseWorst = 0;
    size_t doorNo = 0;
    for (const char* ref : kDoors) {
        const bool house = doorNo++ >= 4;
        nm::Params prm;
        prm.stopIfFine = false;   // the vanilla navmesh is live: run the walk anyway
        nm::DoorPlacement dp = nm::PlaceForDoor(order, ref, {}, prm, g_dmBig, {}, provider);
        ++total;
        if (!dp.found) {
            printf("  door %s: %s\n", ref, dp.why.c_str());
            continue;
        }
        const double dist = dp.result.placed ? std::sqrt(std::pow(dp.result.pos.x - dp.marker.x, 2) + std::pow(dp.result.pos.y - dp.marker.y, 2) + std::pow(dp.result.pos.z - dp.marker.z, 2)) : -1.0;
        printf("  door %s (cell %s): vanilla marker (%.0f, %.0f, %.0f); ", ref, dp.cell.c_str(), dp.marker.x, dp.marker.y, dp.marker.z);
        if (dp.result.placed) printf("placed at step %d (%.1f, %.1f, %.1f), %.1f units from it, floor %s (%s)", dp.result.steps, dp.result.pos.x, dp.result.pos.y, dp.result.pos.z, dist, dp.result.floorRef.c_str(), dp.result.floorSource.c_str());
        else printf("%s", dp.result.reason.c_str());
        printf("; boxes nif %llu obnd %llu, no collision %llu, big left out %llu, unreadable %llu, navmeshes %zu\n", U64c(dp.stats.nifBoxes), U64c(dp.stats.obndBoxes), U64c(dp.stats.noCollision),
               U64c(dp.stats.bigBoxes), U64c(dp.stats.meshesUnreadable), dp.navsConsidered);
        if (getenv("SKQE_DM_VERBOSE") && dp.world.empty()) {
            nm::GatherArea ga;
            ga.interior = true;
            ga.cellKey = dp.cell;
            ga.x0 = dp.doorPos.x - 400, ga.x1 = dp.doorPos.x + 400, ga.y0 = dp.doorPos.y - 400, ga.y1 = dp.doorPos.y + 400;
            nm::GatherOptions go;
            go.ignoreRef = dp.door;
            go.collision = provider;
            go.wantNavs = false;
            nm::Gathered g;
            std::string gerr;
            nm::Gather(order, ga, go, &g, &gerr);
            printf("    door at (%.0f, %.0f, %.0f); objects near it:\n", dp.doorPos.x, dp.doorPos.y, dp.doorPos.z);
            for (const nm::Obb& o : g.objects) printf("      %s %s z %.0f..%.0f centre (%.0f, %.0f) half (%.0f, %.0f, %.0f)\n", o.ref.c_str(), o.nifCollision ? "nif" : "obnd", o.MinZ(), o.MaxZ(), o.c[0], o.c[1], o.h[0], o.h[1], o.h[2]);
        }
        if (getenv("SKQE_DM_VERBOSE")) {
            std::vector<std::pair<uint64_t, std::string>> top;
            for (const auto& [m, n] : dp.stats.noCollisionModels) top.push_back({n, m});
            std::sort(top.rbegin(), top.rend());
            for (size_t i = 0; i < top.size() && i < 25; ++i) printf("      no collision x%llu: %s\n", U64c(top[i].first), top[i].second.c_str());
        }
        if (dp.result.placed) {
            ++placed;
            worst = std::max(worst, dist);
            if (dist <= 100) ++near100;
            if (house) {
                ++housePlaced;
                houseWorst = std::max(houseWorst, dist);
                if (dist <= 100) ++houseNear;
                CHECK(std::fabs(dp.result.pos.z - dp.marker.z) <= 30);   // the same floor level as the game's marker
            }
        } else {
            for (const nm::StepTrace& st : dp.result.trace) printf("    step %d (%.0f, %.0f) %s%s%s\n", st.step, st.x, st.y, st.outcome.c_str(), st.floorRef.empty() ? "" : " floor ", st.floorRef.c_str());
        }
    }
    // Update.esm:002FC9 (a door of the mine cell Skyrim.esm:03B698 with an all-zero OBND on its base, so the plane normal is the door's heading) with the five masters alone and
    // nothing dropped, the walk run anyway: its existing marker lies 40 units along the heading, so the visible side is the heading's and the steps go that way (-x, away
    // from the door), not along the wall. The mine's navmesh Skyrim.esm:0A3DBF is under the door and is the floor: placed at step 1.
    {
        nm::Params prm;
        prm.stopIfFine = false;
        const nm::DoorPlacement pl = nm::PlaceForDoor(order, "Update.esm:002FC9", {}, prm, g_dmBig, {}, provider);
        const double dx = pl.result.pos.x - pl.doorPos.x, dy = pl.result.pos.y - pl.doorPos.y;
        printf("  door Update.esm:002FC9, nothing dropped: placed %d at step %d (%.1f, %.1f), %.1f units from the door's position, frame (%.3f, %.3f) from the marker %d\n", pl.result.placed, pl.result.steps, pl.result.pos.x, pl.result.pos.y,
               std::sqrt(dx * dx + dy * dy), pl.result.frame.nx, pl.result.frame.ny, pl.result.frame.sideFromMarker);
        CHECK(pl.found && pl.result.placed && pl.result.frame.sideFromMarker);
        // The heading (rot_z 4.82) points to (sin, cos) = (-0.99, 0.10): the frame, and every step, follows it.
        CHECK(pl.result.frame.nx < -0.9 && std::fabs(pl.result.frame.ny) < 0.3);
        for (const nm::StepTrace& st : pl.result.trace) CHECK((st.x - pl.doorPos.x) * pl.result.frame.nx + (st.y - pl.doorPos.y) * pl.result.frame.ny > 0);
        // (with the Creation Club plugin in the order the marker is not the master's: see below)
        if (!_wgetenv(L"SKQE_DM_EXTRA")) CHECK(pl.result.placed && std::sqrt(std::pow(pl.result.pos.x - pl.marker.x, 2) + std::pow(pl.result.pos.y - pl.marker.y, 2)) <= 30);
    }
    // The same door with the cell's one navmesh dropped (Skyrim.esm:0A3DBF, so no live navmesh to stand on): the mine's pieces are one collision object each, floor and walls
    // together, so there IS a floor in front of the door, and the refusal says what is missing: no_live_navmesh_in_range (not no_floor_in_range), the range named. (The volume
    // Update.esm:002FCE across the passage is a primitive, skipped like every primitive: it plays no part.)
    {
        nm::Params prm;
        prm.stopIfFine = false;
        const nm::DoorPlacement nf = nm::PlaceForDoor(order, "Update.esm:002FC9", {"Skyrim.esm:0A3DBF"}, prm, g_dmBig, {}, provider);
        printf("  door Update.esm:002FC9, navmesh Skyrim.esm:0A3DBF dropped: %s (%s)\n", nf.found ? (nf.result.placed ? "placed" : nf.result.reason.c_str()) : nf.why.c_str(), nf.result.detail.c_str());
        std::map<std::string, int> outcomes;
        for (const nm::StepTrace& st : nf.result.trace) ++outcomes[st.outcome];
        for (const auto& [k, c] : outcomes) printf("    %s x%d\n", k.c_str(), c);
        CHECK(nf.found && !nf.result.placed && nf.result.reason == "no_live_navmesh_in_range");
        CHECK(nf.result.detail.find("no live navmesh within 300 units in front of the door: there is a floor") != std::string::npos);
        CHECK(outcomes["no_navmesh"] > 0 && outcomes.count("placed") == 0);
    }
    // With ccEEJSSE003-Hollow.esl in the order (SKQE_DM_EXTRA) the test cell Update.esm:002F98 is the one Update.esm:002FC9 leads to, and that plugin's override of the partner
    // door Update.esm:002FCC moves its marker to the far side of the passage's blocker (Update.esm:002FCE, 294.7 units out). The procedure for 002FC9 follows that marker: its
    // frame is the heading and the marker is placed on the door's side of the blocker; for 002FCC itself the result is printed and a placement or a refusal reason is required.
    if (_wgetenv(L"SKQE_DM_EXTRA")) {
        nm::Params prm;
        prm.stopIfFine = false;
        const nm::DoorPlacement d9 = nm::PlaceForDoor(order, "Update.esm:002FC9", {}, prm, g_dmBig, {}, provider);
        printf("  door Update.esm:002FC9 with the extra plugins: %s at step %d (%.0f, %.0f), marker (%.0f, %.0f)\n", d9.found ? (d9.result.placed ? "placed" : d9.result.reason.c_str()) : "not found", d9.result.steps, d9.result.pos.x,
               d9.result.pos.y, d9.marker.x, d9.marker.y);
        CHECK(d9.found && d9.result.placed);
        // On the door's side of the blocker (294.7 units out along the heading): 100 units from the door.
        CHECK(d9.result.placed && std::sqrt(std::pow(d9.result.pos.x - d9.doorPos.x, 2) + std::pow(d9.result.pos.y - d9.doorPos.y, 2)) < 250);
        const nm::DoorPlacement cc = nm::PlaceForDoor(order, "Update.esm:002FCC", {}, prm, g_dmBig, {}, provider);
        printf("  door Update.esm:002FCC (cell %s): %s%s%s\n", cc.cell.c_str(), cc.found ? (cc.result.placed ? "placed" : cc.result.reason.c_str()) : "not found: ", cc.found ? "" : cc.why.c_str(),
               cc.result.detail.empty() ? "" : (std::string(" (") + cc.result.detail + ")").c_str());
        for (const nm::StepTrace& st : cc.result.trace) printf("    step %d (%.0f, %.0f) %s\n", st.step, st.x, st.y, st.outcome.c_str());
        CHECK(cc.found && (cc.result.placed || !cc.result.reason.empty()));
    }
    printf("  interior door markers: %d of %d placed, %d within 100 units of the vanilla marker, worst %.1f\n", placed, total, near100, worst);
    // The houses' floors are separate statics with collision: the floor is found for most of them and the marker lands within
    // two steps of the game's. The mine's pieces (one collision object per room section, floor and walls together) give no floor.
    CHECK(housePlaced >= 4 && houseNear >= 4 && houseWorst <= 100);
}

// The Whiterun doors again with the objects' shapes from the meshes' collision, against the boxes of their bases, and with the large-box filter
// at different values. Printed only (the numbers go in the documentation); needs SKQE_GAME_DATA.
void TestRealExteriorCollision() {
    if (kFinGameData.empty() || !FinExists(kFinGameData + L"\\Skyrim.esm")) return;
    std::vector<std::unique_ptr<Plugin>> owned;
    std::vector<const Plugin*> order;
    for (const wchar_t* name : {L"Skyrim.esm", L"Update.esm", L"Dawnguard.esm", L"HearthFires.esm", L"Dragonborn.esm"}) {
        std::string err;
        auto p = Plugin::Open(kFinGameData + L"\\" + name, g_catalog, &err);
        if (!p) return;
        order.push_back(p.get());
        owned.push_back(std::move(p));
    }
    nm::CollisionProvider provider = nm::MakeNifCollisionProvider(kFinGameData, std::wstring());
    if (!provider) return;
    const char* const kDoors[] = {"Skyrim.esm:01A6FF", "Skyrim.esm:0506F9", "Skyrim.esm:01B1F1", "Skyrim.esm:01A6F7", "Skyrim.esm:0252CB", "Skyrim.esm:01DB52"};
    struct Mode {
        const char* name;
        bool mesh;
        double big;
    };
    for (const Mode& m : {Mode{"OBND, big box filter 700", false, 700}, Mode{"mesh collision, big box filter 700", true, 700}, Mode{"mesh collision, big box filter 1400", true, 1400},
                          Mode{"mesh collision, no big box filter", true, 0}}) {
        int placed = 0, near60 = 0;
        double worst = 0;
        std::string line;
        for (const char* ref : kDoors) {
            nm::Params prm;
            prm.stopIfFine = false;
            prm.meshCollisionExterior = m.mesh;
            nm::DoorPlacement dp = nm::PlaceForDoor(order, ref, {}, prm, m.big, {}, provider);
            if (!dp.found || !dp.result.placed) {
                line += " -";
                continue;
            }
            const double dist = std::hypot(dp.result.pos.x - dp.marker.x, dp.result.pos.y - dp.marker.y);
            ++placed;
            worst = std::max(worst, dist);
            if (dist <= 60) ++near60;
            char b[32];
            std::snprintf(b, sizeof b, " %.0f", dist);
            line += b;
        }
        printf("  exterior, %s: %d of 6 placed, %d within 60 units; distances:%s\n", m.name, placed, near60, line.c_str());
    }
}

// The provisional criterion for a portal-type (walk-into) load door: the Automatic Door flag, or an AutoLoadMarker model.
void TestPortalDoorBase() {
    CHECK(nm::IsPortalDoorBase(2, "AutoLoadMarker01.nif"));
    CHECK(nm::IsPortalDoorBase(10, ""));                       // Automatic + Minimal use
    CHECK(nm::IsPortalDoorBase(14, "Markers/anything.nif"));   // Automatic whatever the model
    CHECK(nm::IsPortalDoorBase(0, "Meshes/AutoLoadMarker02.NIF"));  // the model alone
    CHECK(!nm::IsPortalDoorBase(0, "Architecture/WhiteRun/WRDoor01.nif"));
    CHECK(!nm::IsPortalDoorBase(8, "Architecture/Solitude/Doors/SHouseDoor01.nif"));  // Minimal use alone is an ordinary door
    CHECK(!nm::IsPortalDoorBase(4, ""));
    CHECK(!nm::IsPortalDoorBase(0, ""));
}

// The vanilla masters: the walk-into doors (AutoLoadDoor01 and its two variants) come out as portal_door, an ordinary load door does not.
void TestRealPortalDoors() {
    const std::wstring dir = MarkMasters();
    if (!FinExists(dir + L"Skyrim.esm")) {
        printf("  (portal door real data skipped: %ls not found)\n", dir.c_str());
        return;
    }
    std::vector<std::unique_ptr<Plugin>> owned;
    std::vector<const Plugin*> order;
    for (const wchar_t* name : {L"Skyrim.esm", L"Update.esm", L"Dawnguard.esm", L"HearthFires.esm", L"Dragonborn.esm"}) {
        std::string err;
        auto p = Plugin::Open(dir + name, g_catalog, &err);
        if (!p) {
            printf("  (portal door real data skipped: %ls: %s)\n", name, err.c_str());
            return;
        }
        order.push_back(p.get());
        owned.push_back(std::move(p));
    }
    // AutoLoadDoor01 (025094), AutoLoadDoorMinUse01 (05253F), AutoLoadDoorHiddenMinUse01 (02609A); and Whiterun's ordinary 01A6FF.
    for (const char* ref : {"Skyrim.esm:025094", "Skyrim.esm:05253F", "Skyrim.esm:02609A"}) {
        nm::Params prm;
        prm.stopIfFine = false;
        const nm::DoorPlacement dp = nm::PlaceForDoor(order, ref, {}, prm, g_dmBig);
        CHECK(dp.found && !dp.result.placed && dp.result.reason == "portal_door" && dp.result.detail.find("AutoLoadMarker01.nif") != std::string::npos);
    }
    nm::Params prm;
    prm.stopIfFine = false;
    const nm::DoorPlacement ord = nm::PlaceForDoor(order, "Skyrim.esm:01A6FF", {}, prm, g_dmBig);
    CHECK(ord.found && ord.result.reason != "portal_door");
}

void RunDoorMarkerTests() {
    if (_wgetenv(L"SKQE_DM_BIG")) g_dmBig = _wtof(_wgetenv(L"SKQE_DM_BIG"));
    printf("door marker tests\n");
    TestVhgtAndHeights();
    TestBoxes();
    TestIntersection();
    TestLowestFreeZ();
    TestDoorFrame();
    TestProcedure();
    TestProcedureJumpAndRaise();
    TestProcedureCellAndInterior();
    TestGather();
    TestGatherInterior();
    TestPlaceForDoorSynthetic();
    TestInteriorFloor();
    TestVisibleSide();
    TestCollisionFromInspect();
    TestInteriorGather();
    TestRealDoors();
    TestPortalDoorBase();
    TestRealPortalDoors();
    TestRealInteriorDoors();
    TestRealExteriorCollision();
}

}  // namespace navmark_tests
