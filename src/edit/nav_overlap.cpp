#include "edit/nav_overlap.h"

#include <algorithm>
#include <array>
#include <map>
#include <cmath>
#include <set>

namespace skqe::edit::navint {

namespace {

using Pt2 = std::array<double, 2>;
using Poly = std::vector<Pt2>;

bool Finite(const V3& v) { return SaneV(v); }

// Keeps the part of a convex polygon where c0 + c1 x + c2 y >= 0.
Poly ClipHalf(const Poly& in, double c0, double c1, double c2) {
    Poly out;
    const size_t n = in.size();
    for (size_t i = 0; i < n; ++i) {
        const Pt2 &p = in[i], &q = in[(i + 1) % n];
        const double dp = c0 + c1 * p[0] + c2 * p[1], dq = c0 + c1 * q[0] + c2 * q[1];
        if (dp >= 0) out.push_back(p);
        if ((dp >= 0) != (dq >= 0)) {
            const double t = dp / (dp - dq);
            out.push_back({p[0] + t * (q[0] - p[0]), p[1] + t * (q[1] - p[1])});
        }
    }
    return out;
}

double AreaOf(const Poly& p) {
    double s = 0;
    for (size_t i = 0; i < p.size(); ++i) {
        const Pt2 &a = p[i], &b = p[(i + 1) % p.size()];
        s += a[0] * b[1] - b[0] * a[1];
    }
    return std::fabs(s) / 2;
}

// The centroid of the polygon's area (not the mean of its corners: a clipped piece has four or more).
Pt2 CentroidOf(const Poly& p) {
    double a2 = 0, cx = 0, cy = 0;
    for (size_t i = 0; i < p.size(); ++i) {
        const Pt2 &u = p[i], &v = p[(i + 1) % p.size()];
        const double cr = u[0] * v[1] - v[0] * u[1];
        a2 += cr, cx += (u[0] + v[0]) * cr, cy += (u[1] + v[1]) * cr;
    }
    if (std::fabs(a2) < 1e-12) {
        Pt2 c{0, 0};
        for (const Pt2& q : p) c[0] += q[0], c[1] += q[1];
        return {c[0] / static_cast<double>(p.size()), c[1] / static_cast<double>(p.size())};
    }
    return {cx / (3 * a2), cy / (3 * a2)};
}

// z = c[0] + c[1] x + c[2] y over the triangle's plane; false for a vertical or collapsed one.
bool PlaneOf(const V3& a, const V3& b, const V3& c, double out[3]) {
    const double det = (static_cast<double>(b.x) - a.x) * (static_cast<double>(c.y) - a.y) - (static_cast<double>(c.x) - a.x) * (static_cast<double>(b.y) - a.y);
    if (det == 0 || !std::isfinite(det)) return false;
    const double c1 = ((static_cast<double>(b.z) - a.z) * (static_cast<double>(c.y) - a.y) - (static_cast<double>(c.z) - a.z) * (static_cast<double>(b.y) - a.y)) / det;
    const double c2 = ((static_cast<double>(c.z) - a.z) * (static_cast<double>(b.x) - a.x) - (static_cast<double>(b.z) - a.z) * (static_cast<double>(c.x) - a.x)) / det;
    out[1] = c1, out[2] = c2, out[0] = a.z - c1 * a.x - c2 * a.y;
    return std::isfinite(c1) && std::isfinite(c2) && std::isfinite(out[0]);
}

// The triangle as a counter-clockwise polygon.
Poly TriPoly(const V3& a, const V3& b, const V3& c) {
    Poly p{{a.x, a.y}, {b.x, b.y}, {c.x, c.y}};
    const double det = (p[1][0] - p[0][0]) * (p[2][1] - p[0][1]) - (p[2][0] - p[0][0]) * (p[1][1] - p[0][1]);
    if (det < 0) std::swap(p[1], p[2]);
    return p;
}

}  // namespace

Screen ScreenVertices(const Nav& a, const std::vector<uint32_t>& aTris, const Nav& b, const TriGrid& gb) {
    Screen out;
    std::set<uint32_t> used;
    for (uint32_t t : aTris)
        if (UsableTri(a, t))
            for (int k = 0; k < 3; ++k) used.insert(a.tris[t].v[k]);
    std::vector<uint32_t> cand;
    for (uint32_t vi : used) {
        const V3& p = a.verts[vi];
        if (!Finite(p)) continue;
        ++out.vertices;
        cand.clear();
        gb.Near(p.x, p.y, &cand);
        double best = -1;
        for (uint32_t t : cand) {
            const Tri& tr = b.tris[t];
            const V3 &q0 = b.verts[tr.v[0]], &q1 = b.verts[tr.v[1]], &q2 = b.verts[tr.v[2]];
            if (!PointInTriangleXY(p.x, p.y, q0, q1, q2)) continue;
            double z;
            if (!PlaneZ(q0, q1, q2, p.x, p.y, &z)) continue;
            const double d = std::fabs(static_cast<double>(p.z) - z);
            if (best < 0 || d < best) best = d;
        }
        if (best < 0) continue;
        ++out.inXY;
        for (int l = 0; l < kLevels; ++l)
            if (best <= kLevelUnits[l]) ++out.within[l];
    }
    return out;
}

Exact ExactOverlap(const Nav& a, const std::vector<uint32_t>& aTris, const Nav& b, const TriGrid& gb) {
    Exact out;
    double gapArea = 0, gapSum = 0;
    std::vector<uint32_t> cand;
    for (uint32_t at : aTris) {
        if (!UsableTri(a, at)) continue;
        const Tri& ta = a.tris[at];
        const V3 &a0 = a.verts[ta.v[0]], &a1 = a.verts[ta.v[1]], &a2 = a.verts[ta.v[2]];
        if (!Finite(a0) || !Finite(a1) || !Finite(a2)) continue;
        const Poly pa = TriPoly(a0, a1, a2);
        const double ownArea = AreaOf(pa);
        out.planArea += ownArea;
        double plA[3];
        if (ownArea <= 0 || !PlaneOf(a0, a1, a2, plA)) continue;
        cand.clear();
        gb.NearBox(std::min({a0.x, a1.x, a2.x}), std::min({a0.y, a1.y, a2.y}), std::max({a0.x, a1.x, a2.x}), std::max({a0.y, a1.y, a2.y}), &cand);
        double xy = 0, within[kLevels] = {0, 0, 0, 0, 0};
        for (uint32_t bt : cand) {
            const Tri& tb = b.tris[bt];
            const V3 &b0 = b.verts[tb.v[0]], &b1 = b.verts[tb.v[1]], &b2 = b.verts[tb.v[2]];
            if (!Finite(b0) || !Finite(b1) || !Finite(b2)) continue;
            double plB[3];
            if (!PlaneOf(b0, b1, b2, plB)) continue;
            const Poly pb = TriPoly(b0, b1, b2);
            Poly piece = pa;
            for (int e = 0; e < 3 && !piece.empty(); ++e) {
                const Pt2 &p = pb[e], &q = pb[(e + 1) % 3];
                // Left of p -> q: cross(q - p, x - p) >= 0.
                const double dx = q[0] - p[0], dy = q[1] - p[1];
                piece = ClipHalf(piece, -dx * p[1] + dy * p[0], -dy, dx);
            }
            if (piece.size() < 3) continue;
            const double area = AreaOf(piece);
            if (area <= 0) continue;
            xy += area;
            // The gap g = zA - zB is linear in x and y.
            const double g0 = plA[0] - plB[0], g1 = plA[1] - plB[1], g2 = plA[2] - plB[2];
            for (const Pt2& v : piece) out.maxGap = std::max(out.maxGap, std::fabs(g0 + g1 * v[0] + g2 * v[1]));
            for (int l = 0; l < kLevels; ++l) {
                Poly w = ClipHalf(piece, g0 + kLevelUnits[l], g1, g2);
                if (w.size() >= 3) w = ClipHalf(w, kLevelUnits[l] - g0, -g1, -g2);
                if (w.size() >= 3) within[l] += AreaOf(w);
            }
            // The mean gap: the part above zero and the part below, each at its centroid (the gap is linear there).
            const Poly up = ClipHalf(piece, g0, g1, g2), dn = ClipHalf(piece, -g0, -g1, -g2);
            for (const Poly* w : {&up, &dn}) {
                if (w->size() < 3) continue;
                const double wa = AreaOf(*w);
                const Pt2 c = CentroidOf(*w);
                gapArea += wa;
                gapSum += wa * std::fabs(g0 + g1 * c[0] + g2 * c[1]);
            }
        }
        out.xyArea += std::min(xy, ownArea);
        for (int l = 0; l < kLevels; ++l) out.within[l] += std::min(within[l], ownArea);
    }
    out.meanGap = gapArea > 0 ? gapSum / gapArea : 0;
    return out;
}

bool SameVertexSet(const Nav& a, const std::vector<uint32_t>& aTris, const Nav& b, const std::vector<uint32_t>& bTris, double tol) {
    auto points = [&](const Nav& n, const std::vector<uint32_t>& tris) {
        std::set<uint32_t> used;
        for (uint32_t t : tris)
            if (UsableTri(n, t))
                for (int k = 0; k < 3; ++k)
                    if (Finite(n.verts[n.tris[t].v[k]])) used.insert(n.tris[t].v[k]);
        std::vector<V3> out;
        for (uint32_t v : used) out.push_back(n.verts[v]);
        return out;
    };
    const std::vector<V3> pa = points(a, aTris), pb = points(b, bTris);
    if (pa.empty() || pb.empty()) return false;
    // Every point of each set has a point of the other within tol (hashed in cells of tol, the 27 neighbours probed).
    auto cover = [&](const std::vector<V3>& from, const std::vector<V3>& to) {
        std::map<std::array<int64_t, 3>, std::vector<size_t>> cells;
        auto cellOf = [&](const V3& v) { return std::array<int64_t, 3>{static_cast<int64_t>(std::floor(v.x / tol)), static_cast<int64_t>(std::floor(v.y / tol)), static_cast<int64_t>(std::floor(v.z / tol))}; };
        for (size_t i = 0; i < to.size(); ++i) cells[cellOf(to[i])].push_back(i);
        for (const V3& v : from) {
            const auto c = cellOf(v);
            bool hit = false;
            for (int dx = -1; dx <= 1 && !hit; ++dx)
                for (int dy = -1; dy <= 1 && !hit; ++dy)
                    for (int dz = -1; dz <= 1 && !hit; ++dz) {
                        auto it = cells.find({c[0] + dx, c[1] + dy, c[2] + dz});
                        if (it == cells.end()) continue;
                        for (size_t i : it->second) {
                            const double ex = static_cast<double>(v.x) - to[i].x, ey = static_cast<double>(v.y) - to[i].y, ez = static_cast<double>(v.z) - to[i].z;
                            if (ex * ex + ey * ey + ez * ez <= tol * tol) hit = true;
                        }
                    }
            if (!hit) return false;
        }
        return true;
    };
    return cover(pa, pb) && cover(pb, pa);
}

// Whether any triangle of a overlaps any triangle of b in plan view over an area (touching along an edge or at a point is not overlap).
bool PlanOverlap(const Nav& a, const std::vector<uint32_t>& aTris, const Nav& b, const TriGrid& gb) {
    std::vector<uint32_t> cand;
    for (uint32_t at : aTris) {
        if (!UsableTri(a, at)) continue;
        const Tri& ta = a.tris[at];
        const V3 P[3] = {a.verts[ta.v[0]], a.verts[ta.v[1]], a.verts[ta.v[2]]};
        if (!Finite(P[0]) || !Finite(P[1]) || !Finite(P[2])) continue;
        cand.clear();
        gb.NearBox(std::min({P[0].x, P[1].x, P[2].x}), std::min({P[0].y, P[1].y, P[2].y}), std::max({P[0].x, P[1].x, P[2].x}), std::max({P[0].y, P[1].y, P[2].y}), &cand);
        for (uint32_t bt : cand) {
            const Tri& tb = b.tris[bt];
            const V3 Q[3] = {b.verts[tb.v[0]], b.verts[tb.v[1]], b.verts[tb.v[2]]};
            if (!Finite(Q[0]) || !Finite(Q[1]) || !Finite(Q[2])) continue;
            // Separating axis test on the six edge normals; a gap of at most 1e-7 of the size counts as touching.
            bool separated = false;
            for (int w = 0; w < 2 && !separated; ++w) {
                const V3* T = w == 0 ? P : Q;
                for (int e = 0; e < 3 && !separated; ++e) {
                    const double nx = -(static_cast<double>(T[(e + 1) % 3].y) - T[e].y), ny = static_cast<double>(T[(e + 1) % 3].x) - T[e].x;
                    double lo1 = 1e300, hi1 = -1e300, lo2 = 1e300, hi2 = -1e300;
                    for (int k = 0; k < 3; ++k) {
                        const double d1 = nx * P[k].x + ny * P[k].y, d2 = nx * Q[k].x + ny * Q[k].y;
                        lo1 = std::min(lo1, d1), hi1 = std::max(hi1, d1), lo2 = std::min(lo2, d2), hi2 = std::max(hi2, d2);
                    }
                    const double eps = 1e-7 * std::max({std::fabs(hi1), std::fabs(lo1), std::fabs(hi2), std::fabs(lo2), 1.0});
                    if (hi1 <= lo2 + eps || hi2 <= lo1 + eps) separated = true;
                }
            }
            if (!separated) return true;
        }
    }
    return false;
}

bool BoxXY(const Nav& n, const std::vector<uint32_t>& tris, double* x0, double* y0, double* x1, double* y1) {
    bool any = false;
    for (uint32_t t : tris) {
        if (!UsableTri(n, t)) continue;
        for (int k = 0; k < 3; ++k) {
            const V3& v = n.verts[n.tris[t].v[k]];
            if (!Finite(v)) continue;
            if (!any) *x0 = *x1 = v.x, *y0 = *y1 = v.y;
            *x0 = std::min<double>(*x0, v.x), *x1 = std::max<double>(*x1, v.x), *y0 = std::min<double>(*y0, v.y), *y1 = std::max<double>(*y1, v.y);
            any = true;
        }
    }
    return any;
}

}  // namespace skqe::edit::navint
