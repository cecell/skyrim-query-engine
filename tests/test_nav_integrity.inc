// Navmesh integrity checks on plain data (nav_integrity.h): one failing and one passing navmesh per rule, the geometry
// helpers, and the pair checks between two navmeshes of a cell. The navmeshes are small and drawn by hand.
//
// The clean mesh is a 100 x 100 square in the plane z = 0:
//
//   v3(0,100)  v2(100,100)
//   v0(0,0)    v1(100,0)
//
// with t0 (v0 v1 v2) and t1 (v0 v2 v3), both counter-clockwise seen from above. Edge 2 of t0 (v2 to v0) and edge 0 of t1
// (v0 to v2) are the diagonal, linked to each other; every other edge is open.


namespace navint_tests {

using ::skqe::edit::navfin::Nav;
using ::skqe::edit::navfin::Tri;
using ::skqe::edit::navfin::V3;
namespace ni = ::skqe::edit::navint;

Nav Square() {
    Nav n;
    n.verts = {{0, 0, 0}, {100, 0, 0}, {100, 100, 0}, {0, 100, 0}};
    Tri a, b;
    a.v[0] = 0, a.v[1] = 1, a.v[2] = 2;
    a.slot[2] = 1;
    b.v[0] = 0, b.v[1] = 2, b.v[2] = 3;
    b.slot[0] = 0;
    n.tris = {a, b};
    return n;
}

Tri T(uint16_t a, uint16_t b, uint16_t c) {
    Tri t;
    t.v[0] = a, t.v[1] = b, t.v[2] = c;
    return t;
}

size_t Count(const Nav& n, const char* rule, bool withMirrors = false) {
    std::vector<ni::Issue> out;
    ni::CheckMesh(n, &out);
    size_t c = 0;
    for (const auto& i : out) c += std::string(i.rule) == rule && (withMirrors || !i.mirror);
    return c;
}

size_t CountBetween(const Nav& a, const Nav& b, const char* rule) {
    std::vector<ni::Issue> out;
    ni::CheckBetween(a, b, &out);
    size_t c = 0;
    for (const auto& i : out) c += std::string(i.rule) == rule;
    return c;
}

void TestNavIntClean() {
    const Nav n = Square();
    std::vector<ni::Issue> out;
    ni::CheckMesh(n, &out);
    CHECK(out.empty());
}

void TestNavIntDownfacing() {
    Nav n;
    n.verts = {{0, 0, 0}, {100, 0, 0}, {0, 100, 0}};
    n.tris = {T(0, 2, 1)};  // clockwise seen from above
    CHECK(Count(n, ni::kDownfacing) == 1);
    n.tris = {T(0, 1, 2)};
    CHECK(Count(n, ni::kDownfacing) == 0);
    // No area: never downfacing. A vertical triangle (normal horizontal) is not downfacing either.
    n.verts = {{0, 0, 0}, {50, 0, 0}, {100, 0, 0}};
    n.tris = {T(0, 2, 1)};
    CHECK(Count(n, ni::kDownfacing) == 0);
    n.verts = {{0, 0, 0}, {100, 0, 0}, {100, 0, 50}};
    n.tris = {T(0, 1, 2)};
    CHECK(Count(n, ni::kDownfacing) == 0);
    // Only the clockwise one of the clean square's triangles is named.
    n = Square();
    n.tris[1].v[1] = 3, n.tris[1].v[2] = 2;  // t1 (v0 v3 v2): clockwise
    CHECK(Count(n, ni::kDownfacing) == 1);
    std::vector<ni::Issue> out;
    ni::CheckMesh(n, &out);
    bool named = false;
    for (const auto& i : out) named = named || (std::string(i.rule) == ni::kDownfacing && i.tri == 1);
    CHECK(named);
}

void TestNavIntFlip() {
    // t1 clockwise (v0 v3 v2) with a link bit on edge 0 and a neighbour on edge 1: flipped, v0 and v1 trade places, and the
    // first two slots and link bits trade places.
    Nav n = Square();
    n.tris[1].v[1] = 3, n.tris[1].v[2] = 2;
    n.tris[1].slot[0] = 0, n.tris[1].slot[1] = 7, n.tris[1].word = 1;
    const std::vector<uint32_t> f = ni::FlipDownfacing(&n);
    CHECK(f.size() == 1 && f[0] == 1);
    CHECK(n.tris[1].v[0] == 3 && n.tris[1].v[1] == 0 && n.tris[1].v[2] == 2);
    CHECK(n.tris[1].slot[0] == 7 && n.tris[1].slot[1] == 0 && n.tris[1].word == 2);
    CHECK(Count(n, ni::kDownfacing) == 0);
    // Nothing to flip in the clean square.
    Nav c = Square();
    CHECK(ni::FlipDownfacing(&c).empty());
}

void TestNavIntWinding() {
    // t1 wound the other way: the diagonal is run in the same direction by both triangles.
    Nav n = Square();
    n.tris[1].v[1] = 3, n.tris[1].v[2] = 2;
    CHECK(Count(n, ni::kOppositeNormals) == 1);        // one pair
    CHECK(Count(n, ni::kOppositeNormals, true) == 2);  // a log prints it from both triangles
    CHECK(Count(Square(), ni::kOppositeNormals, true) == 0);
}

void TestNavIntShouldBeLinked() {
    Nav n = Square();
    n.tris[0].slot[2] = 0xFFFF;
    n.tris[1].slot[0] = 0xFFFF;
    CHECK(Count(n, ni::kShouldBeLinked) == 1 && Count(n, ni::kShouldBeLinked, true) == 2);
    // One side only: the test fails from both triangles (and the one-way link is reported on its own).
    n = Square();
    n.tris[0].slot[2] = 0xFFFF;
    CHECK(Count(n, ni::kShouldBeLinked) == 1);
    CHECK(Count(n, ni::kLinkNoBack) == 1);
    // A portal on the edge: not linked.
    n = Square();
    n.tris[0].word = 4, n.tris[0].slot[2] = 0;
    n.links = {{0, 7, 3}};
    CHECK(Count(n, ni::kShouldBeLinked) >= 1);
    // Linked properly: nothing.
    CHECK(Count(Square(), ni::kShouldBeLinked, true) == 0);
}

void TestNavIntLinkConsistency() {
    // The back link exists but the edge does not run between the same vertices (a second vertex at the same place).
    Nav n = Square();
    n.verts.push_back({0, 0, 0});
    n.tris[1].v[0] = 4;
    CHECK(Count(n, ni::kLinkVerticesDiffer) == 2);  // from each triangle
    CHECK(Count(n, ni::kLinkNoBack) == 0);
    CHECK(Count(n, ni::kShouldBeLinked, true) == 0);  // they share one vertex index only
    CHECK(Count(Square(), ni::kLinkVerticesDiffer) == 0);
    // A link to a triangle that does not link back.
    n = Square();
    n.tris[0].slot[2] = 0xFFFF;
    CHECK(Count(n, ni::kLinkNoBack) == 1);
    // A link that points past the triangles is the index rules', not this one's.
    n = Square();
    n.tris[0].slot[0] = 9;
    CHECK(Count(n, ni::kLinkNoBack) == 0);
}

void TestNavIntSameTarget() {
    Nav n = Square();
    n.tris[0].slot[0] = 1;  // edges 0 and 2 both name t1
    CHECK(Count(n, ni::kSameTarget) == 1);
    CHECK(Count(Square(), ni::kSameTarget) == 0);
    // Two open edges, or two portals, are not a target.
    n = Square();
    n.tris[0].word = 3, n.tris[0].slot[0] = 0, n.tris[0].slot[1] = 0;
    n.links = {{0, 7, 3}};
    CHECK(Count(n, ni::kSameTarget) == 0);
}

void TestNavIntLinkTables() {
    Nav n = Square();
    n.tris[0].word = 1, n.tris[0].slot[0] = 5;
    CHECK(Count(n, ni::kBadEdgeLinkIndex) == 1);
    n.links = {{0, 7, 3}, {0, 7, 3}, {0, 7, 3}, {0, 7, 3}, {0, 7, 3}, {0, 7, 3}};
    CHECK(Count(n, ni::kBadEdgeLinkIndex) == 0);
    n = Square();
    n.doors = {{9, 3834344435u, 1}};
    CHECK(Count(n, ni::kDoorLinkTriangle) == 1);
    n.doors = {{1, 3834344435u, 1}};
    CHECK(Count(n, ni::kDoorLinkTriangle) == 0);
    // A door link's triangle should carry flag 0x400.
    CHECK(Count(n, ni::kDoorTriFlag) == 1);
    n.tris[1].word = 0x400;
    CHECK(Count(n, ni::kDoorTriFlag) == 0);
}

void TestNavIntDuplicateVertices() {
    Nav n = Square();
    n.verts.push_back({0.005f, 0, 0});
    CHECK(Count(n, ni::kDuplicateVertex) == 1);
    n = Square();
    n.verts.push_back({0.02f, 0, 0});
    CHECK(Count(n, ni::kDuplicateVertex) == 0);
    n = Square();
    n.verts.push_back({0, 0, 0.5f});
    CHECK(Count(n, ni::kDuplicateVertex) == 0);
    // Three at one place: the second and the third each name the first.
    n = Square();
    n.verts.push_back({0, 0, 0});
    n.verts.push_back({0, 0, 0});
    CHECK(Count(n, ni::kDuplicateVertex) == 2);
}

void TestNavIntCoincidentEdges() {
    // The diagonal made of two vertex pairs that are the same points, no link: two open edges on top of one another.
    Nav n = Square();
    n.verts.push_back({0, 0, 0});
    n.tris[1].v[0] = 4;
    n.tris[0].slot[2] = 0xFFFF, n.tris[1].slot[0] = 0xFFFF;
    CHECK(Count(n, ni::kCoincidentTight) == 1 && Count(n, ni::kCoincidentLoose) == 0);
    n.verts[4] = {0.5f, 0, 0};  // half a unit off: the loose band
    CHECK(Count(n, ni::kCoincidentTight) == 0 && Count(n, ni::kCoincidentLoose) == 1);
    n.verts[4] = {5, 0, 0};  // five units off: neither (and not collinear)
    CHECK(Count(n, ni::kCoincidentTight) == 0 && Count(n, ni::kCoincidentLoose) == 0 && Count(n, ni::kCollinearOverlap) == 0);
    // The same vertex indices are the should-be-linked rule's, not a coincidence by position.
    n = Square();
    n.tris[0].slot[2] = 0xFFFF, n.tris[1].slot[0] = 0xFFFF;
    CHECK(Count(n, ni::kCoincidentTight) == 0 && Count(n, ni::kShouldBeLinked) == 1);
    // Linked edges are not open.
    CHECK(Count(Square(), ni::kCoincidentTight) == 0);
}

void TestNavIntCollisame() {
    Nav n;
    n.verts = {{0, 0, 0}, {100, 0, 0}, {50, 50, 0}, {160, 0, 0}, {60, 0, 0}, {110, -50, 0}};
    n.tris = {T(0, 1, 2), T(3, 4, 5)};  // edge 0 of t0 runs 0..100, edge 0 of t1 runs 160..60 on the same line
    CHECK(Count(n, ni::kCollinearOverlap) == 1);
    n.verts[3] = {250, 0, 0}, n.verts[4] = {150, 0, 0}, n.verts[5] = {200, -50, 0};  // no overlap
    CHECK(Count(n, ni::kCollinearOverlap) == 0);
    n.verts = {{0, 0, 0}, {100, 0, 0}, {50, 50, 0}, {160, 0, 5}, {60, 0, 5}, {110, -50, 5}};  // parallel five units above
    CHECK(Count(n, ni::kCollinearOverlap) == 0);
    // An edge that lies inside a longer one (a T-junction's short side) overlaps along its whole length.
    n.verts = {{0, 0, 0}, {100, 0, 0}, {50, 50, 0}, {70, 0, 0}, {30, 0, 0}, {50, -50, 0}};
    CHECK(Count(n, ni::kCollinearOverlap) == 1);
}

void TestNavIntFolded() {
    Nav n;
    n.verts = {{0, 0, 0}, {100, 0, 0}, {100, 100, 0}, {50, 50, 0}};
    n.tris = {T(0, 1, 2), T(0, 1, 3)};  // both above the edge v0 v1
    CHECK(Count(n, ni::kFolded) == 1);
    n.verts[3] = {50, -50, 0};  // below: a proper neighbour
    CHECK(Count(n, ni::kFolded) == 0);
    n.verts[3] = {50, 0, 0};  // on the line: no side, nothing to say here
    CHECK(Count(n, ni::kFolded) == 0);
    CHECK(Count(Square(), ni::kFolded) == 0);
}

void TestNavIntPlanFlat() {
    Nav n;
    n.verts = {{0, 0, 0}, {100, 0, 0}, {100, 0, 50}};
    n.tris = {T(0, 1, 2)};
    CHECK(Count(n, ni::kPlanFlat) == 1);
    n.verts[2] = {100, 10, 50};
    CHECK(Count(n, ni::kPlanFlat) == 0);
    // A repeated index is C-NAVM-013's.
    n.tris = {T(0, 1, 1)};
    CHECK(Count(n, ni::kPlanFlat) == 0);
}

void TestNavIntBetween() {
    Nav a, b;
    a.verts = {{0, 0, 0}, {100, 0, 0}, {50, 50, 0}};
    a.tris = {T(0, 1, 2)};
    b.verts = {{100, 0, 0}, {0, 0, 0}, {50, -50, 0}};  // edge 0 of b runs 100,0 to 0,0: the same segment, reversed
    b.tris = {T(0, 1, 2)};
    CHECK(CountBetween(a, b, ni::kCoincidentTight) == 1);
    b.verts[0] = {100, 0.4f, 0}, b.verts[1] = {0, 0.4f, 0};
    CHECK(CountBetween(a, b, ni::kCoincidentTight) == 0 && CountBetween(a, b, ni::kCoincidentLoose) == 1);
    b.verts = {{100, 20, 0}, {0, 20, 0}, {50, -50, 0}};
    CHECK(CountBetween(a, b, ni::kCoincidentLoose) == 0 && CountBetween(a, b, ni::kCollinearOverlap) == 0);
    b.verts = {{150, 0, 0}, {50, 0, 0}, {100, -50, 0}};  // half on top
    CHECK(CountBetween(a, b, ni::kCollinearOverlap) == 1);
}

void TestNavIntGeometry() {
    const V3 a{0, 0, 0}, b{100, 0, 100}, c{0, 100, 0};
    CHECK(ni::PointInTriangleXY(10, 10, a, b, c) && ni::PointInTriangleXY(0, 0, a, b, c) && ni::PointInTriangleXY(50, 50, a, b, c));
    CHECK(!ni::PointInTriangleXY(60, 60, a, b, c) && !ni::PointInTriangleXY(-1, 10, a, b, c));
    CHECK(!ni::PointInTriangleXY(0, 0, V3{0, 0, 0}, V3{10, 0, 0}, V3{20, 0, 0}));  // no area
    double z = -1;
    CHECK(ni::PlaneZ(a, b, c, 50, 25, &z) && std::fabs(z - 50) < 1e-9);
    CHECK(!ni::PlaneZ(V3{0, 0, 0}, V3{10, 0, 0}, V3{10, 0, 10}, 1, 1, &z));
    // A centroid share: a triangle inside a larger one, away from it, and under a triangle flagged 0x20.
    Nav big, small;
    big.verts = {{-100, -100, 0}, {300, -100, 0}, {-100, 300, 0}};
    big.tris = {T(0, 1, 2)};
    small.verts = {{0, 0, 0}, {50, 0, 0}, {0, 50, 0}};
    small.tris = {T(0, 1, 2)};
    CHECK(ni::CentroidShare(small, big) == 1.0 && ni::CentroidShare(big, small) == 0.0);
    big.tris[0].word = 0x20;
    CHECK(ni::CentroidShare(small, big) == 0.0);
    const Nav sq = Square();
    ni::TriGrid g(sq);
    CHECK(g.Find(80, 20) == 0 && g.Find(20, 80) == 1 && g.Find(150, 50) == -1);
}

void TestNavIntOverlap() {
    const Nav a = Square();
    const std::vector<uint32_t> all = {0, 1};
    auto same = [](double v, double w) { return std::fabs(v - w) < 1e-6 * std::max(1.0, std::fabs(w)); };
    // The same square ten units higher: all of it overlaps, within 16 and 64 but not within 8.
    Nav b = Square();
    for (auto& v : b.verts) v.z = 10;
    ni::TriGrid gb(b);
    ni::Exact e = ni::ExactOverlap(a, all, b, gb);
    CHECK(same(e.planArea, 10000) && same(e.xyArea, 10000));
    CHECK(same(e.within[0], 0) && same(e.within[1], 0) && same(e.within[2], 0) && same(e.within[3], 10000) && same(e.within[4], 10000));
    CHECK(same(e.meanGap, 10) && same(e.maxGap, 10));
    ni::Screen sc = ni::ScreenVertices(a, all, b, gb);
    CHECK(sc.vertices == 4 && sc.inXY == 4 && sc.within[2] == 0 && sc.within[3] == 4 && sc.within[4] == 4);
    // A tilted plane: the gap grows from 0 to 20 along x, so within 8 units is the first 40 percent, within 1 the first 5.
    for (auto& v : b.verts) v.z = v.x * 0.2f;
    ni::TriGrid gt(b);
    e = ni::ExactOverlap(a, all, b, gt);
    CHECK(std::fabs(e.within[0] - 500) < 0.5 && std::fabs(e.within[1] - 1000) < 0.5 && std::fabs(e.within[2] - 4000) < 0.5 && std::fabs(e.within[3] - 8000) < 0.5 && same(e.within[4], 10000));
    CHECK(std::fabs(e.meanGap - 10) < 0.01 && std::fabs(e.maxGap - 20) < 1e-6);
    // Shifted by half: half of the area overlaps; apart: none.
    b = Square();
    for (auto& v : b.verts) v.x += 50;
    ni::TriGrid gs(b);
    e = ni::ExactOverlap(a, all, b, gs);
    CHECK(same(e.xyArea, 5000) && same(e.within[0], 5000));
    for (auto& v : b.verts) v.x += 500;
    ni::TriGrid gf(b);
    e = ni::ExactOverlap(a, all, b, gf);
    CHECK(e.xyArea == 0 && ni::ScreenVertices(a, all, b, gf).inXY == 0);
    // The same points are the same vertex set, in any order of triangles; one point off is not.
    Nav c = Square();
    CHECK(ni::SameVertexSet(a, all, c, {1, 0}));
    c.verts[2].x += 0.5f;
    CHECK(!ni::SameVertexSet(a, all, c, all));
    double x0, y0, x1, y1;
    CHECK(ni::BoxXY(a, all, &x0, &y0, &x1, &y1) && x0 == 0 && y0 == 0 && x1 == 100 && y1 == 100);
}

// The exact indices a finding carries (the Creation Kit comparison keys on them), mirror or not.
bool Has(const Nav& n, const char* rule, bool mirror, int64_t tri, int64_t edge, int64_t tri2, int64_t edge2) {
    std::vector<ni::Issue> out;
    ni::CheckMesh(n, &out);
    for (const auto& i : out)
        if (std::string(i.rule) == rule && i.mirror == mirror && i.tri == tri && i.edge == edge && i.tri2 == tri2 && i.edge2 == edge2) return true;
    return false;
}

void TestNavIntTuples() {
    // Same-direction diagonal: t0 runs v2 -> v0 (edge 2), t1 = (v0 v3 v2) runs it the same way as its edge 2.
    Nav n = Square();
    n.tris[1].v[1] = 3, n.tris[1].v[2] = 2;
    CHECK(Has(n, ni::kOppositeNormals, false, 0, 2, 1, -1) && Has(n, ni::kOppositeNormals, true, 1, 2, 0, -1));
    // Unlinked diagonal: t0 edge 2 and t1 edge 0, from both sides.
    n = Square();
    n.tris[0].slot[2] = 0xFFFF, n.tris[1].slot[0] = 0xFFFF;
    CHECK(Has(n, ni::kShouldBeLinked, false, 0, 2, 1, 0) && Has(n, ni::kShouldBeLinked, true, 1, 0, 0, 2));
    // One-way link: t1 edge 0 names t0, t0 does not name t1.
    n = Square();
    n.tris[0].slot[2] = 0xFFFF;
    CHECK(Has(n, ni::kLinkNoBack, false, 1, 0, 0, -1));
    // Linked across different vertex indices: t0 edge 2 with t1 edge 0, and the other way.
    n = Square();
    n.verts.push_back({0, 0, 0});
    n.tris[1].v[0] = 4;
    CHECK(Has(n, ni::kLinkVerticesDiffer, false, 0, 2, 1, 0) && Has(n, ni::kLinkVerticesDiffer, false, 1, 0, 0, 2));
    // Clockwise t1 only: triangle 1, no edge.
    n = Square();
    n.tris[1].v[1] = 3, n.tris[1].v[2] = 2;
    CHECK(Has(n, ni::kDownfacing, false, 1, -1, -1, -1));
    // A portal edge that is not linked: the first triangle of the pair, the edge and the other's edge.
    n = Square();
    n.tris[0].word = 4, n.tris[0].slot[2] = 0;
    n.links = {{0, 7, 3}};
    CHECK(Has(n, ni::kShouldBeLinked, false, 0, 2, 1, 0));
}

void TestNavIntHugeCoordinates() {
    // A vertex at x = -1e30 (and one at 1e30): reported, left out, and nothing loops or overflows.
    Nav n = Square();
    n.verts[0].x = -1e30f;
    n.verts.push_back({1e30f, 5e29f, 0});
    n.tris.push_back(T(4, 1, 2));
    CHECK(Count(n, ni::kHugeVertex) == 2);
    ni::TriGrid g(n);
    CHECK(g.Find(50, 50) >= 0 || g.Find(50, 50) == -1);  // returns
    std::vector<uint32_t> found;
    g.NearBox(-1e30, -1e30, 1e30, 1e30, &found);
    CHECK(found.empty());
    const Nav sq = Square();
    ni::TriGrid gs(sq);
    const std::vector<uint32_t> all = {0, 1, 2};
    const ni::Exact e = ni::ExactOverlap(n, all, sq, gs);
    CHECK(e.planArea >= 0);
    CHECK(ni::CentroidShare(n, sq) >= 0);
    std::vector<ni::Issue> out;
    ni::CheckBetween(n, sq, &out);
    CHECK(Count(Square(), ni::kHugeVertex) == 0);
}

void TestNavIntCapIsListOnly() {
    // 2,500 vertices at one place: 2,499 duplicates. The list holds 2,000, the closing row the other 499: nothing is lost from the count.
    Nav n = Square();
    for (int i = 0; i < 2499; ++i) n.verts.push_back({0, 0, 0});
    std::vector<ni::Issue> out;
    ni::CheckMesh(n, &out);
    size_t listed = 0, omitted = 0;
    for (const auto& i : out)
        if (std::string(i.rule) == ni::kDuplicateVertex) {
            if (i.omitted) omitted += i.omitted;
            else ++listed;
        }
    CHECK(listed == 2000 && omitted == 499);
}

void TestNavIntRepeatedIndexNotFolded() {
    // A triangle with a repeated index is C-NAVM-013's: no fold, no pairing with itself, and vertex 0 never stands in for its third corner.
    Nav n;
    n.verts = {{500, 500, 0}, {0, 0, 0}, {100, 0, 0}, {50, 50, 0}};
    n.tris = {T(1, 2, 3), T(1, 2, 2), T(2, 2, 1)};
    CHECK(Count(n, ni::kFolded) == 0);
    n.tris = {T(1, 2, 3), T(1, 2, 0)};  // a real fold: both above the edge 1-2 (vertex 0 is far above)
    CHECK(Count(n, ni::kFolded) == 1);
}

void TestNavIntPlanOverlap() {
    // Two strips crossing like a plus sign: no vertex of either lies over the other, yet they overlap in a square.
    Nav a, b;
    a.verts = {{0, 40, 0}, {100, 40, 0}, {100, 60, 0}, {0, 60, 0}};
    a.tris = {T(0, 1, 2), T(0, 2, 3)};
    b.verts = {{40, 0, 0}, {60, 0, 0}, {60, 100, 0}, {40, 100, 0}};
    b.tris = {T(0, 1, 2), T(0, 2, 3)};
    const std::vector<uint32_t> all = {0, 1};
    ni::TriGrid ga(a), gb(b);
    CHECK(ni::ScreenVertices(a, all, b, gb).inXY == 0 && ni::ScreenVertices(b, all, a, ga).inXY == 0);
    CHECK(ni::PlanOverlap(a, all, b, gb));
    const ni::Exact e = ni::ExactOverlap(a, all, b, gb);
    CHECK(std::fabs(e.xyArea - 400) < 1e-6);
    // Neighbours that share an edge only touch.
    Nav c;
    c.verts = {{100, 40, 0}, {200, 40, 0}, {200, 60, 0}, {100, 60, 0}};
    c.tris = {T(0, 1, 2), T(0, 2, 3)};
    ni::TriGrid gc(c);
    CHECK(!ni::PlanOverlap(a, all, c, gc));
    // A tolerance, not a rounding grid: points 0.004 apart across a rounding boundary are the same.
    Nav d = Square(), e2 = Square();
    d.verts[0].x = 0.0049f;
    e2.verts[0].x = 0.0051f;
    CHECK(ni::SameVertexSet(d, {0, 1}, e2, {0, 1}));
}

void TestNavIntHugeUnused() {
    // A beyond-the-bound vertex that a triangle uses is C-NAVM-048 (warning); one no triangle uses is C-NAVM-049 (info).
    Nav n = Square();
    n.verts.push_back({1e9f, 0, 0});  // vertex 4, unused
    CHECK(Count(n, ni::kHugeVertex) == 0 && Count(n, ni::kHugeUnusedVertex) == 1);
    n.tris.push_back(T(4, 1, 2));
    CHECK(Count(n, ni::kHugeVertex) == 1 && Count(n, ni::kHugeUnusedVertex) == 0);
}

void TestNavIntMirrorsPastTheCap() {
    // 2,100 unlinked diagonals: 2,100 findings and 2,100 mirrors; each list holds 2,000 and a closing row carries the other 100.
    Nav n;
    for (int i = 0; i < 2100; ++i) {
        const float x = static_cast<float>(i * 300);
        const uint16_t b = static_cast<uint16_t>(n.verts.size());
        n.verts.push_back({x, 0, 0}), n.verts.push_back({x + 100, 0, 0}), n.verts.push_back({x + 100, 100, 0}), n.verts.push_back({x, 100, 0});
        n.tris.push_back(T(b, b + 1, b + 2)), n.tris.push_back(T(b, b + 2, b + 3));
    }
    std::vector<ni::Issue> out;
    ni::CheckMesh(n, &out);
    size_t listed = 0, omitted = 0, mirrorListed = 0, mirrorOmitted = 0;
    for (const auto& i : out) {
        if (std::string(i.rule) != ni::kShouldBeLinked) continue;
        if (i.mirror) {
            if (i.omitted) mirrorOmitted += i.omitted;
            else ++mirrorListed;
        } else {
            if (i.omitted) omitted += i.omitted;
            else ++listed;
        }
    }
    CHECK(listed == 2000 && omitted == 100 && mirrorListed == 2000 && mirrorOmitted == 100);
}

void RunNavIntegrityTests() {
    TestNavIntClean();
    TestNavIntDownfacing();
    TestNavIntFlip();
    TestNavIntWinding();
    TestNavIntShouldBeLinked();
    TestNavIntLinkConsistency();
    TestNavIntSameTarget();
    TestNavIntLinkTables();
    TestNavIntDuplicateVertices();
    TestNavIntCoincidentEdges();
    TestNavIntCollisame();
    TestNavIntFolded();
    TestNavIntPlanFlat();
    TestNavIntBetween();
    TestNavIntGeometry();
    TestNavIntOverlap();
    TestNavIntTuples();
    TestNavIntHugeCoordinates();
    TestNavIntCapIsListOnly();
    TestNavIntRepeatedIndexNotFolded();
    TestNavIntPlanOverlap();
    TestNavIntHugeUnused();
    TestNavIntMirrorsPastTheCap();
}

}  // namespace navint_tests
