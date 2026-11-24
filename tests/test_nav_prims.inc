// Primitive navmesh ops: add-triangles, remove-triangles, flip-triangle, set-navmesh-geometry, add-navmesh, trim-navi, remove-navi, move-record,
// the split of a navmesh into its disconnected parts (the pure part, split-disconnected-parts and finalize-navmesh's
// split-disconnected-parts), and the plain functions underneath (nav_prims.h).
// The test mesh of test_nav_geometry.inc (Grid(): 3 x 2 points, four triangles, one edge link on t2 edge 0, one door link on t3):
//
//   v3(0,1000)  v4(1000,1000)  v5(2000,1000)
//   v0(0,0)     v1(1000,0)     v2(2000,0)
//
//   t0 (v0 v1 v4)  slots {open, t3, t1}      t1 (v0 v4 v3)  slots {t0, open, open}
//   t2 (v1 v2 v5)  slots {link 0, open, t3}  t3 (v1 v5 v4)  slots {t2, open, t0}

namespace navprims_tests {

using namespace navfin_tests;
namespace np = skqe::edit::navprims;

navfin::Nav NavOfMesh(const Mesh& m) {
    navfin::Nav n;
    const Bytes b = Nvnm(m);
    std::string why;
    const bool ok = navfin::ParseNvnm(b.data(), b.size(), [](uint32_t v) { return static_cast<navfin::Handle>(v); }, &n, &why);
    CHECK(ok);
    return n;
}

bool SameNav(const navfin::Nav& a, const navfin::Nav& b) {
    if (a.verts.size() != b.verts.size() || a.tris.size() != b.tris.size() || !(a.links == b.links) || !(a.doors == b.doors) || a.cover != b.cover || a.divisor != b.divisor || a.cells != b.cells) return false;
    for (size_t i = 0; i < a.verts.size(); ++i)
        if (a.verts[i].x != b.verts[i].x || a.verts[i].y != b.verts[i].y || a.verts[i].z != b.verts[i].z) return false;
    for (size_t i = 0; i < a.tris.size(); ++i) {
        for (int k = 0; k < 3; ++k)
            if (a.tris[i].v[k] != b.tris[i].v[k] || a.tris[i].slot[k] != b.tris[i].slot[k]) return false;
        if (a.tris[i].word != b.tris[i].word) return false;
    }
    return true;
}

np::NewTriangle NT(uint32_t a, uint32_t b, uint32_t c, uint32_t s0 = np::kOpen, uint32_t s1 = np::kOpen, uint32_t s2 = np::kOpen, uint32_t flags = 0, uint32_t cover = 0) {
    np::NewTriangle t;
    t.v[0] = a, t.v[1] = b, t.v[2] = c, t.slot[0] = s0, t.slot[1] = s1, t.slot[2] = s2, t.flags = flags, t.cover = cover;
    return t;
}

Value NavOpOf(const OpResult& r) {
    Value v;
    std::string err;
    if (!ParseJson(ResultJson(r), &v, &err)) return Value();
    const Value* s = v.Find("navmesh_op");
    return s ? *s : Value();
}

// --- the plain functions -----------------------------------------------------------------------------------------------

void TestPrimsAdd() {
    navfin::Nav n = NavOfMesh(Grid());
    const navfin::Nav before = n;
    size_t first = 99;
    std::string why;
    // A new vertex and a triangle that names an existing vertex, the new one and an existing neighbour.
    CHECK(np::AddTriangles(&n, {{3000, 0, 0}}, {NT(2, 6, 5, np::kOpen, np::kOpen, 2)}, &first, &why));
    CHECK(first == 4 && n.verts.size() == 7 && n.tris.size() == 5 && n.verts[6].x == 3000);
    CHECK(n.tris[4].v[0] == 2 && n.tris[4].v[1] == 6 && n.tris[4].v[2] == 5 && n.tris[4].slot[2] == 2 && n.tris[4].slot[0] == 0xFFFF && n.tris[4].word == 0);
    // The rest is as it was; the grid is not touched.
    for (size_t i = 0; i < 4; ++i) CHECK(std::memcmp(&n.tris[i], &before.tris[i], sizeof(navfin::Tri)) == 0);
    CHECK(n.cells == before.cells && n.cover == before.cover);
    // A neighbour may be a triangle of the same call (index 5 is the second new one).
    CHECK(np::AddTriangles(&n, {}, {NT(0, 1, 2, 5), NT(1, 2, 3, np::kOpen, 4)}, &first, &why) && first == 5 && n.tris.size() == 7 && n.tris[5].slot[0] == 5);
    // Flags and cover words: 16 bits each, the cover above the flags.
    CHECK(np::AddTriangles(&n, {}, {NT(0, 1, 2, np::kOpen, np::kOpen, np::kOpen, 0x0400, 0x1234)}, &first, &why) && n.tris[7].word == 0x12340400u);
    // An edge flagged as a link names the link table.
    CHECK(np::AddTriangles(&n, {}, {NT(0, 1, 2, 0, np::kOpen, np::kOpen, 1)}, &first, &why) && n.tris[8].slot[0] == 0 && n.tris[8].Link(0));
    // Refusals leave the navmesh alone.
    const navfin::Nav keep = n;
    CHECK(!np::AddTriangles(&n, {}, {NT(0, 1, 99)}, &first, &why) && why.find("vertex 2") != std::string::npos && SameNav(n, keep));
    CHECK(!np::AddTriangles(&n, {{1, 2, 3}}, {NT(0, 1, 8)}, &first, &why) && SameNav(n, keep));  // 8 = 7 existing + 1 new: 8 is past
    CHECK(!np::AddTriangles(&n, {}, {NT(0, 1, 2, 500)}, &first, &why) && why.find("neighbour") != std::string::npos && SameNav(n, keep));
    CHECK(!np::AddTriangles(&n, {}, {NT(0, 1, 2, 1, np::kOpen, np::kOpen, 1)}, &first, &why) && why.find("edge link") != std::string::npos && SameNav(n, keep));  // only link 0 exists
    CHECK(!np::AddTriangles(&n, {}, {NT(0, 1, 2, np::kOpen, np::kOpen, np::kOpen, 0x10000)}, &first, &why) && SameNav(n, keep));
}

void TestPrimsRemove() {
    // Take t1 out: t0's slot 2 opens, t2 and t3 become t1 and t2 and the slots follow, the door link on t3 follows.
    {
        navfin::Nav n = NavOfMesh(Grid());
        np::RemoveReport rr;
        std::string why;
        CHECK(np::RemoveTriangles(&n, {1}, false, &rr, &why));
        CHECK(n.tris.size() == 3 && n.verts.size() == 6 && n.links.size() == 1);
        CHECK(n.tris[0].slot[1] == 2 && n.tris[0].slot[2] == 0xFFFF && n.tris[0].v[2] == 4);
        CHECK(n.tris[1].v[0] == 1 && n.tris[1].Link(0) && n.tris[1].slot[0] == 0 && n.tris[1].slot[2] == 2);
        CHECK(n.tris[2].v[1] == 5 && n.tris[2].slot[0] == 1 && n.tris[2].slot[2] == 0);
        CHECK(n.doors.size() == 1 && n.doors[0].tri == 2);
        CHECK(rr.triMap == (std::vector<int64_t>{0, -1, 1, 2}) && rr.slotsOpened == 1 && rr.renumberedTriangles == 2 && rr.renumberedDoorLinks == 1 && rr.verticesRemoved == 0);
        CHECK(rr.vertMap.size() == 6 && rr.vertMap[3] == 3);
    }
    // An edge link entry a kept triangle names too: it goes with the removed triangle, and the kept edge is reported.
    {
        navfin::Nav n = NavOfMesh(Grid());
        n.tris[3].word |= 2;  // t3 edge 1 names link 0, as t2 edge 0 does
        n.tris[3].slot[1] = 0;
        np::RemoveReport rr;
        std::string why;
        CHECK(np::RemoveTriangles(&n, {2}, false, &rr, &why));
        CHECK(rr.links.size() == 1 && rr.keptLinksOpened.size() == 1 && rr.keptLinksOpened[0].first == 3 && rr.keptLinksOpened[0].second == 1);
        CHECK(n.links.empty() && !n.tris[2].Link(1));
    }
    // With prune the vertex only t1 used goes, and the vertices after it move down.
    {
        navfin::Nav n = NavOfMesh(Grid());
        np::RemoveReport rr;
        std::string why;
        CHECK(np::RemoveTriangles(&n, {1}, true, &rr, &why));
        CHECK(n.verts.size() == 5 && rr.verticesRemoved == 1 && rr.vertMap[3] == -1 && rr.vertMap[4] == 3 && rr.vertMap[5] == 4);
        CHECK(n.verts[3].x == 1000 && n.verts[3].y == 1000 && n.verts[4].x == 2000);
        CHECK(n.tris[0].v[2] == 3 && n.tris[1].v[2] == 4 && n.tris[2].v[1] == 4 && n.tris[2].v[2] == 3);
    }
    // t2 holds the edge link: it goes with the triangle; t3's slot to it opens.
    {
        navfin::Nav n = NavOfMesh(Grid());
        np::RemoveReport rr;
        std::string why;
        CHECK(np::RemoveTriangles(&n, {2}, false, &rr, &why));
        CHECK(n.links.empty() && rr.links.size() == 1 && rr.links[0].tri == 2 && rr.links[0].edge == 0 && rr.links[0].nav == 0x01000900u && rr.links[0].targetTri == 5);
        CHECK(n.tris.size() == 3 && n.tris[2].slot[0] == 0xFFFF && n.tris[2].v[0] == 1 && n.doors[0].tri == 2);
    }
    // The link table keeps no gap: the last entry takes the place of the one that goes, and the triangle that held it follows.
    {
        navfin::Nav n = NavOfMesh(Grid());
        n.tris[3].word |= 2;  // t3 edge 1 is link 1
        n.tris[3].slot[1] = 1;
        n.links.push_back({0, 0x01000901, 7});
        np::RemoveReport rr;
        std::string why;
        CHECK(np::RemoveTriangles(&n, {2}, false, &rr, &why));
        CHECK(n.links.size() == 1 && n.links[0].nav == 0x01000901u && n.links[0].tri == 7);
        CHECK(n.tris[2].Link(1) && n.tris[2].slot[1] == 0);
    }
    // The cover list and the grid keep what they still name, renumbered.
    {
        navfin::Nav n = NavOfMesh(Grid());
        n.cover = {1, 3};
        n.cells = {{0, 1, 2, 3}};
        np::RemoveReport rr;
        std::string why;
        CHECK(np::RemoveTriangles(&n, {0, 1}, false, &rr, &why));
        CHECK(n.cover == (std::vector<uint16_t>{1}) && n.cells.size() == 1 && n.cells[0] == (std::vector<uint16_t>{0, 1}) && rr.coverChanged && rr.gridChanged);
    }
    // Refusals.
    {
        navfin::Nav n = NavOfMesh(Grid());
        const navfin::Nav keep = n;
        np::RemoveReport rr;
        std::string why;
        CHECK(!np::RemoveTriangles(&n, {4}, false, &rr, &why) && SameNav(n, keep));
        CHECK(!np::RemoveTriangles(&n, {1, 1}, false, &rr, &why) && why.find("twice") != std::string::npos && SameNav(n, keep));
    }
}

void TestPrimsFlip() {
    navfin::Nav n = NavOfMesh(Grid());
    navfin::Tri& t = n.tris[0];
    t.v[0] = 0, t.v[1] = 1, t.v[2] = 4;
    t.slot[0] = 10, t.slot[1] = 11, t.slot[2] = 12;
    // Edge 0 is a link (bit 0); cover field of edge 0: N 10, S 1 (0x1A); of edge 1: N 5, S 2 (0x25).
    t.word = 1u | (0x1Au << 16) | (0x25u << 22);
    const navfin::Tri original = t;
    {
        navfin::Nav a = n;
        np::FlipReport fr;
        std::string why;
        CHECK(np::FlipTriangle(&a, 0, false, &fr, &why));
        const navfin::Tri& r = a.tris[0];
        // The Creation Kit's way: entries 0 and 1 trade places, slot 2 stays; the cover fields trade places turned (S 1 <-> 2, N kept).
        CHECK(r.v[0] == 1 && r.v[1] == 0 && r.v[2] == 4 && r.slot[0] == 11 && r.slot[1] == 10 && r.slot[2] == 12);
        CHECK((r.word & 7u) == 2u);  // the link bit of edge 0 is edge 1's now
        CHECK(((r.word >> 16) & 0x3F) == 0x15u && ((r.word >> 22) & 0x3F) == 0x2Au);
        CHECK(!fr.wasClockwise);
    }
    {
        navfin::Nav a = n;
        np::FlipReport fr;
        std::string why;
        CHECK(np::FlipTriangle(&a, 0, true, &fr, &why));
        const navfin::Tri& r = a.tris[0];
        // Every slot stays on its edge: edge 0 is still v0-v1 (now v1 to v0), the old edge 1 (v1-v4) is the new edge 2, the old edge 2 (v4-v0) the new edge 1.
        CHECK(r.v[0] == 1 && r.v[1] == 0 && r.v[2] == 4 && r.slot[0] == 10 && r.slot[1] == 12 && r.slot[2] == 11);
        CHECK((r.word & 7u) == 1u);
        CHECK(((r.word >> 16) & 0x3F) == 0x2Au && ((r.word >> 22) & 0x3F) == 0);
        CHECK(fr.coverLost);
        // Flipping it back gives the original winding and slots (the edge-1 cover field is gone).
        CHECK(np::FlipTriangle(&a, 0, true, &fr, &why));
        CHECK(std::memcmp(a.tris[0].v, original.v, sizeof(original.v)) == 0 && std::memcmp(a.tris[0].slot, original.slot, sizeof(original.slot)) == 0);
    }
    {
        // A clockwise triangle is reported as such.
        navfin::Nav a = n;
        std::swap(a.tris[0].v[0], a.tris[0].v[1]);
        np::FlipReport fr;
        std::string why;
        CHECK(np::FlipTriangle(&a, 0, false, &fr, &why) && fr.wasClockwise);
        CHECK(!np::FlipTriangle(&a, 4, false, &fr, &why));
    }
}

void TestPrimsGeometry() {
    navfin::Nav n = NavOfMesh(Grid());
    n.crc = 0x1234;
    np::GeometrySpec g;
    g.vertices = {{0, 0, 0}, {1000, 0, 0}, {1000, 1000, 0}, {0, 1000, 0}};
    g.triangles = {NT(0, 1, 2, np::kOpen, np::kOpen, 1), NT(0, 2, 3, 0, np::kOpen, np::kOpen)};
    std::string why;
    CHECK(np::SetGeometry(&n, g, false, &why));
    CHECK(n.verts.size() == 4 && n.tris.size() == 2 && n.links.empty() && n.doors.empty() && n.cover.empty() && n.crc == 0x1234);
    CHECK(n.divisor == 1 && n.cells.size() == 1 && n.cells[0] == (std::vector<uint16_t>{0, 1}) && n.bmin.x == 0 && n.bmax.x == 1000 && n.bmax.y == 1000);
    // Links, doors and a cover list as given.
    g.edgeLinks = {{0, 0x01000900, 3}};
    g.triangles[1] = NT(0, 2, 3, 0, 0, np::kOpen, 2);  // edge 1 is link 0
    g.triangles[0].cover = 0x0020;
    g.doorLinks = {{1, navfin::kDoorCrc, 0x01000A00}};
    g.hasCover = true;
    g.cover = {1};
    CHECK(np::SetGeometry(&n, g, false, &why) && n.links.size() == 1 && n.doors.size() == 1 && n.cover == (std::vector<uint16_t>{1}) && n.tris[1].Link(1));
    // Without a cover list it is built from the triangles: a cover bit other than the lowest of an edge field puts the triangle in it.
    g.hasCover = false;
    CHECK(np::SetGeometry(&n, g, false, &why));
    // Refusals.
    const navfin::Nav keep = n;
    np::GeometrySpec bad = g;
    bad.triangles[0].v[2] = 9;
    CHECK(!np::SetGeometry(&n, bad, false, &why) && SameNav(n, keep));
    bad = g;
    bad.doorLinks[0].tri = 2;
    CHECK(!np::SetGeometry(&n, bad, false, &why) && why.find("door link") != std::string::npos && SameNav(n, keep));
    bad = g;
    bad.hasCover = true, bad.cover = {7};
    CHECK(!np::SetGeometry(&n, bad, false, &why) && SameNav(n, keep));
    bad = g;
    bad.triangles[1].slot[1] = 5;  // flagged as a link: only link 0 exists
    CHECK(!np::SetGeometry(&n, bad, false, &why) && SameNav(n, keep));
    // No triangles: no grid.
    np::GeometrySpec none;
    CHECK(np::SetGeometry(&n, none, false, &why) && n.tris.empty() && n.divisor == 0);
}

void TestPrimsGridModes() {
    navfin::Nav n = NavOfMesh(Grid());
    n.exterior = true, n.gx = 2, n.gy = -1;
    np::GeometrySpec g;
    g.vertices = n.verts;
    for (const navfin::Tri& t : n.tris) g.triangles.push_back(NT(t.v[0], t.v[1], t.v[2], t.slot[0], t.slot[1], t.slot[2], t.word & 0xFFFF, t.word >> 16));
    g.edgeLinks = n.links, g.doorLinks = n.doors;
    std::string why;
    // keep: the grid the navmesh has stays as it is, the cover list is rebuilt.
    navfin::Nav k = n;
    k.divisor = 3, k.gsx = 7, k.cells.assign(9, {});
    k.cells[4] = {0, 1};
    g.grid = np::GridMode::Keep;
    CHECK(np::SetGeometry(&k, g, false, &why) && k.divisor == 3 && k.gsx == 7 && k.cells.size() == 9 && k.cells[4] == (std::vector<uint16_t>{0, 1}));
    // empty: 12 x 12, the cell's box (x from 4096 * gx), z from the vertices, an empty cover list unless one is given.
    navfin::Nav e = n;
    g.grid = np::GridMode::Empty;
    CHECK(np::SetGeometry(&e, g, false, &why) && e.divisor == 12 && e.cells.size() == 144 && e.cover.empty());
    CHECK(e.bmin.x == 8192 && e.bmin.y == -4096 && e.bmax.x == 12288 && e.bmax.y == 0 && e.gsx == 4096.0f / 12.0f);
    g.hasCover = true, g.cover = {1, 2};
    CHECK(np::SetGeometry(&e, g, false, &why) && e.cover == (std::vector<uint16_t>{1, 2}));
    // build is the default.
    navfin::Nav b = n;
    np::GeometrySpec g2 = g;
    g2.grid = np::GridMode::Build, g2.hasCover = false;
    CHECK(np::SetGeometry(&b, g2, false, &why) && b.divisor >= 1 && !b.cells.empty());
}

void TestPrimsHeader() {
    uint8_t h[16];
    np::NvnmHeader(0xA5E9A03C, 0x3C, 2, -1, 0, h);
    const uint8_t want[16] = {12, 0, 0, 0, 0x3C, 0xA0, 0xE9, 0xA5, 0x3C, 0, 0, 0, 0xFF, 0xFF, 2, 0};
    CHECK(std::memcmp(h, want, 16) == 0);
    np::NvnmHeader(0xA5E9A03C, 0, 0, 0, 0x01000801, h);
    const uint8_t want2[16] = {12, 0, 0, 0, 0x3C, 0xA0, 0xE9, 0xA5, 0, 0, 0, 0, 0x01, 0x08, 0x00, 0x01};
    CHECK(std::memcmp(h, want2, 16) == 0);
}

// Two quads that share nothing: triangles 0 and 1, then 2 and 3.
Mesh TwoQuads() {
    Mesh m;
    m.world = kWorldId, m.gx = 0, m.gy = 0;
    m.verts = {{100, 100, 0}, {1000, 100, 0}, {1000, 1000, 0}, {100, 1000, 0}, {2000, 100, 0}, {3000, 100, 0}, {3000, 1000, 0}, {2000, 1000, 0}};
    m.tris = {{{0, 1, 2}, {kNone, kNone, 1}, 0}, {{0, 2, 3}, {0, kNone, kNone}, 0}, {{4, 5, 6}, {kNone, kNone, 3}, 0}, {{4, 6, 7}, {2, kNone, kNone}, 0}};
    Regrid(m);
    return m;
}

void TestPrimsSplit() {
    navfin::Nav n = NavOfMesh(TwoQuads());
    // A portal on t0 (stays), a portal on t2 (moves), a door link on each side, a cover bit on t3.
    n.tris[0].word |= 1, n.tris[0].slot[0] = 0;
    n.tris[2].word |= 1, n.tris[2].slot[0] = 1;
    n.links = {{0, 0x01000900, 4}, {0, 0x01000901, 9}};
    n.doors = {{1, navfin::kDoorCrc, 0x01000A00}, {3, navfin::kDoorCrc, 0x01000A01}};
    n.tris[3].word |= 0x0400;
    navfin::PartsReport pr;
    CHECK(navfin::MakePartsReport(1, n, &pr) && pr.pieces.size() == 2 && pr.gate.wouldSplit);
    std::vector<np::SplitPart> parts;
    std::string why;
    CHECK(np::SplitParts(n, pr, &parts, &why) && parts.size() == 2);
    if (parts.size() != 2) return;
    const navfin::Nav& stay = parts[0].nav;
    const navfin::Nav& moved = parts[1].nav;
    CHECK(stay.tris.size() == 2 && stay.verts.size() == 4 && stay.links.size() == 1 && stay.links[0].nav == 0x01000900u && stay.tris[0].Link(0) && stay.tris[0].slot[0] == 0);
    CHECK(stay.doors.size() == 1 && stay.doors[0].tri == 1 && stay.doors[0].door == 0x01000A00u);
    CHECK(moved.tris.size() == 2 && moved.verts.size() == 4 && moved.links.size() == 1 && moved.links[0].nav == 0x01000901u && moved.links[0].tri == 9);
    CHECK(moved.tris[0].Link(0) && moved.tris[0].slot[0] == 0 && moved.tris[0].slot[2] == 1 && moved.tris[1].slot[0] == 0);
    CHECK(moved.doors.size() == 1 && moved.doors[0].tri == 1 && moved.doors[0].door == 0x01000A01u && (moved.tris[1].word & 0x400) != 0);
    CHECK(moved.verts[0].x == 2000 && moved.verts[3].x == 2000 && moved.tris[0].v[0] == 0 && moved.tris[0].v[1] == 1 && moved.tris[0].v[2] == 2);
    CHECK(stay.divisor >= 1 && moved.divisor >= 1 && moved.bmin.x == 2000 && moved.bmax.x == 3000 && stay.bmax.x == 1000);
    CHECK(parts[1].triMap[2] == 0 && parts[1].triMap[3] == 1 && parts[1].triMap[0] == -1 && parts[0].triMap[1] == 1 && parts[0].triMap[3] == -1);
    // The neighbours' portals: a navmesh with links to the split one, one at a triangle that stays and one at a moved triangle.
    navfin::Nav other = NavOfMesh(Grid());
    other.links = {{0, 1, 0}, {0, 1, 2}, {0, 5, 2}, {0, 1, 3}};  // targets: split navmesh (1) at tri 0, 2, 3; another navmesh (5)
    other.tris[0].word |= 1, other.tris[0].slot[0] = 0;
    other.tris[1].word |= 1, other.tris[1].slot[0] = 1;
    other.tris[2].word |= 1, other.tris[2].slot[0] = 2;
    other.tris[3].word |= 1, other.tris[3].slot[0] = 3;
    navfin::Nav a = other;
    const np::PortalFix f = np::FixPortalsAfterSplit(&a, 1, parts[0].triMap);
    CHECK(f.removed == 2 && f.renumbered == 0);
    CHECK(a.links.size() == 2);
    size_t keptToSplit = 0, keptToOther = 0;
    for (const auto& l : a.links) (l.nav == 1 ? keptToSplit : keptToOther)++;
    CHECK(keptToSplit == 1 && keptToOther == 1);
    // The removal rule: the triangles that named the removed entries are open, the others still name their own entry.
    size_t open = 0, linked = 0;
    for (const auto& t : a.tris)
        for (int e = 0; e < 3; ++e) {
            if (t.Link(e)) {
                ++linked;
                CHECK(t.slot[e] < a.links.size());
            }
        }
    for (size_t i = 0; i < 4; ++i) open += !a.tris[i].Link(0);
    CHECK(linked == 2 && open == 2);
    // A portal at a triangle that stays but has another index now is removed too (it is not retargeted); one at a triangle that keeps its index stays.
    navfin::Nav keepLinks = NavOfMesh(Grid());
    keepLinks.links = {{0, 1, 1}, {0, 1, 0}};
    keepLinks.tris[0].word |= 1, keepLinks.tris[0].slot[0] = 0;
    keepLinks.tris[1].word |= 1, keepLinks.tris[1].slot[0] = 1;
    std::vector<int64_t> shift = {0, -1, 1};  // tri 0 stays where it is, tri 1 moved out, tri 2 stays as tri 1
    const np::PortalFix f2 = np::FixPortalsAfterSplit(&keepLinks, 1, shift);
    CHECK(f2.removed == 1 && f2.renumbered == 0 && keepLinks.links.size() == 1 && keepLinks.links[0].tri == 0 && !keepLinks.tris[0].Link(0) && keepLinks.tris[1].Link(0) && keepLinks.tris[1].slot[0] == 0);
    navfin::Nav renum = NavOfMesh(Grid());
    renum.links = {{0, 1, 2}};
    renum.tris[0].word |= 1, renum.tris[0].slot[0] = 0;
    const np::PortalFix f3 = np::FixPortalsAfterSplit(&renum, 1, shift);
    CHECK(f3.removed == 1 && f3.renumbered == 1 && renum.links.empty() && !renum.tris[0].Link(0));
    // The order: the neighbour's triangles ascending, not its link table. Entries 0 and 1 go (held by t1 and t0), 2 and 3 stay; the table ends
    // [entry 2, entry 3] when t0's entry (1) is taken first, [entry 3, entry 2] when the table order is followed.
    navfin::Nav ord = NavOfMesh(Grid());
    ord.links = {{0, 1, 2}, {0, 1, 3}, {0, 5, 7}, {0, 5, 9}};
    ord.tris[0].word |= 1, ord.tris[0].slot[0] = 1;
    ord.tris[1].word |= 1, ord.tris[1].slot[0] = 0;
    ord.tris[2].word |= 1, ord.tris[2].slot[0] = 2;
    ord.tris[3].word |= 1, ord.tris[3].slot[0] = 3;
    const np::PortalFix f4 = np::FixPortalsAfterSplit(&ord, 1, parts[0].triMap);
    CHECK(f4.removed == 2 && ord.links.size() == 2 && ord.links[0].tri == 7 && ord.links[1].tri == 9 && ord.tris[2].slot[0] == 0 && ord.tris[3].slot[0] == 1);
    // The new parts: flag 0x800 on every triangle.
    for (const np::SplitPart& part : parts)
        for (const navfin::Tri& t : part.nav.tris) CHECK((t.word & 0x800u) != 0);
}

// --- the ops on a plugin that holds one navmesh ---------------------------------------------------------------------------

Value Json(const std::string& s) {
    Value v;
    std::string err;
    ParseJson(s, &v, &err);
    return v;
}

void TestPrimsOpsTriangles() {
    const Bytes in = FileOf(Grid());
    // add-triangles.
    {
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"add-triangles","form":"Test.esp:000800","vertices":[{"x":3000,"y":0,"z":5},[3000,1000,5]],"triangles":[{"v":[2,6,5],"slots":[null,null,2]},{"v":[5,6,7],"slots":[1,null,null],"flags":1024,"cover":3}]})"));
        CHECK(r.ok);
        if (!r.ok) printf("  %s: %s\n", r.code.c_str(), r.message.c_str());
        const PNav p = ReadNav(f.Out(), 0x01000800, "Test.esp");
        CHECK(p.found && p.v.size() == 8 && p.t.size() == 6 && p.v[6][0] == 3000 && p.v[7][1] == 1000 && p.v[7][2] == 5);
        CHECK(p.t[4].v[0] == 2 && p.t[4].v[1] == 6 && p.t[4].v[2] == 5 && p.t[4].n[0] == 0xFFFF && p.t[4].n[2] == 2);
        CHECK(p.t[5].n[0] == 1 && p.t[5].flags == 0x0400u);
        CHECK(p.links.size() == 1 && p.doors.size() == 1);
        const Value rep = NavOpOf(r);
        CHECK(Num(rep.Find("first_new_triangle")) == 4 && Num(rep.Find("first_new_vertex")) == 6 && Num(rep.Find("triangles_added")) == 2);
        const Value staleAdd = StaleOf(r);
        CHECK(staleAdd.Find("grid") != nullptr && !r.changes.empty() && r.changes[0].what == "add-triangles");
    }
    // Refusals write nothing.
    {
        Fixture f(in);
        auto refused = [&](const char* json, const char* code) {
            OpResult r = f.ed->Apply(Op(json));
            const bool ok = !r.ok && r.code == code && Same(f.Out(), in);
            if (!ok) printf("  expected %s, got ok=%d %s: %s\n", code, r.ok ? 1 : 0, r.code.c_str(), r.message.c_str());
            return ok;
        };
        CHECK(refused(R"({"op":"add-triangles","form":"Test.esp:000800","triangles":[{"v":[0,1,6]}]})", "bad_geometry"));
        CHECK(refused(R"({"op":"add-triangles","form":"Test.esp:000800","triangles":[{"v":[0,1,2],"slots":[9,null,null]}]})", "bad_geometry"));
        CHECK(refused(R"({"op":"add-triangles","form":"Test.esp:000800","triangles":[{"v":[0,1]}]})", "bad_op"));
        CHECK(refused(R"({"op":"add-triangles","form":"Test.esp:000800"})", "bad_op"));
        CHECK(refused(R"({"op":"add-triangles","form":"Test.esp:000999","vertices":[[0,0,0]]})", "not_found"));
        CHECK(refused(R"({"op":"add-triangles","form":"Test.esp:000800","vertices":[{"x":1,"y":2}]})", "bad_op"));
        CHECK(refused(R"({"op":"remove-triangles","form":"Test.esp:000800","triangles":[4]})", "bad_index"));
        CHECK(refused(R"({"op":"remove-triangles","form":"Test.esp:000800","triangles":[]})", "bad_op"));
        CHECK(refused(R"({"op":"remove-triangles","form":"Test.esp:000800","triangles":[1,1]})", "bad_index"));
        CHECK(refused(R"({"op":"flip-triangle","form":"Test.esp:000800","triangle":4})", "bad_index"));
        CHECK(refused(R"({"op":"flip-triangle","form":"Test.esp:000800","triangle":1,"mode":"x"})", "bad_op"));
        CHECK(refused(R"({"op":"set-navmesh-geometry","form":"Test.esp:000800","vertices":[[0,0,0]],"triangles":[{"v":[0,1,2]}]})", "bad_geometry"));
        CHECK(refused(R"({"op":"set-navmesh-geometry","form":"Test.esp:000800","vertices":[[0,0,0],[1,0,0],[0,1,0]],"triangles":[{"v":[0,1,2]}],"door-links":[{"triangle":0,"door":"Nope.esm:000800"}]})", "master_missing"));
    }
    // remove-triangles: t1 out with its vertex.
    {
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"remove-triangles","form":"Test.esp:000800","triangles":[1],"prune-vertices":true})"));
        CHECK(r.ok);
        if (!r.ok) printf("  %s: %s\n", r.code.c_str(), r.message.c_str());
        const PNav p = ReadNav(f.Out(), 0x01000800, "Test.esp");
        CHECK(p.found && p.t.size() == 3 && p.v.size() == 5 && p.t[0].n[2] == 0xFFFF && p.t[0].n[1] == 2 && p.t[0].v[2] == 3);
        CHECK(p.links.size() == 1 && p.doors.size() == 1 && p.doors[0].tri == 2);
        const Value rep = NavOpOf(r);
        CHECK(Num(rep.Find("vertices_removed")) == 1 && Num(rep.Find("neighbour_slots_opened")) == 1 && Num(rep.Find("edge_links_removed")) == 0);
        const Value s = StaleOf(r);
        CHECK(IntList(s.Find("triangles_removed")) == (std::vector<int64_t>{1}) && Num(s.Find("triangles_renumbered")) == 2);
        const Value* doors = s.Find("door_links");
        CHECK(doors && doors->Items().size() == 1 && Num(doors->Items()[0].Find("now")) == 2);
        CHECK(s.Find("incoming_links") && s.Find("navi"));
        // Without prune the vertices stay.
        Fixture g(in);
        r = g.ed->Apply(Op(R"({"op":"remove-triangles","form":"Test.esp:000800","triangles":[1]})"));
        CHECK(r.ok && ReadNav(g.Out(), 0x01000800, "Test.esp").v.size() == 6);
    }
    // remove-triangles of the triangle that holds the link and of the one that holds the door.
    {
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"remove-triangles","form":"Test.esp:000800","triangles":[2,3]})"));
        CHECK(r.ok);
        const PNav p = ReadNav(f.Out(), 0x01000800, "Test.esp");
        CHECK(p.found && p.t.size() == 2 && p.links.empty() && p.doors.empty());
        const Value rep = NavOpOf(r);
        CHECK(Num(rep.Find("edge_links_removed")) == 1 && Num(rep.Find("door_links_removed")) == 1);
        const Value staleRm = StaleOf(r);
        const Value* doors = staleRm.Find("door_links");
        CHECK(doors && doors->Items().size() == 1 && doors->Items()[0].Find("door")->AsString() == "Test.esp:000A00");
    }
    // flip-triangle.
    {
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"flip-triangle","form":"Test.esp:000800","triangle":2,"mode":"full"})"));
        CHECK(r.ok);
        PNav p = ReadNav(f.Out(), 0x01000800, "Test.esp");
        // t2 was (v1 v2 v5) with link on edge 0 and slot 3 on edge 2: now (v2 v1 v5), the link on edge 0, the slot to t3 on edge 1 (v1 v5).
        CHECK(p.t[2].v[0] == 2 && p.t[2].v[1] == 1 && p.t[2].v[2] == 5 && p.t[2].n[0] == 0 && (p.t[2].flags & 7) == 1 && p.t[2].n[1] == 3 && p.t[2].n[2] == 0xFFFF);
        const Value flipRep = NavOpOf(r);
        CHECK(flipRep.Find("cover_lost") && !flipRep.Find("cover_lost")->AsBool());
        Fixture g(in);
        r = g.ed->Apply(Op(R"({"op":"flip-triangle","form":"Test.esp:000800","triangle":2})"));
        CHECK(r.ok);
        p = ReadNav(g.Out(), 0x01000800, "Test.esp");
        // The Creation Kit's way: v0 and v1 trade places, slots 0 and 1 too (the link bit goes with its slot).
        CHECK(p.t[2].v[0] == 2 && p.t[2].v[1] == 1 && p.t[2].n[0] == 0xFFFF && p.t[2].n[1] == 0 && (p.t[2].flags & 7) == 2 && p.t[2].n[2] == 3);
        const Value staleFlip = StaleOf(r);
        CHECK(staleFlip.Find("neighbour_slots") != nullptr);
    }
    // set-navmesh-geometry: the geometry is replaced, the grid and cover list built, the header kept.
    {
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"set-navmesh-geometry","form":"Test.esp:000800","vertices":[[0,0,0],[1000,0,0],[1000,1000,0],[0,1000,0]],"triangles":[{"v":[0,1,2],"slots":[null,null,1]},{"v":[0,2,3],"slots":[0,null,null],"flags":1025}],"edge-links":[{"type":0,"navmesh":"Test.esp:000900","triangle":7}],"door-links":[{"triangle":1,"door":"Test.esp:000A00"}]})"));
        CHECK(r.ok);
        if (!r.ok) printf("  %s: %s\n", r.code.c_str(), r.message.c_str());
        const Bytes out = f.Out();
        const PNav p = ReadNav(out, 0x01000800, "Test.esp");
        CHECK(p.found && p.v.size() == 4 && p.t.size() == 2 && p.links.size() == 1 && p.links[0].tri == 7 && p.doors.size() == 1 && p.doors[0].tri == 1);
        CHECK(p.divisor == 1 && p.cells.size() == 1 && p.cells[0] == (std::vector<int>{0, 1}) && p.bmax[0] == 1000);
        // The 16 header bytes are as they were.
        const Bytes was = BytesOf(in, 0x01000800, "NVNM"), now = BytesOf(out, 0x01000800, "NVNM");
        CHECK(was.size() > 16 && now.size() > 16 && std::equal(was.begin(), was.begin() + 16, now.begin()));
        const Value setRep = NavOpOf(r);
        CHECK(Num(setRep.Find("grid_divisor")) == 1);
    }
}

