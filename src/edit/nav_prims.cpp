#include "edit/nav_prims.h"

#include <algorithm>
#include <cstring>
#include <set>

namespace skqe::edit::navprims {

using navfin::DLink;
using navfin::ELink;

namespace {

bool Fail(std::string* why, const std::string& m) {
    if (why) *why = m;
    return false;
}

// Checks one triangle against the sizes of the finished navmesh.
bool CheckTriangle(const NewTriangle& t, size_t index, size_t vertices, size_t triangles, size_t links, std::string* why) {
    const std::string at = "triangle " + std::to_string(index);
    for (int k = 0; k < 3; ++k)
        if (t.v[k] >= vertices) return Fail(why, at + ": vertex " + std::to_string(k) + " is " + std::to_string(t.v[k]) + ", and there are " + std::to_string(vertices) + " vertices");
    if (t.flags > 0xFFFF) return Fail(why, at + ": flags are 16 bits");
    if (t.cover > 0xFFFF) return Fail(why, at + ": cover is 16 bits");
    for (int e = 0; e < 3; ++e) {
        if (t.flags >> e & 1) {
            if (t.slot[e] >= links) return Fail(why, at + ": edge " + std::to_string(e) + " is an edge link (flags bit " + std::to_string(e) + ") with index " + std::to_string(t.slot[e]) + ", and there are " + std::to_string(links) + " edge links");
        } else if (t.slot[e] != kOpen && t.slot[e] >= triangles) {
            return Fail(why, at + ": the neighbour of edge " + std::to_string(e) + " is " + std::to_string(t.slot[e]) + ", and there are " + std::to_string(triangles) + " triangles");
        }
    }
    return true;
}

Tri ToTri(const NewTriangle& t) {
    Tri r;
    for (int k = 0; k < 3; ++k) {
        r.v[k] = static_cast<uint16_t>(t.v[k]);
        r.slot[k] = static_cast<uint16_t>(t.slot[k]);
    }
    r.word = (t.flags & 0xFFFF) | (t.cover & 0xFFFF) << 16;
    return r;
}

}  // namespace

bool AddTriangles(Nav* n, const std::vector<V3>& vertices, const std::vector<NewTriangle>& triangles, size_t* firstTriangle, std::string* why) {
    const size_t nv = n->verts.size() + vertices.size(), nt = n->tris.size() + triangles.size();
    if (nv > 0xFFFF) return Fail(why, "the navmesh would have " + std::to_string(nv) + " vertices (the most is 65535)");
    if (nt > 0xFFFF) return Fail(why, "the navmesh would have " + std::to_string(nt) + " triangles (the most is 65535)");
    for (size_t i = 0; i < triangles.size(); ++i)
        if (!CheckTriangle(triangles[i], i, nv, nt, n->links.size(), why)) return false;
    if (firstTriangle) *firstTriangle = n->tris.size();
    n->verts.insert(n->verts.end(), vertices.begin(), vertices.end());
    for (const NewTriangle& t : triangles) n->tris.push_back(ToTri(t));
    return true;
}

bool RemoveTriangles(Nav* n, const std::vector<uint32_t>& which, bool pruneVertices, RemoveReport* report, std::string* why) {
    const size_t nt = n->tris.size();
    std::vector<uint32_t> gone = which;
    std::sort(gone.begin(), gone.end());
    for (size_t i = 0; i < gone.size(); ++i) {
        if (gone[i] >= nt) return Fail(why, "triangle " + std::to_string(gone[i]) + " does not exist: the navmesh has " + std::to_string(nt) + " triangles");
        if (i && gone[i] == gone[i - 1]) return Fail(why, "triangle " + std::to_string(gone[i]) + " is listed twice");
    }
    RemoveReport rep;
    rep.removed = gone;
    std::vector<char> isGone(nt, 0);
    for (uint32_t g : gone) isGone[g] = 1;
    Nav w = *n;

    // 1. The edge links of the removed triangles, one at a time (each removal moves the last entry of the table).
    for (uint32_t g : gone)
        for (int e = 0; e < 3; ++e) {
            const Tri& t = w.tris[g];
            if (!t.Link(e) || t.slot[e] >= w.links.size()) continue;
            const ELink l = w.links[t.slot[e]];
            RemovedLink r;
            r.tri = g, r.edge = e, r.type = l.type, r.nav = l.nav, r.targetTri = l.tri;
            rep.links.push_back(r);
            navfin::RemoveEdgeLink(w, t.slot[e]);
        }
    // 2. Renumbering.
    rep.triMap.assign(nt, -1);
    {
        int64_t k = 0;
        for (size_t i = 0; i < nt; ++i)
            if (!isGone[i]) rep.triMap[i] = k++;
    }
    for (size_t i = 0; i < nt; ++i)
        if (!isGone[i] && rep.triMap[i] != static_cast<int64_t>(i)) ++rep.renumberedTriangles;
    std::vector<Tri> tris;
    for (size_t i = 0; i < nt; ++i) {
        if (isGone[i]) continue;
        Tri t = w.tris[i];
        for (int e = 0; e < 3; ++e) {
            if (t.Link(e) || t.slot[e] == kOpen) continue;
            if (t.slot[e] >= nt || isGone[t.slot[e]]) {
                if (t.slot[e] < nt) ++rep.slotsOpened;
                t.slot[e] = kOpen;
            } else {
                t.slot[e] = static_cast<uint16_t>(rep.triMap[t.slot[e]]);
            }
        }
        tris.push_back(t);
    }
    // 3. Door links.
    std::vector<DLink> doors;
    for (const DLink& d : w.doors) {
        if (d.tri < nt && isGone[d.tri]) {
            rep.doors.push_back(d);
            continue;
        }
        DLink x = d;
        if (d.tri < nt && rep.triMap[d.tri] != d.tri) ++rep.renumberedDoorLinks, x.tri = static_cast<uint16_t>(rep.triMap[d.tri]);
        doors.push_back(x);
    }
    // 4. The cover list and the grid keep what they still name.
    std::vector<uint16_t> cover;
    for (uint16_t c : w.cover) {
        if (c < nt && !isGone[c]) cover.push_back(static_cast<uint16_t>(rep.triMap[c]));
        else rep.coverChanged = true;
    }
    rep.coverChanged = rep.coverChanged || (rep.renumberedTriangles != 0 && !cover.empty());
    std::vector<std::vector<uint16_t>> cells = w.cells;
    for (auto& cell : cells) {
        std::vector<uint16_t> kept;
        for (uint16_t c : cell) {
            if (c < nt && !isGone[c]) kept.push_back(static_cast<uint16_t>(rep.triMap[c]));
            else rep.gridChanged = true;
        }
        if (kept != cell) rep.gridChanged = true;
        cell = std::move(kept);
    }
    // 5. Vertices no triangle uses.
    rep.vertMap.resize(w.verts.size());
    std::vector<V3> verts = w.verts;
    if (pruneVertices) {
        std::vector<char> used(w.verts.size(), 0);
        for (const Tri& t : tris)
            for (int k = 0; k < 3; ++k)
                if (t.v[k] < used.size()) used[t.v[k]] = 1;
        verts.clear();
        for (size_t i = 0; i < w.verts.size(); ++i) {
            if (used[i]) rep.vertMap[i] = static_cast<int64_t>(verts.size()), verts.push_back(w.verts[i]);
            else rep.vertMap[i] = -1, ++rep.verticesRemoved;
        }
        for (Tri& t : tris)
            for (int k = 0; k < 3; ++k)
                if (t.v[k] < used.size()) t.v[k] = static_cast<uint16_t>(rep.vertMap[t.v[k]]);
    } else {
        for (size_t i = 0; i < rep.vertMap.size(); ++i) rep.vertMap[i] = static_cast<int64_t>(i);
    }
    w.tris = std::move(tris);
    w.doors = std::move(doors);
    w.cover = std::move(cover);
    w.cells = std::move(cells);
    w.verts = std::move(verts);
    *n = std::move(w);
    if (report) *report = std::move(rep);
    return true;
}

bool FlipTriangle(Nav* n, size_t tri, bool full, FlipReport* report, std::string* why) {
    if (tri >= n->tris.size()) return Fail(why, "triangle " + std::to_string(tri) + " does not exist: the navmesh has " + std::to_string(n->tris.size()) + " triangles");
    Tri& t = n->tris[tri];
    for (int k = 0; k < 3; ++k)
        if (t.v[k] >= n->verts.size()) return Fail(why, "triangle " + std::to_string(tri) + " names vertex " + std::to_string(t.v[k]) + ", which does not exist");
    FlipReport rep;
    {
        const V3 &a = n->verts[t.v[0]], &b = n->verts[t.v[1]], &c = n->verts[t.v[2]];
        rep.wasClockwise = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x) < 0;
    }
    if (!full) {
        navfin::TurnTriangleCk(t);
    } else {
        std::swap(t.v[0], t.v[1]);
        std::swap(t.slot[1], t.slot[2]);
        const uint32_t l0 = t.word & 1u, l1 = (t.word >> 1) & 1u, l2 = (t.word >> 2) & 1u;
        const uint32_t f0 = (t.word >> 16) & 0x3F, f1 = (t.word >> 22) & 0x3F;
        rep.coverLost = f1 != 0;
        t.word = (t.word & ~(7u | 0x0FFF0000u)) | l0 | (l2 << 1) | (l1 << 2) | (navfin::TurnedCover(f0) << 16);
    }
    if (report) *report = rep;
    return true;
}

