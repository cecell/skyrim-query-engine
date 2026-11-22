#include "edit/nav_integrity.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <map>
#include <set>
#include <unordered_map>

namespace skqe::edit::navint {

namespace {

constexpr size_t kMaxPerRule = 2000;  // findings listed per rule and call; the rest are counted in one closing issue (omitted)

const char* const kAllRules[] = {kDownfacing, kOppositeNormals, kLinkNoBack, kLinkVerticesDiffer, kShouldBeLinked, kBadEdgeLinkIndex, kSameTarget, kDoorLinkTriangle,
                                 kDoorTriFlag, kCoincidentTight, kCoincidentLoose, kCollinearOverlap, kDuplicateVertex, kFolded, kPlanFlat, kHugeVertex, kHugeUnusedVertex};

// Lists issues up to a cap per rule and counts every one: the closing issue holds the number not listed. A mirror (the same
// finding seen from the other triangle) is listed while its own count is under the cap and never counts toward the rule's total.
struct Sink {
    std::vector<Issue>* out;
    std::map<std::string, size_t> count, mirrors;
    void Add(Issue i) {
        if (i.mirror) {
            if (++mirrors[i.rule] <= kMaxPerRule) out->push_back(std::move(i));
            return;
        }
        const size_t c = ++count[i.rule];
        if (c <= kMaxPerRule) out->push_back(std::move(i));
    }
    void Finish() {
        for (int m = 0; m < 2; ++m)
            for (const auto& [rule, c] : m ? mirrors : count) {
                if (c <= kMaxPerRule) continue;
                Issue i;
                for (const char* r : kAllRules)
                    if (rule == r) i.rule = r;
                i.omitted = c - kMaxPerRule;
                i.mirror = m != 0;  // a closing row for the mirrors too: kept with them, dropped with them
                i.what = std::to_string(c - kMaxPerRule) + " more like these were not listed";
                out->push_back(std::move(i));
            }
    }
};

double Dist(const V3& a, const V3& b) {
    const double dx = static_cast<double>(a.x) - b.x, dy = static_cast<double>(a.y) - b.y, dz = static_cast<double>(a.z) - b.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// A usable coordinate: finite and inside the sane bound.
bool Finite(const V3& v) { return SaneV(v); }

// One open edge, with the vertices it runs between.
struct OpenEdge {
    uint32_t tri;
    int edge;
    uint16_t i0, i1;
    V3 p, q;
    double minX, maxX;
};

std::vector<OpenEdge> OpenEdges(const Nav& n) {
    std::vector<OpenEdge> out;
    for (size_t t = 0; t < n.tris.size(); ++t) {
        if (!UsableTri(n, t)) continue;
        const Tri& tr = n.tris[t];
        for (int e = 0; e < 3; ++e) {
            if (!tr.Open(e)) continue;
            OpenEdge oe;
            oe.tri = static_cast<uint32_t>(t);
            oe.edge = e;
            oe.i0 = tr.v[e];
            oe.i1 = tr.v[(e + 1) % 3];
            oe.p = n.verts[oe.i0];
            oe.q = n.verts[oe.i1];
            if (!Finite(oe.p) || !Finite(oe.q)) continue;
            oe.minX = std::min(oe.p.x, oe.q.x);
            oe.maxX = std::max(oe.p.x, oe.q.x);
            out.push_back(oe);
        }
    }
    return out;
}

std::string Num(double d) {
    char b[48];
    std::snprintf(b, sizeof(b), "%g", d);
    return b;
}

std::string Pt(const V3& v) { return "(" + Num(v.x) + ", " + Num(v.y) + ", " + Num(v.z) + ")"; }

// Two open edges: coincident by position, or collinear and partly on top of one another. Appends to the sink.
void PairEdges(const OpenEdge& a, const OpenEdge& b, bool same, Sink* sink) {
    const double d1 = std::max(Dist(a.p, b.p), Dist(a.q, b.q));
    const double d2 = std::max(Dist(a.p, b.q), Dist(a.q, b.p));
    const double d = std::min(d1, d2);
    if (same) {
        // The same two vertices (either order) are the should-be-linked rule's.
        if ((a.i0 == b.i0 && a.i1 == b.i1) || (a.i0 == b.i1 && a.i1 == b.i0)) return;
    }
    if (d <= kLooseTol) {
        Issue i;
        i.rule = d <= kTightTol ? kCoincidentTight : kCoincidentLoose;
        i.tri = a.tri, i.edge = a.edge, i.tri2 = b.tri, i.edge2 = b.edge;
        i.what = "open edge " + Pt(a.p) + " - " + Pt(a.q) + " and open edge " + Pt(b.p) + " - " + Pt(b.q) + " have their ends within " + Num(d) + " units, but are not linked";
        sink->Add(std::move(i));
        return;
    }
    // Collinear and overlapping: the longer edge is the reference line.
    const OpenEdge& r = Dist(a.p, a.q) >= Dist(b.p, b.q) ? a : b;
    const OpenEdge& o = &r == &a ? b : a;
    const double ux = static_cast<double>(r.q.x) - r.p.x, uy = static_cast<double>(r.q.y) - r.p.y, uz = static_cast<double>(r.q.z) - r.p.z;
    const double len = std::sqrt(ux * ux + uy * uy + uz * uz);
    if (len < kLooseTol) return;
    const double dx = ux / len, dy = uy / len, dz = uz / len;
    double t[2], perp[2];
    const V3* pts[2] = {&o.p, &o.q};
    for (int k = 0; k < 2; ++k) {
        const double wx = static_cast<double>(pts[k]->x) - r.p.x, wy = static_cast<double>(pts[k]->y) - r.p.y, wz = static_cast<double>(pts[k]->z) - r.p.z;
        t[k] = wx * dx + wy * dy + wz * dz;
        const double px = wx - t[k] * dx, py = wy - t[k] * dy, pz = wz - t[k] * dz;
        perp[k] = std::sqrt(px * px + py * py + pz * pz);
    }
    if (perp[0] > kLooseTol || perp[1] > kLooseTol) return;
    const double lo = std::max(std::min(t[0], t[1]), 0.0), hi = std::min(std::max(t[0], t[1]), len);
    if (hi - lo <= kLooseTol) return;
    Issue i;
    i.rule = kCollinearOverlap;
    i.tri = a.tri, i.edge = a.edge, i.tri2 = b.tri, i.edge2 = b.edge;
    i.what = "open edge " + Pt(a.p) + " - " + Pt(a.q) + " and open edge " + Pt(b.p) + " - " + Pt(b.q) + " lie on one line and overlap along " + Num(hi - lo) + " units";
    sink->Add(std::move(i));
}

// Pairs of open edges whose boxes (grown by the loose tolerance) meet, by a sweep along x.
void SweepPairs(const std::vector<OpenEdge>& A, const std::vector<OpenEdge>* B, Sink* sink) {
    std::vector<size_t> ia(A.size());
    for (size_t i = 0; i < ia.size(); ++i) ia[i] = i;
    std::sort(ia.begin(), ia.end(), [&](size_t x, size_t y) { return A[x].minX < A[y].minX; });
    auto boxHit = [](const OpenEdge& a, const OpenEdge& b) {
        const double t = kLooseTol;
        return !(std::max(a.p.y, a.q.y) + t < std::min(b.p.y, b.q.y) || std::max(b.p.y, b.q.y) + t < std::min(a.p.y, a.q.y) ||
                 std::max(a.p.z, a.q.z) + t < std::min(b.p.z, b.q.z) || std::max(b.p.z, b.q.z) + t < std::min(a.p.z, a.q.z));
    };
    if (!B) {
        for (size_t x = 0; x < ia.size(); ++x) {
            const OpenEdge& a = A[ia[x]];
            for (size_t y = x + 1; y < ia.size(); ++y) {
                const OpenEdge& b = A[ia[y]];
                if (b.minX > a.maxX + kLooseTol) break;
                if (!boxHit(a, b)) continue;
                const OpenEdge& lo = (a.tri < b.tri || (a.tri == b.tri && a.edge < b.edge)) ? a : b;
                const OpenEdge& hi = &lo == &a ? b : a;
                if (lo.tri == hi.tri && lo.edge == hi.edge) continue;
                PairEdges(lo, hi, true, sink);
            }
        }
        return;
    }
    std::vector<size_t> ib(B->size());
    for (size_t i = 0; i < ib.size(); ++i) ib[i] = i;
    std::sort(ib.begin(), ib.end(), [&](size_t x, size_t y) { return (*B)[x].minX < (*B)[y].minX; });
    std::vector<double> prefixMax(ib.size());
    for (size_t i = 0; i < ib.size(); ++i) prefixMax[i] = std::max(i ? prefixMax[i - 1] : -1e300, (*B)[ib[i]].maxX);
    for (size_t x = 0; x < ia.size(); ++x) {
        const OpenEdge& a = A[ia[x]];
        // The first b that can still reach a (prefixMax never decreases).
        size_t y = static_cast<size_t>(std::lower_bound(prefixMax.begin(), prefixMax.end(), a.minX - kLooseTol) - prefixMax.begin());
        for (; y < ib.size(); ++y) {
            const OpenEdge& b = (*B)[ib[y]];
            if (b.minX > a.maxX + kLooseTol) break;
            if (b.maxX + kLooseTol < a.minX || !boxHit(a, b)) continue;
            PairEdges(a, b, false, sink);
        }
    }
}

}  // namespace

bool UsableTri(const Nav& n, size_t t) {
    if (t >= n.tris.size()) return false;
    const Tri& tr = n.tris[t];
    for (int k = 0; k < 3; ++k)
        if (tr.v[k] >= n.verts.size()) return false;
    return true;
}

std::vector<std::vector<uint32_t>> TrianglesPerVertex(const Nav& n) {
    std::vector<std::vector<uint32_t>> out(n.verts.size());
    for (size_t t = 0; t < n.tris.size(); ++t)
        for (int k = 0; k < 3; ++k) {
            const uint16_t v = n.tris[t].v[k];
            if (v < out.size() && (out[v].empty() || out[v].back() != t)) out[v].push_back(static_cast<uint32_t>(t));
        }
    return out;
}

bool PointInTriangleXY(double px, double py, const V3& a, const V3& b, const V3& c) {
    const double det = (static_cast<double>(b.x) - a.x) * (static_cast<double>(c.y) - a.y) - (static_cast<double>(c.x) - a.x) * (static_cast<double>(b.y) - a.y);
    if (det == 0 || !std::isfinite(det)) return false;
    const double l1 = ((px - a.x) * (static_cast<double>(c.y) - a.y) - (static_cast<double>(c.x) - a.x) * (py - a.y)) / det;
    const double l2 = ((static_cast<double>(b.x) - a.x) * (py - a.y) - (px - a.x) * (static_cast<double>(b.y) - a.y)) / det;
    return l1 >= 0 && l2 >= 0 && l1 + l2 <= 1;
}

bool PlaneZ(const V3& a, const V3& b, const V3& c, double x, double y, double* z) {
    const double det = (static_cast<double>(b.x) - a.x) * (static_cast<double>(c.y) - a.y) - (static_cast<double>(c.x) - a.x) * (static_cast<double>(b.y) - a.y);
    if (det == 0 || !std::isfinite(det)) return false;
    const double l1 = ((x - a.x) * (static_cast<double>(c.y) - a.y) - (static_cast<double>(c.x) - a.x) * (y - a.y)) / det;
    const double l2 = ((static_cast<double>(b.x) - a.x) * (y - a.y) - (x - a.x) * (static_cast<double>(b.y) - a.y)) / det;
    *z = a.z + l1 * (static_cast<double>(b.z) - a.z) + l2 * (static_cast<double>(c.z) - a.z);
    return true;
}

namespace {
constexpr double kGridCell = 128.0;
int64_t CellOf(double v) {
    v = std::min(std::max(v, -kSaneBound), kSaneBound);  // no value can overflow the conversion
    return static_cast<int64_t>(std::floor(v / kGridCell));
}
double CellSpan(double lo, double hi) { return (std::min(std::max(hi, -kSaneBound), kSaneBound) - std::min(std::max(lo, -kSaneBound), kSaneBound)) / kGridCell + 1; }
}  // namespace

TriGrid::TriGrid(const Nav& n, bool skipFlag20) : n_(n) {
    for (size_t t = 0; t < n.tris.size(); ++t) Add(static_cast<uint32_t>(t), skipFlag20);
}

TriGrid::TriGrid(const Nav& n, const std::vector<uint32_t>& subset, bool skipFlag20) : n_(n) {
    for (uint32_t t : subset) Add(t, skipFlag20);
}

void TriGrid::Add(uint32_t t, bool skipFlag20) {
    const Nav& n = n_;
    if (!UsableTri(n, t) || (skipFlag20 && (n.tris[t].word & 0x20))) return;
    const Tri& tr = n.tris[t];
    double lox = 1e300, hix = -1e300, loy = 1e300, hiy = -1e300;
    bool fin = true;
    for (int k = 0; k < 3; ++k) {
        const V3& v = n.verts[tr.v[k]];
        fin = fin && v.x >= -kSaneBound && v.x <= kSaneBound && v.y >= -kSaneBound && v.y <= kSaneBound;
        lox = std::min<double>(lox, v.x), hix = std::max<double>(hix, v.x), loy = std::min<double>(loy, v.y), hiy = std::max<double>(hiy, v.y);
    }
    if (!fin) return;
    const int64_t x0 = CellOf(lox), x1 = CellOf(hix), y0 = CellOf(loy), y1 = CellOf(hiy);
    if (CellSpan(lox, hix) * CellSpan(loy, hiy) > 1000000.0) return;  // a triangle that covers a million grid cells is not a navmesh triangle
    for (int64_t cx = x0; cx <= x1; ++cx)
        for (int64_t cy = y0; cy <= y1; ++cy) cells_[Key(cx, cy)].push_back(t);
}

void TriGrid::NearBox(double x0, double y0, double x1, double y1, std::vector<uint32_t>* out) const {
    const size_t start = out->size();
    if (!(CellSpan(x0, x1) * CellSpan(y0, y1) <= 1000000.0)) return;  // also false for NaN
    const int64_t cx0 = CellOf(x0), cx1 = CellOf(x1), cy0 = CellOf(y0), cy1 = CellOf(y1);
    for (int64_t cx = cx0; cx <= cx1; ++cx)
        for (int64_t cy = cy0; cy <= cy1; ++cy) {
            auto it = cells_.find(Key(cx, cy));
            if (it != cells_.end()) out->insert(out->end(), it->second.begin(), it->second.end());
        }
    std::sort(out->begin() + static_cast<std::ptrdiff_t>(start), out->end());
    out->erase(std::unique(out->begin() + static_cast<std::ptrdiff_t>(start), out->end()), out->end());
}

void TriGrid::Near(double x, double y, std::vector<uint32_t>* out) const {
    auto it = cells_.find(Key(CellOf(x), CellOf(y)));
    if (it != cells_.end()) out->insert(out->end(), it->second.begin(), it->second.end());
}

int64_t TriGrid::Find(double x, double y) const {
    auto it = cells_.find(Key(CellOf(x), CellOf(y)));
    if (it == cells_.end()) return -1;
    for (uint32_t t : it->second) {
        const Tri& tr = n_.tris[t];
        if (PointInTriangleXY(x, y, n_.verts[tr.v[0]], n_.verts[tr.v[1]], n_.verts[tr.v[2]])) return t;
    }
    return -1;
}

double CentroidShare(const Nav& a, const TriGrid& grid) {
    if (grid.empty()) return 0;
    size_t used = 0, hit = 0;
    for (size_t t = 0; t < a.tris.size(); ++t) {
        if (!UsableTri(a, t)) continue;
        const Tri& tr = a.tris[t];
        const V3 &p = a.verts[tr.v[0]], &q = a.verts[tr.v[1]], &r = a.verts[tr.v[2]];
        const double cx = (static_cast<double>(p.x) + q.x + r.x) / 3.0, cy = (static_cast<double>(p.y) + q.y + r.y) / 3.0;
        if (!std::isfinite(cx) || !std::isfinite(cy)) continue;
        ++used;
        if (grid.Find(cx, cy) >= 0) ++hit;
    }
    return used ? static_cast<double>(hit) / static_cast<double>(used) : 0;
}

double CentroidShare(const Nav& a, const Nav& b) {
    TriGrid grid(b, true);
    return CentroidShare(a, grid);
}

void CheckMesh(const Nav& n, std::vector<Issue>* out) {
    Sink sink{out, {}};
    const size_t nt = n.tris.size();
    auto link = [&](size_t t, int e) { return n.tris[t].Link(e); };
    // The neighbour a slot names: 0xFFFF for a link bit, a portal, or none.
    auto nbr = [&](size_t t, int e) -> uint32_t { return link(t, e) ? 0xFFFFu : n.tris[t].slot[e]; };

    // --- link tables --------------------------------------------------------------------------------------------------
    for (size_t t = 0; t < nt; ++t)
        for (int e = 0; e < 3; ++e)
            if (link(t, e) && n.tris[t].slot[e] >= n.links.size()) {
                Issue i;
                i.rule = kBadEdgeLinkIndex;
                i.tri = static_cast<int64_t>(t), i.edge = e;
                i.what = "triangle " + std::to_string(t) + " edge " + std::to_string(e) + " is an edge link to entry " + std::to_string(n.tris[t].slot[e]) + " but the table has " + std::to_string(n.links.size());
                sink.Add(std::move(i));
            }
    for (size_t d = 0; d < n.doors.size(); ++d)
        if (n.doors[d].tri >= nt) {
            Issue i;
            i.rule = kDoorLinkTriangle;
            i.tri = n.doors[d].tri;
            i.what = "door link " + std::to_string(d) + " names triangle " + std::to_string(n.doors[d].tri) + " but the navmesh has " + std::to_string(nt);
            sink.Add(std::move(i));
        } else if ((n.tris[n.doors[d].tri].word & 0x400) == 0) {
            Issue i;
            i.rule = kDoorTriFlag;
            i.tri = n.doors[d].tri;
            i.what = "door link " + std::to_string(d) + " is on triangle " + std::to_string(n.doors[d].tri) + ", which does not carry the door flag (0x400)";
            sink.Add(std::move(i));
        }

    // --- downfacing normals -------------------------------------------------------------------------------------------
    for (size_t t = 0; t < nt; ++t) {
        if (!UsableTri(n, t)) continue;
        const Tri& tr = n.tris[t];
        const V3 &p0 = n.verts[tr.v[0]], &p1 = n.verts[tr.v[1]], &p2 = n.verts[tr.v[2]];
        const float ax = p1.x - p0.x, ay = p1.y - p0.y, az = p1.z - p0.z;
        const float bx = p2.x - p0.x, by = p2.y - p0.y, bz = p2.z - p0.z;
        const float cx = ay * bz - az * by, cy = az * bx - ax * bz, cz = ax * by - ay * bx;
        const float len = std::sqrt(cx * cx + cy * cy + cz * cz);
        if (len > 1e-6f && cz / len < 0.0f) {
            Issue i;
            i.rule = kDownfacing;
            i.tri = static_cast<int64_t>(t);
            i.what = "triangle " + std::to_string(t) + " winds clockwise seen from above: its normal points down";
            sink.Add(std::move(i));
        }
    }

    // --- winding and links between triangles that share two vertex indices ---------------------------------------------
    const std::vector<std::vector<uint32_t>> perVertex = TrianglesPerVertex(n);
    {
        std::set<std::array<int64_t, 5>> seen;  // kind, A, i, B, s
        for (size_t A = 0; A < nt; ++A) {
            const Tri& ta = n.tris[A];
            for (int i = 0; i < 3; ++i) {
                const uint16_t a = ta.v[i], b = ta.v[(i + 1) % 3];
                if (b >= perVertex.size()) continue;
                for (uint32_t B : perVertex[b]) {
                    if (B == A) continue;
                    const Tri& tb = n.tris[B];
                    for (int s = 0; s < 3; ++s) {
                        if (tb.v[s] != b) continue;
                        for (int t = 0; t < 3; ++t) {
                            if (t == s || tb.v[t] != a) continue;
                            if (t != (s + 1) % 3) {
                                const std::array<int64_t, 5> key{0, static_cast<int64_t>(A), i, static_cast<int64_t>(B), 0};
                                if (!seen.count(key)) {
                                    Issue is;
                                    is.rule = kOppositeNormals;
                                    is.tri = static_cast<int64_t>(A), is.edge = i, is.tri2 = B;
                                    // The same pair seen from B (any edge of B) before: a mirror.
                                    bool mirror = false;
                                    for (int k = 0; k < 3 && !mirror; ++k) mirror = seen.count({0, static_cast<int64_t>(B), k, static_cast<int64_t>(A), 0}) != 0;
                                    is.mirror = mirror;
                                    seen.insert(key);
                                    is.what = "triangles " + std::to_string(A) + " and " + std::to_string(B) + " share vertices " + std::to_string(a) + " and " + std::to_string(b) +
                                              " in the same direction (inconsistent winding)";
                                    sink.Add(std::move(is));
                                }
                            }
                            if (nbr(A, i) != B || nbr(B, s) != A) {
                                const std::array<int64_t, 5> key{1, static_cast<int64_t>(A), i, static_cast<int64_t>(B), s};
                                if (!seen.count(key)) {
                                    Issue is;
                                    is.rule = kShouldBeLinked;
                                    is.tri = static_cast<int64_t>(A), is.edge = i, is.tri2 = B, is.edge2 = s;
                                    is.mirror = seen.count({1, static_cast<int64_t>(B), s, static_cast<int64_t>(A), i}) != 0;
                                    seen.insert(key);
                                    is.what = "triangle " + std::to_string(A) + " edge " + std::to_string(i) + " and triangle " + std::to_string(B) + " edge " + std::to_string(s) +
                                              " share vertices " + std::to_string(a) + " and " + std::to_string(b) + " but their neighbour slots do not point at each other";
                                    sink.Add(std::move(is));
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // --- neighbour symmetry --------------------------------------------------------------------------------------------
    for (size_t A = 0; A < nt; ++A) {
        const Tri& ta = n.tris[A];
        for (int i = 0; i < 3; ++i) {
            if (link(A, i) || ta.slot[i] == 0xFFFF || ta.slot[i] >= nt) continue;
            const size_t B = ta.slot[i];
            const Tri& tb = n.tris[B];
            int j = -1;
            for (int k = 0; k < 3; ++k)
                if (!link(B, k) && tb.slot[k] != 0xFFFF && tb.slot[k] == A) {
                    j = k;
                    break;
                }
            if (j < 0) {
                Issue is;
                is.rule = kLinkNoBack;
                is.tri = static_cast<int64_t>(A), is.edge = i, is.tri2 = static_cast<int64_t>(B);
                is.what = "triangle " + std::to_string(A) + " edge " + std::to_string(i) + " links to triangle " + std::to_string(B) + ", which has no edge linking back";
                sink.Add(std::move(is));
                continue;
            }
            if (!(ta.v[i] == tb.v[(j + 1) % 3] && ta.v[(i + 1) % 3] == tb.v[j])) {
                Issue is;
                is.rule = kLinkVerticesDiffer;
                is.tri = static_cast<int64_t>(A), is.edge = i, is.tri2 = static_cast<int64_t>(B), is.edge2 = j;
                is.what = "triangle " + std::to_string(A) + " edge " + std::to_string(i) + " and triangle " + std::to_string(B) + " edge " + std::to_string(j) +
                          " are linked to each other, but the edge does not run between the same two vertices";
                sink.Add(std::move(is));
            }
        }
    }

    // --- two edges of one triangle that name the same neighbour --------------------------------------------------------
    for (size_t A = 0; A < nt; ++A) {
        for (int i = 0; i < 3; ++i)
            for (int j = i + 1; j < 3; ++j) {
                if (link(A, i) || link(A, j)) continue;
                const uint32_t s = n.tris[A].slot[i];
                if (s == 0xFFFF || s != n.tris[A].slot[j]) continue;
                Issue is;
                is.rule = kSameTarget;
                is.tri = static_cast<int64_t>(A), is.edge = i, is.tri2 = s, is.edge2 = j;
                is.what = "triangle " + std::to_string(A) + " edges " + std::to_string(i) + " and " + std::to_string(j) + " both name triangle " + std::to_string(s) + " as neighbour";
                sink.Add(std::move(is));
            }
    }

    // --- vertices ------------------------------------------------------------------------------------------------------
    std::vector<char> usedVertex(n.verts.size(), 0);
    for (const Tri& t : n.tris)
        for (int k = 0; k < 3; ++k)
            if (t.v[k] < usedVertex.size()) usedVertex[t.v[k]] = 1;
    for (size_t v = 0; v < n.verts.size(); ++v) {
        const V3& p = n.verts[v];
        if (std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) && !SaneV(p)) {
            Issue is;
            is.rule = usedVertex[v] ? kHugeVertex : kHugeUnusedVertex;
            is.edge = static_cast<int64_t>(v);
            is.what = "vertex " + std::to_string(v) + " " + Pt(p) + " lies beyond +-1e7 units" + (usedVertex[v] ? ": it is left out of the position tests" : " (no triangle uses it)");
            sink.Add(std::move(is));
        }
    }
    {
        std::unordered_map<int64_t, std::vector<uint32_t>> grid;
        auto key = [](int64_t x, int64_t y, int64_t z) { return (x * 73856093) ^ (y * 19349663) ^ (z * 83492791); };
        const double cell = kTightTol * 2;
        for (size_t v = 0; v < n.verts.size(); ++v) {
            const V3& p = n.verts[v];
            if (!Finite(p)) continue;
            const int64_t cx = static_cast<int64_t>(std::floor(p.x / cell)), cy = static_cast<int64_t>(std::floor(p.y / cell)), cz = static_cast<int64_t>(std::floor(p.z / cell));
            int64_t first = -1;
            for (int64_t dx = -1; dx <= 1 && first < 0; ++dx)
                for (int64_t dy = -1; dy <= 1 && first < 0; ++dy)
                    for (int64_t dz = -1; dz <= 1 && first < 0; ++dz) {
                        auto it = grid.find(key(cx + dx, cy + dy, cz + dz));
                        if (it == grid.end()) continue;
                        for (uint32_t u : it->second)
                            if (Dist(n.verts[u], p) <= kTightTol && (first < 0 || static_cast<int64_t>(u) < first)) first = u;
                    }
            if (first >= 0) {
                Issue is;
                is.rule = kDuplicateVertex;
                is.tri = -1;
                is.tri2 = -1;
                is.what = "vertex " + std::to_string(v) + " " + Pt(p) + " is at the position of vertex " + std::to_string(first);
                is.edge = static_cast<int64_t>(v);
                is.edge2 = first;
                sink.Add(std::move(is));
            }
            grid[key(cx, cy, cz)].push_back(static_cast<uint32_t>(v));
        }
    }

    // --- open edges that coincide or overlap ---------------------------------------------------------------------------
    {
        const std::vector<OpenEdge> open = OpenEdges(n);
        SweepPairs(open, nullptr, &sink);
    }

    // --- shapes in plan view -------------------------------------------------------------------------------------------
    {
        std::map<std::pair<uint16_t, uint16_t>, std::vector<std::pair<uint32_t, int>>> byEdge;  // sorted vertex pair -> (triangle, edge)
        for (size_t t = 0; t < nt; ++t) {
            if (!UsableTri(n, t)) continue;
            const Tri& tr = n.tris[t];
            if (tr.v[0] == tr.v[1] || tr.v[1] == tr.v[2] || tr.v[0] == tr.v[2]) continue;  // a repeated index is C-NAVM-013's
            if (!Finite(n.verts[tr.v[0]]) || !Finite(n.verts[tr.v[1]]) || !Finite(n.verts[tr.v[2]])) continue;
            for (int e = 0; e < 3; ++e) {
                uint16_t a = tr.v[e], b = tr.v[(e + 1) % 3];
                if (a == b) continue;
                if (a > b) std::swap(a, b);
                byEdge[{a, b}].push_back({static_cast<uint32_t>(t), e});
            }
        }
        auto side = [&](const V3& a, const V3& b, const V3& c) {
            const double s = (static_cast<double>(b.x) - a.x) * (static_cast<double>(c.y) - a.y) - (static_cast<double>(c.x) - a.x) * (static_cast<double>(b.y) - a.y);
            return s > 0 ? 1 : s < 0 ? -1 : 0;
        };
        for (const auto& [vp, list] : byEdge) {
            for (size_t x = 0; x < list.size(); ++x)
                for (size_t y = x + 1; y < list.size(); ++y) {
                    if (list[x].first == list[y].first) continue;  // never a triangle against itself
                    const Tri &ta = n.tris[list[x].first], &tb = n.tris[list[y].first];
                    uint16_t ca = 0, cb = 0;
                    for (int k = 0; k < 3; ++k) {
                        if (ta.v[k] != vp.first && ta.v[k] != vp.second) ca = ta.v[k];
                        if (tb.v[k] != vp.first && tb.v[k] != vp.second) cb = tb.v[k];
                    }
                    const V3 &a = n.verts[vp.first], &b = n.verts[vp.second];
                    const int sa = side(a, b, n.verts[ca]), sb = side(a, b, n.verts[cb]);
                    if (sa != 0 && sa == sb) {
                        Issue is;
                        is.rule = kFolded;
                        is.tri = list[x].first, is.edge = list[x].second, is.tri2 = list[y].first, is.edge2 = list[y].second;
                        is.what = "triangles " + std::to_string(is.tri) + " and " + std::to_string(is.tri2) + " share vertices " + std::to_string(vp.first) + " and " + std::to_string(vp.second) +
                                  " and lie on the same side of the edge seen from above (folded over)";
                        sink.Add(std::move(is));
                    }
                }
        }
        for (size_t t = 0; t < nt; ++t) {
            if (!UsableTri(n, t)) continue;
            const Tri& tr = n.tris[t];
            if (tr.v[0] == tr.v[1] || tr.v[1] == tr.v[2] || tr.v[0] == tr.v[2]) continue;  // a repeated index is C-NAVM-013's
            const V3 &a = n.verts[tr.v[0]], &b = n.verts[tr.v[1]], &c = n.verts[tr.v[2]];
            if (!Finite(a) || !Finite(b) || !Finite(c)) continue;
            const double area2 = std::fabs((static_cast<double>(b.x) - a.x) * (static_cast<double>(c.y) - a.y) - (static_cast<double>(c.x) - a.x) * (static_cast<double>(b.y) - a.y));
            if (area2 < 0.01) {
                Issue is;
                is.rule = kPlanFlat;
                is.tri = static_cast<int64_t>(t);
                is.what = "triangle " + std::to_string(t) + " has no area seen from above (twice the area " + Num(area2) + "): a vertical or collapsed triangle";
                sink.Add(std::move(is));
            }
        }
    }
    sink.Finish();
}

std::vector<uint32_t> FlipDownfacing(Nav* n) {
    std::vector<uint32_t> out;
    for (size_t t = 0; t < n->tris.size(); ++t) {
        if (!UsableTri(*n, t)) continue;
        Tri& tr = n->tris[t];
        const V3 &p0 = n->verts[tr.v[0]], &p1 = n->verts[tr.v[1]], &p2 = n->verts[tr.v[2]];
        const float ax = p1.x - p0.x, ay = p1.y - p0.y, az = p1.z - p0.z;
        const float bx = p2.x - p0.x, by = p2.y - p0.y, bz = p2.z - p0.z;
        const float cx = ay * bz - az * by, cy = az * bx - ax * bz, cz = ax * by - ay * bx;
        const float len = std::sqrt(cx * cx + cy * cy + cz * cz);
        if (!(len > 1e-6f && cz / len < 0.0f)) continue;
        std::swap(tr.v[0], tr.v[1]);
        std::swap(tr.slot[0], tr.slot[1]);
        const uint32_t b0 = tr.word & 1, b1 = (tr.word >> 1) & 1;
        tr.word = (tr.word & ~3u) | (b0 << 1) | b1;
        out.push_back(static_cast<uint32_t>(t));
    }
    return out;
}

void CheckBetween(const Nav& a, const Nav& b, std::vector<Issue>* out) {
    Sink sink{out, {}};
    const std::vector<OpenEdge> ea = OpenEdges(a), eb = OpenEdges(b);
    SweepPairs(ea, &eb, &sink);
    sink.Finish();
}

}  // namespace skqe::edit::navint