// --- add-navmesh, trim-navi, remove-navi, move-record ---------------------------------------------------------------------

std::vector<std::string> SigsOf(const Bytes& file, uint32_t id);

void TestPrimsAddNavmesh() {
    // An exterior cell with one navmesh and a NAVI in the master; the plugin overrides nothing.
    {
        Sky sky(L"skqeedit_prims1");
        Mesh c = CMesh(), e = EMesh();
        sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x800}, c), Nvmi({0x801}, e)});
        Run run(sky,
                R"({"op":"add-navmesh","cell":"Skyrim.esm:000100","vertices":[[500,500,0],[1500,500,0],[1500,1500,0],[500,1500,0]],"triangles":[{"v":[0,1,2],"slots":[null,null,1]},{"v":[0,2,3],"slots":[0,null,null]}]})");
        CHECK(run.r.ok);
        if (!run.r.ok) {
            printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
            return;
        }
        // The new record sits in the cell the plugin now overrides, with the next object ID, a header as a navmesh of that cell holds.
        Bytes out = run.Out();
        std::string err;
        auto p = Plugin::FromMemory(out.data(), out.size(), "Out.esp", g_catalog, &err);
        CHECK(p != nullptr);
        if (!p) return;
        const Record* nav = nullptr;
        for (const Record& rec : p->records())
            if (rec.type == "NAVM") nav = &rec;
        CHECK(nav && (nav->formId & 0xFFFFFF) == 0x900 && (nav->formId >> 24) == 1);
        if (nav) {
            CHECK(nav->parent == 0x00000100 && (nav->flags & 0x40000) != 0);
            const PNav pn = ReadNavRec(*p, *nav);
            CHECK(pn.found && pn.v.size() == 4 && pn.t.size() == 2 && pn.divisor == 1);
            CHECK(pn.raw.size() > 16 && pn.raw[0] == 12 && pn.raw[4] == 0x3C && pn.raw[5] == 0xA0 && pn.raw[6] == 0xE9 && pn.raw[7] == 0xA5);
            CHECK(pn.raw[8] == (kWorldId & 0xFF) && pn.raw[12] == 0 && pn.raw[13] == 0 && pn.raw[14] == 0 && pn.raw[15] == 0);  // world, then gy 0, gx 0
        }
        CHECK(run.r.newForm == "Out.esp:000900");
        const Value rep = NavOpOf(run.r);
        CHECK(rep.Find("navmesh") && rep.Find("navmesh")->AsString() == "Out.esp:000900" && rep.Find("exterior") && rep.Find("exterior")->AsBool());
        // HEDR's next object ID moved past it.
        CHECK(p->info().nextObjectId == 0x901);
    }
    // An interior cell, the entry in the NAVI copied from the master's, the object ID asked for.
    {
        Sky sky(L"skqeedit_prims2");
        Mesh c = CMesh();
        Mesh inner;
        inner.world = 0, inner.cell = 0x00000300;
        inner.verts = {{0, 0, 0}, {1000, 0, 0}, {0, 1000, 0}};
        inner.tris = {{{0, 1, 2}, {kNone, kNone, kNone}, 0}};
        Regrid(inner);
        sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}}, {Nvmi({0x800}, c)}, IntCell(0x300, {{0x801, inner}}, {}));
        {
            std::ofstream pl(sky.dir / L"plugins.txt");
            pl << "*Out.esp\n";
        }
        Bytes in = PluginWith(0, 0x900, Bytes{});
        Fixture f(in, "Out.esp");
        f.ed->SetDataFolder(sky.dir.wstring());
        f.ed->SetLoadOrderPath((sky.dir / L"plugins.txt").wstring());
        OpResult r = f.ed->Apply(Op(R"({"op":"add-navmesh","cell":"Skyrim.esm:000300","vertices":[[10,10,0],[900,10,0],[10,900,0]],"triangles":[{"v":[0,1,2]}],"objectId":"0x820","navi":true})"));
        CHECK(r.ok);
        if (!r.ok) {
            printf("  %s: %s\n", r.code.c_str(), r.message.c_str());
            return;
        }
        CHECK(r.newForm == "Out.esp:000820");
        const Bytes out = f.Out();
        PNav pn = ReadNav(out, 0x01000820);
        CHECK(pn.found && pn.t.size() == 1);
        // Interior: the header holds no world and the parent cell.
        CHECK(pn.raw.size() > 16 && pn.raw[8] == 0 && pn.raw[9] == 0 && pn.raw[10] == 0 && pn.raw[11] == 0 && pn.raw[12] == 0x00 && pn.raw[13] == 0x03 && pn.raw[14] == 0 && pn.raw[15] == 0);
        // The NAVI is the plugin's own now, with only the entry of the new navmesh.
        const std::vector<NviRead> ni = ReadNavi(out);
        (void)ni;
        std::string err;
        auto p = Plugin::FromMemory(out.data(), out.size(), "Out.esp", g_catalog, &err);
        size_t nvmi = 0;
        bool mine = false;
        if (p)
            for (const Record* rec : p->OfType("NAVI")) {
                std::vector<Plugin::RawSub> subs;
                if (!p->RawSubrecords(*rec, &subs)) continue;
                for (const auto& s : subs)
                    if (s.sig == "NVMI") {
                        ++nvmi;
                        mine = mine || (s.bytes.size() >= 4 && s.bytes[0] == 0x20 && s.bytes[1] == 0x08 && s.bytes[2] == 0 && s.bytes[3] == 0x01);
                    }
            }
        CHECK(nvmi == 1 && mine);
    }
    // navi: the load order's last NAVI is another plugin's (not a master of the plugin): no master is added for it; the NAVI is the master's, cut.
    {
        Sky sky(L"skqeedit_prims2b");
        Mesh c = CMesh();
        Mesh inner;
        inner.world = 0, inner.cell = 0x00000300;
        inner.verts = {{0, 0, 0}, {1000, 0, 0}, {0, 1000, 0}};
        inner.tris = {{{0, 1, 2}, {kNone, kNone, kNone}, 0}};
        Regrid(inner);
        sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}}, {Nvmi({0x800}, c)}, IntCell(0x300, {{0x801, inner}}, {}));
        NviSpec spec;
        spec.nav = 0x01000900;
        Mesh o = EMesh();
        Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 0, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
        Bytes navi = Group(Label("NAVI"), 0, Rec("NAVI", 0, 0x00012FB4, Join({Sub("NVER", Bytes{12, 0, 0, 0}), Sub("NVMI", Nvmi(spec, o)), Sub("NVPP", Bytes(8, 0))})));
        WriteBytes(sky.dir / L"Other.esp", Join({Rec("TES4", 1, 0, tes4), navi}));
        {
            std::ofstream pl(sky.dir / L"plugins.txt");
            pl << "*Other.esp\n*Out.esp\n";
        }
        Bytes in = PluginWith(0, 0x900, Bytes{});
        Fixture f(in, "Out.esp");
        f.ed->SetDataFolder(sky.dir.wstring());
        f.ed->SetLoadOrderPath((sky.dir / L"plugins.txt").wstring());
        OpResult r = f.ed->Apply(Op(R"({"op":"add-navmesh","cell":"Skyrim.esm:000300","vertices":[[10,10,0],[900,10,0],[10,900,0]],"triangles":[{"v":[0,1,2]}],"objectId":"0x820","navi":true})"));
        CHECK(r.ok);
        if (!r.ok) printf("  %s: %s\n", r.code.c_str(), r.message.c_str());
        CHECK(f.ed->masters() == (std::vector<std::string>{"Skyrim.esm"}));
        const std::vector<NviRead> ni = ReadNavi(f.Out());
        CHECK(ni.size() == 1 && ni[0].nav == 0x01000820);
    }
    // navi keeps the NVPP of the master's NAVI (a path list naming a form of the master), as finalize-navmesh does; a later finalize keeps it.
    {
        Sky sky(L"skqeedit_prims2d");
        Mesh c = CMesh();
        Bytes nvpp;
        U32(&nvpp, 1);
        U32(&nvpp, 2), U32(&nvpp, 0x800), U32(&nvpp, 0x00000801);
        U32(&nvpp, 0);
        Bytes body = Join({Sub("NVER", Bytes{12, 0, 0, 0}), Sub("NVMI", Nvmi({0x800}, c)), Sub("NVPP", nvpp), Sub("NVSI", Bytes{0x8B, 0x2D, 0x03, 0x00})});
        Bytes groups = Join({Group(Label("NAVI"), 0, Rec("NAVI", 0, 0x00012FB4, body)), Wrld({{0x100, 0, 0, {{0x800, c}}, {}, {}}}, {})});
        WriteStub(sky.dir / L"Skyrim.esm", 1, {}, groups);
        {
            std::ofstream pl(sky.dir / L"plugins.txt");
            pl << "*Out.esp\n";
        }
        Bytes in = PluginWith(0, 0x900, Bytes{});
        Fixture f(in, "Out.esp");
        f.ed->SetDataFolder(sky.dir.wstring());
        f.ed->SetLoadOrderPath((sky.dir / L"plugins.txt").wstring());
        OpResult r = f.ed->Apply(Op(R"({"op":"add-navmesh","cell":"Skyrim.esm:000100","vertices":[[10,10,0],[900,10,0],[10,900,0]],"triangles":[{"v":[0,1,2]}],"objectId":"0x820","navi":true})"));
        CHECK(r.ok);
        if (!r.ok) {
            printf("  %s: %s\n", r.code.c_str(), r.message.c_str());
            return;
        }
        CHECK(f.ed->masters() == (std::vector<std::string>{"Skyrim.esm"}));
        CHECK(SigsOf(f.Out(), 0x00012FB4) == (std::vector<std::string>{"NVER", "NVMI", "NVPP"}));
        CHECK(BytesOf(f.Out(), 0x00012FB4, "NVPP") == nvpp);
        OpResult fr = f.ed->Apply(Op(R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100"})"));
        CHECK(fr.ok);
        if (!fr.ok) printf("  %s: %s\n", fr.code.c_str(), fr.message.c_str());
        CHECK(BytesOf(f.Out(), 0x00012FB4, "NVPP") == nvpp);
    }
    // grid empty: divisor 12, the cell's bounds, an empty cover list (what nvnm_tools.blank writes).
    {
        Sky sky(L"skqeedit_prims2c");
        Mesh c = CMesh();
        sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}}, {Nvmi({0x800}, c)});
        Run run(sky, R"({"op":"add-navmesh","cell":"Skyrim.esm:000100","vertices":[[10,10,5],[900,10,-7],[10,900,0]],"triangles":[{"v":[0,1,2]}],"grid":"empty"})");
        CHECK(run.r.ok);
        if (run.r.ok) {
            const PNav pn = ReadNav(run.Out(), 0x01000900);
            CHECK(pn.found && pn.divisor == 12 && pn.cells.size() == 144 && pn.cover.empty());
            bool allEmpty = true;
            for (const auto& cell : pn.cells) allEmpty = allEmpty && cell.empty();
            CHECK(allEmpty && pn.bmin[0] == 0 && pn.bmin[1] == 0 && pn.bmin[2] == -7 && pn.bmax[0] == 4096 && pn.bmax[1] == 4096 && pn.bmax[2] == 5);
            CHECK(std::fabs(pn.gsx - 4096.0 / 12) < 1e-3 && std::fabs(pn.gsy - 4096.0 / 12) < 1e-3);
        } else {
            printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
        }
        Run keep(sky, R"({"op":"add-navmesh","cell":"Skyrim.esm:000100","vertices":[[10,10,5],[900,10,-7],[10,900,0]],"triangles":[{"v":[0,1,2]}],"grid":"keep"})");
        CHECK(!keep.r.ok && keep.r.code == "bad_op");
        Run odd(sky, R"({"op":"add-navmesh","cell":"Skyrim.esm:000100","vertices":[[10,10,5],[900,10,-7],[10,900,0]],"triangles":[{"v":[0,1,2]}],"grid":"full"})");
        CHECK(!odd.r.ok && odd.r.code == "bad_op");
    }
    // Refusals.
    {
        Sky sky(L"skqeedit_prims3");
        Mesh c = CMesh();
        sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}}, {Nvmi({0x800}, c)});
        Run a(sky, R"({"op":"add-navmesh","vertices":[],"triangles":[]})");
        CHECK(!a.r.ok && a.r.code == "bad_op");
        Run b(sky, R"({"op":"add-navmesh","cell":"Skyrim.esm:000999","vertices":[[0,0,0],[1,0,0],[0,1,0]],"triangles":[{"v":[0,1,2]}]})");
        CHECK(!b.r.ok);
        Run d(sky, R"({"op":"add-navmesh","cell":"Skyrim.esm:000100","vertices":[[0,0,0]],"triangles":[{"v":[0,1,2]}]})");
        CHECK(!d.r.ok && d.r.code == "bad_geometry" && Same(d.Out(), d.in));
    }
}