bool SetGeometry(Nav* n, const GeometrySpec& g, bool safeGrid, std::string* why) {
    if (g.vertices.size() > 0xFFFF) return Fail(why, "more than 65535 vertices");
    if (g.triangles.size() > 0xFFFF) return Fail(why, "more than 65535 triangles");
    if (g.edgeLinks.size() > 0xFFFF || g.doorLinks.size() > 0xFFFF) return Fail(why, "more than 65535 links");
    for (size_t i = 0; i < g.triangles.size(); ++i)
        if (!CheckTriangle(g.triangles[i], i, g.vertices.size(), g.triangles.size(), g.edgeLinks.size(), why)) return false;
    for (size_t i = 0; i < g.doorLinks.size(); ++i)
        if (g.doorLinks[i].tri >= g.triangles.size()) return Fail(why, "door link " + std::to_string(i) + " names triangle " + std::to_string(g.doorLinks[i].tri) + ", and there are " + std::to_string(g.triangles.size()) + " triangles");
    if (g.hasCover)
        for (uint16_t c : g.cover)
            if (c >= g.triangles.size()) return Fail(why, "the cover list names triangle " + std::to_string(c) + ", and there are " + std::to_string(g.triangles.size()) + " triangles");
    n->verts = g.vertices;
    n->tris.clear();
    for (const NewTriangle& t : g.triangles) n->tris.push_back(ToTri(t));
    n->links = g.edgeLinks;
    n->doors = g.doorLinks;
    navfin::BuildGrid(n, safeGrid);
    n->cover = g.hasCover ? g.cover : navfin::CoverList(*n);
    return true;
}

