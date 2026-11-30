// Primitive navmesh ops: add-triangles, remove-triangles, flip-triangle, set-navmesh-geometry, add-navmesh, trim-navi, remove-navi, move-record,
// the analysis of a navmesh into its disconnected parts (skqeedit never splits: finalize-navmesh refuses a clean one), and the plain functions
// underneath (nav_prims.h).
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

// The analysis the refusal rests on (skqeedit does not split): the disconnected parts of a navmesh and the gate that says whether the Creation Kit would split it.
void TestPrimsSplit() {
    navfin::Nav n = NavOfMesh(TwoQuads());
    n.tris[0].word |= 1, n.tris[0].slot[0] = 0;
    n.tris[2].word |= 1, n.tris[2].slot[0] = 1;
    n.links = {{0, 0x01000900, 4}, {0, 0x01000901, 9}};
    n.doors = {{1, navfin::kDoorCrc, 0x01000A00}, {3, navfin::kDoorCrc, 0x01000A01}};
    navfin::PartsReport pr;
    CHECK(navfin::MakePartsReport(1, n, &pr) && pr.pieces.size() == 2 && pr.gate.wouldSplit);
    if (pr.pieces.size() != 2) return;
    CHECK(pr.pieces[0].size() == 2 && pr.pieces[0][0] == 0 && pr.pieces[1].size() == 2 && pr.pieces[1][0] == 2);
    // A single-part navmesh has no report; an inconsistent edge (a slot naming a triangle without the edge's vertices) blocks the gate.
    navfin::PartsReport one;
    CHECK(!navfin::MakePartsReport(1, NavOfMesh(Grid()), &one));
    navfin::Nav bad = NavOfMesh(TwoQuads());
    bad.tris[0].slot[1] = 3;
    navfin::PartsReport pb;
    CHECK(navfin::MakePartsReport(1, bad, &pb) && !pb.gate.wouldSplit && pb.gate.slotWithoutPair >= 1);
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
    // navi takes the NAVI that wins among the plugin's masters through their own (as finalize-navmesh does), not only among its direct masters: Out.esp has Skyrim.esm and X.esp
    // as masters, X.esp has Y.esp (which holds a NAVI with its own path list) as a master, and Y.esp loads after Skyrim.esm.
    {
        Sky sky(L"skqeedit_prims2e");
        Mesh c = CMesh();
        Mesh inner;
        inner.world = 0, inner.cell = 0x00000300;
        inner.verts = {{0, 0, 0}, {1000, 0, 0}, {0, 1000, 0}};
        inner.tris = {{{0, 1, 2}, {kNone, kNone, kNone}, 0}};
        Regrid(inner);
        sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}}, {Nvmi({0x800}, c)}, IntCell(0x300, {{0x801, inner}}, {}));
        Bytes nvpp;
        U32(&nvpp, 1);
        U32(&nvpp, 2), U32(&nvpp, 0x800), U32(&nvpp, 0x00000801);
        U32(&nvpp, 0);
        WriteStub(sky.dir / L"Y.esp", 0, {"Skyrim.esm"}, Group(Label("NAVI"), 0, Rec("NAVI", 0, 0x00012FB4, Join({Sub("NVER", Bytes{12, 0, 0, 0}), Sub("NVPP", nvpp)}))));
        WriteStub(sky.dir / L"X.esp", 0, {"Skyrim.esm", "Y.esp"});
        {
            std::ofstream pl(sky.dir / L"plugins.txt");
            pl << "*Y.esp" << std::endl << "*X.esp" << std::endl << "*Out.esp" << std::endl;
        }
        Bytes in = PluginWith(0, 0x900, Bytes{}, {"Skyrim.esm", "X.esp"});
        Fixture f(in, "Out.esp");
        f.ed->SetDataFolder(sky.dir.wstring());
        f.ed->SetLoadOrderPath((sky.dir / L"plugins.txt").wstring());
        OpResult r = f.ed->Apply(Op(R"({"op":"add-navmesh","cell":"Skyrim.esm:000300","vertices":[[10,10,0],[900,10,0],[10,900,0]],"triangles":[{"v":[0,1,2]}],"objectId":"0x820","navi":true})"));
        CHECK(r.ok);
        if (!r.ok) {
            printf("  %s: %s\n", r.code.c_str(), r.message.c_str());
            return;
        }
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

// --- finalize-navmesh ignores a multi-part navmesh ------------------------------------------------------------