Bytes NaviPlugin(const std::vector<uint32_t>& navs, bool nvpp = true) {
    Bytes body = Sub("NVER", Bytes{12, 0, 0, 0});
    for (uint32_t n : navs) {
        Bytes e;
        U32(&e, n), U32(&e, 0);
        F32(&e, 1), F32(&e, 2), F32(&e, 3), F32(&e, 0);
        U32(&e, 0), U32(&e, 0), U32(&e, 0);
        e.push_back(0);
        U32(&e, 0xA5E9A03C), U32(&e, 0x3C);
        U16(&e, 0), U16(&e, 0);
        body = Join({body, Sub("NVMI", e)});
    }
    if (nvpp) body = Join({body, Sub("NVPP", Bytes(8, 0))});
    body = Join({body, Sub("NVSI", Bytes{1, 2, 3, 4})});
    return PluginWith(0, 0x900, Group(Label("NAVI"), 0, Rec("NAVI", 0, 0x00012FB4, body)));
}

std::vector<std::string> SigsOf(const Bytes& file, uint32_t id) {
    std::vector<std::string> out;
    for (const auto& s : SubsOf(file, id)) out.push_back(s.first);
    return out;
}

void TestPrimsNavi() {
    const Bytes in = NaviPlugin({0x01000800, 0x01000801, 0x00000802});
    {
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"trim-navi","keep":["Test.esp:000801","Skyrim.esm:000802"]})"));
        CHECK(r.ok);
        if (!r.ok) printf("  %s: %s\n", r.code.c_str(), r.message.c_str());
        const std::vector<std::string> sigs = SigsOf(f.Out(), 0x00012FB4);
        CHECK(sigs == (std::vector<std::string>{"NVER", "NVMI", "NVMI"}));
        const Value rep = NavOpOf(r);
        CHECK(Num(rep.Find("info_entries_kept")) == 2 && Num(rep.Find("info_entries_dropped")) == 1 && rep.Find("nvpp")->AsString() == "dropped" && Num(rep.Find("nvsi_dropped")) == 1);
        // The entries kept are the ones asked for, in their order.
        const std::vector<NviRead> ni = ReadNavi(f.Out());
        CHECK(ni.size() == 2 && ni[0].nav == 0x01000801 && ni[1].nav == 0x802);
    }
    {
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"trim-navi","keep":["Test.esp:000800"],"nvpp":"keep"})"));
        CHECK(r.ok);
        CHECK(SigsOf(f.Out(), 0x00012FB4) == (std::vector<std::string>{"NVER", "NVMI", "NVPP"}));
        // A navmesh with no entry is said.
        Fixture g(in);
        r = g.ed->Apply(Op(R"({"op":"trim-navi","keep":["Test.esp:000999"]})"));
        CHECK(r.ok && SigsOf(g.Out(), 0x00012FB4) == (std::vector<std::string>{"NVER"}));
        const Value keepRep = NavOpOf(r);
        CHECK(keepRep.Find("kept_not_found") && keepRep.Find("kept_not_found")->Items().size() == 1);
        // An empty list keeps none.
        Fixture h(in);
        r = h.ed->Apply(Op(R"({"op":"trim-navi","keep":[]})"));
        CHECK(r.ok && SigsOf(h.Out(), 0x00012FB4) == (std::vector<std::string>{"NVER"}));
        // No keep, a bad nvpp.
        Fixture i(in);
        CHECK(!i.ed->Apply(Op(R"({"op":"trim-navi"})")).ok);
        CHECK(!i.ed->Apply(Op(R"({"op":"trim-navi","keep":[],"nvpp":"x"})")).ok);
    }
    {
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"remove-navi"})"));
        CHECK(r.ok);
        if (!r.ok) printf("  %s: %s\n", r.code.c_str(), r.message.c_str());
        CHECK(!HasRec(f.Out(), 0x00012FB4));
        Fixture g(FileOf(Grid()));
        r = g.ed->Apply(Op(R"({"op":"remove-navi"})"));
        CHECK(!r.ok && r.code == "not_found");
        r = g.ed->Apply(Op(R"({"op":"trim-navi","keep":[]})"));
        CHECK(!r.ok && r.code == "not_found");
    }
}