void NvnmHeader(uint32_t crc, uint32_t world, int16_t gx, int16_t gy, uint32_t cell, uint8_t out[16]) {
    auto put32 = [&](size_t at, uint32_t v) {
        for (int k = 0; k < 4; ++k) out[at + k] = static_cast<uint8_t>(v >> (8 * k));
    };
    put32(0, 12);
    put32(4, crc);
    put32(8, world);
    if (world) {
        put32(12, static_cast<uint32_t>(static_cast<uint16_t>(gy)) | static_cast<uint32_t>(static_cast<uint16_t>(gx)) << 16);
    } else {
        put32(12, cell);
    }
}

// --- splitting ----------------------------------------------------------------------------------------------------------

bool SplitParts(const Nav& n, const navfin::PartsReport& report, std::vector<SplitPart>* out, std::string* why) {
    out->clear();
    if (report.pieces.size() < 2 || report.vertices.size() != report.pieces.size()) return Fail(why, "the navmesh has one disconnected part");
    // The navmesh that stays: the links of the triangles that move are taken out first, with the removal rule, in the order the Creation Kit takes the
    // triangles out (disconnected part by disconnected part, each from its highest triangle down).
    Nav stay = n;
    std::vector<char> moved(n.tris.size(), 0);
    for (size_t k = 1; k < report.pieces.size(); ++k) {
        std::vector<uint32_t> p = report.pieces[k];
        std::sort(p.begin(), p.end());
        for (size_t j = p.size(); j-- > 0;) {
            if (p[j] >= n.tris.size()) return Fail(why, "the report names a triangle that does not exist");
            moved[p[j]] = 1;
            for (int e = 0; e < 3; ++e) {
                const Tri& t = stay.tris[p[j]];
                if (t.Link(e) && t.slot[e] < stay.links.size()) navfin::RemoveEdgeLink(stay, t.slot[e]);
            }
        }
    }
    for (size_t k = 0; k < report.pieces.size(); ++k) {
        SplitPart part;
        part.tris = report.pieces[k];
        part.verts = report.vertices[k];
        part.triMap.assign(n.tris.size(), -1);
        for (size_t i = 0; i < part.tris.size(); ++i) {
            if (part.tris[i] >= n.tris.size()) return Fail(why, "the report names a triangle that does not exist");
            part.triMap[part.tris[i]] = static_cast<int64_t>(i);
        }
        std::vector<int64_t> vmap(n.verts.size(), -1);
        for (size_t i = 0; i < part.verts.size(); ++i) {
            if (part.verts[i] >= n.verts.size()) return Fail(why, "the report names a vertex that does not exist");
            vmap[part.verts[i]] = static_cast<int64_t>(i);
        }
        Nav r;
        r.exterior = n.exterior, r.gx = n.gx, r.gy = n.gy, r.crc = n.crc;
        for (uint32_t v : part.verts) r.verts.push_back(n.verts[v]);
        const Nav& src = k == 0 ? stay : n;
        for (uint32_t ot : part.tris) {
            Tri t = src.tris[ot];
            for (int c = 0; c < 3; ++c) {
                if (t.v[c] >= vmap.size() || vmap[t.v[c]] < 0) return Fail(why, "a triangle uses a vertex its part does not hold");
                t.v[c] = static_cast<uint16_t>(vmap[t.v[c]]);
            }
            for (int e = 0; e < 3; ++e) {
                if (t.Link(e)) continue;  // the link index is fixed below
                if (t.slot[e] == kOpen) continue;
                t.slot[e] = t.slot[e] < part.triMap.size() && part.triMap[t.slot[e]] >= 0 ? static_cast<uint16_t>(part.triMap[t.slot[e]]) : static_cast<uint16_t>(kOpen);
            }
            r.tris.push_back(t);
        }
        if (k == 0) {
            // The table is the staying navmesh's own, with the moved triangles' links already out: the indexes in the triangles still fit.
            r.links = stay.links;
            for (const DLink& d : n.doors)
                if (d.tri < part.triMap.size() && part.triMap[d.tri] >= 0) {
                    DLink x = d;
                    x.tri = static_cast<uint16_t>(part.triMap[d.tri]);
                    r.doors.push_back(x);
                }
        } else {
            for (Tri& t : r.tris)
                for (int e = 0; e < 3; ++e)
                    if (t.Link(e)) {
                        if (t.slot[e] < n.links.size()) {
                            r.links.push_back(n.links[t.slot[e]]);
                            t.slot[e] = static_cast<uint16_t>(r.links.size() - 1);
                        } else {
                            t.word &= ~(1u << e);
                            t.slot[e] = static_cast<uint16_t>(kOpen);
                        }
                    }
            for (const DLink& d : n.doors)
                if (d.tri < part.triMap.size() && part.triMap[d.tri] >= 0) {
                    DLink x = d;
                    x.tri = static_cast<uint16_t>(part.triMap[d.tri]);
                    r.doors.push_back(x);
                }
        }
        navfin::BuildGrid(&r, false);
        r.cover = navfin::CoverList(r);
        part.nav = std::move(r);
        out->push_back(std::move(part));
    }
    (void)moved;
    return true;
}

PortalFix FixPortalsAfterSplit(Nav* other, Handle target, const std::vector<int64_t>& stayMap, bool retarget) {
    PortalFix fix;
    size_t i = 0;
    while (i < other->links.size()) {
        ELink& l = other->links[i];
        if (l.type != 0 || l.nav != target) {
            ++i;
            continue;
        }
        if (l.tri >= stayMap.size()) {  // names no triangle of the navmesh that was split: not ours to touch
            ++i;
            continue;
        }
        const int64_t now = stayMap[l.tri];
        if (now < 0) {
            navfin::RemoveEdgeLink(*other, i);  // the entry that takes its place is looked at next
            ++fix.removed;
            continue;
        }
        if (retarget && now != l.tri) l.tri = static_cast<uint16_t>(now), ++fix.retargeted;
        ++i;
    }
    return fix;
}

}  // namespace skqe::edit::navprims
