#include "edit/nav_overlap.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <set>

namespace skqe::edit::navint {

namespace {

using Pt2 = std::array<double, 2>;
using Poly = std::vector<Pt2>;

bool Finite(const V3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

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

Pt2 CentroidOf(const Poly& p) {
    Pt2 c{0, 0};
    for (const Pt2& q : p) c[0] += q[0], c[1] += q[1];
    c[0] /= static_cast<double>(p.size()), c[1] /= static_cast<double>(p.size());
    return c;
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
    auto keys = [&](const Nav& n, const std::vector<uint32_t>& tris) {
        std::set<std::array<int64_t, 3>> s;
        for (uint32_t t : tris)
            if (UsableTri(n, t))
                for (int k = 0; k < 3; ++k) {
                    const V3& v = n.verts[n.tris[t].v[k]];
                    if (!Finite(v)) continue;
                    s.insert({static_cast<int64_t>(std::llround(v.x / tol)), static_cast<int64_t>(std::llround(v.y / tol)), static_cast<int64_t>(std::llround(v.z / tol))});
                }
        return s;
    };
    const auto ka = keys(a, aTris), kb = keys(b, bTris);
    return !ka.empty() && ka == kb;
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