// The order of the records of a top group, as the FormIDs in file order.
std::vector<uint32_t> OrderOf(const Bytes& file, const char* type) {
    std::vector<uint32_t> out;
    std::string err;
    auto p = Plugin::FromMemory(file.data(), file.size(), "Test.esp", g_catalog, &err);
    if (!p) return out;
    for (const Record& r : p->records())
        if (r.type == type) out.push_back(r.formId);
    return out;
}

void TestPrimsMoveRecord() {
    Bytes recs = Join({Rec("GLOB", 0, 0x01000800, Sub("EDID", Str("A"))), Rec("GLOB", 0, 0x01000801, Sub("EDID", Str("B"))), Rec("GLOB", 0, 0x01000802, Sub("EDID", Str("C"))),
                       Rec("GLOB", 0, 0x01000803, Sub("EDID", Str("D")))});
    const Bytes in = PluginWith(0, 0x900, Group(Label("GLOB"), 0, recs));
    auto order = [&](const char* json) {
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(json));
        if (!r.ok) printf("  %s: %s\n", r.code.c_str(), r.message.c_str());
        return std::make_pair(r.ok, OrderOf(f.Out(), "GLOB"));
    };
    using V = std::vector<uint32_t>;
    CHECK(order(R"({"op":"move-record","form":"Test.esp:000800","to":"last"})") == std::make_pair(true, V{0x01000801, 0x01000802, 0x01000803, 0x01000800}));
    CHECK(order(R"({"op":"move-record","form":"Test.esp:000803","to":"first"})") == std::make_pair(true, V{0x01000803, 0x01000800, 0x01000801, 0x01000802}));
    CHECK(order(R"({"op":"move-record","form":"Test.esp:000800","after":"Test.esp:000802"})") == std::make_pair(true, V{0x01000801, 0x01000802, 0x01000800, 0x01000803}));
    CHECK(order(R"({"op":"move-record","form":"Test.esp:000803","before":"Test.esp:000801"})") == std::make_pair(true, V{0x01000800, 0x01000803, 0x01000801, 0x01000802}));
    CHECK(order(R"({"op":"move-record","form":"Test.esp:000801","before":"Test.esp:000800"})") == std::make_pair(true, V{0x01000801, 0x01000800, 0x01000802, 0x01000803}));
    CHECK(order(R"({"op":"move-record","form":"Test.esp:000802","after":"Test.esp:000803"})") == std::make_pair(true, V{0x01000800, 0x01000801, 0x01000803, 0x01000802}));
    // Where it already is: nothing changes.
    {
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"move-record","form":"Test.esp:000803","to":"last"})"));
        CHECK(r.ok && Same(f.Out(), in));
        r = f.ed->Apply(Op(R"({"op":"move-record","form":"Test.esp:000801","after":"Test.esp:000800"})"));
        CHECK(r.ok && Same(f.Out(), in));
        // Only the order changes: the same records, the same size.
        r = f.ed->Apply(Op(R"({"op":"move-record","form":"Test.esp:000800","to":"last"})"));
        CHECK(r.ok && f.Out().size() == in.size());
    }
    // Refusals.
    {
        Fixture f(in);
        auto refused = [&](const char* json, const char* code) {
            OpResult r = f.ed->Apply(Op(json));
            const bool ok = !r.ok && r.code == code && Same(f.Out(), in);
            if (!ok) printf("  expected %s, got ok=%d %s: %s\n", code, r.ok ? 1 : 0, r.code.c_str(), r.message.c_str());
            return ok;
        };
        CHECK(refused(R"({"op":"move-record","form":"Test.esp:000800"})", "bad_op"));
        CHECK(refused(R"({"op":"move-record","form":"Test.esp:000800","to":"middle"})", "bad_op"));
        CHECK(refused(R"({"op":"move-record","form":"Test.esp:000800","to":"last","after":"Test.esp:000801"})", "bad_op"));
        CHECK(refused(R"({"op":"move-record","form":"Test.esp:000800","before":"Test.esp:000800"})", "bad_op"));
        CHECK(refused(R"({"op":"move-record","form":"Test.esp:000999","to":"last"})", "not_found"));
        CHECK(refused(R"({"op":"move-record","form":"Test.esp:000800","after":"Test.esp:000999"})", "not_found"));
    }
    // A world's persistent cell stays the first thing in the world's children.
    {
        const Bytes file = PluginWith(0, 0x900, Wrld({{0x100, 0, 0, {{0x800, Grid()}}, {}, {}}}));
        Fixture f(file);
        OpResult r = f.ed->Apply(Op(R"({"op":"move-record","form":"Skyrim.esm:000200","to":"last"})"));
        CHECK(!r.ok && r.code == "bad_op" && Same(f.Out(), file));
    }
    // A cell takes its children with it, and a record of another group is refused.
    {
        Mesh m = Grid();
        Bytes cellA = Join({Rec("CELL", 0, 0x01000100, Join({Sub("EDID", Str("A")), Sub("DATA", Bytes{1, 0})})), Group(0x01000100, 6, Group(0x01000100, 9, Rec("NAVM", 0, 0x01000800, Sub("NVNM", Nvnm(m)))))});
        Bytes cellB = Join({Rec("CELL", 0, 0x01000101, Join({Sub("EDID", Str("B")), Sub("DATA", Bytes{1, 0})})), Group(0x01000101, 6, Group(0x01000101, 9, Rec("NAVM", 0, 0x01000801, Sub("NVNM", Nvnm(m)))))});
        const Bytes file = PluginWith(0, 0x900, Group(Label("CELL"), 0, Group(0, 2, Group(0, 3, Join({cellA, cellB})))));
        Fixture f(file);
        OpResult r = f.ed->Apply(Op(R"({"op":"move-record","form":"Test.esp:000100","after":"Test.esp:000101"})"));
        CHECK(r.ok);
        if (!r.ok) printf("  %s: %s\n", r.code.c_str(), r.message.c_str());
        CHECK(OrderOf(f.Out(), "CELL") == (std::vector<uint32_t>{0x01000101, 0x01000100}));
        // The navmeshes still sit under their cells (the parent of each is the cell before its group).
        std::string err;
        const Bytes out = f.Out();
        auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
        bool ok = p != nullptr;
        if (p)
            for (const Record& rec : p->records())
                if (rec.type == "NAVM") ok = ok && rec.parent == (rec.formId == 0x01000800 ? 0x01000100u : 0x01000101u);
        CHECK(ok);
        // Not across groups: a navmesh is not in the group of a cell.
        r = f.ed->Apply(Op(R"({"op":"move-record","form":"Test.esp:000800","before":"Test.esp:000801"})"));
        CHECK(!r.ok && r.code == "not_same_group");
        r = f.ed->Apply(Op(R"({"op":"move-record","form":"Test.esp:000800","after":"Test.esp:000100"})"));
        CHECK(!r.ok && r.code == "not_same_group");
    }
}

