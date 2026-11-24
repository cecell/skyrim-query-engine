// Navmesh finalize: see nav_finalize.h. The rules are those of the finalize behaviour spec (strip, border portals with
// T-junction splits, triangle grid, door links, save-time rules, info entries); the numbers (tolerances, thresholds)
// are the spec's. Every coordinate operation is float32.
#include "edit/nav_finalize.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <tuple>

namespace skqe::edit::navfin {

namespace {

// --- reading and writing bytes ---------------------------------------------------------------------------------------

struct Reader {
    const uint8_t* d;
    size_t n;
    size_t p = 0;
    bool ok = true;
    bool Need(size_t k) {
        if (!ok || n - p < k) ok = false;
        return ok;
    }
    size_t Left() const { return n - p; }
    uint32_t U32() {
        if (!Need(4)) return 0;
        uint32_t v = d[p] | d[p + 1] << 8 | d[p + 2] << 16 | static_cast<uint32_t>(d[p + 3]) << 24;
        p += 4;
        return v;
    }
    uint16_t U16() {
        if (!Need(2)) return 0;
        uint16_t v = static_cast<uint16_t>(d[p] | d[p + 1] << 8);
        p += 2;
        return v;
    }
    uint8_t U8() {
        if (!Need(1)) return 0;
        return d[p++];
    }
    float F32() {
        uint32_t u = U32();
        float f;
        std::memcpy(&f, &u, 4);
        return f;
    }
};

void PutU32(Bytes* b, uint32_t v) {
    for (int i = 0; i < 4; ++i) b->push_back(static_cast<uint8_t>(v >> (8 * i)));
}
void PutU16(Bytes* b, uint16_t v) {
    b->push_back(static_cast<uint8_t>(v));
    b->push_back(static_cast<uint8_t>(v >> 8));
}
void PutF32(Bytes* b, float f) {
    uint32_t u;
    std::memcpy(&u, &f, 4);
    PutU32(b, u);
}

}  // namespace

bool ParseNvnm(const uint8_t* d, size_t n, const std::function<Handle(uint32_t)>& handleOf, Nav* out, std::string* why) {
    Reader r{d, n};
    auto fail = [&](const char* m) {
        if (why) *why = m;
        return false;
    };
    *out = Nav();
    if (n < 16) return fail("the NVNM is shorter than its header");
    r.U32();  // version
    out->crc = r.U32();
    const uint32_t world = r.U32();
    out->exterior = world != 0;
    if (out->exterior) {
        out->gy = static_cast<int16_t>(r.U16());
        out->gx = static_cast<int16_t>(r.U16());
    } else {
        r.U32();  // the parent cell
    }
    const uint32_t nv = r.U32();
    if (!r.ok || static_cast<uint64_t>(nv) * 12 > r.Left()) return fail("the vertex count runs past the data");
    out->verts.resize(nv);
    for (V3& v : out->verts) v.x = r.F32(), v.y = r.F32(), v.z = r.F32();
    const uint32_t nt = r.U32();
    if (!r.ok || static_cast<uint64_t>(nt) * 16 > r.Left()) return fail("the triangle count runs past the data");
    out->tris.resize(nt);
    for (Tri& t : out->tris) {
        for (int k = 0; k < 3; ++k) t.v[k] = r.U16();
        for (int k = 0; k < 3; ++k) t.slot[k] = r.U16();
        t.word = r.U32();
    }
    const uint32_t ne = r.U32();
    if (!r.ok || static_cast<uint64_t>(ne) * 10 > r.Left()) return fail("the edge link count runs past the data");
    out->links.resize(ne);
    for (ELink& l : out->links) {
        l.type = r.U32();
        l.nav = handleOf(r.U32());
        l.tri = r.U16();
    }
    const uint32_t nd = r.U32();
    if (!r.ok || static_cast<uint64_t>(nd) * 10 > r.Left()) return fail("the door link count runs past the data");
    out->doors.resize(nd);
    for (DLink& l : out->doors) {
        l.tri = r.U16();
        l.crc = r.U32();
        l.door = handleOf(r.U32());
    }
    const uint32_t nc = r.U32();
    if (!r.ok || static_cast<uint64_t>(nc) * 2 > r.Left()) return fail("the cover count runs past the data");
    out->cover.resize(nc);
    for (uint16_t& c : out->cover) c = r.U16();
    out->divisor = r.U32();
    out->gsx = r.F32();
    out->gsy = r.F32();
    out->bmin.x = r.F32(), out->bmin.y = r.F32(), out->bmin.z = r.F32();
    out->bmax.x = r.F32(), out->bmax.y = r.F32(), out->bmax.z = r.F32();
    if (!r.ok) return fail("the grid header runs past the data");
    if (out->divisor > 4096) return fail("the grid divisor is out of range");
    const uint64_t cells = static_cast<uint64_t>(out->divisor) * out->divisor;
    if (cells * 4 > r.Left()) return fail("the grid has fewer bytes than its divisor needs");
    out->cells.resize(static_cast<size_t>(cells));
    for (std::vector<uint16_t>& c : out->cells) {
        const uint32_t k = r.U32();
        if (!r.ok || static_cast<uint64_t>(k) * 2 > r.Left()) return fail("a grid cell runs past the data");
        c.resize(k);
        for (uint16_t& e : c) e = r.U16();
    }
    if (!r.ok) return fail("the grid runs past the data");
    if (r.Left() != 0) return fail("bytes trail the grid");
    return true;
}

bool SerializeNvnm(const Nav& nav, const uint8_t header[16], const std::function<bool(Handle, uint32_t*)>& stored, Bytes* out, std::string* why) {
    out->clear();
    out->insert(out->end(), header, header + 16);
    if (nav.verts.size() > 0xFFFF || nav.tris.size() > 0xFFFF) {
        if (why) *why = "the navmesh has more than 65535 vertices or triangles";
        return false;
    }
    PutU32(out, static_cast<uint32_t>(nav.verts.size()));
    for (const V3& v : nav.verts) PutF32(out, v.x), PutF32(out, v.y), PutF32(out, v.z);
    PutU32(out, static_cast<uint32_t>(nav.tris.size()));
    for (const Tri& t : nav.tris) {
        for (int k = 0; k < 3; ++k) PutU16(out, t.v[k]);
        for (int k = 0; k < 3; ++k) PutU16(out, t.slot[k]);
        PutU32(out, t.word);
    }
    PutU32(out, static_cast<uint32_t>(nav.links.size()));
    for (const ELink& l : nav.links) {
        uint32_t s = 0;
        if (!stored(l.nav, &s)) {
            if (why) *why = "an edge link names a navmesh the plugin cannot name";
            return false;
        }
        PutU32(out, l.type);
        PutU32(out, s);
        PutU16(out, l.tri);
    }
    PutU32(out, static_cast<uint32_t>(nav.doors.size()));
    for (const DLink& l : nav.doors) {
        uint32_t s = 0;
        if (!stored(l.door, &s)) {
            if (why) *why = "a door link names a door the plugin cannot name";
            return false;
        }
        PutU16(out, l.tri);
        PutU32(out, l.crc);
        PutU32(out, s);
    }
    PutU32(out, static_cast<uint32_t>(nav.cover.size()));
    for (uint16_t c : nav.cover) PutU16(out, c);
    PutU32(out, nav.divisor);
    PutF32(out, nav.gsx);
    PutF32(out, nav.gsy);
    PutF32(out, nav.bmin.x), PutF32(out, nav.bmin.y), PutF32(out, nav.bmin.z);
    PutF32(out, nav.bmax.x), PutF32(out, nav.bmax.y), PutF32(out, nav.bmax.z);
    for (const auto& c : nav.cells) {
        PutU32(out, static_cast<uint32_t>(c.size()));
        for (uint16_t e : c) PutU16(out, e);
    }
    return true;
}

namespace {

bool SameBits(const V3& a, const V3& b) { return std::memcmp(&a, &b, sizeof(V3)) == 0; }
bool SameBits(float a, float b) { return std::memcmp(&a, &b, 4) == 0; }

}  // namespace

bool SameIgnoringTableOrder(const Nav& a, const Nav& b) {
    if (a.exterior != b.exterior || a.gx != b.gx || a.gy != b.gy || a.crc != b.crc) return false;
    if (a.verts.size() != b.verts.size() || a.tris.size() != b.tris.size()) return false;
    for (size_t i = 0; i < a.verts.size(); ++i)
        if (!SameBits(a.verts[i], b.verts[i])) return false;
    for (size_t i = 0; i < a.tris.size(); ++i) {
        const Tri& x = a.tris[i];
        const Tri& y = b.tris[i];
        if (std::memcmp(x.v, y.v, sizeof(x.v)) != 0 || x.word != y.word) return false;
        for (int e = 0; e < 3; ++e) {
            if (x.Link(e)) {
                if (x.slot[e] >= a.links.size() || y.slot[e] >= b.links.size()) {
                    // A link slot past its table names nothing: the same raw value is the same.
                    if (x.slot[e] != y.slot[e]) return false;
                    continue;
                }
                if (!(a.links[x.slot[e]] == b.links[y.slot[e]])) return false;
            } else if (x.slot[e] != y.slot[e]) {
                return false;
            }
        }
    }
    std::vector<ELink> la = a.links, lb = b.links;
    std::sort(la.begin(), la.end());
    std::sort(lb.begin(), lb.end());
    if (la != lb) return false;
    std::vector<DLink> da = a.doors, db = b.doors;
    std::sort(da.begin(), da.end());
    std::sort(db.begin(), db.end());
    if (da != db) return false;
    if (a.cover != b.cover) return false;
    if (a.divisor != b.divisor || !SameBits(a.gsx, b.gsx) || !SameBits(a.gsy, b.gsy) || !SameBits(a.bmin, b.bmin) || !SameBits(a.bmax, b.bmax)) return false;
    return a.cells == b.cells;
}

std::vector<std::string> IndexProblems(const Nav& n) {
    std::vector<std::string> out;
    size_t badV = 0, badN = 0, badL = 0, badD = 0;
    for (const Tri& t : n.tris) {
        for (int k = 0; k < 3; ++k) {
            badV += t.v[k] >= n.verts.size();
            if (t.Link(k)) badL += t.slot[k] >= n.links.size();
            else badN += t.slot[k] != 0xFFFF && t.slot[k] >= n.tris.size();
        }
    }
    for (const DLink& d : n.doors) badD += d.tri >= n.tris.size();
    auto add = [&](size_t c, const char* what) {
        if (c) out.push_back(std::to_string(c) + " " + what);
    };
    add(badV, "triangle vertex index(es) past the vertex count");
    add(badN, "neighbour slot(s) past the triangle count");
    add(badL, "edge link slot(s) past the edge link table");
    add(badD, "door link triangle(s) past the triangle count");
    return out;
}

Handle World::CellAt(Handle world, int32_t gx, int32_t gy) const {
    for (const auto& [id, c] : cells)
        if (c.exterior && c.world == world && c.gx == gx && c.gy == gy) return id;
    return 0;
}

// --- small geometry (float32) ------------------------------------------------------------------------------------------

namespace {

float Cross2(float ax, float ay, float bx, float by) { return ax * by - ay * bx; }

// A point in a triangle seen from above, edges included. A triangle with no area holds nothing.
bool InTri(float px, float py, const V3& a, const V3& b, const V3& c) {
    if (Cross2(b.x - a.x, b.y - a.y, c.x - a.x, c.y - a.y) == 0) return false;
    const float d1 = Cross2(b.x - a.x, b.y - a.y, px - a.x, py - a.y);
    const float d2 = Cross2(c.x - b.x, c.y - b.y, px - b.x, py - b.y);
    const float d3 = Cross2(a.x - c.x, a.y - c.y, px - c.x, py - c.y);
    const bool neg = d1 < 0 || d2 < 0 || d3 < 0;
    const bool pos = d1 > 0 || d2 > 0 || d3 > 0;
    return !(neg && pos);
}

// The height of a triangle's plane at (px, py).
float SurfaceZ(float px, float py, const V3& a, const V3& b, const V3& c) {
    const float det = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
    if (det == 0) return a.z;
    const float u = ((px - a.x) * (c.y - a.y) - (c.x - a.x) * (py - a.y)) / det;
    const float v = ((b.x - a.x) * (py - a.y) - (px - a.x) * (b.y - a.y)) / det;
    return a.z + u * (b.z - a.z) + v * (c.z - a.z);
}

float Side(float ax, float ay, float bx, float by, float px, float py) { return Cross2(bx - ax, by - ay, px - ax, py - ay); }

// Segments c-d and a-b cross: c, d not strictly on one side of a-b, and a, b strictly on opposite sides of c-d.
bool Crosses(float cx, float cy, float dx, float dy, float ax, float ay, float bx, float by) {
    const float s1 = Side(ax, ay, bx, by, cx, cy), s2 = Side(ax, ay, bx, by, dx, dy);
    if ((s1 > 0 && s2 > 0) || (s1 < 0 && s2 < 0)) return false;
    const float t1 = Side(cx, cy, dx, dy, ax, ay), t2 = Side(cx, cy, dx, dy, bx, by);
    return (t1 > 0 && t2 < 0) || (t1 < 0 && t2 > 0);
}

float Sq(float x) { return x * x; }

// --- the grid -----------------------------------------------------------------------------------------------------------

struct GridGeometry {
    V3 lo, hi;
    uint32_t d = 0;
    float w = 0, h = 0;
};

bool UsedBounds(const Nav& n, V3* lo, V3* hi) {
    bool any = false;
    for (const Tri& t : n.tris) {
        for (int k = 0; k < 3; ++k) {
            if (t.v[k] >= n.verts.size()) continue;
            const V3& v = n.verts[t.v[k]];
            if (!any) {
                *lo = *hi = v;
                any = true;
                continue;
            }
            lo->x = std::min(lo->x, v.x), lo->y = std::min(lo->y, v.y), lo->z = std::min(lo->z, v.z);
            hi->x = std::max(hi->x, v.x), hi->y = std::max(hi->y, v.y), hi->z = std::max(hi->z, v.z);
        }
    }
    return any;
}

uint32_t Divisor(size_t triangles) {
    if (triangles <= 16) return 1;
    const size_t d = triangles / 50 + 2;
    return static_cast<uint32_t>(std::min<size_t>(12, std::max<size_t>(2, d)));
}

// The grid cell (column or row) of one coordinate: a true float division, clamped.
int CellOf(float v, float lo, float size, uint32_t d) {
    if (!(size > 0)) return 0;
    const float q = std::floor((v - lo) / size);
    if (!(q > 0)) return 0;
    if (q >= static_cast<float>(d - 1)) return static_cast<int>(d) - 1;
    return static_cast<int>(q);
}

}  // namespace

void BuildGrid(Nav* n, bool safe) {
    V3 lo, hi;
    n->cells.clear();
    if (!UsedBounds(*n, &lo, &hi)) {
        n->divisor = 0;
        n->gsx = n->gsy = 0;
        n->bmin = {FLT_MAX, FLT_MAX, FLT_MAX};
        n->bmax = {-FLT_MAX, -FLT_MAX, -FLT_MAX};
        return;
    }
    const uint32_t d = Divisor(n->tris.size());
    const float inv = 1.0f / static_cast<float>(d);
    const float w = std::fabs(inv * (hi.x - lo.x));
    const float h = std::fabs(inv * (hi.y - lo.y));
    n->divisor = d;
    n->gsx = w;
    n->gsy = h;
    n->bmin = lo;
    n->bmax = hi;
    n->cells.assign(static_cast<size_t>(d) * d, {});
    const float eps = safe ? 0.01f : 0.0f;
    for (size_t ti = 0; ti < n->tris.size(); ++ti) {
        const Tri& t = n->tris[ti];
        if (t.v[0] >= n->verts.size() || t.v[1] >= n->verts.size() || t.v[2] >= n->verts.size()) continue;
        const V3& a = n->verts[t.v[0]];
        const V3& b = n->verts[t.v[1]];
        const V3& c = n->verts[t.v[2]];
        const V3* p[3] = {&a, &b, &c};
        int col[3], row[3];
        for (int k = 0; k < 3; ++k) col[k] = CellOf(p[k]->x, lo.x, w, d), row[k] = CellOf(p[k]->y, lo.y, h, d);
        int c0 = std::min({col[0], col[1], col[2]}), c1 = std::max({col[0], col[1], col[2]});
        int r0 = std::min({row[0], row[1], row[2]}), r1 = std::max({row[0], row[1], row[2]});
        if (safe) {
            // Touches count: the box is that of the triangle widened by eps.
            c0 = std::min(c0, CellOf(std::min({a.x, b.x, c.x}) - eps, lo.x, w, d));
            c1 = std::max(c1, CellOf(std::max({a.x, b.x, c.x}) + eps, lo.x, w, d));
            r0 = std::min(r0, CellOf(std::min({a.y, b.y, c.y}) - eps, lo.y, h, d));
            r1 = std::max(r1, CellOf(std::max({a.y, b.y, c.y}) + eps, lo.y, h, d));
        }
        if (c0 == c1 && r0 == r1) {
            n->cells[static_cast<size_t>(r0) * d + c0].push_back(static_cast<uint16_t>(ti));
            continue;
        }
        const bool flat = Cross2(b.x - a.x, b.y - a.y, c.x - a.x, c.y - a.y) == 0;
        for (int cc = c0; cc <= c1; ++cc) {
            for (int rr = r0; rr <= r1; ++rr) {
                const float x0 = lo.x + static_cast<float>(cc) * w - eps, x1 = lo.x + static_cast<float>(cc + 1) * w + eps;
                const float y0 = lo.y + static_cast<float>(rr) * h - eps, y1 = lo.y + static_cast<float>(rr + 1) * h + eps;
                bool in = false;
                // a. a vertex has this cell.
                for (int k = 0; k < 3 && !in; ++k) in = col[k] == cc && row[k] == rr;
                // b. a vertex lies in the cell's rectangle (for the second vertex the lower bound is tested on the
                //    third vertex's y).
                if (!in) {
                    in = (a.x >= x0 && a.x <= x1 && a.y >= y0 && a.y <= y1) || (b.x >= x0 && b.x <= x1 && c.y >= y0 && b.y <= y1) ||
                         (c.x >= x0 && c.x <= x1 && c.y >= y0 && c.y <= y1);
                }
                // c. a cell corner lies inside the triangle (the corner's height is the grid's lowest; the CK's rule
                //    drops a triangle whose surface there is more than 180 above it).
                if (!in && !flat) {
                    const float cx[4] = {x0, x1, x0, x1}, cy[4] = {y0, y0, y1, y1};
                    for (int k = 0; k < 4 && !in; ++k) {
                        if (!InTri(cx[k], cy[k], a, b, c)) continue;
                        in = safe || SurfaceZ(cx[k], cy[k], a, b, c) - lo.z <= 180.0f;
                    }
                }
                // d. a triangle edge crosses an edge of the cell's rectangle.
                if (!in) {
                    const float rx[4] = {x0, x1, x1, x0}, ry[4] = {y0, y0, y1, y1};
                    for (int k = 0; k < 3 && !in; ++k) {
                        const V3& e0 = *p[k];
                        const V3& e1 = *p[(k + 1) % 3];
                        for (int s = 0; s < 4 && !in; ++s) in = Crosses(e0.x, e0.y, e1.x, e1.y, rx[s], ry[s], rx[(s + 1) % 4], ry[(s + 1) % 4]);
                    }
                }
                if (in) n->cells[static_cast<size_t>(rr) * d + cc].push_back(static_cast<uint16_t>(ti));
            }
        }
    }
}

std::vector<uint16_t> CoverList(const Nav& n) {
    std::vector<uint16_t> out;
    const uint32_t mask = 0x3E0000u | 0x0F800000u;  // bits 17-21 and 23-27
    for (size_t i = 0; i < n.tris.size(); ++i)
        if (!(n.tris[i].word & 0x20) && (n.tris[i].word & mask)) out.push_back(static_cast<uint16_t>(i));
    return out;
}

int FindTriangleAt(const Nav& n, V3 p) {
    if (n.divisor == 0 || n.cells.size() != static_cast<size_t>(n.divisor) * n.divisor) return -1;
    if (!(p.x >= n.bmin.x && p.x <= n.bmax.x && p.y >= n.bmin.y && p.y <= n.bmax.y)) return -1;
    const int col = CellOf(p.x, n.bmin.x, n.gsx, n.divisor), row = CellOf(p.y, n.bmin.y, n.gsy, n.divisor);
    const std::vector<uint16_t>& list = n.cells[static_cast<size_t>(row) * n.divisor + col];
    int best = -1;
    float bestDiff = 0;
    for (uint16_t ti : list) {
        if (ti >= n.tris.size()) continue;
        const Tri& t = n.tris[ti];
        if (t.word & 0x20) continue;
        if (t.v[0] >= n.verts.size() || t.v[1] >= n.verts.size() || t.v[2] >= n.verts.size()) continue;
        const V3& a = n.verts[t.v[0]];
        const V3& b = n.verts[t.v[1]];
        const V3& c = n.verts[t.v[2]];
        if (!InTri(p.x, p.y, a, b, c)) continue;
        const float diff = p.z - SurfaceZ(p.x, p.y, a, b, c);  // above the surface: positive
        if (diff > 180.0f || diff <= -64.0f) continue;  // the window is -64 < dz <= 180
        const float ad = std::fabs(diff);
        if (diff > -40.0f && diff <= 40.0f) {  // near enough: -40 < dz <= 40 ends the search with this triangle
            best = ti;
            break;
        }
        if (best < 0 || ad < bestDiff) {
            best = ti;
            bestDiff = ad;
        }
    }
    return best;
}

SplitGate CheckSplitGate(const Nav& n) {
    SplitGate g;
    const size_t nt = n.tris.size();
    std::map<std::pair<uint16_t, uint16_t>, std::vector<uint32_t>> undirected;
    std::map<std::pair<uint16_t, uint16_t>, uint32_t> directed;
    for (size_t t = 0; t < nt; ++t)
        for (int e = 0; e < 3; ++e) {
            const uint16_t a = n.tris[t].v[e], b = n.tris[t].v[(e + 1) % 3];
            if (a == b) continue;
            undirected[{std::min(a, b), std::max(a, b)}].push_back(static_cast<uint32_t>(t));
            ++directed[{a, b}];
        }
    auto add = [&](const char* kind, const char* rule, size_t t, int e, uint64_t* count) {
        ++*count;
        if (g.first.size() < 20) g.first.push_back({kind, rule, static_cast<uint32_t>(t), e});
    };
    for (size_t t = 0; t < nt; ++t) {
        const Tri& tr = n.tris[t];
        for (int e = 0; e < 3; ++e) {
            const uint16_t a = tr.v[e], b = tr.v[(e + 1) % 3];
            if (a == b) continue;
            if (directed[{a, b}] > 1) add("same_direction", "C-NAVM-019", t, e, &g.sameDirection);
            if (tr.Link(e)) continue;
            const std::vector<uint32_t>& sharing = undirected[{std::min(a, b), std::max(a, b)}];
            bool others = false, named = false;
            for (uint32_t o : sharing) {
                if (o == t) continue;
                others = true;
                named = named || tr.slot[e] == o;
            }
            if (tr.slot[e] == 0xFFFF) {
                if (others) add("open_slot_shared_pair", "C-NAVM-022", t, e, &g.openSlotSharedPair);
            } else if (tr.slot[e] >= nt || !named) {
                add("slot_without_pair", "C-NAVM-020", t, e, &g.slotWithoutPair);
            }
        }
    }
    g.wouldSplit = g.openSlotSharedPair + g.slotWithoutPair + g.sameDirection == 0;
    return g;
}

std::vector<std::vector<uint32_t>> DisconnectedParts(const Nav& n) {
    // Two triangles are one disconnected part when they share two vertex indices (an edge). Union-find over the triangles.
    const size_t nt = n.tris.size();
    std::vector<size_t> parent(nt);
    for (size_t i = 0; i < nt; ++i) parent[i] = i;
    auto find = [&](size_t x) {
        while (parent[x] != x) x = parent[x] = parent[parent[x]];
        return x;
    };
    std::map<std::pair<uint16_t, uint16_t>, size_t> edgeOwner;
    for (size_t t = 0; t < nt; ++t) {
        for (int e = 0; e < 3; ++e) {
            uint16_t a = n.tris[t].v[e], b = n.tris[t].v[(e + 1) % 3];
            if (a > b) std::swap(a, b);
            auto ins = edgeOwner.emplace(std::make_pair(a, b), t);
            if (!ins.second) parent[find(t)] = find(ins.first->second);
        }
    }
    std::vector<std::vector<uint32_t>> out;
    std::map<size_t, size_t> index;
    for (size_t t = 0; t < nt; ++t) {
        const size_t r = find(t);
        auto it = index.find(r);
        if (it == index.end()) it = index.emplace(r, out.size()).first, out.emplace_back();
        out[it->second].push_back(static_cast<uint32_t>(t));
    }
    return out;
}

bool MakePartsReport(Handle h, const Nav& hn, PartsReport* out) {
    std::vector<std::vector<uint32_t>> pieces = DisconnectedParts(hn);
    if (pieces.size() < 2) return false;
    PartsReport ir;
    ir.nav = h;
    ir.gate = CheckSplitGate(hn);
    for (size_t pi = 0; pi < pieces.size(); ++pi) {
        std::vector<uint32_t>& p = pieces[pi];
        std::vector<uint32_t> vs;
        if (pi == 0) {
            // The navmesh that stays: disconnected part by disconnected part, the disconnected part's triangles are taken out (from its highest index down, the last
            // triangle moving into the hole), then every vertex no triangle uses is taken out, the highest first, the last vertex
            // moving into the hole.
            std::vector<uint32_t> list(hn.tris.size());
            for (size_t i = 0; i < list.size(); ++i) list[i] = static_cast<uint32_t>(i);
            std::vector<uint32_t> refs(hn.verts.size(), 0);
            for (const Tri& tr : hn.tris)
                for (int k = 0; k < 3; ++k)
                    if (tr.v[k] < refs.size()) ++refs[tr.v[k]];
            vs.resize(hn.verts.size());
            for (size_t i = 0; i < vs.size(); ++i) vs[i] = static_cast<uint32_t>(i);
            for (size_t k = 1; k < pieces.size(); ++k) {
                for (size_t j = pieces[k].size(); j-- > 0;) {
                    const auto it = std::find(list.begin(), list.end(), pieces[k][j]);
                    *it = list.back();
                    list.pop_back();
                    for (int e = 0; e < 3; ++e) {
                        const uint32_t v = hn.tris[pieces[k][j]].v[e];
                        if (v < refs.size() && refs[v] > 0) --refs[v];
                    }
                }
                for (size_t i = vs.size(); i-- > 0;) {
                    if (refs[vs[i]] != 0) continue;
                    vs[i] = vs.back();
                    vs.pop_back();
                }
            }
            p = list;
        } else {
            // A new navmesh: its triangles in the order a depth-first walk from its lowest triangle reaches them (neighbour slots in
            // edge order, a pair of shared vertices where a slot is open), its vertices in order of first use.
            const std::set<uint32_t> in(p.begin(), p.end());
            std::map<std::pair<uint16_t, uint16_t>, std::vector<uint32_t>> byEdge;
            for (uint32_t t : p)
                for (int e = 0; e < 3; ++e) {
                    uint16_t x = hn.tris[t].v[e], y = hn.tris[t].v[(e + 1) % 3];
                    if (x > y) std::swap(x, y);
                    byEdge[{x, y}].push_back(t);
                }
            std::vector<uint32_t> order;
            std::set<uint32_t> seen;
            auto neighbour = [&](uint32_t t, int e) -> uint32_t {
                const Tri& tr = hn.tris[t];
                if (!tr.Link(e) && tr.slot[e] < hn.tris.size() && in.count(tr.slot[e])) return tr.slot[e];
                uint16_t x = tr.v[e], y = tr.v[(e + 1) % 3];
                if (x > y) std::swap(x, y);
                for (uint32_t c : byEdge[{x, y}])
                    if (c != t && !seen.count(c)) return c;
                return 0xFFFFFFFFu;
            };
            for (uint32_t start : p) {
                if (seen.count(start)) continue;
                std::vector<std::pair<uint32_t, int>> stack;  // a triangle and the next of its edges to look at
                seen.insert(start), order.push_back(start), stack.push_back({start, 0});
                while (!stack.empty()) {
                    auto& top = stack.back();
                    if (top.second >= 3) {
                        stack.pop_back();
                        continue;
                    }
                    const uint32_t o = neighbour(top.first, top.second++);
                    if (o == 0xFFFFFFFFu || seen.count(o)) continue;
                    seen.insert(o), order.push_back(o), stack.push_back({o, 0});
                }
            }
            p = order;
            for (uint32_t t : p)
                for (int k = 0; k < 3; ++k)
                    if (std::find(vs.begin(), vs.end(), hn.tris[t].v[k]) == vs.end()) vs.push_back(hn.tris[t].v[k]);
        }
        ir.vertices.push_back(std::move(vs));
    }
    ir.pieces = std::move(pieces);
    *out = std::move(ir);
    return true;
}

void RemoveEdgeLink(Nav& n, size_t idx) {
    const size_t last = n.links.size() - 1;
    for (Tri& t : n.tris)
        for (int e = 0; e < 3; ++e)
            if (t.Link(e) && t.slot[e] == idx) {
                t.word &= ~(1u << e);
                t.slot[e] = 0xFFFF;
            }
    if (idx != last) {
        n.links[idx] = n.links[last];
        for (Tri& t : n.tris)
            for (int e = 0; e < 3; ++e)
                if (t.Link(e) && t.slot[e] == last) t.slot[e] = static_cast<uint16_t>(idx);
    }
    n.links.pop_back();
}


// The cover field of an edge, as the Creation Kit rewrites it when it turns a triangle over: a nibble N (bits 0-3) that stays and a 2-bit S
// (bits 4-5) whose values 1 and 2 trade places, cleared when N is 0 or 1.
static uint32_t TurnedCoverField(uint32_t f) {
    const uint32_t n = f & 0xF;
    uint32_t sd = (f >> 4) & 3;
    if (sd == 1) sd = 2;
    else if (sd == 2) sd = 1;
    if (n <= 1) sd = 0;
    return n | (sd << 4);
}

void TurnTriangleCk(Tri& t) {
    std::swap(t.v[0], t.v[1]);
    std::swap(t.slot[0], t.slot[1]);
    const uint32_t b0 = t.word & 1u, b1 = (t.word >> 1) & 1u;
    const uint32_t f0 = (t.word >> 16) & 0x3F, f1 = (t.word >> 22) & 0x3F;
    t.word = (t.word & ~(3u | 0x0FFF0000u)) | (b0 << 1) | b1 | (TurnedCoverField(f1) << 16) | (TurnedCoverField(f0) << 22);
}

uint32_t TurnedCover(uint32_t field) { return TurnedCoverField(field); }

// --- finalize -----------------------------------------------------------------------------------------------------------

namespace {

// The Creation Kit turns a clockwise triangle (negative area seen from above) over when it saves, by swapping its entries 0 and 1: the first
// two vertices, the first two neighbour slots with their link bits, and the cover fields of edge 0 and edge 1 (TurnedCoverField); slot 2 and the
// other bits stay. The slots do not follow the geometry afterwards (the neighbours of the other edge sit in them). Every clockwise triangle is
// listed; with turn they are turned over. (The vanilla navmeshes have none: 0 of 3,312,888.)
void ClockwiseTriangles(Handle h, Nav& n, bool turn, Outcome* out) {
    for (size_t ti = 0; ti < n.tris.size(); ++ti) {
        Tri& t = n.tris[ti];
        if (t.v[0] >= n.verts.size() || t.v[1] >= n.verts.size() || t.v[2] >= n.verts.size()) continue;
        const V3 &a = n.verts[t.v[0]], &b = n.verts[t.v[1]], &c = n.verts[t.v[2]];
        if (!(Cross2(b.x - a.x, b.y - a.y, c.x - a.x, c.y - a.y) < 0)) continue;
        out->clockwise.push_back({h, static_cast<uint32_t>(ti)});
        if (!turn) continue;
        TurnTriangleCk(t);
        out->clockwiseTurned.push_back({h, static_cast<uint32_t>(ti)});
    }
}

enum Side4 { kEast, kWest, kNorth, kSouth };
const char kSideChar[4] = {'E', 'W', 'N', 'S'};
const int kSideDx[4] = {1, -1, 0, 0}, kSideDy[4] = {0, 0, 1, -1};
Side4 Opposite(Side4 s) { return s == kEast ? kWest : s == kWest ? kEast : s == kNorth ? kSouth : kNorth; }

struct BEdge {
    Handle nav = 0;
    uint32_t tri = 0;
    int edge = 0;
    V3 a, b;
    uint16_t va = 0, vb = 0;  // the vertex indices of a and b
};

struct Work {
    const World* world = nullptr;
    std::map<Handle, Nav> cur;
    Nav& Get(Handle h) {
        auto it = cur.find(h);
        if (it == cur.end()) it = cur.emplace(h, world->navs.at(h)).first;
        return it->second;
    }
};

float Along(Side4 s, const V3& v) { return (s == kEast || s == kWest) ? v.y : v.x; }
float Across(Side4 s, const V3& v) { return (s == kEast || s == kWest) ? v.x : v.y; }

// One side of a cell's border: the edges of its navmeshes that lie in the band and run the way a border edge runs.
std::vector<BEdge> BorderEdges(Work& w, const std::vector<Handle>& navs, Side4 side, float line) {
    std::vector<BEdge> out;
    for (Handle h : navs) {
        const Nav& n = w.Get(h);
        for (size_t ti = 0; ti < n.tris.size(); ++ti) {
            const Tri& t = n.tris[ti];
            bool have = false;
            BEdge best;
            float bestMean = 0;
            for (int e = 0; e < 3; ++e) {
                if (!t.Open(e)) continue;
                if (t.v[e] >= n.verts.size() || t.v[(e + 1) % 3] >= n.verts.size()) continue;
                const V3& p0 = n.verts[t.v[e]];
                const V3& p1 = n.verts[t.v[(e + 1) % 3]];
                const float d0 = std::fabs(Across(side, p0) - line), d1 = std::fabs(Across(side, p1) - line);
                if (!(d0 < 8.0f && d1 < 8.0f)) continue;
                const float a0 = Along(side, p0), a1 = Along(side, p1);
                bool runs;
                switch (side) {
                    case kEast: runs = a0 <= a1; break;
                    case kWest: runs = a0 > a1; break;
                    case kNorth: runs = a0 > a1; break;
                    default: runs = a0 <= a1; break;
                }
                if (!runs) continue;
                const float mean = (d0 + d1) / 2.0f;
                if (!have || mean < bestMean) {
                    have = true;
                    bestMean = mean;
                    best = {h, static_cast<uint32_t>(ti), e, p0, p1, t.v[e], t.v[(e + 1) % 3]};
                }
            }
            if (have) out.push_back(best);
        }
    }
    return out;
}

V3 ClosestOnSegment(const V3& p, const V3& a, const V3& b) {
    const float dx = b.x - a.x, dy = b.y - a.y, dz = b.z - a.z;
    const float len2 = dx * dx + dy * dy + dz * dz;
    float t = 0;
    if (len2 > 0) t = ((p.x - a.x) * dx + (p.y - a.y) * dy + (p.z - a.z) * dz) / len2;
    t = std::min(1.0f, std::max(0.0f, t));
    return {a.x + t * dx, a.y + t * dy, a.z + t * dz};
}

float Dist3Sq(const V3& a, const V3& b) { return Sq(a.x - b.x) + Sq(a.y - b.y) + Sq(a.z - b.z); }

struct SplitHit {
    Handle nav;
    uint32_t tri;
    int edge;
    uint16_t va, vb;  // the vertex indices of the edge's ends
    V3 a, b, q;
    Handle pnav;      // the neighbour vertex that causes the split: its navmesh and index (one vertex splits an edge once)
    uint16_t pvert;
};

void FindSplits(const std::vector<BEdge>& lc, const std::vector<BEdge>& ln, std::vector<SplitHit>* out) {
    for (int dir = 0; dir < 2; ++dir) {
        const std::vector<BEdge>& first = dir == 0 ? lc : ln;
        const std::vector<BEdge>& second = dir == 0 ? ln : lc;
        for (const BEdge& A : first) {
            for (const BEdge& B : second) {
                for (int pk = 0; pk < 2; ++pk) {
                    const V3* p = pk == 0 ? &B.a : &B.b;
                    const V3 q = ClosestOnSegment(*p, A.a, A.b);
                    if (Sq(q.x - p->x) + Sq(q.y - p->y) <= 256.0f && std::fabs(q.z - p->z) <= 64.0f && Dist3Sq(q, A.a) >= 1024.0f && Dist3Sq(q, A.b) >= 1024.0f)
                        out->push_back({A.nav, A.tri, A.edge, A.va, A.vb, A.a, A.b, q, B.nav, pk == 0 ? B.va : B.vb});
                }
            }
        }
    }
}

uint32_t CoverField(uint32_t word, int edge) {
    if (edge == 0) return (word >> 16) & 0x3F;
    if (edge == 1) return (word >> 22) & 0x3F;
    return 0;
}

// Splits triangle t of n at q on edge e. The first new triangle (q, o, a0) is appended; the second (a1, o, q) takes
// the old one's place (the swap-with-last of the old triangle leaves exactly this). Returns the second's index (it
// is where the rest of the edge, q to a1, now is: its edge 2).
uint32_t SplitEdge(Nav& n, uint32_t t, int e, const V3& q) {
    const Tri old = n.tris[t];
    const uint16_t a0 = old.v[e], a1 = old.v[(e + 1) % 3], o = old.v[(e + 2) % 3];
    const uint16_t qi = static_cast<uint16_t>(n.verts.size());
    n.verts.push_back(q);
    const uint16_t i1 = static_cast<uint16_t>(n.tris.size()), i2 = static_cast<uint16_t>(t);
    const int k1 = (e + 2) % 3, k2 = (e + 1) % 3;  // the kept edges: o to a0, a1 to o
    Tri t1, t2;
    t1.v[0] = qi, t1.v[1] = o, t1.v[2] = a0;
    t2.v[0] = a1, t2.v[1] = o, t2.v[2] = qi;
    t1.slot[0] = i2;
    t1.slot[1] = old.slot[k1];
    t2.slot[0] = old.slot[k2];
    t2.slot[1] = i1;
    const uint32_t keep = (old.word & 0x1FF0u) | (old.word & 0xF0000000u);  // the flags 0x10..0x1000 and the autogen / top bits
    t1.word = keep, t2.word = keep;
    if (old.Link(k1)) t1.word |= 2u;
    if (old.Link(k2)) t2.word |= 1u;
    if (k1 < 2) t1.word |= CoverField(old.word, k1) << 22;
    if (k2 < 2) t2.word |= CoverField(old.word, k2) << 16;
    // The neighbour across o to a0 pointed at t: it now points at the first new triangle.
    if (!old.Link(k1) && old.slot[k1] != 0xFFFF && old.slot[k1] < n.tris.size()) {
        Tri& nb = n.tris[old.slot[k1]];
        int fix = -1;
        for (int j = 0; j < 3; ++j) {
            if (nb.Link(j) || nb.slot[j] != t) continue;
            if (nb.v[j] == a0 && nb.v[(j + 1) % 3] == o) fix = j;
            else if (fix < 0) fix = j;
        }
        if (fix >= 0) nb.slot[fix] = i1;
    }
    n.tris[t] = t2;
    n.tris.push_back(t1);
    return i2;
}

// After triangle t of X was split (t now the second half (a1, o, q), i1 the first (q, o, a0), which holds the kept edge o to a0):
// a portal another navmesh holds into t on that edge now names i1, and a door link of X on t goes to the half that holds its marker.
void RepointAfterSplit(Work& w, Handle x, uint32_t t, uint32_t i1, const V3& a0, const V3& o) {
    std::vector<Handle> all;
    for (const auto& kv : w.world->navs) all.push_back(kv.first);
    for (Handle h : all) {
        if (h == x) continue;
        Nav& hn = w.Get(h);
        for (size_t li = 0; li < hn.links.size(); ++li) {
            ELink& l = hn.links[li];
            if (l.type != 0 || l.nav != x || l.tri != t) continue;
            bool onKept = false;
            for (const Tri& tr : hn.tris) {
                for (int e = 0; e < 3 && !onKept; ++e) {
                    if (!tr.Link(e) || tr.slot[e] != li) continue;
                    if (tr.v[e] >= hn.verts.size() || tr.v[(e + 1) % 3] >= hn.verts.size()) continue;
                    const V3& h0 = hn.verts[tr.v[e]];
                    const V3& h1 = hn.verts[tr.v[(e + 1) % 3]];
                    onKept = Sq(h0.x - a0.x) + Sq(h0.y - a0.y) <= 256.0f && std::fabs(h0.z - a0.z) <= 64.0f && Sq(h1.x - o.x) + Sq(h1.y - o.y) <= 256.0f && std::fabs(h1.z - o.z) <= 64.0f;
                }
            }
            if (onKept) l.tri = static_cast<uint16_t>(i1);
        }
    }
    Nav& xn = w.Get(x);
    for (DLink& d : xn.doors) {
        if (d.tri != t) continue;
        auto m = w.world->markers.find(d.door);
        if (m == w.world->markers.end()) continue;
        auto inTri = [&](uint32_t ti) {
            const Tri& tr = xn.tris[ti];
            return tr.v[0] < xn.verts.size() && tr.v[1] < xn.verts.size() && tr.v[2] < xn.verts.size() && InTri(m->second.x, m->second.y, xn.verts[tr.v[0]], xn.verts[tr.v[1]], xn.verts[tr.v[2]]);
        };
        if (!inTri(t) && inTri(i1)) d.tri = static_cast<uint16_t>(i1);
    }
}

}  // namespace

Outcome FinalizeCell(const World& worldIn, Handle cellId, const Options& opt) {
    Outcome out;
    // Navmeshes with no triangles: the Creation Kit saves them as deleted records and every link to them is removed. They take no part
    // in the rest (with emptyNavs 0 they stay as they are and are left alone as before).
    World stripped;
    const World* wp = &worldIn;
    {
        std::set<Handle> empty;
        for (const auto& [id, c] : worldIn.cells)
            for (Handle h : c.navs)
                if (worldIn.navs.count(h) && worldIn.navs.at(h).tris.empty()) {
                    if (worldIn.deletable.count(h)) empty.insert(h);
                    else out.emptyElsewhere.push_back(h);
                }
        out.emptied.assign(empty.begin(), empty.end());
        if (!empty.empty() && opt.emptyNavs != 0) {
            stripped = worldIn;
            for (auto& [id, c] : stripped.cells) c.navs.erase(std::remove_if(c.navs.begin(), c.navs.end(), [&](Handle h) { return empty.count(h) != 0; }), c.navs.end());
            wp = &stripped;
        }
    }
    const World& world = *wp;
    auto cit = worldIn.cells.find(cellId);
    if (cit == worldIn.cells.end() || cit->second.navs.empty()) {
        out.noNavmeshes = true;
        return out;
    }
    const CellInfo& cell = world.cells.at(cellId);
    Work w;
    w.world = &world;
    for (Handle h : cell.navs) out.cellNavs.insert(h);

    // The neighbours of an exterior cell (the four orthogonal ones that have navmeshes), in the order east, west, north, south.
    Handle neighbour[4] = {0, 0, 0, 0};
    std::vector<Handle> holders = cell.navs;
    if (cell.exterior) {
        for (int s = 0; s < 4; ++s) {
            const Handle nc = world.CellAt(cell.world, cell.gx + kSideDx[s], cell.gy + kSideDy[s]);
            if (!nc) continue;
            const CellInfo& ci = world.cells.at(nc);
            if (ci.navs.empty()) continue;
            neighbour[s] = nc;
            for (Handle h : ci.navs) holders.push_back(h);
        }
    }
    for (Handle h : world.extraHolders)
        if (world.navs.count(h)) holders.push_back(h);
    {
        std::set<Handle> seen;
        std::vector<Handle> uniq;
        for (Handle h : holders)
            if (world.navs.count(h) && seen.insert(h).second) uniq.push_back(h);
        holders = std::move(uniq);
    }

    // Links to a navmesh that is deleted are removed from every navmesh read.
    if (&world != &worldIn) {
        const std::set<Handle> gone(out.emptied.begin(), out.emptied.end());
        for (const auto& kv : world.navs) {
            if (gone.count(kv.first)) continue;
            bool any = false;
            for (const ELink& l : kv.second.links) any = any || gone.count(l.nav) != 0;
            if (!any) continue;
            Nav& n = w.Get(kv.first);
            for (size_t i = 0; i < n.links.size();) {
                if (gone.count(n.links[i].nav)) RemoveEdgeLink(n, i);
                else ++i;
            }
            out.infoRebuild.insert(kv.first);
        }
    }

    std::set<Handle> stripDoors;

    // 1. Strip: per navmesh of the cell, in array order.
    for (Handle m : cell.navs) {
        // 1a. portals into m held by any other navmesh.
        for (Handle hh : holders) {
            if (hh == m) continue;
            const Nav& peek = w.Get(hh);
            bool any = false;
            for (const ELink& l : peek.links) any = any || (l.type == 0 && l.nav == m);
            if (!any) continue;
            Nav& h = w.Get(hh);
            size_t i = 0;
            while (i < h.links.size()) {
                if (h.links[i].type == 0 && h.links[i].nav == m) {
                    // A portal with no partner on the other side is a one-way leftover.
                    bool back = false;
                    for (const ELink& l : w.Get(m).links) back = back || (l.type == 0 && l.nav == hh);
                    if (!back) {
                        OneWayLink ow;
                        ow.holder = hh;
                        ow.target = m;
                        ow.targetTri = h.links[i].tri;
                        bool found = false;
                        for (size_t ti = 0; ti < h.tris.size() && !found; ++ti)
                            for (int e = 0; e < 3 && !found; ++e)
                                if (h.tris[ti].Link(e) && h.tris[ti].slot[e] == i) {
                                    ow.tri = static_cast<uint32_t>(ti), ow.edge = e, ow.hasTri = true;
                                    found = true;
                                }
                        out.oneWay.push_back(ow);
                    }
                    RemoveEdgeLink(h, i);
                    out.infoRebuild.insert(hh);
                } else {
                    ++i;
                }
            }
        }
        Nav& n = w.Get(m);
        // 1b. its own portals (exterior only).
        if (cell.exterior) {
            size_t i = 0;
            while (i < n.links.size()) {
                if (n.links[i].type == 0 && !world.unread.count(n.links[i].nav)) RemoveEdgeLink(n, i);
                else ++i;
            }
        }
        // 1c. door links, last to first; the flag on every triangle.
        for (size_t k = n.doors.size(); k-- > 0;) {
            if (n.doors[k].door) stripDoors.insert(n.doors[k].door);
            n.doors.erase(n.doors.begin() + static_cast<std::ptrdiff_t>(k));
        }
        for (Tri& t : n.tris) t.word &= ~0x400u;
    }

    // 2. Portals, in an exterior cell: east, west, north, south.
    if (cell.exterior) {
        for (int s = 0; s < 4; ++s) {
            if (!neighbour[s]) continue;
            const Side4 side = static_cast<Side4>(s);
            const CellInfo& nc = world.cells.at(neighbour[s]);
            float line;
            switch (side) {
                case kEast: line = static_cast<float>(4096 * (cell.gx + 1)); break;
                case kWest: line = static_cast<float>(4096 * cell.gx); break;
                case kNorth: line = static_cast<float>(4096 * (cell.gy + 1)); break;
                default: line = static_cast<float>(4096 * cell.gy); break;
            }
            // Pass 1: split T-junctions. Every split is found once, from the border edges as they are before any split (a vertex
            // made by a split does not split another edge); the edges are then split one after the other, each found again by its
            // two vertices because an earlier split can move a triangle's index.
            {
                std::vector<BEdge> lc = BorderEdges(w, cell.navs, side, line);
                std::vector<BEdge> ln = BorderEdges(w, nc.navs, Opposite(side), line);
                std::vector<SplitHit> hits;
                FindSplits(lc, ln, &hits);
                struct EdgeGroup {
                    Handle nav;
                    uint16_t va, vb;
                    uint32_t tri;
                    int edge;
                    V3 a, b;
                    std::vector<V3> pts;
                    std::vector<std::pair<Handle, uint16_t>> from;
                };
                std::vector<EdgeGroup> groups;
                for (const SplitHit& h : hits) {
                    EdgeGroup* g = nullptr;
                    for (EdgeGroup& x : groups)
                        if (x.nav == h.nav && x.va == h.va && x.vb == h.vb) g = &x;
                    if (!g) {
                        groups.push_back({h.nav, h.va, h.vb, h.tri, h.edge, h.a, h.b, {}, {}});
                        g = &groups.back();
                    }
                    // One point for each neighbour vertex (a vertex that ends two neighbour edges splits once; two vertices at one spot
                    // split twice).
                    const std::pair<Handle, uint16_t> key(h.pnav, h.pvert);
                    if (std::find(g->from.begin(), g->from.end(), key) != g->from.end()) continue;
                    g->from.push_back(key);
                    g->pts.push_back(h.q);
                }
                for (EdgeGroup& g : groups) {
                    std::stable_sort(g.pts.begin(), g.pts.end(), [&](const V3& p, const V3& q) { return Dist3Sq(p, g.a) < Dist3Sq(q, g.a); });
                    Nav& n = w.Get(g.nav);
                    uint32_t tri = g.tri;
                    int edge = g.edge;
                    if (opt.split != 0) {
                        // Where the edge is now.
                        bool found = false;
                        for (size_t ti = 0; ti < n.tris.size() && !found; ++ti)
                            for (int e = 0; e < 3 && !found; ++e)
                                if (n.tris[ti].Open(e) && n.tris[ti].v[e] == g.va && n.tris[ti].v[(e + 1) % 3] == g.vb) tri = static_cast<uint32_t>(ti), edge = e, found = true;
                        if (!found) {
                            out.notes.push_back("a border edge of vertices " + std::to_string(g.va) + " and " + std::to_string(g.vb) + " was found for a split but not again when the split was to be made (two triangles with the same directed edge?): it was not split");
                            continue;
                        }
                    }
                    SplitPoint sp;
                    sp.side = kSideChar[s];
                    sp.nav = g.nav;
                    sp.tri = tri;
                    sp.edge = edge;
                    sp.a = g.a;
                    sp.b = g.b;
                    sp.points = g.pts;
                    out.splits.push_back(sp);
                    if (opt.split == 0) continue;
                    out.infoRebuild.insert(g.nav);
                    // The points are made from the one farthest from a0 down, each time splitting the part that still reaches a0 (the
                    // appended triangle (q, o, a0), its edge 2): the Creation Kit's order, which numbers the new vertices that way.
                    for (size_t qi = g.pts.size(); qi-- > 0;) {
                        const V3& q = g.pts[qi];
                        const Tri before = n.tris[tri];
                        const V3 pa0 = n.verts[before.v[edge]], po = n.verts[before.v[(edge + 2) % 3]];
                        const uint32_t newTri = static_cast<uint32_t>(n.tris.size());
                        const uint32_t old = tri;
                        SplitEdge(n, tri, edge, q);
                        RepointAfterSplit(w, g.nav, old, newTri, pa0, po);
                        tri = newTri;
                        edge = 2;  // the rest of the edge, a0 to q
                    }
                }
            }
            // Pass 2: match and link.
            std::vector<BEdge> lc = BorderEdges(w, cell.navs, side, line);
            std::vector<BEdge> ln = BorderEdges(w, nc.navs, Opposite(side), line);
            for (const BEdge& A : lc) {
                size_t found = ln.size();
                for (size_t bi = 0; bi < ln.size(); ++bi) {
                    const BEdge& B = ln[bi];
                    if (Sq(B.a.x - A.b.x) + Sq(B.a.y - A.b.y) < 256.0f && std::fabs(B.a.z - A.b.z) < 64.0f && Sq(B.b.x - A.a.x) + Sq(B.b.y - A.a.y) < 256.0f &&
                        std::fabs(B.b.z - A.a.z) < 64.0f) {
                        found = bi;
                        break;
                    }
                }
                if (found == ln.size()) continue;
                const BEdge B = ln[found];
                ln.erase(ln.begin() + static_cast<std::ptrdiff_t>(found));
                if (A.nav == B.nav && A.tri == B.tri) continue;
                auto put = [&](const BEdge& x, const BEdge& y) {
                    Nav& n = w.Get(x.nav);
                    Tri& t = n.tris[x.tri];
                    size_t idx;
                    if (t.Link(x.edge) && t.slot[x.edge] < n.links.size()) {
                        idx = t.slot[x.edge];
                    } else {
                        idx = n.links.size();
                        n.links.push_back(ELink());
                        t.word |= 1u << x.edge;
                        t.slot[x.edge] = static_cast<uint16_t>(idx);
                    }
                    n.links[idx].type = 0;
                    n.links[idx].nav = y.nav;
                    n.links[idx].tri = static_cast<uint16_t>(y.tri);
                };
                put(A, B);
                put(B, A);
                out.infoRebuild.insert(A.nav);
                out.infoRebuild.insert(B.nav);
            }
        }
    }

    // 2b. A link from a navmesh of the cell to another navmesh that has no link back to it is a one-way leftover (observed: the Creation Kit's finalize
    // removed it in an interior cell's ledge link between two navmeshes of the cell, and in the planted-portal runs). Only a target that was read counts; a link to a navmesh nothing read has is kept as it is.
    {
        auto cur = [&](Handle h) -> const Nav& {
            auto it = w.cur.find(h);
            return it != w.cur.end() ? it->second : world.navs.at(h);
        };
        for (Handle m : cell.navs) {
            size_t i = 0;
            while (i < cur(m).links.size()) {
                const ELink l = cur(m).links[i];
                bool oneWay = false;
                if (l.nav != 0 && l.nav != m && world.navs.count(l.nav) && !world.unread.count(l.nav)) {
                    oneWay = true;
                    for (const ELink& b : cur(l.nav).links) oneWay = oneWay && b.nav != m;
                }
                if (!oneWay) {
                    ++i;
                    continue;
                }
                Nav& n = w.Get(m);
                OneWayLink ow;
                ow.holder = m;
                ow.target = l.nav;
                ow.targetTri = l.tri;
                bool found = false;
                for (size_t ti = 0; ti < n.tris.size() && !found; ++ti)
                    for (int e = 0; e < 3 && !found; ++e)
                        if (n.tris[ti].Link(e) && n.tris[ti].slot[e] == i) {
                            ow.tri = static_cast<uint32_t>(ti), ow.edge = e, ow.hasTri = true;
                            found = true;
                        }
                out.oneWay.push_back(ow);
                RemoveEdgeLink(n, i);
                out.infoRebuild.insert(m);
            }
        }
    }

    // 3. Grid of every navmesh of the cell.
    for (Handle m : cell.navs) BuildGrid(&w.Get(m), opt.safeGrid);

    // 4. Doors whose marker lies in the cell.
    std::map<Handle, DoorWanted> wanted;
    for (Handle d : stripDoors) {
        DoorWanted dw;
        dw.door = d;
        wanted[d] = dw;
    }
    {
        std::vector<const DoorInfo*> mine;
        for (const auto& [id, d] : world.doors) {
            if (!d.hasMarker) continue;
            bool in = false;
            if (cell.exterior) {
                auto dc = world.cells.find(d.cell);
                if (dc != world.cells.end() && dc->second.world == cell.world) {
                    const int32_t gx = static_cast<int32_t>(std::floor(d.marker.x / 4096.0f)), gy = static_cast<int32_t>(std::floor(d.marker.y / 4096.0f));
                    in = gx == cell.gx && gy == cell.gy;
                }
            } else {
                in = d.cell == cell.id;
            }
            if (in) mine.push_back(&d);
        }
        std::sort(mine.begin(), mine.end(), [](const DoorInfo* a, const DoorInfo* b) { return a->order != b->order ? a->order < b->order : a->id < b->id; });
        for (const DoorInfo* d : mine) {
            DoorWanted dw;
            dw.door = d->id;
            bool placed = false;
            for (Handle m : cell.navs) {
                Nav& n = w.Get(m);
                const int t = FindTriangleAt(n, d->marker);
                if (t < 0) continue;
                DLink l;
                l.tri = static_cast<uint16_t>(t);
                l.crc = kDoorCrc;
                l.door = d->id;
                n.doors.push_back(l);
                n.tris[static_cast<size_t>(t)].word |= 0x400u;
                dw.has = true, dw.nav = m, dw.tri = static_cast<uint16_t>(t);
                placed = true;
                break;
            }
            if (!placed) {
                out.markerOnNoNav.push_back(d->id);
                // An XNDP goes with the door link that named it (a door found in a link table above); a door nothing in the tables names
                // keeps the XNDP it has.
                if (!stripDoors.count(d->id)) continue;
            }
            wanted[d->id] = dw;
        }
    }

    // What differs now: a navmesh that is only in another table order is kept as it was.
    auto settle = [&]() {
        for (auto& [h, n] : w.cur) {
            const Nav& orig = world.navs.at(h);
            if (SameIgnoringTableOrder(orig, n)) {
                if (!(orig.links == n.links) || !(orig.doors == n.doors)) {
                    if (std::find(out.restoredOrder.begin(), out.restoredOrder.end(), h) == out.restoredOrder.end()) out.restoredOrder.push_back(h);
                }
                n = orig;
            }
        }
    };
    settle();
    std::set<Handle> save;
    for (auto& [h, n] : w.cur)
        if (!SameIgnoringTableOrder(world.navs.at(h), n)) save.insert(h);

    // 6. What saving a changed navmesh does: the grid of one outside the cell, the cover list, the pieces, XNDP.
    for (Handle m : cell.navs) save.insert(m);
    for (Handle h : save) {
        Nav& n = w.Get(h);
        if (!out.cellNavs.count(h)) BuildGrid(&n, opt.safeGrid);
        ClockwiseTriangles(h, n, opt.clockwise != 0, &out);
        n.cover = CoverList(n);
    }
    settle();
    for (auto& [h, n] : w.cur)
        if (!SameIgnoringTableOrder(world.navs.at(h), n)) out.changed.insert(h);
    for (Handle h : out.changed) out.infoRebuild.insert(h);
    for (Handle h : out.cellNavs) out.infoRebuild.insert(h);
    for (Handle h : save) {
        PartsReport ir;
        if (MakePartsReport(h, w.Get(h), &ir)) out.parts.push_back(std::move(ir));
    }
    for (Handle h : save) {
        const Nav& n = w.Get(h);
        for (const DLink& l : n.doors) {
            if (!l.door) continue;
            DoorWanted dw;
            dw.door = l.door;
            dw.has = true;
            dw.nav = h;
            dw.tri = l.tri;
            wanted[l.door] = dw;
        }
    }
    for (const auto& [d, dw] : wanted) out.doors.push_back(dw);
    out.navs = w.cur;
    return out;
}

// --- the navmesh info map -----------------------------------------------------------------------------------------------

bool Nvmi::operator==(const Nvmi& o) const {
    return nav == o.nav && flags == o.flags && std::memcmp(approx, o.approx, sizeof(approx)) == 0 && std::memcmp(&pct, &o.pct, 4) == 0 && edge == o.edge && prefEdge == o.prefEdge &&
           doors == o.doors && hasIsland == o.hasIsland && island == o.island && crc == o.crc && world == o.world && cell == o.cell && gy == o.gy && gx == o.gx;
}

Nvmi BuildNvmi(Handle id, const Nav& n, uint32_t oldFlags, float oldPct, const NviContext& ctx) {
    Nvmi e;
    e.nav = id;
    e.flags = oldFlags & 0x40u;
    if (n.tris.empty()) e.flags |= 0x08u;
    float sx = 0, sy = 0, sz = 0;
    for (const V3& v : n.verts) sx += v.x, sy += v.y, sz += v.z;
    if (!n.verts.empty()) {
        const float inv = 1.0f / static_cast<float>(n.verts.size());
        e.approx[0] = sx * inv, e.approx[1] = sy * inv, e.approx[2] = sz * inv;
    }
    e.pct = oldPct;  // no triangles: left as it was
    if (!n.tris.empty()) {
        size_t pref = 0;
        for (const Tri& t : n.tris) pref += (t.word & 0x40) ? 1 : 0;
        e.pct = static_cast<float>(pref) / static_cast<float>(n.tris.size());
    }
    std::vector<Handle> list;
    size_t nn = 0;
    for (const Tri& t : n.tris) {
        for (int k = 0; k < 3; ++k) {
            if (!t.Link(k)) continue;
            if (t.slot[k] >= n.links.size()) continue;
            const ELink& l = n.links[t.slot[k]];
            if (l.nav == 0 || l.tri == 0xFFFF || l.nav == id) continue;
            if (ctx.hasInfo && !ctx.hasInfo(l.nav)) continue;
            const bool pref = (t.word & 0x40) != 0;
            size_t i = list.size();
            for (size_t j = 0; j < list.size(); ++j)
                if (list[j] == l.nav) {
                    i = j;
                    break;
                }
            const bool found = i != list.size();
            if (found && pref && i < nn) {
                if (i < nn - 1) std::swap(list[i], list[nn - 1]);
                nn -= 1;
            }
            if (!found) {
                if (pref) {
                    list.push_back(l.nav);
                } else {
                    list.insert(list.begin(), l.nav);
                    nn += 1;
                }
            }
        }
    }
    e.edge.assign(list.begin(), list.begin() + static_cast<std::ptrdiff_t>(nn));
    e.prefEdge.assign(list.begin() + static_cast<std::ptrdiff_t>(nn), list.end());
    for (const DLink& d : n.doors)
        if (d.door) e.doors.push_back({d.crc, d.door});
    e.crc = n.crc;
    return e;
}

bool ParseNvmi(const uint8_t* d, size_t n, const std::function<Handle(uint32_t)>& handleOf, Nvmi* out, std::string* why) {
    Reader r{d, n};
    auto fail = [&](const char* m) {
        if (why) *why = m;
        return false;
    };
    *out = Nvmi();
    out->nav = handleOf(r.U32());
    out->flags = r.U32();
    for (float& f : out->approx) f = r.F32();
    out->pct = r.F32();
    uint32_t k = r.U32();
    if (!r.ok || static_cast<uint64_t>(k) * 4 > r.Left()) return fail("the edge link count runs past the data");
    for (uint32_t i = 0; i < k; ++i) out->edge.push_back(handleOf(r.U32()));
    k = r.U32();
    if (!r.ok || static_cast<uint64_t>(k) * 4 > r.Left()) return fail("the preferred edge link count runs past the data");
    for (uint32_t i = 0; i < k; ++i) out->prefEdge.push_back(handleOf(r.U32()));
    k = r.U32();
    if (!r.ok || static_cast<uint64_t>(k) * 8 > r.Left()) return fail("the door link count runs past the data");
    for (uint32_t i = 0; i < k; ++i) {
        const uint32_t crc = r.U32();
        out->doors.push_back({crc, handleOf(r.U32())});
    }
    out->hasIsland = r.U8() != 0;
    if (out->hasIsland) {
        const size_t start = r.p;
        if (!r.Need(24)) return fail("the island bounds run past the data");
        r.p += 24;
        const uint32_t tc = r.U32();
        if (!r.ok || static_cast<uint64_t>(tc) * 6 > r.Left()) return fail("the island triangle count runs past the data");
        r.p += static_cast<size_t>(tc) * 6;
        const uint32_t vc = r.U32();
        if (!r.ok || static_cast<uint64_t>(vc) * 12 > r.Left()) return fail("the island vertex count runs past the data");
        r.p += static_cast<size_t>(vc) * 12;
        out->island.assign(d + start, d + r.p);
    }
    out->crc = r.U32();
    out->world = handleOf(r.U32());
    if (out->world == 0) {
        out->cell = handleOf(r.U32());
    } else {
        out->gy = static_cast<int16_t>(r.U16());
        out->gx = static_cast<int16_t>(r.U16());
    }
    if (!r.ok) return fail("the entry runs past the data");
    if (r.Left() != 0) return fail("bytes trail the entry");
    return true;
}

bool SerializeNvmi(const Nvmi& e, const std::function<bool(Handle, uint32_t*)>& stored, Bytes* out, std::string* why) {
    out->clear();
    auto put = [&](Handle h) {
        uint32_t s = 0;
        if (!stored(h, &s)) {
            if (why) *why = "a form the plugin cannot name";
            return false;
        }
        PutU32(out, s);
        return true;
    };
    if (!put(e.nav)) return false;
    PutU32(out, e.flags);
    for (float f : e.approx) PutF32(out, f);
    PutF32(out, e.pct);
    PutU32(out, static_cast<uint32_t>(e.edge.size()));
    for (Handle h : e.edge)
        if (!put(h)) return false;
    PutU32(out, static_cast<uint32_t>(e.prefEdge.size()));
    for (Handle h : e.prefEdge)
        if (!put(h)) return false;
    PutU32(out, static_cast<uint32_t>(e.doors.size()));
    for (const auto& dl : e.doors) {
        PutU32(out, dl.first);
        if (!put(dl.second)) return false;
    }
    out->push_back(e.hasIsland ? 1 : 0);
    if (e.hasIsland) out->insert(out->end(), e.island.begin(), e.island.end());
    PutU32(out, e.crc);
    if (e.world == 0) {
        PutU32(out, 0);
        if (!put(e.cell)) return false;
    } else {
        if (!put(e.world)) return false;
        PutU16(out, static_cast<uint16_t>(e.gy));
        PutU16(out, static_cast<uint16_t>(e.gx));
    }
    return true;
}

Bytes BoxIsland(V3 lo, V3 hi) {
    Bytes b;
    PutF32(&b, lo.x), PutF32(&b, lo.y), PutF32(&b, lo.z);
    PutF32(&b, hi.x), PutF32(&b, hi.y), PutF32(&b, hi.z);
    PutU32(&b, 0);
    PutU32(&b, 0);
    return b;
}

std::vector<BoundsResult> ComputeBounds(const std::vector<const Nav*>& navs) {
    std::vector<BoundsResult> out(navs.size());
    if (navs.size() < 2) return out;
    std::vector<V3> lo(navs.size()), hi(navs.size());
    std::vector<bool> has(navs.size(), false);
    for (size_t i = 0; i < navs.size(); ++i) has[i] = UsedBounds(*navs[i], &lo[i], &hi[i]);
    bool overlap = false;
    for (size_t i = 0; i < navs.size() && !overlap; ++i) {
        for (size_t j = i + 1; j < navs.size(); ++j) {
            if (!has[i] || !has[j]) continue;
            if (lo[i].x < hi[j].x && lo[j].x < hi[i].x && lo[i].y < hi[j].y && lo[j].y < hi[i].y && lo[i].z - 180.0f < hi[j].z + 180.0f &&
                lo[j].z - 180.0f < hi[i].z + 180.0f) {
                overlap = true;
                break;
            }
        }
    }
    for (size_t i = 0; i < navs.size(); ++i) {
        if (overlap) {
            out[i].kind = BoundsResult::Overlap;
        } else if (i + 1 < navs.size() && has[i]) {
            out[i].kind = BoundsResult::Box;
            out[i].lo = lo[i];
            out[i].hi = hi[i];
        }
    }
    return out;
}

}  // namespace skqe::edit::navfin
