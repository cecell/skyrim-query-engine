#include "edit/nav_geometry.h"

#include <algorithm>
#include <cmath>

namespace skqe::edit {

namespace {

bool Num(const Value* v, double* out) {
    if (!v) return false;
    if (v->kind() == Value::Kind::Float) {
        *out = v->AsFloat();
        return true;
    }
    int64_t i;
    if (v->ToInt(&i)) {
        *out = static_cast<double>(i);
        return true;
    }
    return false;
}

int64_t IntOr(const Value* v, int64_t dflt) {
    int64_t i;
    return v && v->ToInt(&i) ? i : dflt;
}

float FloatOr(const Value* v, float dflt) {
    double d;
    return Num(v, &d) ? static_cast<float>(d) : dflt;
}

const Value* List(const Value& m, const char* key) {
    const Value* v = m.Find(key);
    return v && v->kind() == Value::Kind::List ? v : nullptr;
}

}  // namespace

bool NavMeshFromValue(const Value& nvnm, NavMesh* out, std::string* why) {
    auto fail = [&](const std::string& s) {
        if (why) *why = s;
        return false;
    };
    if (nvnm.kind() != Value::Kind::Map) return fail("the NVNM did not decode");
    NavMesh m;
    if (const Value* g = nvnm.Find("navmesh_geometry"); g && g->kind() == Value::Kind::Map && g->Find("grid_x")) {
        m.exterior = true;
        m.gridX = static_cast<int32_t>(IntOr(g->Find("grid_x"), 0));
        m.gridY = static_cast<int32_t>(IntOr(g->Find("grid_y"), 0));
    }
    const Value* verts = List(nvnm, "vertices");
    const Value* tris = List(nvnm, "triangles");
    if (!verts || !tris) return fail("the NVNM has no vertex or triangle list");
    for (const Value& v : verts->Items()) {
        double x, y, z;
        if (v.kind() != Value::Kind::Map || !Num(v.Find("x"), &x) || !Num(v.Find("y"), &y) || !Num(v.Find("z"), &z))
            return fail("a vertex does not read as x, y, z");
        NavVertex nv;
        nv.x = static_cast<float>(x), nv.y = static_cast<float>(y), nv.z = static_cast<float>(z);
        m.vertices.push_back(nv);
    }
    for (const Value& t : tris->Items()) {
        if (t.kind() != Value::Kind::Map) return fail("a triangle does not decode");
        NavTriangle nt;
        const char* vs[3] = {"v0", "v1", "v2"};
        const char* ns[3] = {"n01", "n12", "n20"};
        for (int i = 0; i < 3; ++i) {
            nt.v[i] = static_cast<uint32_t>(IntOr(t.Find(vs[i]), 0));
            nt.slot[i] = static_cast<uint32_t>(IntOr(t.Find(ns[i]), 0xFFFF));
        }
        nt.flags = static_cast<uint32_t>(IntOr(t.Find("flags"), 0));
        m.triangles.push_back(nt);
    }
    if (const Value* links = List(nvnm, "edge_links")) {
        for (const Value& l : links->Items()) {
            NavEdgeLink el;
            el.type = static_cast<uint32_t>(IntOr(l.Find("type"), 0));
            el.navmesh = static_cast<uint32_t>(IntOr(l.Find("navmesh"), 0));
            el.triangle = static_cast<uint32_t>(IntOr(l.Find("triangle"), 0));
            m.edgeLinks.push_back(el);
        }
    }
    if (const Value* doors = List(nvnm, "door_links")) {
        for (const Value& d : doors->Items()) {
            NavDoorLink dl;
            dl.triangle = static_cast<uint32_t>(IntOr(d.Find("triangle"), 0));
            dl.crc = static_cast<uint32_t>(IntOr(d.Find("crc_hash"), 0));
            dl.door = static_cast<uint32_t>(IntOr(d.Find("door_ref"), 0));
            m.doorLinks.push_back(dl);
        }
    }
    if (const Value* cover = List(nvnm, "cover_triangles")) {
        for (const Value& c : cover->Items()) m.cover.push_back(static_cast<uint32_t>(IntOr(&c, 0)));
    }
    m.divisor = IntOr(nvnm.Find("divisor"), 0);
    m.gridSize[0] = FloatOr(nvnm.Find("grid_size_x"), 0), m.gridSize[1] = FloatOr(nvnm.Find("grid_size_y"), 0);
    m.boundsMin[0] = FloatOr(nvnm.Find("bounds_min_x"), 0), m.boundsMin[1] = FloatOr(nvnm.Find("bounds_min_y"), 0);
    m.boundsMin[2] = FloatOr(nvnm.Find("bounds_min_z"), 0);
    m.boundsMax[0] = FloatOr(nvnm.Find("bounds_max_x"), 0), m.boundsMax[1] = FloatOr(nvnm.Find("bounds_max_y"), 0);
    m.boundsMax[2] = FloatOr(nvnm.Find("bounds_max_z"), 0);
    if (const Value* cells = List(nvnm, "cells")) m.cellCount = cells->Items().size();
    *out = std::move(m);
    return true;
}

bool NavFinite(const NavVertex& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

bool NavFlat(const NavVertex& a, const NavVertex& b, const NavVertex& c) {
    if (!NavFinite(a) || !NavFinite(b) || !NavFinite(c)) return false;
    const double ux = static_cast<double>(b.x) - a.x, uy = static_cast<double>(b.y) - a.y, uz = static_cast<double>(b.z) - a.z;
    const double wx = static_cast<double>(c.x) - a.x, wy = static_cast<double>(c.y) - a.y, wz = static_cast<double>(c.z) - a.z;
    const double cx = uy * wz - uz * wy, cy = uz * wx - ux * wz, cz = ux * wy - uy * wx;
    return cx * cx + cy * cy + cz * cz < 0.01 * 0.01;
}

bool NavPlanFlat(const NavVertex& a, const NavVertex& b, const NavVertex& c) {
    if (!NavFinite(a) || !NavFinite(b) || !NavFinite(c)) return false;
    const double area = (static_cast<double>(b.x) - a.x) * (static_cast<double>(c.y) - a.y) - (static_cast<double>(c.x) - a.x) * (static_cast<double>(b.y) - a.y);
    return std::fabs(area) < 0.01;
}

int NavWinding(const NavVertex& a, const NavVertex& b, const NavVertex& c) {
    const double area = (static_cast<double>(b.x) - a.x) * (static_cast<double>(c.y) - a.y) -
                        (static_cast<double>(c.x) - a.x) * (static_cast<double>(b.y) - a.y);
    return area > 0 ? 1 : area < 0 ? -1 : 0;
}

std::vector<size_t> NavTrianglesUsing(const NavMesh& m, const std::set<uint32_t>& vertices) {
    std::vector<size_t> out;
    for (size_t t = 0; t < m.triangles.size(); ++t) {
        const NavTriangle& tr = m.triangles[t];
        if (vertices.count(tr.v[0]) || vertices.count(tr.v[1]) || vertices.count(tr.v[2])) out.push_back(t);
    }
    return out;
}

bool NavCellRange(const NavMesh& m, double* xLo, double* xHi, double* yLo, double* yHi) {
    if (!m.exterior) return false;
    *xLo = 4096.0 * m.gridX, *xHi = *xLo + 4096.0;
    *yLo = 4096.0 * m.gridY, *yHi = *yLo + 4096.0;
    return true;
}

bool NavInCell(const NavMesh& m, const NavVertex& v) {
    double xl, xh, yl, yh;
    if (!NavCellRange(m, &xl, &xh, &yl, &yh)) return true;
    return v.x >= xl && v.x <= xh && v.y >= yl && v.y <= yh;
}

bool NavUsedBounds(const NavMesh& m, float lo[3], float hi[3]) {
    bool any = false;
    for (const NavTriangle& t : m.triangles) {
        for (int i = 0; i < 3; ++i) {
            if (t.v[i] >= m.vertices.size()) continue;
            const NavVertex& v = m.vertices[t.v[i]];
            const float c[3] = {v.x, v.y, v.z};
            for (int k = 0; k < 3; ++k) {
                if (!any || c[k] < lo[k]) lo[k] = c[k];
                if (!any || c[k] > hi[k]) hi[k] = c[k];
            }
            any = true;
        }
    }
    return any;
}

}  // namespace skqe::edit