// --- split-disconnected-parts, and finalize-navmesh's split-disconnected-parts ------------------------------------------------

// Cell C (0, 0) holds the two quads of TwoQuads() as one navmesh 000800; cell E (1, 0) holds 000801 with a portal into triangle 0 (stays) and one into
// triangle 2 (moves) of it.
struct SplitWorld {
    Mesh c, e;
    SplitWorld() {
        c = TwoQuads();
        e = EMesh();
        e.links = {{0, 0x00000800, 0}, {0, 0x00000800, 2}};
        e.tris[0].word |= 1, e.tris[0].n[0] = 0;
        e.tris[1].word |= 1, e.tris[1].n[0] = 1;
        Regrid(e);
    }
    void Build(Sky& sky) { sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x800}, c), Nvmi({0x801}, e)}); }
};

size_t NaviEntries(const Bytes& file, std::set<uint32_t>* navs) {
    size_t n = 0;
    for (const NviRead& r : ReadNavi(file)) ++n, navs->insert(r.nav);
    return n;
}

void TestPrimsSplitOp() {
    // The standalone op: a master's navmesh becomes an override, the second part a new navmesh of the same cell.
    {
        Sky sky(L"skqeedit_split1");
        SplitWorld w;
        w.Build(sky);
        Run run(sky, R"({"op":"split-disconnected-parts","form":"Skyrim.esm:000800"})");
        CHECK(run.r.ok);
        if (!run.r.ok) {
            printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
            return;
        }
        const Bytes out = run.Out();
        const PNav stay = ReadNav(out, 0x00000800), moved = ReadNav(out, 0x01000900);
        CHECK(stay.found && stay.t.size() == 2 && stay.v.size() == 4 && stay.v[0][0] == 100 && stay.v[2][0] == 1000);
        CHECK(moved.found && moved.t.size() == 2 && moved.v.size() == 4 && moved.v[0][0] == 2000 && moved.v[1][0] == 3000);
        CHECK(moved.t[0].v[0] == 0 && moved.t[0].v[1] == 1 && moved.t[0].v[2] == 2 && moved.t[0].n[2] == 1 && moved.t[1].n[0] == 0);
        CHECK(moved.divisor >= 1 && moved.bmin[0] == 2000 && moved.bmax[0] == 3000 && stay.bmax[0] == 1000);
        // Every triangle of the navmeshes the split made has flag 0x800.
        for (const PNav* pn : {&stay, &moved})
            for (const auto& t : pn->t) CHECK((t.flags & 0x800) != 0);
        // The neighbour is a master's navmesh: the default (split-neighbours keep) leaves it alone, as a plain save of the Creation Kit does, and says so.
        CHECK(!HasRec(out, 0x00000801));
        // The cell: an override holding both navmeshes, the new one after the one it comes from.
        std::string err;
        auto p = Plugin::FromMemory(out.data(), out.size(), "Out.esp", g_catalog, &err);
        CHECK(p != nullptr);
        if (p) {
            const Record* nr = p->Find(0x01000900);
            CHECK(nr && nr->parent == 0x00000100 && (nr->flags & 0x20) == 0);
            CHECK(p->info().nextObjectId == 0x901);
        }
        // The info entries: the new navmesh has one, the two that changed are made again.
        std::set<uint32_t> navs;
        CHECK(NaviEntries(out, &navs) == 2 && navs.count(0x01000900) && navs.count(0x00000800) && !navs.count(0x00000801));
        const std::vector<NviRead> ni = ReadNavi(out);
        const NviRead* n9 = NaviOf(ni, 0x01000900);
        CHECK(n9 && n9->edge.empty() && n9->pref.empty());
        CHECK(run.r.counts.count("navmeshes_split") && run.r.counts.at("navmeshes_split") == 1 && run.r.counts.at("navmeshes_made") == 1);
        const Value rep = NavOpOf(run.r);
        CHECK(rep.Find("split") && rep.Find("split")->Find("split") && rep.Find("split")->Find("split")->Items().size() == 1);
        const Value* one = rep.Find("split") ? &rep.Find("split")->Find("split")->Items()[0] : nullptr;
        const Value* left = one ? one->Find("neighbours_stale_portals_left") : nullptr;
        CHECK(rep.Find("split")->Find("neighbours") && rep.Find("split")->Find("neighbours")->AsString() == "keep");
        CHECK(left && left->Items().size() == 1 && left->Items()[0].Find("navmesh")->AsString() == "Skyrim.esm:000801" && Num(left->Items()[0].Find("stale_portals")) == 1);
        bool warned = false;
        for (const auto& wn : run.r.warnings) warned = warned || wn.find("does not hold") != std::string::npos;
        CHECK(warned);
    }
    // split-neighbours write: the neighbour is overridden and loses the portal into the triangle that moved (it keeps the other).
    {
        Sky sky(L"skqeedit_split1w");
        SplitWorld w;
        w.Build(sky);
        Run run(sky, R"({"op":"split-disconnected-parts","form":"Skyrim.esm:000800","split-neighbours":"write"})");
        CHECK(run.r.ok);
        if (!run.r.ok) {
            printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
            return;
        }
        const Bytes out = run.Out();
        const PNav e = ReadNav(out, 0x00000801);
        CHECK(e.found && e.links.size() == 1 && e.links[0].nav == "Skyrim.esm:000800" && e.links[0].tri == 0);
        CHECK((e.t[0].flags & 1) == 1 && e.t[0].n[0] == 0 && (e.t[1].flags & 1) == 0 && e.t[1].n[0] == 0xFFFF);
        std::set<uint32_t> navs;
        CHECK(NaviEntries(out, &navs) == 3 && navs.count(0x01000900) && navs.count(0x00000800) && navs.count(0x00000801));
        const std::vector<NviRead> niw = ReadNavi(out);
        const NviRead* ne = NaviOf(niw, 0x00000801);
        CHECK(ne && ne->edge == std::vector<uint32_t>{0x00000800});
        Run bad(sky, R"({"op":"split-disconnected-parts","form":"Skyrim.esm:000800","split-neighbours":"all"})");
        CHECK(!bad.r.ok && bad.r.code == "bad_op");
    }
    // A neighbour the plugin holds is changed even with keep (the plugin has its own copy).
    {
        Sky sky(L"skqeedit_split1h");
        SplitWorld w;
        w.Build(sky);
        const std::string from = (sky.dir / L"Skyrim.esm").generic_u8string();
        Run own(sky, ("{\"op\":\"copy-as-override\",\"from\":\"" + from + "\",\"form\":\"Skyrim.esm:000801\"}").c_str());
        CHECK(own.r.ok);
        if (own.r.ok) {
            OpResult r = own.f->ed->Apply(Op(R"({"op":"split-disconnected-parts","form":"Skyrim.esm:000800"})"));
            CHECK(r.ok);
            const PNav e = ReadNav(own.Out(), 0x00000801);
            CHECK(r.ok && e.found && e.links.size() == 1 && e.links[0].tri == 0);
        }
    }
    // Doors: the one whose link moved gets the new place in its XNDP; the one whose link stays keeps its XNDP (not written, listed). The Creation Kit's
    // jump of 0x5100 is made once: a second split in the run goes on from the next object ID.
    {
        Sky sky(L"skqeedit_split1d");
        SplitWorld w;
        w.c.doors = {{1, 3834344435u, 0x00000A00}, {3, 3834344435u, 0x00000A01}};
        w.c.tris[1].word |= 0x400, w.c.tris[3].word |= 0x400;
        Mesh c2 = w.c;
        c2.doors.clear();
        c2.tris[1].word &= ~0x400u, c2.tris[3].word &= ~0x400u;
        const Bytes refs = Join({XndpOnlyRef(0x00000A00, Xndp(0x800, 0)), XndpOnlyRef(0x00000A01, Xndp(0x800, 3))});
        sky.Master({{0x100, 0, 0, {{0x800, w.c}, {0x802, c2}}, refs, {}}, {0x101, 1, 0, {{0x801, w.e}}, {}, {}}}, {Nvmi({0x800}, w.c), Nvmi({0x801}, w.e), Nvmi({0x802}, c2)});
        Run run(sky, R"({"op":"split-disconnected-parts","form":"Skyrim.esm:000800","split-formids":"ck"})");
        CHECK(run.r.ok);
        if (!run.r.ok) {
            printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
            return;
        }
        Bytes out = run.Out();
        const XndpRead moved = XndpOf(out, 0x00000A01);
        CHECK(moved.has && moved.nav == 0x01005A00 && moved.tri == 1);
        CHECK(!HasRec(out, 0x00000A00));  // not written: its XNDP is as it was
        const Value rep = NavOpOf(run.r);
        const Value* one = &rep.Find("split")->Find("split")->Items()[0];
        CHECK(one->Find("doors_xndp_left") && one->Find("doors_xndp_left")->Items().size() == 1 && one->Find("doors_moved")->Items().size() == 1);
        // The second navmesh, in the same run: its new navmesh follows the first's.
        OpResult r2 = run.f->ed->Apply(Op(R"({"op":"split-disconnected-parts","form":"Skyrim.esm:000802","split-formids":"ck"})"));
        CHECK(r2.ok);
        if (r2.ok) CHECK(HasRec(run.Out(), 0x01005A01) && !HasRec(run.Out(), 0x0100AB02));
    }
    // The Creation Kit's FormIDs: the next object ID + 0x5100.
    {
        Sky sky(L"skqeedit_split2");
        SplitWorld w;
        w.Build(sky);
        Run run(sky, R"({"op":"split-disconnected-parts","form":"Skyrim.esm:000800","split-formids":"ck"})");
        CHECK(run.r.ok && HasRec(run.Out(), 0x01005A00) && !HasRec(run.Out(), 0x01000900));
        std::string err;
        const Bytes out = run.Out();
        auto p = Plugin::FromMemory(out.data(), out.size(), "Out.esp", g_catalog, &err);
        CHECK(p && p->info().nextObjectId == 0x5A01);
    }
    // plan: nothing is written, the report names what would be.
    {
        Sky sky(L"skqeedit_split3");
        SplitWorld w;
        w.Build(sky);
        Run run(sky, R"({"op":"split-disconnected-parts","form":"Skyrim.esm:000800","plan":true})");
        CHECK(run.r.ok && Same(run.Out(), run.in));
        const Value rep = NavOpOf(run.r);
        const Value* sp = rep.Find("split");
        const Value* sl = sp ? sp->Find("split") : nullptr;
        CHECK(sl && sl->Items().size() == 1 && sl->Items()[0].Find("new_navmeshes")->Items().size() == 1);
    }
    // One part: nothing to do. A blocked navmesh (an open slot where a triangle shares the pair): refused, nothing written.
    {
        Sky sky(L"skqeedit_split4");
        SplitWorld w;
        w.c = CMesh();
        w.Build(sky);
        Run run(sky, R"({"op":"split-disconnected-parts","form":"Skyrim.esm:000800"})");
        CHECK(run.r.ok && Same(run.Out(), run.in));
        Sky sky2(L"skqeedit_split5");
        SplitWorld w2;
        w2.c.tris[0].n[2] = kNone;
        Regrid(w2.c);
        w2.Build(sky2);
        Run run2(sky2, R"({"op":"split-disconnected-parts","form":"Skyrim.esm:000800"})");
        CHECK(!run2.r.ok && run2.r.code == "split_blocked" && Same(run2.Out(), run2.in));
        Run run3(sky2, R"({"op":"split-disconnected-parts","form":"Skyrim.esm:000999"})");
        CHECK(!run3.r.ok && run3.r.code == "not_found");
        Run run4(sky2, R"({"op":"split-disconnected-parts"})");
        CHECK(!run4.r.ok && run4.r.code == "bad_op");
    }
    // finalize-navmesh: no leaves it (as before), ask refuses with the question, yes splits.
    {
        Sky sky(L"skqeedit_split6");
        SplitWorld w;
        w.Build(sky);
        Run no(sky, R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100","plan":true})");
        CHECK(no.r.ok);
        Run ask(sky, R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100","split-disconnected-parts":"ask"})");
        CHECK(!ask.r.ok && ask.r.code == "split_disconnected_parts" && ask.r.confirm == "split_disconnected_parts" && Same(ask.Out(), ask.in));
        Run confirmed(sky, R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100","split-disconnected-parts":"ask","confirm":["split_disconnected_parts"]})");
        CHECK(confirmed.r.ok && HasRec(confirmed.Out(), 0x01000900));
        Run yes(sky, R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100","split-disconnected-parts":"yes"})");
        CHECK(yes.r.ok);
        if (!yes.r.ok) {
            printf("  %s: %s\n", yes.r.code.c_str(), yes.r.message.c_str());
            return;
        }
        const Bytes out = yes.Out();
        const PNav stay = ReadNav(out, 0x00000800), moved = ReadNav(out, 0x01000900);
        CHECK(stay.found && stay.t.size() == 2 && moved.found && moved.t.size() == 2);
        // The portal into the moved triangle is gone from E, and finalize made the portal between E and the triangle that stays.
        const PNav e = ReadNav(out, 0x00000801);
        for (const auto& l : e.links) CHECK(l.nav != "Skyrim.esm:000800" || l.tri == 0);
        std::set<uint32_t> navs;
        NaviEntries(out, &navs);
        CHECK(navs.count(0x01000900) && navs.count(0x00000800));
        Value rep;
        std::string err;
        ParseJson(ResultJson(yes.r), &rep, &err);
        const Value* fin = rep.Find("finalize");
        CHECK(fin && fin->Find("split_disconnected_parts") && fin->Find("split_disconnected_parts")->Find("split")->Items().size() == 1);
        const Value* dp = fin ? fin->Find("disconnected_parts") : nullptr;
        CHECK(dp && dp->Items().size() == 1 && dp->Items()[0].Find("new_navmeshes")->Items()[0].Find("new_object_id")->AsString() == "Out.esp:000900");
        // Finalize again on what it made: nothing left to split, nothing changes.
        Fixture f2(out, "Out.esp");
        f2.ed->SetDataFolder(sky.dir.wstring());
        OpResult again = f2.ed->Apply(Op(R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100","split-disconnected-parts":"yes"})"));
        CHECK(again.ok);
    }
    // Two navmeshes of one cell, each of two disconnected parts, both split in one run, and a neighbour cell's navmesh with a portal into the moved part
    // of each: both portals are gone from the neighbour (the fix made for the first split is not lost to the second), and both navmeshes were split.
    // (Finalize strips every portal of the cell's navmeshes and makes the border portals again, so two navmeshes of one cell cannot hold portals into each
    // other when the split runs.)
    {
        Sky sky(L"skqeedit_split8");
        Mesh a = TwoQuads(), b = TwoQuads(), n;
        // The second part of each stands on the east border of cell C (x 4096): a quad of two triangles whose edge 1 (t2) lies on it.
        for (Mesh* m : {&a, &b}) {
            m->verts[4] = {3096, 100, 0}, m->verts[5] = {4096, 100, 0}, m->verts[6] = {4096, 1000, 0}, m->verts[7] = {3096, 1000, 0};
        }
        for (auto& v : b.verts) v[1] += 2000;
        Regrid(a), Regrid(b);
        n.world = kWorldId, n.gx = 1, n.gy = 0;
        n.verts = {{4096, 1000, 0}, {4096, 100, 0}, {5000, 100, 0}, {5000, 1000, 0}, {4096, 3000, 0}, {4096, 2100, 0}, {5000, 2100, 0}, {5000, 3000, 0}};
        n.tris = {{{0, 1, 2}, {kNone, kNone, 1}, 0}, {{0, 2, 3}, {0, kNone, kNone}, 0}, {{4, 5, 6}, {kNone, kNone, 3}, 0}, {{4, 6, 7}, {2, kNone, kNone}, 0}};
        Regrid(n);
        sky.Master({{0x100, 0, 0, {{0x800, a}, {0x802, b}}, {}, {}}, {0x101, 1, 0, {{0x801, n}}, {}, {}}}, {Nvmi({0x800}, a), Nvmi({0x802}, b), Nvmi({0x801}, n)});
        Run plain(sky, R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100","split-disconnected-parts":"no"})");
        CHECK(plain.r.ok);
        const PNav before = ReadNav(plain.Out(), 0x00000801);
        const bool hadPortals = !HasRec(plain.Out(), 0x00000801) || before.links.size() == 2;
        CHECK(hadPortals);
        Run run(sky, R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100","split-disconnected-parts":"yes"})");
        CHECK(run.r.ok);
        if (!run.r.ok) {
            printf("  %s: %s%c", run.r.code.c_str(), run.r.message.c_str(), 10);
            return;
        }
        // The neighbour is split too (two parts), so three navmeshes are split: A and B of cell C, N of cell E, each with its second quad moved to a new navmesh.
        CHECK(run.r.counts.count("navmeshes_split") && run.r.counts.at("navmeshes_split") == 3 && run.r.counts.at("navmeshes_made") == 3);
        const Bytes out = run.Out();
        // The portals A.t2 - N.t0 and B.t2 - N.t2 are made by finalize before the split. All of them point at a moved triangle on one side or the other, except
        // the one into N.t0 held by A's new part (N.t0 stays): that one stays, the rest are removed on both sides, also from the new parts (the fixes of the
        // splits made first are not lost when the later ones are made).
        size_t total = 0, intoStaying = 0;
        for (uint32_t id : {0x00000800u, 0x00000802u, 0x00000801u, 0x01000900u, 0x01000901u, 0x01000902u}) {
            const PNav pn = ReadNav(out, id);
            CHECK(pn.found && pn.t.size() == 2);
            total += pn.links.size();
            for (const auto& l : pn.links) {
                intoStaying += l.nav == "Skyrim.esm:000801" && l.tri == 0 && id >= 0x01000900u;
            }
            if (id < 0x01000900u) CHECK(pn.links.empty());
        }
        CHECK(total == 1 && intoStaying == 1);
    }
    // A blocked navmesh in a finalize with split yes: left as it is, said.
    {
        Sky sky(L"skqeedit_split7");
        SplitWorld w;
        w.c.tris[0].n[2] = kNone;
        Regrid(w.c);
        w.Build(sky);
        Run run(sky, R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100","split-disconnected-parts":"yes"})");
        CHECK(run.r.ok && !HasRec(run.Out(), 0x01000900));
        bool said = false;
        for (const auto& wn : run.r.warnings) said = said || wn.find("inconsistent edge") != std::string::npos;
        CHECK(said);
    }
}