// Cell C (0, 0) holds the two quads of TwoQuads() as one navmesh 000800; cell E (1, 0) holds 000801 with a portal into triangle 0 and one into
// triangle 2 of it.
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
    // A portal of 000800 into 000801 that nothing answers: finalize strips it, so the run writes 000800.
    void StalePortal() {
        c.links = {{0, 0x00000801, 0}};
        c.tris[0].word |= 1, c.tris[0].n[0] = 0;
        Regrid(c);
    }
};

bool Said(const OpResult& r, const char* what) { return r.message.find(what) != std::string::npos; }

bool WarnedParts(const OpResult& r) {
    for (const auto& w : r.warnings)
        if (w.find("disconnected part") != std::string::npos) return true;
    return false;
}

// Multi-part navmeshes are ignored by the ops (user decision): clean or with an inconsistent edge, held by the plugin or changed by the run, the op succeeds with no
// refusal and no multi-part warning; the parts stay in the report as data.
void TestPrimsMultiPartIgnored() {
    // Held by the plugin and clean (every edge consistent): written, no refusal, no warning.
    {
        Sky sky(L"skqeedit_split1");
        SplitWorld w;
        w.Build(sky);
        const std::string from = (sky.dir / L"Skyrim.esm").generic_u8string();
        Run own(sky, ("{\"op\":\"copy-as-override\",\"from\":\"" + from + "\",\"form\":\"Skyrim.esm:000800\"}").c_str());
        CHECK(own.r.ok);
        if (own.r.ok) {
            OpResult r = own.f->ed->Apply(Op(R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100"})"));
            CHECK(r.ok && !WarnedParts(r));
            if (!r.ok) printf("  %s: %s\n", r.code.c_str(), r.message.c_str());
            OpResult p = own.f->ed->Apply(Op(R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100","plan":true})"));
            CHECK(p.ok && !WarnedParts(p));
        }
    }
    // A clean navmesh the run changes (a stale portal is stripped) is written too, without a refusal or warning.
    {
        Sky sky(L"skqeedit_split2");
        SplitWorld w;
        w.StalePortal();
        w.Build(sky);
        Run run(sky, R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100"})");
        CHECK(run.r.ok && !WarnedParts(run.r));
        if (run.r.ok) {
            const PNav c = ReadNav(run.Out(), 0x00000800);
            CHECK(c.found && c.t.size() == 4 && !HasRec(run.Out(), 0x01000900));
        }
    }
    // Not written by the run (unchanged, not in the plugin): the parts are only reported.
    {
        Sky sky(L"skqeedit_split3");
        SplitWorld w;
        w.Build(sky);
        Run run(sky, R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100","plan":true})");
        CHECK(run.r.ok);
        Value rep;
        std::string err;
        ParseJson(ResultJson(run.r), &rep, &err);
        const Value* dp = rep.Find("finalize") ? rep.Find("finalize")->Find("disconnected_parts") : nullptr;
        CHECK(dp && dp->Items().size() == 1 && dp->Items()[0].Find("ck_would_split")->AsBool());
    }
    // One part.
    {
        Sky sky(L"skqeedit_split4");
        SplitWorld w;
        w.c = CMesh();
        w.StalePortal();
        w.Build(sky);
        Run run(sky, R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100"})");
        CHECK(run.r.ok);
    }
    // An inconsistent edge stops the Creation Kit's split: the navmesh is written back as it is, with no refusal and no warning either.
    {
        Sky sky(L"skqeedit_split5");
        SplitWorld w;
        w.c.tris[0].n[2] = kNone;
        w.StalePortal();
        w.Build(sky);
        Run run(sky, R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100"})");
        CHECK(run.r.ok);
        if (run.r.ok) {
            const PNav c = ReadNav(run.Out(), 0x00000800);
            CHECK(c.found && c.t.size() == 4 && !HasRec(run.Out(), 0x01000900));
            CHECK(!WarnedParts(run.r));
        }
    }
    // The options of the split are gone: the op and its arguments are unknown / ignored.
    {
        Sky sky(L"skqeedit_split6");
        SplitWorld w;
        w.Build(sky);
        Run gone(sky, R"({"op":"split-disconnected-parts","form":"Skyrim.esm:000800"})");
        CHECK(!gone.r.ok && gone.r.code == "unknown_op");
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
    TestPrimsMultiPartIgnored();
    TestPrimsRebuildInputs();
}

}  // namespace navprims_tests