// --- against the Creation Kit's saves ---------------------------------------------------------------------------------------
// The black-box runs of the Creation Kit (SKQE_FIN_BLACKBOX, SKQE_GAME_DATA): a plugin holding navmeshes with several disconnected parts, and what the
// Creation Kit wrote when it saved it (the plain resave). The input's navmeshes with several disconnected parts are split with split-disconnected-parts
// (the Creation Kit's FormIDs) and every navmesh of the Creation Kit's output is compared with ours: the vertex and triangle tables, the edge
// links, the door links, the cover list, the grid, and the NVNM as a whole.

struct SplitStats {
    int variants = 0, skipped = 0, navsCompared = 0;
    int splitByCk = 0, splitByUs = 0, keptByCk = 0, keptByUs = 0, decisionsDiffer = 0;
    int vt = 0, links = 0, doors = 0, cover = 0, grid = 0, whole = 0;
    int newNavs = 0, newNavsWhole = 0, splitNavs = 0, splitNavsWhole = 0, touchedNeighbours = 0, touchedNeighboursWhole = 0, ckRuleOnly = 0, oursOnly = 0;
    std::set<std::string> seenKnown;      // the known differences that showed up
    std::set<std::string> ckRuleOnlyKeys; // run|navmesh of the navmeshes counted in ckRuleOnly
    std::vector<std::string> unexpected;  // what differs and is not in the known list, or a decision that differs, or a navmesh only this wrote
    std::string firstDiff;
};

// The differences between this split and the Creation Kit's plain save that are known and explained, by run, navmesh and role (new: a new navmesh of the
// split, split: the navmesh that was split, touched: a neighbour this wrote). Every other difference of these roles fails the test, and so does one of these
// that no longer shows up.
// Each is scoped to the sections it explains (a string of the section names the comparison prints; empty: any): a difference in another section of the same
// navmesh is a failure.
const std::map<std::string, const char*>& KnownSplitDiffs() {
    static const std::map<std::string, const char*> k = {
        {"6a8_islands_with_links|in.esp:005900|new", "the made-up type-0 links of the input are dropped by every save of the Creation Kit (06 rule 6); the split itself is equal"},
        {"6a8_islands_with_links|Skyrim.esm:016688|split", "the made-up type-0 links of the input are dropped by every save of the Creation Kit (06 rule 6); the split itself is equal"},
        {"g7_linked_quad_single_dupquad|in.esp:005901|new", "which of two coincident single-triangle parts gets the lower FormID: one observed case numbers them the other way round from the rule here"},
        {"g7_linked_quad_single_dupquad|in.esp:005902|new", "which of two coincident single-triangle parts gets the lower FormID: one observed case numbers them the other way round from the rule here"},
    };
    return k;
}

// The sections each known difference explains: the made-up type-0 link is one edge-link entry and the link bit of its triangle (vertices/triangles section).
std::string KnownSections(const std::string& key) {
    if (key.rfind("6a8_islands_with_links|", 0) == 0) return " vertices/triangles edge-links";
    return "";
}

// The navmeshes the Creation Kit rewrote for its other save rules (run|navmesh), that this leaves alone: pinned, so that a neighbour fix that stops
// happening (a navmesh that would move from touched to here) shows as a change in this list.
const std::set<std::string>& PinnedCkRuleOnly() {
    static const std::set<std::string> k = {
        "6a12_vanilla_cut_empty_grid|Skyrim.esm:016688",
        "6a14_one_island_links_control|Skyrim.esm:016688",
        "6a5_one_island_control|Skyrim.esm:016688",
        "g13_degenerate_chain_plus_single|Skyrim.esm:0EA096",
        "g14_degenerate_chain_alone|Skyrim.esm:0EA096",
        "g15_thin_chain_plus_single|Skyrim.esm:0EA096",
        "g1_quad_open_plus_single|Skyrim.esm:0EA096",
        "g2_linked_quad_unlinked_quad_single|Skyrim.esm:0EA096",
        "g4_linked_quad_single_slotlink_novertex|Skyrim.esm:0EA096",
        "g8_open_quad_first_then_linked_quad_single|Skyrim.esm:0EA096",
        "g9_fan3_open_pair_plus_single|Skyrim.esm:0EA096",
        "h1_two_navmeshes_one_clean_one_inconsistent|Skyrim.esm:10373F",
        "m2_v4_compact_vertices|Skyrim.esm:0EA096",
        "m4_v4_flat_z|Skyrim.esm:0EA096",
        "m5_v4_small_subset|Skyrim.esm:0EA096",
        "m6_small_subset_moved|Skyrim.esm:0EA096",
        "m8_m6_blank_header|Skyrim.esm:0EA096",
        "sa_real_2_plus_1|Skyrim.esm:0EA096",
        "sb_real_2_plus_1_rot|Skyrim.esm:0EA096",
        "sc_real_2_plus_1_flip|Skyrim.esm:0EA096",
        "x2_v4_no_cover_empty_grid|Skyrim.esm:0EA096",
        "x3_v4_flags_800_cover0|Skyrim.esm:0EA096",
        "x4_v4_slots_open|Skyrim.esm:0EA096",
        "x5_v4_fully_plain|Skyrim.esm:0EA096",
    };
    return k;
}

bool SameVT(const PNav& a, const PNav& b) {
    if (a.v != b.v || a.t.size() != b.t.size()) return false;
    for (size_t i = 0; i < a.t.size(); ++i) {
        for (int k = 0; k < 3; ++k)
            if (a.t[i].v[k] != b.t[i].v[k] || a.t[i].n[k] != b.t[i].n[k]) return false;
        if (a.t[i].flags != b.t[i].flags) return false;
    }
    return true;
}

bool SameLinks(const PNav& a, const PNav& b) {
    if (a.links.size() != b.links.size()) return false;
    for (size_t i = 0; i < a.links.size(); ++i)
        if (a.links[i].type != b.links[i].type || a.links[i].nav != b.links[i].nav || a.links[i].tri != b.links[i].tri) return false;
    return true;
}

bool SameDoors(const PNav& a, const PNav& b) {
    if (a.doors.size() != b.doors.size()) return false;
    for (size_t i = 0; i < a.doors.size(); ++i)
        if (a.doors[i].tri != b.doors[i].tri || a.doors[i].door != b.doors[i].door) return false;
    return true;
}

bool SameGrid(const PNav& a, const PNav& b) { return a.divisor == b.divisor && a.cells == b.cells && std::memcmp(a.bmin, b.bmin, sizeof(a.bmin)) == 0 && std::memcmp(a.bmax, b.bmax, sizeof(a.bmax)) == 0 && a.gsx == b.gsx && a.gsy == b.gsy; }

// Our output against the Creation Kit's. Four things are asserted (see SplitStats): the split decision; the new navmeshes and the navmesh that was split, each
// whole-NVNM equal to the Creation Kit's (known differences by run); the neighbours this wrote equal to the Creation Kit's, whole; no navmesh this wrote that the
// Creation Kit did not. The navmeshes the Creation Kit rewrote for its other save rules (grid and cover rebuild, made-up and orphaned links, clockwise
// triangles) and this left alone are counted (ckRuleOnly), not compared.
void CompareSplitRun(const std::string& variant, const std::string& label, const Bytes& in, const Bytes& ours, const Bytes& ck, const std::set<uint32_t>& splitIds, SplitStats* t) {
    std::string err;
    auto pi = Plugin::FromMemory(in.data(), in.size(), "in.esp", g_catalog, &err);
    auto po = Plugin::FromMemory(ours.data(), ours.size(), "in.esp", g_catalog, &err);
    auto pc = Plugin::FromMemory(ck.data(), ck.size(), "in.esp", g_catalog, &err);
    if (!pi || !po || !pc) return;
    auto navs = [](const Plugin& p) {
        std::map<uint32_t, PNav> m;
        for (const Record& r : p.records())
            if (r.type == "NAVM" && !(r.flags & 0x20)) m[r.formId] = ReadNavRec(p, r);
        return m;
    };
    const std::map<uint32_t, PNav> mi = navs(*pi), mo = navs(*po), mc = navs(*pc);
    ++t->variants;
    auto note = [&](const std::string& what) {
        t->unexpected.push_back(variant + " " + label + ": " + what);
        if (t->firstDiff.empty()) t->firstDiff = t->unexpected.back();
    };
    auto sections = [&](const PNav& o, const PNav& c) {
        std::string d;
        if (!SameVT(o, c)) d += " vertices/triangles";
        if (!SameLinks(o, c)) d += " edge-links";
        if (!SameDoors(o, c)) d += " door-links";
        if (o.cover != c.cover) d += " cover";
        if (!SameGrid(o, c)) d += " grid";
        return d;
    };
    for (const auto& [id, c] : mc) {
        const std::string key = variant + "|" + pc->FormKey(id);
        auto it = mo.find(id);
        const bool fresh = !mi.count(id);
        const bool split = splitIds.count(id) != 0;
        if (it == mo.end()) {
            // The Creation Kit wrote it, this did not: a navmesh the plugin holds that this left alone (it is the input's own), or a new one this lacks.
            if (fresh) note("the Creation Kit wrote " + pc->FormKey(id) + " (a new navmesh), this did not");
            continue;
        }
        const PNav& o = it->second;
        ++t->navsCompared;
        const bool vt = SameVT(o, c), li = SameLinks(o, c), dr = SameDoors(o, c), cv = o.cover == c.cover, gr = SameGrid(o, c), wh = o.raw == c.raw;
        t->vt += vt, t->links += li, t->doors += dr, t->cover += cv, t->grid += gr, t->whole += wh;
        const bool touched = !fresh && mi.at(id).raw != o.raw;  // this changed an own navmesh (a navmesh that was not split is left as it is)
        const char* role = fresh ? "new" : split && touched ? "split" : touched ? "touched" : "";
        if (!*role) {
            if (!wh) ++t->ckRuleOnly, t->ckRuleOnlyKeys.insert(key);
            continue;
        }
        (fresh ? t->newNavs : split ? t->splitNavs : t->touchedNeighbours) += 1;
        (fresh ? t->newNavsWhole : split ? t->splitNavsWhole : t->touchedNeighboursWhole) += wh;
        const std::string kk = key + "|" + role;
        const auto known = KnownSplitDiffs().find(kk);
        if (wh) {
            if (known != KnownSplitDiffs().end()) note("known difference " + kk + " (" + known->second + ") is gone: remove it from KnownSplitDiffs");
            continue;
        }
        if (known != KnownSplitDiffs().end()) {
            const std::string allowed = KnownSections(kk), got = sections(o, c);
            if (!allowed.empty() && !got.empty()) {
                // Every section that differs must be one the known difference explains.
                std::istringstream ss(got);
                std::string w, extra;
                while (ss >> w)
                    if (allowed.find(" " + w) == std::string::npos) extra += " " + w;
                if (!extra.empty()) {
                    note(std::string(role) + " navmesh " + pc->FormKey(id) + " differs from the Creation Kit's in more than the known difference explains:" + extra);
                    continue;
                }
            }
            t->seenKnown.insert(kk);
            continue;
        }
        note(std::string(role) + " navmesh " + pc->FormKey(id) + " differs from the Creation Kit's:" + sections(o, c) + " (ours " + std::to_string(o.v.size()) + "v " + std::to_string(o.t.size()) + "t " +
             std::to_string(o.links.size()) + "l, CK " + std::to_string(c.v.size()) + "v " + std::to_string(c.t.size()) + "t " + std::to_string(c.links.size()) + "l)");
    }
    for (const auto& [id, o] : mo) {
        if (mc.count(id)) continue;
        if (mi.count(id) && mi.at(id).raw == o.raw) continue;
        ++t->oursOnly;
        note("this wrote " + po->FormKey(id) + ", the Creation Kit did not");
    }
}

void RunSplitItem(const wchar_t* item, const char* suffix, SplitStats* t, const char* only) {
    const std::filesystem::path dir = BlackboxItem(item);
    if (!FinExists(dir)) return;
    for (const BbVariant& v : BbVariants(dir)) {
        if (only && v.name.find(only) == std::string::npos) continue;
        // The zero-triangle navmesh runs (6b) have no split: the save rule they show is the empty-navmesh delete (finalize empty-navmeshes), not this.
        if (v.name.rfind("6b", 0) == 0) {
            ++t->skipped;
            continue;
        }
        const std::filesystem::path in = dir / L"inputs" / std::filesystem::u8path(v.name + ".esp");
        const std::filesystem::path ck = dir / L"outputs" / std::filesystem::u8path(v.name + suffix);
        if (!FinExists(in) || !FinExists(ck)) continue;
        Bytes inb = ReadBytes(in), ckb = ReadBytes(ck);
        Fixture f(inb, (v.name + ".esp").c_str());
        if (!f.ed) continue;
        f.ed->SetDataFolder(kFinGameData);
        std::string err;
        auto pi = Plugin::FromMemory(inb.data(), inb.size(), "in.esp", g_catalog, &err);
        if (!pi) continue;
        std::vector<std::string> multi;
        std::set<uint32_t> splitIds;
        for (const Record& rec : pi->records()) {
            if (rec.type != "NAVM" || (rec.flags & 0x20)) continue;
            navfin::Nav a;
            if (NavmeshOf(*pi, rec, &a) && navfin::DisconnectedParts(a).size() > 1) multi.push_back(pi->FormKey(rec.formId)), splitIds.insert(rec.formId);
        }
        for (const std::string& key : multi) {
            OpResult r = f.ed->Apply(Op(("{\"op\":\"split-disconnected-parts\",\"form\":\"" + key + "\",\"split-formids\":\"ck\"}").c_str()));
            if (!r.ok && r.code != "split_blocked") t->unexpected.push_back(v.name + " " + key + ": " + r.code + ": " + r.message);
        }
        Bytes ours = f.Out();
        auto pc = Plugin::FromMemory(ckb.data(), ckb.size(), "in.esp", g_catalog, &err);
        auto po = Plugin::FromMemory(ours.data(), ours.size(), "in.esp", g_catalog, &err);
        if (!pc || !po) continue;
        auto ownCount = [&](const Plugin& p) {
            int n = 0;
            for (const Record& rec : p.records())
                if (rec.type == "NAVM" && (rec.formId >> 24) >= p.mastersUtf8().size()) ++n;
            return n;
        };
        const bool ckSplit = ownCount(*pc) > ownCount(*pi), usSplit = ownCount(*po) > ownCount(*pi);
        if (!multi.empty()) {
            (ckSplit ? t->splitByCk : t->keptByCk) += 1;
            (usSplit ? t->splitByUs : t->keptByUs) += 1;
        }
        if (ckSplit != usSplit) {
            ++t->decisionsDiffer;
            t->unexpected.push_back(v.name + ": the Creation Kit " + (ckSplit ? "split" : "kept") + " it, this " + (usSplit ? "split" : "kept") + " it");
        }
        CompareSplitRun(v.name, "", inb, ours, ckb, splitIds, t);
    }
}

void PrintSplitStats(const char* what, const SplitStats& t) {
    printf("  split against the CK (%s): %d runs (%d zero-triangle runs left out); with a multi-part navmesh the CK split %d / kept %d, ours split %d / kept %d (%d decisions differ); %d navmeshes of the CK output compared: vertices+triangles %d, edge links %d, door links %d, cover %d, grid %d, whole NVNM %d; new navmeshes %d: %d whole; split navmeshes %d: %d whole; neighbours written here %d: %d whole; rewritten by the CK for its other save rules and left alone here %d; written only here %d\n",
           what, t.variants, t.skipped, t.splitByCk, t.keptByCk, t.splitByUs, t.keptByUs, t.decisionsDiffer, t.navsCompared, t.vt, t.links, t.doors, t.cover, t.grid, t.whole, t.newNavs, t.newNavsWhole, t.splitNavs, t.splitNavsWhole, t.touchedNeighbours,
           t.touchedNeighboursWhole, t.ckRuleOnly, t.oursOnly);
    for (const std::string& u : t.unexpected) printf("    DIFFERENCE: %s\n", u.c_str());
    for (const auto& [k, reason] : KnownSplitDiffs())
        if (t.seenKnown.count(k)) printf("    known: %s (%s)\n", k.c_str(), reason);
}

void TestPrimsBlackboxSplit() {
    if (!FinExists(kFinGameData) || kFinBlackbox.empty()) {
        printf("  (split against the CK skipped: SKQE_FIN_BLACKBOX / SKQE_GAME_DATA not set)\n");
        return;
    }
    const wchar_t* onlyW = _wgetenv(L"SKQE_FIN_BB_ONLY");
    const std::string only = onlyW ? std::filesystem::path(onlyW).u8string() : std::string();
    SplitStats s6, s16;
    RunSplitItem(L"06-save-rules", ".plain.esp", &s6, only.empty() ? nullptr : only.c_str());
    PrintSplitStats("06-save-rules", s6);
    RunSplitItem(L"16-multi-island-navmeshes", ".plain.esp", &s16, only.empty() ? nullptr : only.c_str());
    PrintSplitStats("16-multi-island-navmeshes", s16);
    for (const SplitStats* t : {&s6, &s16}) {
        // The rewritten-by-the-CK-and-left-alone navmeshes are exactly the pinned ones (a full run only).
        if (only.empty()) {
            for (const std::string& k : t->ckRuleOnlyKeys)
                if (!PinnedCkRuleOnly().count(k)) {
                    printf("    DIFFERENCE: %s is rewritten by the Creation Kit and left alone here, and is not pinned\n", k.c_str());
                    CHECK(false);
                }
        }
        CHECK(t->unexpected.empty());
        CHECK(t->decisionsDiffer == 0 && t->splitByCk == t->splitByUs);
    }
    // Every known difference still shows (a full run only).
    if (only.empty()) {
        for (const auto& [k, reason] : KnownSplitDiffs()) CHECK(s6.seenKnown.count(k) || s16.seenKnown.count(k));
        for (const std::string& k : PinnedCkRuleOnly()) {
            const bool seen = s6.ckRuleOnlyKeys.count(k) || s16.ckRuleOnlyKeys.count(k);
            if (!seen) printf("    DIFFERENCE: pinned %s is no longer rewritten by the CK and left alone here\n", k.c_str());
            CHECK(seen);
        }
    }
}

// set-navmesh-geometry with grid empty and an empty cover list rebuilds the synthetic inputs of the black-box runs (item 06: 6a1 to 6a7) byte for byte
// from their own geometry: the grid they hold is the empty one nvnm_tools.blank writes.
void TestPrimsRebuildInputs() {
    const std::filesystem::path dir = BlackboxItem(L"06-save-rules");
    if (!FinExists(dir)) return;
    int made = 0, equal = 0;
    for (const char* name : {"6a1_two_islands_big_first", "6a2_two_islands_small_first", "6a3_three_islands", "6a4_equal_islands", "6a5_one_island_control", "6a6_touching_unlinked", "6a7_shared_vertex_only"}) {
        const std::filesystem::path in = dir / L"inputs" / std::filesystem::u8path(std::string(name) + ".esp");
        if (!FinExists(in)) continue;
        const Bytes inb = ReadBytes(in);
        std::string err;
        auto pi = Plugin::FromMemory(inb.data(), inb.size(), "in.esp", g_catalog, &err);
        if (!pi) continue;
        const Record* rec = pi->Find(0x00016688);
        navfin::Nav a;
        if (!rec || !NavmeshOf(*pi, *rec, &a)) continue;
        const PNav before = ReadNavRec(*pi, *rec);
        auto f32 = [](float v) {
            char b[40];
            snprintf(b, sizeof(b), "%.9g", v);
            return std::string(b);
        };
        std::string j = "{\"op\":\"set-navmesh-geometry\",\"form\":\"Skyrim.esm:016688\",\"grid\":\"empty\",\"cover\":[],\"vertices\":[";
        for (size_t k = 0; k < a.verts.size(); ++k) j += (k ? "," : "") + std::string("[") + f32(a.verts[k].x) + "," + f32(a.verts[k].y) + "," + f32(a.verts[k].z) + "]";
        j += "],\"triangles\":[";
        for (size_t k = 0; k < a.tris.size(); ++k) {
            const navfin::Tri& t = a.tris[k];
            j += (k ? "," : "") + std::string("{\"v\":[") + std::to_string(t.v[0]) + "," + std::to_string(t.v[1]) + "," + std::to_string(t.v[2]) + "],\"slots\":[" + std::to_string(t.slot[0]) + "," + std::to_string(t.slot[1]) + "," + std::to_string(t.slot[2]) +
                 "],\"flags\":" + std::to_string(t.word & 0xFFFF) + ",\"cover\":" + std::to_string(t.word >> 16) + "}";
        }
        j += "],\"edge-links\":[";
        for (size_t k = 0; k < a.links.size(); ++k) j += (k ? "," : "") + std::string("{\"type\":") + std::to_string(a.links[k].type) + ",\"navmesh\":\"" + pi->FormKey(a.links[k].nav) + "\",\"triangle\":" + std::to_string(a.links[k].tri) + "}";
        j += "],\"door-links\":[";
        for (size_t k = 0; k < a.doors.size(); ++k) j += (k ? "," : "") + std::string("{\"triangle\":") + std::to_string(a.doors[k].tri) + ",\"door\":\"" + pi->FormKey(a.doors[k].door) + "\",\"crc\":" + std::to_string(a.doors[k].crc) + "}";
        j += "]}";
        Fixture f(inb, (std::string(name) + ".esp").c_str());
        if (!f.ed) continue;
        OpResult r = f.ed->Apply(Op(j.c_str()));
        ++made;
        if (!r.ok) {
            printf("  %s: %s: %s\n", name, r.code.c_str(), r.message.c_str());
            continue;
        }
        const Bytes out = f.Out();
        auto po = Plugin::FromMemory(out.data(), out.size(), "in.esp", g_catalog, &err);
        const Record* ro = po ? po->Find(0x00016688) : nullptr;
        const bool same = ro && ReadNavRec(*po, *ro).raw == before.raw;
        equal += same;
        if (!same) printf("  %s: the rebuilt NVNM differs from the input's\n", name);
    }
    printf("  rebuilding the synthetic inputs of 06 from their own geometry with grid empty: %d of %d byte-equal\n", equal, made);
    CHECK(made > 0 && equal == made);
}

void RunNavPrimsTests() {
    TestPrimsAdd();
    TestPrimsRemove();
    TestPrimsFlip();
    TestPrimsGeometry();
    TestPrimsHeader();
    TestPrimsGridModes();
    TestPrimsSplit();
    TestPrimsOpsTriangles();
    TestPrimsAddNavmesh();
    TestPrimsNavi();
    TestPrimsMoveRecord();
    TestPrimsSplitOp();
    TestPrimsBlackboxSplit();
    TestPrimsRebuildInputs();
}

}  // namespace navprims_tests
