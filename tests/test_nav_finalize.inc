// finalize-navmesh: the Creation Kit's Finalize Cell done from plugin data. Synthetic worlds in a temporary data
// folder (a Skyrim.esm with a world, five exterior cells and an interior cell, navmeshes, doors and a NAVI record),
// an output plugin that holds nothing, and the op run on a cell; then the real Bethesda masters and the Creation Kit's
// own output where they are present.
//
// The test world (exterior cells are 4096 units wide; the navmeshes are quads of two triangles):
//
//   cell C (0, 0) 000100: navmesh 000800, v0 (3000,1000) v1 (4096,1000) v2 (4096,2000) v3 (3000,2000),
//                         t0 (v0 v1 v2) t1 (v0 v2 v3); t0's edge 1 (v1 v2) lies on the east border
//   cell E (1, 0) 000101: navmesh 000801, w0 (4096,2000) w1 (4096,1000) w2 (5000,1000) w3 (5000,2000),
//                         s0 (w0 w1 w2) s1 (w0 w2 w3); s0's edge 0 (w0 w1) lies on the west border
//
// The expected values are worked out by hand here (and by a small independent grid oracle), not by the code under test.

#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include "edit/nav_integrity.h"

namespace navfin_tests {

using namespace navgeom_tests;

const uint32_t kWorldId = 0x3C;

struct CellDef {
    uint32_t id;
    int x, y;
    std::vector<std::pair<uint32_t, Mesh>> navs;
    Bytes refs;      // temporary references (records)
    Bytes persist;   // persistent references (records)
};

Bytes Xclc(int x, int y) {
    Bytes b;
    U32(&b, static_cast<uint32_t>(x));
    U32(&b, static_cast<uint32_t>(y));
    U32(&b, 0);
    return b;
}

Bytes Navm(uint32_t id, const Mesh& m) { return Rec("NAVM", 0, id, Sub("NVNM", Nvnm(m))); }

Bytes ExtCell(const CellDef& c) {
    Bytes cell = Join({Sub("EDID", Str("Cell")), Sub("DATA", Bytes{0, 0}), Sub("XCLC", Xclc(c.x, c.y))});
    Bytes temp;
    for (const auto& n : c.navs) temp = Join({temp, Navm(n.first, n.second)});
    temp = Join({temp, c.refs});
    Bytes kids;
    if (!c.persist.empty()) kids = Join({kids, Group(c.id, 8, c.persist)});
    if (!temp.empty()) kids = Join({kids, Group(c.id, 9, temp)});
    Bytes out = Rec("CELL", 0, c.id, cell);
    if (!kids.empty()) out = Join({out, Group(c.id, 6, kids)});
    return out;
}

Bytes IntCell(uint32_t id, const std::vector<std::pair<uint32_t, Mesh>>& navs, const Bytes& refs) {
    Bytes cell = Join({Sub("EDID", Str("Interior")), Sub("DATA", Bytes{1, 0})});
    Bytes temp;
    for (const auto& n : navs) temp = Join({temp, Navm(n.first, n.second)});
    temp = Join({temp, refs});
    Bytes out = Rec("CELL", 0, id, cell);
    if (!temp.empty()) out = Join({out, Group(id, 6, Group(id, 9, temp))});
    return Group(Label("CELL"), 0, Group(0, 2, Group(0, 3, out)));
}

Bytes Wrld(const std::vector<CellDef>& cells, const Bytes& persistentCellRefs = {}) {
    Bytes pc = Join({Rec("CELL", 0x400, 0x000200, Join({Sub("EDID", Str("Persistent")), Sub("DATA", Bytes{0, 0}), Sub("XCLC", Xclc(0, 0))}))});
    if (!persistentCellRefs.empty()) pc = Join({pc, Group(0x000200, 6, Group(0x000200, 8, persistentCellRefs))});
    Bytes all;
    for (const CellDef& c : cells) all = Join({all, ExtCell(c)});
    Bytes kids = Join({pc, Group(0, 4, Group(0, 5, all))});
    return Group(Label("WRLD"), 0, Join({Rec("WRLD", 0, kWorldId, Sub("EDID", Str("Tamriel"))), Group(kWorldId, 1, kids)}));
}

// --- an independent oracle for the grid (doubles; exact for the power-of-two divisors the tests use) ---------------

bool TriHitsRect(const std::array<std::array<double, 2>, 3>& t, double x0, double y0, double x1, double y1) {
    // Separating axis test, touching counts as hitting.
    double tx0 = std::min({t[0][0], t[1][0], t[2][0]}), tx1 = std::max({t[0][0], t[1][0], t[2][0]});
    double ty0 = std::min({t[0][1], t[1][1], t[2][1]}), ty1 = std::max({t[0][1], t[1][1], t[2][1]});
    if (tx1 < x0 || tx0 > x1 || ty1 < y0 || ty0 > y1) return false;
    const double rx[4] = {x0, x1, x1, x0}, ry[4] = {y0, y0, y1, y1};
    for (int k = 0; k < 3; ++k) {
        const double ex = t[(k + 1) % 3][0] - t[k][0], ey = t[(k + 1) % 3][1] - t[k][1];
        const double nx = -ey, ny = ex;
        double tmin = 1e300, tmax = -1e300, rmin = 1e300, rmax = -1e300;
        for (int i = 0; i < 3; ++i) {
            const double d = nx * t[i][0] + ny * t[i][1];
            tmin = std::min(tmin, d), tmax = std::max(tmax, d);
        }
        for (int i = 0; i < 4; ++i) {
            const double d = nx * rx[i] + ny * ry[i];
            rmin = std::min(rmin, d), rmax = std::max(rmax, d);
        }
        if (tmax < rmin || rmax < tmin) return false;
    }
    return true;
}

void Regrid(Mesh& m) {
    double lo[3] = {1e300, 1e300, 1e300}, hi[3] = {-1e300, -1e300, -1e300};
    for (const Tri& t : m.tris)
        for (int k = 0; k < 3; ++k)
            for (int a = 0; a < 3; ++a) {
                lo[a] = std::min<double>(lo[a], m.verts[t.v[k]][a]);
                hi[a] = std::max<double>(hi[a], m.verts[t.v[k]][a]);
            }
    const size_t n = m.tris.size();
    const uint32_t d = n <= 16 ? 1 : static_cast<uint32_t>(std::min<size_t>(12, std::max<size_t>(2, n / 50 + 2)));
    m.divisor = d;
    m.gsx = static_cast<float>((hi[0] - lo[0]) / d);
    m.gsy = static_cast<float>((hi[1] - lo[1]) / d);
    for (int a = 0; a < 3; ++a) m.bmin[a] = static_cast<float>(lo[a]), m.bmax[a] = static_cast<float>(hi[a]);
    m.cells.assign(static_cast<size_t>(d) * d, {});
    for (size_t i = 0; i < n; ++i) {
        std::array<std::array<double, 2>, 3> t;
        for (int k = 0; k < 3; ++k) t[k] = {m.verts[m.tris[i].v[k]][0], m.verts[m.tris[i].v[k]][1]};
        for (uint32_t r = 0; r < d; ++r)
            for (uint32_t c = 0; c < d; ++c) {
                const double x0 = lo[0] + (hi[0] - lo[0]) * c / d, x1 = lo[0] + (hi[0] - lo[0]) * (c + 1) / d;
                const double y0 = lo[1] + (hi[1] - lo[1]) * r / d, y1 = lo[1] + (hi[1] - lo[1]) * (r + 1) / d;
                if (TriHitsRect(t, x0, y0, x1, y1)) m.cells[r * d + c].push_back(static_cast<uint16_t>(i));
            }
    }
}

// --- the test meshes ------------------------------------------------------------------------------------------------

Mesh CMesh() {
    Mesh m;
    m.world = kWorldId, m.gx = 0, m.gy = 0;
    m.verts = {{3000, 1000, 0}, {4096, 1000, 0}, {4096, 2000, 0}, {3000, 2000, 0}};
    m.tris = {{{0, 1, 2}, {kNone, kNone, 1}, 0}, {{0, 2, 3}, {0, kNone, kNone}, 0}};
    Regrid(m);
    return m;
}

Mesh EMesh() {
    Mesh m;
    m.world = kWorldId, m.gx = 1, m.gy = 0;
    m.verts = {{4096, 2000, 0}, {4096, 1000, 0}, {5000, 1000, 0}, {5000, 2000, 0}};
    m.tris = {{{0, 1, 2}, {kNone, kNone, 1}, 0}, {{0, 2, 3}, {0, kNone, kNone}, 0}};
    Regrid(m);
    return m;
}

// The portal between the two, as finalize leaves it: C's t0 edge 1 and E's s0 edge 0.
void Portal(Mesh* c, Mesh* e) {
    c->tris[0].n[1] = 0;
    c->tris[0].word |= 2;
    c->links.push_back({0, 0x00000801, 0});
    e->tris[0].n[0] = 0;
    e->tris[0].word |= 1;
    e->links.push_back({0, 0x00000800, 0});
}

// --- NAVI, written by hand ------------------------------------------------------------------------------------------

struct NviSpec {
    uint32_t nav;
    uint32_t flags = 0;
    std::vector<uint32_t> edge, pref;
    std::vector<std::pair<uint32_t, uint32_t>> doors;
    bool island = false;
    float box[6] = {0, 0, 0, 0, 0, 0};
};

Bytes Nvmi(const NviSpec& s, const Mesh& m) {
    Bytes b;
    U32(&b, s.nav);
    U32(&b, s.flags);
    float sx = 0, sy = 0, sz = 0;
    for (const auto& v : m.verts) sx += v[0], sy += v[1], sz += v[2];
    const float inv = 1.0f / static_cast<float>(m.verts.size());
    F32(&b, sx * inv), F32(&b, sy * inv), F32(&b, sz * inv);
    F32(&b, 0.0f);
    U32(&b, static_cast<uint32_t>(s.edge.size()));
    for (uint32_t e : s.edge) U32(&b, e);
    U32(&b, static_cast<uint32_t>(s.pref.size()));
    for (uint32_t e : s.pref) U32(&b, e);
    U32(&b, static_cast<uint32_t>(s.doors.size()));
    for (const auto& d : s.doors) U32(&b, d.first), U32(&b, d.second);
    b.push_back(s.island ? 1 : 0);
    if (s.island) {
        for (float f : s.box) F32(&b, f);
        U32(&b, 0);
        U32(&b, 0);
    }
    U32(&b, 0xA5E9A03C);
    U32(&b, m.world);
    if (m.world) {
        U16(&b, static_cast<uint16_t>(m.gy));
        U16(&b, static_cast<uint16_t>(m.gx));
    } else {
        U32(&b, m.cell);
    }
    return b;
}

Bytes Navi(const std::vector<Bytes>& entries, bool nvsi = false) {
    Bytes body = Sub("NVER", Bytes{12, 0, 0, 0});
    for (const Bytes& e : entries) body = Join({body, Sub("NVMI", e)});
    body = Join({body, Sub("NVPP", Bytes(8, 0))});
    if (nvsi) body = Join({body, Sub("NVSI", Bytes{0x8B, 0x2D, 0x03, 0x00})});
    return Group(Label("NAVI"), 0, Rec("NAVI", 0, 0x00012FB4, body));
}

struct NviRead {
    uint32_t nav = 0, flags = 0;
    std::vector<uint32_t> edge, pref;
    size_t doors = 0;
    bool island = false;
    float approx[3] = {0, 0, 0};
};

std::vector<NviRead> ReadNavi(const Bytes& file) {
    std::vector<NviRead> out;
    auto u32 = [](const Bytes& b, size_t p) { return static_cast<uint32_t>(b[p] | b[p + 1] << 8 | b[p + 2] << 16 | static_cast<uint32_t>(b[p + 3]) << 24); };
    for (const auto& sub : SubsOf(file, 0x00012FB4)) {
        if (sub.first != "NVMI") continue;
        const Bytes& b = sub.second;
        NviRead r;
        r.nav = u32(b, 0), r.flags = u32(b, 4);
        for (int k = 0; k < 3; ++k) {
            const uint32_t u = u32(b, 8 + 4 * k);
            std::memcpy(&r.approx[k], &u, 4);
        }
        size_t p = 24;
        const uint32_t ne = u32(b, p);
        p += 4;
        for (uint32_t i = 0; i < ne; ++i, p += 4) r.edge.push_back(u32(b, p));
        const uint32_t np = u32(b, p);
        p += 4;
        for (uint32_t i = 0; i < np; ++i, p += 4) r.pref.push_back(u32(b, p));
        r.doors = u32(b, p);
        p += 4 + 8 * r.doors;
        r.island = b[p] != 0;
        out.push_back(r);
    }
    return out;
}

const NviRead* NaviOf(const std::vector<NviRead>& v, uint32_t nav) {
    for (const NviRead& r : v)
        if (r.nav == nav) return &r;
    return nullptr;
}

// --- reading a result -------------------------------------------------------------------------------------------------

struct PNav {
    bool found = false;
    std::vector<std::array<float, 3>> v;
    struct T {
        int v[3], n[3];
        uint32_t flags;
    };
    std::vector<T> t;
    struct L {
        int type;
        std::string nav;
        int tri;
    };
    std::vector<L> links;
    struct D {
        int tri;
        std::string door;
    };
    std::vector<D> doors;
    std::vector<int> cover;
    int divisor = 0;
    double gsx = 0, gsy = 0, bmin[3] = {0, 0, 0}, bmax[3] = {0, 0, 0};
    std::vector<std::vector<int>> cells;
    Bytes raw;  // the NVNM as stored
};

PNav ReadNavRec(const Plugin& pl, const Record& rec) {
    PNav out;
    const Plugin* p = &pl;
    const Record* r = &rec;
    for (const Field& f : p->Fields(*r)) {
        if (f.sig != "NVNM" || f.value.kind() != Value::Kind::Map) continue;
        out.found = true;
        {
            std::vector<Plugin::RawSub> rs;
            if (p->RawSubrecords(*r, &rs))
                for (const auto& x : rs)
                    if (x.sig == "NVNM") out.raw = x.bytes;
        }
        const Value& nv = f.value;
        if (const Value* vs = nv.Find("vertices"))
            for (const Value& x : vs->Items()) out.v.push_back({static_cast<float>(Num(x.Find("x"))), static_cast<float>(Num(x.Find("y"))), static_cast<float>(Num(x.Find("z")))});
        if (const Value* ts = nv.Find("triangles"))
            for (const Value& x : ts->Items()) {
                PNav::T t;
                t.v[0] = static_cast<int>(Num(x.Find("v0"))), t.v[1] = static_cast<int>(Num(x.Find("v1"))), t.v[2] = static_cast<int>(Num(x.Find("v2")));
                t.n[0] = static_cast<int>(Num(x.Find("n01"))), t.n[1] = static_cast<int>(Num(x.Find("n12"))), t.n[2] = static_cast<int>(Num(x.Find("n20")));
                t.flags = static_cast<uint32_t>(Num(x.Find("flags")));
                out.t.push_back(t);
            }
        if (const Value* ls = nv.Find("edge_links"))
            for (const Value& x : ls->Items()) out.links.push_back({static_cast<int>(Num(x.Find("type"))), x.Find("navmesh") ? x.Find("navmesh")->AsString() : "", static_cast<int>(Num(x.Find("triangle")))});
        if (const Value* ds = nv.Find("door_links"))
            for (const Value& x : ds->Items()) out.doors.push_back({static_cast<int>(Num(x.Find("triangle"))), x.Find("door_ref") ? x.Find("door_ref")->AsString() : ""});
        out.cover = std::vector<int>();
        for (int64_t c : IntList(nv.Find("cover_triangles"))) out.cover.push_back(static_cast<int>(c));
        out.divisor = static_cast<int>(Num(nv.Find("divisor")));
        out.gsx = Num(nv.Find("grid_size_x")), out.gsy = Num(nv.Find("grid_size_y"));
        out.bmin[0] = Num(nv.Find("bounds_min_x")), out.bmin[1] = Num(nv.Find("bounds_min_y")), out.bmin[2] = Num(nv.Find("bounds_min_z"));
        out.bmax[0] = Num(nv.Find("bounds_max_x")), out.bmax[1] = Num(nv.Find("bounds_max_y")), out.bmax[2] = Num(nv.Find("bounds_max_z"));
        if (const Value* cs = nv.Find("cells"))
            for (const Value& c : cs->Items()) {
                std::vector<int> e;
                for (int64_t i : IntList(c.Find("cell_entries"))) e.push_back(static_cast<int>(i));
                out.cells.push_back(e);
            }
    }
    return out;
}

PNav ReadNav(const Bytes& file, uint32_t stored, const char* name = "Out.esp") {
    std::string err;
    auto p = Plugin::FromMemory(file.data(), file.size(), name, g_catalog, &err);
    if (!p) return PNav();
    const Record* r = p->Find(stored);
    return r ? ReadNavRec(*p, *r) : PNav();
}

std::vector<std::vector<int>> CellsOf(const Mesh& m) {
    std::vector<std::vector<int>> out;
    for (const auto& c : m.cells) out.push_back(std::vector<int>(c.begin(), c.end()));
    return out;
}

// A refr: base, XTEL to a partner at a position, and its position.
Bytes Door(uint32_t id, uint32_t partner, float px, float py, float pz, const Bytes& xndp = {}) {
    Bytes x;
    U32(&x, partner);
    F32(&x, px), F32(&x, py), F32(&x, pz);
    for (int i = 0; i < 3; ++i) F32(&x, 0.0f);
    x.push_back(0), x.push_back(0), x.push_back(0), x.push_back(0);
    Bytes data(24, 0);
    Bytes body = Join({Sub("NAME", Bytes{0x00, 0x09, 0x00, 0x00}), Sub("XTEL", x)});
    if (!xndp.empty()) body = Join({body, Sub("XNDP", xndp)});
    body = Join({body, Sub("DATA", data)});
    return Rec("REFR", 0, id, body);
}

Bytes Xndp(uint32_t nav, uint16_t tri) {
    Bytes b;
    U32(&b, nav);
    U16(&b, tri);
    U16(&b, 0);
    return b;
}

struct XndpRead {
    bool has = false;
    uint32_t nav = 0;
    int tri = -1;
};
XndpRead XndpOf(const Bytes& file, uint32_t id) {
    XndpRead r;
    const Bytes b = BytesOf(file, id, "XNDP");
    if (b.size() >= 6) {
        r.has = true;
        r.nav = static_cast<uint32_t>(b[0] | b[1] << 8 | b[2] << 16 | static_cast<uint32_t>(b[3]) << 24);
        r.tri = b[4] | b[5] << 8;
    }
    return r;
}

// --- the data folder and the editor -----------------------------------------------------------------------------------

struct Sky {
    std::filesystem::path dir;
    bool nvsi = false;  // the NAVI holds an NVSI
    explicit Sky(const wchar_t* name) {
        dir = TestTemp() / name;
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir);
    }
    ~Sky() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
    void Master(const std::vector<CellDef>& cells, const std::vector<Bytes>& nvmi, const Bytes& intCell = {}, const Bytes& persistRefs = {}, bool noNavi = false) {
        Bytes groups = Join({noNavi ? Bytes{} : Navi(nvmi, nvsi), Wrld(cells, persistRefs), intCell});
        WriteStub(dir / L"Skyrim.esm", 1, {}, groups);
    }
};

struct Run {
    Bytes in;
    std::unique_ptr<Fixture> f;
    OpResult r;
    Run(Sky& sky, const char* opJson, std::initializer_list<const char*> masters = {"Skyrim.esm"}) {
        in = PluginWith(0, 0x900, Bytes{}, masters);
        f = std::make_unique<Fixture>(in, "Out.esp");
        f->ed->SetDataFolder(sky.dir.wstring());
        r = f->ed->Apply(Op(opJson));
    }
    Bytes Out() { return f->Out(); }
};

const char* const kRunC = R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100"})";

bool HasRec(const Bytes& file, uint32_t id) {
    std::string err;
    auto p = Plugin::FromMemory(file.data(), file.size(), "Out.esp", g_catalog, &err);
    return p && p->Find(id) != nullptr;
}

// --- portals ---------------------------------------------------------------------------------------------------------

// Two navmeshes whose border edges meet are linked both ways; the info entries and the grids follow.
void TestFinPortals() {
    Sky sky(L"skqeedit_fin1");
    Mesh c = CMesh(), e = EMesh();
    sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x800}, c), Nvmi({0x801}, e)});
    Run run(sky, kRunC);
    CHECK(run.r.ok);
    if (!run.r.ok) printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
    Bytes out = run.Out();
    PNav pc = ReadNav(out, 0x800), pe = ReadNav(out, 0x801);
    CHECK(pc.found && pe.found);
    if (!pc.found || !pe.found) return;
    CHECK(pc.links.size() == 1 && pc.links[0].type == 0 && pc.links[0].nav == "Skyrim.esm:000801" && pc.links[0].tri == 0);
    CHECK((pc.t[0].flags & 2) == 2 && pc.t[0].n[1] == 0);
    CHECK(pe.links.size() == 1 && pe.links[0].type == 0 && pe.links[0].nav == "Skyrim.esm:000800" && pe.links[0].tri == 0);
    CHECK((pe.t[0].flags & 1) == 1 && pe.t[0].n[0] == 0);
    // Nothing else of the navmeshes moved.
    CHECK(pc.v.size() == 4 && pc.t.size() == 2 && pe.v.size() == 4 && pe.t.size() == 2);
    CHECK(pc.t[1].n[0] == 0 && pc.t[0].n[2] == 1);
    // The info entries name each other; the cell is of one navmesh each, so no bounds.
    std::vector<NviRead> navi = ReadNavi(out);
    const NviRead* ic = NaviOf(navi, 0x800);
    const NviRead* ie = NaviOf(navi, 0x801);
    CHECK(ic && ie);
    if (ic && ie) {
        CHECK(ic->edge == std::vector<uint32_t>{0x801} && ic->pref.empty() && !ic->island);
        CHECK(ie->edge == std::vector<uint32_t>{0x800} && ie->pref.empty() && !ie->island);
        CHECK(ic->approx[0] == 3548.0f && ic->approx[1] == 1500.0f && ic->approx[2] == 0.0f);
    }
    // The overrides came with their cells and the master; the report says what happened.
    CHECK(HasRec(out, 0x100) && HasRec(out, 0x101) && HasRec(out, 0x12FB4));
    CHECK(run.f->ed->masters() == std::vector<std::string>{"Skyrim.esm"});
    // The neighbour finalized next finds everything as finalize leaves it: the plugin does not change.
    OpResult next = run.f->ed->Apply(Op(R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000101"})"));
    CHECK(next.ok && Same(run.Out(), out));
    Value rep;
    std::string err;
    CHECK(ParseJson(ResultJson(run.r), &rep, &err) && rep.Find("finalize") && rep.Find("finalize")->Find("navmeshes_changed") &&
          rep.Find("finalize")->Find("navmeshes_changed")->Items().size() == 2);
}

// Portals are made only from matching edges: tolerance 16 across the border and 64 up, strict, and 8 for the band.
void TestFinTolerances() {
    auto run = [&](float dy, float dz, float dx) {
        Sky sky(L"skqeedit_fin2");
        Mesh c = CMesh(), e = EMesh();
        e.verts[1] = {4096 + dx, 1000 + dy, dz};  // w1 is where C's v1 is, moved
        Regrid(e);
        sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x800}, c), Nvmi({0x801}, e)});
        Run r(sky, kRunC);
        PNav pc = ReadNav(r.Out(), 0x800);
        return r.r.ok ? (pc.found ? pc.links.size() : static_cast<size_t>(0)) : static_cast<size_t>(99);
    };
    CHECK(run(0, 0, 0) == 1);
    CHECK(run(15.5f, 0, 0) == 1);   // 15.5 apart in y: inside 16
    CHECK(run(0, 63.5f, 0) == 1);   // 63.5 up: inside 64
    CHECK(run(16.0f, 0, 0) == 0);   // exactly 16: strict, no portal
    CHECK(run(0, 64.0f, 0) == 0);   // exactly 64: strict
    CHECK(run(0, 0, 7.5f) == 1);    // 7.5 inside the 8 band (the edge is still taken)
    CHECK(run(0, 0, 8.0f) == 0);    // 8 is out of the band: no border edge on that side
}

// A stale portal (wrong target triangle), one held by the neighbour with nothing back, and the order of the table:
// ledge links stay, the portal comes last.
void TestFinStrip() {
    Sky sky(L"skqeedit_fin3");
    Mesh c = CMesh(), e = EMesh();
    // C holds a ledge link (type 1) between two stale portals to E; E holds a one-way portal into C's triangle 1.
    c.links = {{0, 0x00000801, 1}, {1, 0x00000900, 0}, {0, 0x00000801, 1}};
    c.tris[0].word |= 2;  // t0 edge 1 -> entry 0
    c.tris[0].n[1] = 0;
    c.tris[1].word |= 4;  // t1 edge 2 -> entry 1 (the ledge link)
    c.tris[1].n[2] = 1;
    c.tris[1].word |= 2;  // t1 edge 1 -> entry 2
    c.tris[1].n[1] = 2;
    e.links = {{0, 0x00000800, 1}};
    e.tris[0].word |= 1;
    e.tris[0].n[0] = 0;
    sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x800}, c), Nvmi({0x801}, e)});
    Run run(sky, kRunC);
    CHECK(run.r.ok);
    Bytes out = run.Out();
    PNav pc = ReadNav(out, 0x800), pe = ReadNav(out, 0x801);
    CHECK(pc.found && pe.found && pc.t.size() == 2);
    if (!pc.found || !pe.found || pc.t.size() != 2) return;
    // Stripped by scanning up the table and testing what moves into a freed slot again: [P P L P] -> [L]; then the portal is appended.
    CHECK(pc.links.size() == 2 && pc.links[0].type == 1 && pc.links[0].nav == "Skyrim.esm:000900" && pc.links[1].type == 0 && pc.links[1].nav == "Skyrim.esm:000801" && pc.links[1].tri == 0);
    CHECK(pc.t[1].n[1] == 0xFFFF && (pc.t[1].flags & 2) == 0);  // t1's stale link bit is cleared and the edge open
    CHECK((pc.t[1].flags & 4) == 4 && pc.t[1].n[2] == 0);        // the ledge link moved to slot 0 and its edge follows
    CHECK((pc.t[0].flags & 2) == 2 && pc.t[0].n[1] == 1);        // t0's edge now holds the second entry
    CHECK(pe.links.size() == 1 && pe.links[0].nav == "Skyrim.esm:000800" && pe.links[0].tri == 0);
}

// A portal the neighbour holds with nothing back from this cell is a one-way leftover: removed, reported, and the real one made.
void TestFinOneWay() {
    Sky sky(L"skqeedit_fin3b");
    Mesh c = CMesh(), e = EMesh();
    e.links = {{0, 0x00000800, 1}};
    e.tris[0].word |= 1;
    e.tris[0].n[0] = 0;
    sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x800}, c), Nvmi({0x801, 0, {0x800}}, e)});
    Run run(sky, kRunC);
    CHECK(run.r.ok);
    Value rep;
    std::string err;
    ParseJson(ResultJson(run.r), &rep, &err);
    const Value* ow = rep.Find("finalize") ? rep.Find("finalize")->Find("one_way_links_cleaned") : nullptr;
    CHECK(ow && ow->Items().size() == 1 && ow->Items()[0].Find("holder") && ow->Items()[0].Find("holder")->AsString() == "Skyrim.esm:000801");
    PNav pe = ReadNav(run.Out(), 0x801);
    CHECK(pe.found && pe.links.size() == 1 && pe.links[0].tri == 0);
}

// A table that only comes out in another order is kept as it was: nothing is written.
void TestFinOrderOnly() {
    Sky sky(L"skqeedit_fin4");
    Mesh c = CMesh(), e = EMesh();
    Portal(&c, &e);
    // E's table: the portal first, then a ledge link. Finalize would strip the portal (the ledge link moves up) and add it last.
    e.links = {{0, 0x00000800, 0}, {1, 0x00000900, 0}};
    e.tris[1].word |= 2;
    e.tris[1].n[1] = 1;
    sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x800, 0, {0x801}}, c), Nvmi({0x801, 0, {0x800}}, e)});
    Run run(sky, kRunC);
    CHECK(run.r.ok);
    CHECK(Same(run.Out(), run.in));
    Value rep;
    std::string err;
    ParseJson(ResultJson(run.r), &rep, &err);
    const Value* kept = rep.Find("finalize") ? rep.Find("finalize")->Find("link_order_only_kept_as_was") : nullptr;
    CHECK(kept && kept->Items().size() == 1 && kept->Items()[0].AsString() == "Skyrim.esm:000801");
}

// Everything already as finalize leaves it: nothing is written, the output plugin is the input.
void TestFinNothingChanged() {
    Sky sky(L"skqeedit_fin5");
    Mesh c = CMesh(), e = EMesh();
    Portal(&c, &e);
    sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x800, 0, {0x801}}, c), Nvmi({0x801, 0, {0x800}}, e)});
    Run run(sky, kRunC);
    CHECK(run.r.ok);
    CHECK(Same(run.Out(), run.in));
    CHECK(!run.r.changes.empty() && run.r.changes[0].what == "unchanged");
    // Run twice: still nothing.
    OpResult again = run.f->ed->Apply(Op(kRunC));
    CHECK(again.ok && Same(run.Out(), run.in));
    // plan: true reports what would change and writes nothing, even where there is something to do.
    Sky sky2(L"skqeedit_fin5b");
    Mesh c2 = CMesh(), e2 = EMesh();
    sky2.Master({{0x100, 0, 0, {{0x800, c2}}, {}, {}}, {0x101, 1, 0, {{0x801, e2}}, {}, {}}}, {Nvmi({0x800}, c2), Nvmi({0x801}, e2)});
    Run plan(sky2, R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100","plan":true})");
    CHECK(plan.r.ok && Same(plan.Out(), plan.in));
    Value rep;
    std::string err;
    ParseJson(ResultJson(plan.r), &rep, &err);
    const Value* ch = rep.Find("finalize") ? rep.Find("finalize")->Find("navmeshes_changed") : nullptr;
    CHECK(ch && ch->Items().size() == 2);
}

// --- T-junctions -----------------------------------------------------------------------------------------------------

// E has a vertex in the middle of the border edge: C's edge is split there first (a question), then both halves match.
void TestFinSplit() {
    Sky sky(L"skqeedit_fin6");
    Mesh c = CMesh(), e;
    e.world = kWorldId, e.gx = 1, e.gy = 0;
    e.verts = {{4096, 2000, 0}, {4096, 1500, 0}, {4096, 1000, 0}, {5000, 1500, 0}};
    e.tris = {{{0, 1, 3}, {kNone, kNone, 1}, 0}, {{1, 2, 3}, {kNone, kNone, 0}, 0}};
    // s0 (w0 w1 w3) edge 1 (w1 w3) meets s1 (w1 w2 w3) edge 2 (w3 w1).
    e.tris[0].n[1] = 1;
    e.tris[0].n[2] = kNone;
    e.tris[1].n[2] = 0;
    e.tris[1].n[0] = kNone;
    Regrid(e);
    sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x800}, c), Nvmi({0x801}, e)});
    // Asked by default: nothing is written.
    Run asked(sky, kRunC);
    CHECK(!asked.r.ok && asked.r.code == "split_tjunction" && asked.r.confirm == "split_tjunction" && Same(asked.Out(), asked.in));
    CHECK(asked.r.message.find("(4096, 1500, 0)") != std::string::npos);
    // no: not split, so the long edge has no partner and gets no portal.
    Run no(sky, R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100","split-tjunctions":"no"})");
    CHECK(no.r.ok);
    PNav n0 = ReadNav(no.Out(), 0x800);
    CHECK(!n0.found || n0.links.empty());
    // yes (or the confirmed question): split, with the new vertex last and the first new triangle appended.
    for (const char* json : {R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100","split-tjunctions":"yes"})", R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100","confirm":["split_tjunction"]})"}) {
        Run yes(sky, json);
        CHECK(yes.r.ok);
        if (!yes.r.ok) printf("  %s: %s\n", yes.r.code.c_str(), yes.r.message.c_str());
        PNav pc = ReadNav(yes.Out(), 0x800);
        CHECK(pc.found && pc.v.size() == 5 && pc.t.size() == 3);
        if (!pc.found || pc.v.size() != 5 || pc.t.size() != 3) continue;
        CHECK(pc.v[4] == (std::array<float, 3>{4096, 1500, 0}));
        // (q, o, a0) = (v4 v0 v1) is appended as triangle 2; (a1, o, q) = (v2 v0 v4) takes the old triangle's place.
        CHECK(pc.t[2].v[0] == 4 && pc.t[2].v[1] == 0 && pc.t[2].v[2] == 1);
        CHECK(pc.t[0].v[0] == 2 && pc.t[0].v[1] == 0 && pc.t[0].v[2] == 4);
        // Wired to each other and to the old neighbour.
        CHECK(pc.t[2].n[0] == 0 && pc.t[0].n[1] == 2);
        CHECK(pc.t[0].n[0] == 1 && pc.t[1].n[0] == 0);
        CHECK(pc.t[2].n[1] == 0xFFFF);
        // Each half has its portal: C's triangle 0 edge 2 (v4 v2, the upper half) and triangle 2 edge 2 (v1 v4, the lower).
        CHECK(pc.links.size() == 2);
        CHECK((pc.t[0].flags & 4) == 4 && (pc.t[2].flags & 4) == 4);
        if (pc.links.size() == 2) {
            const int a = pc.t[0].n[2], b = pc.t[2].n[2];
            CHECK(a >= 0 && a < 2 && b >= 0 && b < 2 && a != b);
            if (a >= 0 && a < 2 && b >= 0 && b < 2) {
                CHECK(pc.links[a].nav == "Skyrim.esm:000801" && pc.links[a].tri == 0);  // the upper half meets s0 (w0 w1)
                CHECK(pc.links[b].nav == "Skyrim.esm:000801" && pc.links[b].tri == 1);  // the lower half meets s1 (w1 w2)
            }
        }
        // C's grid covers the new triangle; both navmeshes changed.
        CHECK(HasRec(yes.Out(), 0x800) && HasRec(yes.Out(), 0x801));
    }
}

// --- doors -----------------------------------------------------------------------------------------------------------

// A door whose partner's marker lies on a triangle of the cell gets a door link, the 0x400 flag and an XNDP; a stale
// link and XNDP go; a marker on no navmesh is reported.
void TestFinDoors() {
    Sky sky(L"skqeedit_fin7");
    Mesh c = CMesh(), e = EMesh();
    Portal(&c, &e);
    // D (000A00) sits in C's cell; its partner P (000A01) in E's cell holds XTEL to D with the position of D's marker.
    const Bytes d = Door(0x00000A00, 0x00000A01, 50000, 50000, 0);
    const Bytes p = Door(0x00000A01, 0x00000A00, 3900, 1200, 5);
    // A stale door link on t1 and an XNDP pointing at it, for a door (000A02) whose marker is gone.
    Mesh cs = c;
    cs.doors = {{1, 3834344435u, 0x00000A02}};
    cs.tris[1].word |= 0x400;
    const Bytes stale = Door(0x00000A02, 0, 0, 0, 0, Xndp(0x800, 1));
    sky.Master({{0x100, 0, 0, {{0x800, cs}}, Join({d, stale}), {}}, {0x101, 1, 0, {{0x801, e}}, p, {}}}, {Nvmi({0x800, 0, {0x801}, {}, {{3834344435u, 0x0A02}}}, cs), Nvmi({0x801, 0, {0x800}}, e)});
    Run run(sky, kRunC);
    CHECK(run.r.ok);
    if (!run.r.ok) printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
    Bytes out = run.Out();
    PNav pc = ReadNav(out, 0x800);
    CHECK(pc.found);
    if (!pc.found) return;
    CHECK(pc.doors.size() == 1 && pc.doors[0].tri == 0 && pc.doors[0].door == "Skyrim.esm:000A00");
    CHECK((pc.t[0].flags & 0x400) == 0x400 && (pc.t[1].flags & 0x400) == 0);
    XndpRead x = XndpOf(out, 0x00000A00);
    CHECK(x.has && x.nav == 0x800 && x.tri == 0);
    Bytes xb = BytesOf(out, 0x00000A00, "XNDP");
    CHECK(xb.size() == 8 && xb[6] == 0 && xb[7] == 0);  // the pad bytes are zero
    CHECK(!XndpOf(out, 0x00000A02).has);
    // The info entry lists the door.
    const auto naviOut = ReadNavi(out);
    const NviRead* ic = NaviOf(naviOut, 0x800);
    CHECK(ic && ic->doors == 1);
    // A marker that lies on no navmesh: no link, no XNDP, a warning.
    Sky sky2(L"skqeedit_fin7b");
    const Bytes p2 = Door(0x00000A01, 0x00000A00, 3900, 1200, 500);  // 495 above the surface: out of the 180 limit
    sky2.Master({{0x100, 0, 0, {{0x800, c}}, d, {}}, {0x101, 1, 0, {{0x801, e}}, p2, {}}}, {Nvmi({0x800, 0, {0x801}}, c), Nvmi({0x801, 0, {0x800}}, e)});
    Run none(sky2, kRunC);
    CHECK(none.r.ok);
    bool warned = false;
    for (const auto& w : none.r.warnings) warned = warned || w.find("not on a navmesh") != std::string::npos;
    CHECK(warned);
    CHECK(Same(none.Out(), none.in));
    // The XNDP goes with the door link that named it: with no link in the tables the door keeps its XNDP (nothing is written) ...
    Sky sky3(L"skqeedit_fin7c");
    const Bytes dx = Door(0x00000A00, 0x00000A01, 50000, 50000, 0, Xndp(0x800, 1));
    sky3.Master({{0x100, 0, 0, {{0x800, c}}, dx, {}}, {0x101, 1, 0, {{0x801, e}}, p2, {}}}, {Nvmi({0x800, 0, {0x801}}, c), Nvmi({0x801, 0, {0x800}}, e)});
    Run kept(sky3, kRunC);
    CHECK(kept.r.ok && Same(kept.Out(), kept.in));
    // ... and with a link in a table the XNDP is removed with it.
    Sky sky4(L"skqeedit_fin7d");
    Mesh cl = c;
    cl.doors = {{1, 3834344435u, 0x00000A00}};
    cl.tris[1].word |= 0x400;
    sky4.Master({{0x100, 0, 0, {{0x800, cl}}, dx, {}}, {0x101, 1, 0, {{0x801, e}}, p2, {}}}, {Nvmi({0x800, 0, {0x801}, {}, {{3834344435u, 0x0A00}}}, cl), Nvmi({0x801, 0, {0x800}}, e)});
    Run gone(sky4, kRunC);
    CHECK(gone.r.ok && !XndpOf(gone.Out(), 0x00000A00).has);
}

// The marker's grid cell decides which cell a door belongs to (not the door's own position); within -64 and +180 of the surface.
void TestFinDoorHeights() {
    auto xndpFor = [&](float z) {
        Sky sky(L"skqeedit_fin8");
        Mesh c = CMesh(), e = EMesh();
        Portal(&c, &e);
        const Bytes d = Door(0x00000A00, 0x00000A01, 50000, 50000, 0);
        const Bytes p = Door(0x00000A01, 0x00000A00, 3900, 1200, z);
        sky.Master({{0x100, 0, 0, {{0x800, c}}, d, {}}, {0x101, 1, 0, {{0x801, e}}, p, {}}}, {Nvmi({0x800, 0, {0x801}}, c), Nvmi({0x801, 0, {0x800}}, e)});
        Run run(sky, kRunC);
        return run.r.ok && XndpOf(run.Out(), 0x00000A00).has;
    };
    CHECK(xndpFor(179.0f));
    CHECK(!xndpFor(181.0f));
    CHECK(xndpFor(-63.0f));
    CHECK(!xndpFor(-65.0f));
    // The window is -64 < dz <= 180: 180 is in, -64 is out.
    CHECK(xndpFor(180.0f));
    CHECK(!xndpFor(-64.0f));
    CHECK(xndpFor(-63.99f));
}

// An interior cell: no portals, doors by their own cell.
void TestFinInterior() {
    Sky sky(L"skqeedit_fin9");
    Mesh m;
    m.world = 0, m.cell = 0x00000300;
    m.verts = {{0, 0, 0}, {1000, 0, 0}, {1000, 1000, 0}, {0, 1000, 0}};
    m.tris = {{{0, 1, 2}, {kNone, kNone, 1}, 0}, {{0, 2, 3}, {0, kNone, kNone}, 0}};
    Regrid(m);
    const Bytes d = Door(0x00000A10, 0x00000A11, 50000, 50000, 0);
    const Bytes p = Door(0x00000A11, 0x00000A10, 800, 300, 0);
    Mesh c = CMesh();
    sky.Master({{0x100, 0, 0, {{0x800, c}}, p, {}}}, {Nvmi({0x800}, c), Nvmi({0x802}, m)}, IntCell(0x300, {{0x802, m}}, d));
    Run run(sky, R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000300"})");
    CHECK(run.r.ok);
    if (!run.r.ok) printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
    Bytes out = run.Out();
    PNav pm = ReadNav(out, 0x802);
    CHECK(pm.found && pm.links.empty() && pm.doors.size() == 1 && pm.doors[0].door == "Skyrim.esm:000A10" && pm.doors[0].tri == 0);
    CHECK(XndpOf(out, 0x00000A10).has && XndpOf(out, 0x00000A10).nav == 0x802);
    // The exterior cell's navmesh was not touched.
    CHECK(!HasRec(out, 0x800));
    // Finalized already: nothing more.
    Sky sky2(L"skqeedit_fin9b");
    Mesh m2 = m;
    m2.doors = {{0, 3834344435u, 0x00000A10}};
    m2.tris[0].word |= 0x400;
    const Bytes d2 = Door(0x00000A10, 0x00000A11, 50000, 50000, 0, Xndp(0x802, 0));
    sky2.Master({{0x100, 0, 0, {{0x800, c}}, p, {}}}, {Nvmi({0x800}, c), Nvmi({0x802, 0, {}, {}, {{3834344435u, 0x0A10}}}, m2)}, IntCell(0x300, {{0x802, m2}}, d2));
    Run again(sky2, R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000300"})");
    CHECK(again.r.ok && Same(again.Out(), again.in));
}

// --- the triangle grid -------------------------------------------------------------------------------------------------

// 20 triangles: divisor 2; every cell lists the triangles that overlap it, ascending.
void TestFinGrid() {
    Sky sky(L"skqeedit_fin10");
    Mesh m;
    m.world = kWorldId, m.gx = 0, m.gy = 0;
    const float xs[6] = {0, 700, 1500, 2500, 3300, 4096}, ys[3] = {0, 900, 2000};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 6; ++c) m.verts.push_back({xs[c], ys[r], 0});
    for (int r = 0; r < 2; ++r)
        for (int c = 0; c < 5; ++c) {
            const uint16_t a = static_cast<uint16_t>(r * 6 + c), b = static_cast<uint16_t>(a + 1), d = static_cast<uint16_t>(a + 6), e = static_cast<uint16_t>(d + 1);
            m.tris.push_back({{a, b, e}, {kNone, kNone, kNone}, 0});
            m.tris.push_back({{a, e, d}, {kNone, kNone, kNone}, 0});
        }
    // The stored grid is wrong (one cell).
    m.divisor = 1, m.gsx = 4096, m.gsy = 2000;
    m.bmin[0] = 0, m.bmin[1] = 0, m.bmax[0] = 4096, m.bmax[1] = 2000;
    m.cells = {{0, 1, 2}};
    Mesh want = m;
    Regrid(want);
    CHECK(want.divisor == 2 && want.cells.size() == 4);
    sky.Master({{0x100, 0, 0, {{0x800, m}}, {}, {}}}, {Nvmi({0x800}, m)});
    Run run(sky, kRunC);
    CHECK(run.r.ok);
    PNav pm = ReadNav(run.Out(), 0x800);
    CHECK(pm.found && pm.divisor == 2 && pm.cells == CellsOf(want));
    Bytes nv = BytesOf(run.Out(), 0x800, "NVNM");
    // The header: divisor and the cell size (half the range), the bounds.
    CHECK(pm.found && pm.t.size() == 20);
    // safe: the same where nothing touches a cell edge.
    Run safe(sky, R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100","grid":"safe"})");
    PNav ps = ReadNav(safe.Out(), 0x800);
    CHECK(safe.r.ok && ps.found && ps.cells == CellsOf(want));
    CHECK(Refused(PluginWith(0, 0x900, Bytes{}), R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100","grid":"nope"})", "bad_op"));
}

// A navmesh of two unjoined pieces is reported, never split into new navmeshes.
void TestFinParts() {
    Sky sky(L"skqeedit_fin16");
    Mesh m;
    m.world = kWorldId, m.gx = 0, m.gy = 0;
    m.verts = {{100, 100, 0}, {1000, 100, 0}, {1000, 1000, 0}, {100, 1000, 0}, {2000, 100, 0}, {3000, 100, 0}, {3000, 1000, 0}, {2000, 1000, 0}};
    m.tris = {{{0, 1, 2}, {kNone, kNone, 1}, 0}, {{0, 2, 3}, {0, kNone, kNone}, 0}, {{4, 5, 6}, {kNone, kNone, 3}, 0}, {{4, 6, 7}, {2, kNone, kNone}, 0}};
    Regrid(m);
    sky.Master({{0x100, 0, 0, {{0x800, m}}, {}, {}}}, {Nvmi({0x800}, m)});
    Run run(sky, kRunC);
    CHECK(run.r.ok && Same(run.Out(), run.in));
    Value rep;
    std::string err;
    ParseJson(ResultJson(run.r), &rep, &err);
    const Value* isl = rep.Find("finalize") ? rep.Find("finalize")->Find("disconnected_parts") : nullptr;
    CHECK(isl && isl->Items().size() == 1 && isl->Items()[0].Find("pieces") && Num(isl->Items()[0].Find("pieces")) == 2);
    bool warned = false;
    for (const auto& w : run.r.warnings) warned = warned || w.find("more than one disconnected part") != std::string::npos;
    CHECK(!warned);  // multi-part navmeshes are ignored by the ops: data in the report, no warning
    // The report says what the Creation Kit makes of the second piece: a new navmesh with its triangles (original indices, in order)
    // and the vertices they use in order of first use; the first piece (the one with triangle 0) stays.
    const Value& i0 = isl->Items()[0];
    const Value* stays = i0.Find("stays");
    const Value* nn = i0.Find("new_navmeshes");
    CHECK(stays && stays->Find("triangles") && stays->Find("triangles")->Items().size() == 2 && nn && nn->Items().size() == 1);
    if (nn && nn->Items().size() == 1) {
        const Value& n0 = nn->Items()[0];
        CHECK(n0.Find("triangles") && n0.Find("triangles")->Items().size() == 2 && Num(&n0.Find("triangles")->Items()[0]) == 2 && Num(&n0.Find("triangles")->Items()[1]) == 3);
        CHECK(n0.Find("vertices") && n0.Find("vertices")->Items().size() == 4 && Num(&n0.Find("vertices")->Items()[0]) == 4);
        CHECK(n0.Find("new_object_id") && n0.Find("new_object_id")->AsString().find("0x5100") != std::string::npos);
    }
    // Pieces are triangles joined by shared vertex pairs, not by neighbour slots: a slot that names nothing leaves one piece when the
    // vertices are shared, and a slot that names a triangle with no shared edge does not join.
    Sky sky2(L"skqeedit_fin16b");
    Mesh one = CMesh();
    one.tris[0].n[2] = kNone;
    Regrid(one);
    sky2.Master({{0x100, 0, 0, {{0x800, one}}, {}, {}}}, {Nvmi({0x800}, one)});
    Run run2(sky2, kRunC);
    Value rep2;
    ParseJson(ResultJson(run2.r), &rep2, &err);
    const Value* isl2 = rep2.Find("finalize") ? rep2.Find("finalize")->Find("disconnected_parts") : nullptr;
    CHECK(run2.r.ok && (!isl2 || isl2->Items().empty()));
    Sky sky3(L"skqeedit_fin16c");
    Mesh sep = CMesh();
    sep.verts.push_back({3200, 1000, 0});  // a copy of v1 and v2 for t1: it shares only v0 with t0, and the slots still join them
    sep.verts.push_back({3200, 2000, 0});
    sep.tris[1].v[1] = 4, sep.tris[1].v[2] = 5;
    Regrid(sep);
    sky3.Master({{0x100, 0, 0, {{0x800, sep}}, {}, {}}}, {Nvmi({0x800}, sep)});
    Run run3(sky3, kRunC);
    Value rep3;
    ParseJson(ResultJson(run3.r), &rep3, &err);
    const Value* isl3 = rep3.Find("finalize") ? rep3.Find("finalize")->Find("disconnected_parts") : nullptr;
    CHECK(run3.r.ok && isl3 && isl3->Items().size() == 1 && Num(isl3->Items()[0].Find("pieces")) == 2);
}

// --- the info map and its bounds -------------------------------------------------------------------------------------

// Two navmeshes in one cell that do not overlap: the first gets a box-only island entry, the last none.
void TestFinBounds() {
    Sky sky(L"skqeedit_fin11");
    Mesh c = CMesh(), e = EMesh();
    Mesh c2;
    c2.world = kWorldId, c2.gx = 0, c2.gy = 0;
    c2.verts = {{100, 100, 0}, {1000, 100, 0}, {1000, 1000, 0}, {100, 1000, 0}};
    c2.tris = {{{0, 1, 2}, {kNone, kNone, 1}, 0}, {{0, 2, 3}, {0, kNone, kNone}, 0}};
    Regrid(c2);
    sky.Master({{0x100, 0, 0, {{0x800, c}, {0x802, c2}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x800}, c), Nvmi({0x801}, e), Nvmi({0x802}, c2)});
    Run run(sky, kRunC);
    CHECK(run.r.ok);
    std::vector<NviRead> navi = ReadNavi(run.Out());
    const NviRead* a = NaviOf(navi, 0x800);
    const NviRead* b = NaviOf(navi, 0x802);
    CHECK(a && a->island && (a->flags & 0x20) == 0x20);
    CHECK(!b);  // the last navmesh has no bounds, as its entry had none: not rewritten
    // The info of a navmesh that had bounds and is now last loses them.
    Sky sky2(L"skqeedit_fin11b");
    sky2.Master({{0x100, 0, 0, {{0x800, c}, {0x802, c2}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}},
                 {Nvmi({0x800, 0x20, {}, {}, {}, true, {3000, 1000, 0, 4096, 2000, 0}}, c), Nvmi({0x801}, e), Nvmi({0x802, 0x20, {}, {}, {}, true, {100, 100, 0, 1000, 1000, 0}}, c2)});
    Run run2(sky2, kRunC);
    CHECK(run2.r.ok);
    navi = ReadNavi(run2.Out());
    const NviRead* b2 = NaviOf(navi, 0x802);
    CHECK(b2 && !b2->island && (b2->flags & 0x20) == 0);
}

// The cell's navmeshes get their entries even where nothing about the geometry changed, when the entry is stale.
void TestFinInfoStale() {
    Sky sky(L"skqeedit_fin12");
    Mesh c = CMesh(), e = EMesh();
    Portal(&c, &e);
    // The stored entries are those of the geometry shifted by one (a stale position average), and E's lacks the link back.
    Mesh old = c;
    old.verts[0][0] = 2996;
    sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x800, 0, {0x801}}, old), Nvmi({0x801, 0, {}}, e)});
    Run run(sky, kRunC);
    CHECK(run.r.ok);
    Bytes out = run.Out();
    CHECK(!HasRec(out, 0x800) && !HasRec(out, 0x801));  // the navmeshes are as finalize leaves them
    std::vector<NviRead> navi = ReadNavi(out);
    const NviRead* ic = NaviOf(navi, 0x800);
    const NviRead* ie = NaviOf(navi, 0x801);
    CHECK(ic && ie && ic->approx[0] == 3548.0f && ie->edge == std::vector<uint32_t>{0x800});
}

// --- plugins and masters ---------------------------------------------------------------------------------------------

bool FinExists(const std::filesystem::path& p);
// --- review round: the load order, door overrides, NVSI, overlap bounds, split references, unread targets, thresholds ----------

struct ModCell {
    uint32_t cell;
    int x, y;
    Bytes temp, persist;
};

// A plugin of the data folder that overrides cells of Tamriel (a master of Skyrim.esm; own records count from 01).
Bytes ModFile(uint32_t flags, const std::vector<ModCell>& cells, const Bytes& extraTop = {}) {
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 0, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    Bytes all;
    for (const ModCell& c : cells) {
        Bytes cell = Join({Sub("EDID", Str("Cell")), Sub("DATA", Bytes{0, 0}), Sub("XCLC", Xclc(c.x, c.y))});
        Bytes kids;
        if (!c.persist.empty()) kids = Group(c.cell, 8, c.persist);
        if (!c.temp.empty()) kids = Join({kids, Group(c.cell, 9, c.temp)});
        all = Join({all, Rec("CELL", 0, c.cell, cell)});
        if (!kids.empty()) all = Join({all, Group(c.cell, 6, kids)});
    }
    Bytes groups = Group(Label("WRLD"), 0, Join({Rec("WRLD", 0, 0x0000003C, Sub("EDID", Str("Tamriel"))), Group(0x0000003C, 1, Group(0, 4, Group(0, 5, all)))}));
    return Join({Rec("TES4", flags, 0, tes4), groups, extraTop});
}

Bytes PlainRef(uint32_t id) { return Rec("REFR", 0, id, Join({Sub("NAME", Bytes{0x00, 0x09, 0x00, 0x00}), Sub("DATA", Bytes(24, 0))})); }
Bytes XndpOnlyRef(uint32_t id, const Bytes& xndp) { return Rec("REFR", 0, id, Join({Sub("NAME", Bytes{0x00, 0x09, 0x00, 0x00}), Sub("XNDP", xndp), Sub("DATA", Bytes(24, 0))})); }

void WriteText(const std::filesystem::path& p, const std::string& text) { WriteBytes(p, Bytes(text.begin(), text.end())); }

// Runs the op on an empty plugin with a plugins.txt of the given lines (written in the data folder) as the load order.
struct RunLo {
    Bytes in;
    std::unique_ptr<Fixture> f;
    OpResult r;
    RunLo(Sky& sky, const char* opJson, const std::string& plugins) {
        WriteText(sky.dir / L"plugins.txt", plugins);
        in = PluginWith(0, 0x900, Bytes{});
        f = std::make_unique<Fixture>(in, "Out.esp");
        f->ed->SetDataFolder(sky.dir.wstring());
        f->ed->SetLoadOrderPath((sky.dir / L"plugins.txt").wstring());
        r = f->ed->Apply(Op(opJson));
    }
    Bytes Out() { return f->Out(); }
};

bool WarnsAbout(const OpResult& r, const char* a, const char* b = nullptr) {
    for (const auto& w : r.warnings)
        if (w.find(a) != std::string::npos && (!b || w.find(b) != std::string::npos)) return true;
    return false;
}

// H1: the load order is the game's: starred plugins.txt lines only, Skyrim.ccc after the base masters.
void TestFinLoadOrder() {
    Sky sky(L"skqeedit_fin20\\Data");
    Mesh c = CMesh(), e = EMesh();
    sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x800}, c), Nvmi({0x801}, e)});
    // Inactive.esp and ccTest.esm both raise E's navmesh 100 units: no portal fits against them.
    Mesh moved = EMesh();
    for (auto& v : moved.verts) v[2] += 100;  // 100 up: no portal fits (64 is the limit), nothing is split
    Regrid(moved);
    const Bytes override801 = ModFile(0, {{0x101, 1, 0, Navm(0x801, moved), {}}});
    WriteBytes(sky.dir / L"Inactive.esp", override801);
    // An unstarred line is inactive: the portal is made from Skyrim.esm's navmeshes, and the plugin is no master.
    {
        RunLo run(sky, kRunC, "Inactive.esp\r\n");
        CHECK(run.r.ok);
        PNav pc = ReadNav(run.Out(), 0x800);
        CHECK(pc.found && pc.links.size() == 1);
        CHECK(run.f->ed->masters() == std::vector<std::string>{"Skyrim.esm"});
    }
    // A starred line is active: its navmesh wins, nothing fits, nothing is written.
    {
        RunLo run(sky, kRunC, "*Inactive.esp\r\n");
        CHECK(run.r.ok && Same(run.Out(), run.in));
        if (!run.r.ok) printf("%s: %s\n", run.r.code.c_str(), run.r.message.c_str());
    }
    // A Creation Club plugin (Skyrim.ccc, next to the Data folder) loads before plugins.txt's.
    WriteBytes(sky.dir / L"ccTest.esm", ModFile(1, {{0x101, 1, 0, Navm(0x801, moved), {}}}));
    WriteText(sky.dir.parent_path() / L"Skyrim.ccc", "ccTest.esm\r\n");
    {
        RunLo run(sky, kRunC, "\r\n");
        CHECK(run.r.ok && Same(run.Out(), run.in));
    }
}

// The document is in the masters group (an .esm, here outside the data folder and listed in plugins.txt). Every plugin outside the group loads after it, whatever
// line plugins.txt gives it; a masters-group plugin loads after it only when listed after it. What loads after it is not read.
void TestFinLoadOrderMasterGroupDoc() {
    Sky sky(L"skqeedit_fin20mg\\Data");
    Mesh c = CMesh(), e = EMesh();
    sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x800}, c), Nvmi({0x801}, e)});
    Mesh moved = EMesh();
    for (auto& v : moved.verts) v[2] += 100;  // 100 up: no portal fits against it
    Regrid(moved);
    WriteBytes(sky.dir / L"Early.esp", ModFile(0, {{0x101, 1, 0, Navm(0x801, moved), {}}}));
    WriteBytes(sky.dir / L"EarlyMg.esm", ModFile(1, {{0x101, 1, 0, Navm(0x801, moved), {}}}));
    WriteBytes(sky.dir / L"LateMg.esm", ModFile(1, {{0x101, 1, 0, Navm(0x801, moved), {}}}));
    // Whether C's portal to E was made (E's navmesh was the one Skyrim.esm holds) for a plugins.txt.
    auto portalMade = [&](const std::string& plugins) {
        WriteText(sky.dir / L"plugins.txt", plugins);
        const Bytes in = PluginWith(1, 0x900, Bytes{});
        Fixture f(in, "Doc.esm");
        f.ed->SetDataFolder(sky.dir.wstring());
        f.ed->SetLoadOrderPath((sky.dir / L"plugins.txt").wstring());
        OpResult r = f.ed->Apply(Op(kRunC));
        CHECK(r.ok);
        const PNav pc = ReadNav(f.Out(), 0x800);
        return r.ok && pc.found && pc.links.size() == 1;
    };
    CHECK(portalMade("*Doc.esm\r\n*Early.esp\r\n"));      // an esp listed after: loads after
    CHECK(portalMade("*Early.esp\r\n*Doc.esm\r\n"));      // an esp listed before still loads after a masters-group document: not read
    CHECK(portalMade("*Doc.esm\r\n*LateMg.esm\r\n"));     // a masters-group plugin listed after: loads after
    CHECK(!portalMade("*EarlyMg.esm\r\n*Doc.esm\r\n"));   // a masters-group plugin listed before: read, its navmesh wins, no portal fits
}

// Door world: C's navmesh holds door A00 (marker from partner A01 in E's cell); Mod.esp overrides a door record.
void DoorWorld(Sky& sky) {
    Mesh c = CMesh(), e = EMesh();
    Portal(&c, &e);
    Mesh cs = c;
    cs.doors = {{0, 3834344435u, 0x00000A00}};
    cs.tris[0].word |= 0x400;
    const Bytes d = Door(0x00000A00, 0x00000A01, 50000, 50000, 0, Xndp(0x800, 0));
    const Bytes p = Door(0x00000A01, 0x00000A00, 3900, 1200, 5);
    sky.Master({{0x100, 0, 0, {{0x800, cs}}, d, {}}, {0x101, 1, 0, {{0x801, e}}, p, {}}}, {Nvmi({0x800, 0, {0x801}, {}, {{3834344435u, 0xA00}}}, cs), Nvmi({0x801, 0, {0x800}}, e)});
}

// H2 / M1: the winning record as a whole decides: a later override without XTEL ends the door, XNDP follows.
void TestFinDoorOverrides() {
    {
        Sky sky(L"skqeedit_fin21");
        DoorWorld(sky);
        WriteBytes(sky.dir / L"Mod.esp", ModFile(0, {{0x100, 0, 0, PlainRef(0xA00), {}}}));
        RunLo run(sky, kRunC, "*Mod.esp\r\n");
        CHECK(run.r.ok);
        Bytes out = run.Out();
        PNav pc = ReadNav(out, 0x800);
        CHECK(pc.found && pc.doors.empty() && (pc.t[0].flags & 0x400) == 0);
        CHECK(!HasRec(out, 0xA00));  // the older door, with XTEL, is not copied back
    }
    {
        // With an XNDP and no XTEL (a door that points at the navmesh but no longer teleports): the XNDP goes.
        Sky sky(L"skqeedit_fin22");
        DoorWorld(sky);
        WriteBytes(sky.dir / L"Mod.esp", ModFile(0, {{0x100, 0, 0, XndpOnlyRef(0xA00, Xndp(0x800, 0)), {}}}));
        RunLo run(sky, kRunC, "*Mod.esp\r\n");
        CHECK(run.r.ok);
        Bytes out = run.Out();
        PNav pc = ReadNav(out, 0x800);
        CHECK(pc.found && pc.doors.empty());
        CHECK(HasRec(out, 0xA00) && !XndpOf(out, 0xA00).has && BytesOf(out, 0xA00, "XTEL").empty());
    }
    {
        // The partner's override without XTEL: the door has no marker, so no link and no XNDP.
        Sky sky(L"skqeedit_fin23");
        DoorWorld(sky);
        WriteBytes(sky.dir / L"Mod.esp", ModFile(0, {{0x101, 1, 0, PlainRef(0xA01), {}}}));
        RunLo run(sky, kRunC, "*Mod.esp\r\n");
        CHECK(run.r.ok);
        Bytes out = run.Out();
        PNav pc = ReadNav(out, 0x800);
        CHECK(pc.found && pc.doors.empty());
        CHECK(HasRec(out, 0xA00) && !XndpOf(out, 0xA00).has);
    }
    {
        // A deleted partner: the same.
        Sky sky(L"skqeedit_fin24");
        DoorWorld(sky);
        WriteBytes(sky.dir / L"Mod.esp", ModFile(0, {{0x101, 1, 0, Rec("REFR", 0x20, 0xA01, Bytes{}), {}}}));
        RunLo run(sky, kRunC, "*Mod.esp\r\n");
        CHECK(run.r.ok);
        Bytes out = run.Out();
        PNav pc = ReadNav(out, 0x800);
        CHECK(pc.found && pc.doors.empty() && HasRec(out, 0xA00) && !XndpOf(out, 0xA00).has);
    }
}

// M2: the copied NAVI keeps no NVSI (a normal plugin has none), whatever the source had.
void TestFinNvsi() {
    Sky sky(L"skqeedit_fin25");
    Mesh c = CMesh(), e = EMesh();
    sky.nvsi = true;
    sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x800}, c), Nvmi({0x801}, e)});
    Run run(sky, kRunC);
    CHECK(run.r.ok);
    Bytes out = run.Out();
    CHECK(HasRec(out, 0x12FB4) && !BytesOf(out, 0x12FB4, "NVPP").empty() && !BytesOf(out, 0x12FB4, "NVER").empty());
    CHECK(BytesOf(out, 0x12FB4, "NVSI").empty());
}

// M3: navmeshes of a cell overlap, so their island outline is not computed: each entry that is affected says so.
void TestFinOverlapBounds() {
    Sky sky(L"skqeedit_fin26");
    Mesh c = CMesh(), e = EMesh();
    Mesh over = c;  // a second navmesh over the same ground
    sky.Master({{0x100, 0, 0, {{0x800, c}, {0x802, over}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x800, 0x20, {}, {}, {}, true, {3000, 1000, 0, 4096, 2000, 0}}, c), Nvmi({0x801}, e)});
    Run run(sky, kRunC);
    CHECK(run.r.ok);
    CHECK(WarnsAbout(run.r, "Skyrim.esm:000802", "overlap"));
    Value rep;
    std::string err;
    ParseJson(ResultJson(run.r), &rep, &err);
    const Value* list = rep.Find("finalize") && rep.Find("finalize")->Find("navi") ? rep.Find("finalize")->Find("navi")->Find("bounds_not_recomputed") : nullptr;
    bool listed = false;
    if (list)
        for (const Value& v : list->Items()) listed = listed || v.AsString() == "Skyrim.esm:000802";
    CHECK(listed);
}

// M4: a split moves one kept edge to the new triangle: portals and door links elsewhere that name the old triangle follow.
void TestFinSplitReferences() {
    Sky sky(L"skqeedit_fin27");
    // C: vertex c2 (4096, 3500) lies mid-edge of E's west border edge. E: one triangle whose other border edge (north) holds a
    // portal to M (cell 1, 1), and a door link whose marker lies on the half that gets the north edge.
    Mesh c;
    c.world = kWorldId, c.gx = 0, c.gy = 0;
    c.verts = {{3000, 3000, 0}, {4096, 3000, 0}, {4096, 3500, 0}, {4096, 4095, 0}, {3000, 4095, 0}};
    c.tris = {{{0, 1, 2}, {kNone, kNone, 1}, 0}, {{0, 2, 3}, {0, kNone, 2}, 0}, {{0, 3, 4}, {1, kNone, kNone}, 0}};
    Regrid(c);
    Mesh e;
    e.world = kWorldId, e.gx = 1, e.gy = 0;
    e.verts = {{4096, 4095, 0}, {4096, 3000, 0}, {5000, 4095, 0}};
    e.tris = {{{0, 1, 2}, {kNone, kNone, 0}, 4}};  // edge 2 (v2 v0, the north border) is entry 0
    e.links = {{0, 0x00000803, 0}};
    e.doors = {{0, 3834344435u, 0x00000A00}};
    e.tris[0].word |= 0x400;
    Regrid(e);
    Mesh m;
    m.world = kWorldId, m.gx = 1, m.gy = 1;
    m.verts = {{4096, 4096, 0}, {5000, 4096, 0}, {4500, 5000, 0}};
    m.tris = {{{0, 1, 2}, {0, kNone, kNone}, 1}};  // edge 0 (v0 v1, the south border) is entry 0
    m.links = {{0, 0x00000801, 0}};
    Regrid(m);
    // D in E's cell: its marker (partner A01's XTEL position) is on the north half; XNDP names the old triangle.
    const Bytes d = Door(0x00000A00, 0x00000A01, 50000, 50000, 0, Xndp(0x801, 0));
    const Bytes p = Door(0x00000A01, 0x00000A00, 4600, 4000, 0);
    sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, d, {}}, {0x102, -1, 0, {}, p, {}}, {0x103, 1, 1, {{0x803, m}}, {}, {}}},
               {Nvmi({0x800}, c), Nvmi({0x801, 0, {0x803}, {}, {{3834344435u, 0xA00}}}, e), Nvmi({0x803, 0, {0x801}}, m)});
    Run run(sky, R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100","split-tjunctions":"yes"})");
    CHECK(run.r.ok);
    if (!run.r.ok) printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
    Bytes out = run.Out();
    PNav pe = ReadNav(out, 0x801), pm = ReadNav(out, 0x803);
    CHECK(pe.found && pe.t.size() == 2 && pe.v.size() == 4);
    if (!pe.found || pe.t.size() != 2) return;
    // (q, o, a0) is triangle 1: it holds the north edge (its edge 1) and the door marker.
    CHECK(pe.t[1].v[0] == 3 && pe.t[1].v[1] == 2 && pe.t[1].v[2] == 0);
    CHECK((pe.t[1].flags & 2) == 2 && pe.t[1].n[1] < pe.links.size() && pe.links[pe.t[1].n[1]].nav == "Skyrim.esm:000803");
    CHECK(pe.doors.size() == 1 && pe.doors[0].tri == 1);
    CHECK(pm.found && pm.links.size() == 1 && pm.links[0].nav == "Skyrim.esm:000801" && pm.links[0].tri == 1);
    CHECK(XndpOf(out, 0xA00).has && XndpOf(out, 0xA00).nav == 0x801 && XndpOf(out, 0xA00).tri == 1);
}

// M5: a portal to a navmesh no read plugin has is kept as it is, with a warning, never cut silently.
void TestFinUnreadTargets() {
    Sky sky(L"skqeedit_fin28");
    Mesh c = CMesh(), e = EMesh();
    Portal(&c, &e);
    c.links.push_back({0, 0x00000900, 3});  // a portal to a navmesh that is in none of the plugins read
    c.tris[1].word |= 2;
    c.tris[1].n[1] = 1;
    sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x800, 0, {0x801}}, c), Nvmi({0x801, 0, {0x800}}, e)});
    Run run(sky, kRunC);
    CHECK(run.r.ok);
    CHECK(WarnsAbout(run.r, "Skyrim.esm:000900"));
    PNav pc = ReadNav(run.Out(), 0x800);
    // The navmesh is unchanged (the link stays), so it is not written; if it were, the link would be there.
    CHECK(!pc.found || (pc.links.size() == 2 && pc.links[1].nav == "Skyrim.esm:000900"));
}

// M6: the split thresholds at their edges (a point 32 from the end of a 1024 long edge splits; 31 does not), and the vertical 64.
bool SplitAsked(float y, float z, bool nearHigh = false) {
    Sky sky(L"skqeedit_fin29");
    Mesh c;
    c.world = kWorldId, c.gx = 0, c.gy = 0;
    c.verts = {{3000, 1000, 0}, {4096, 1000, 0}, {4096, 2024, 0}, {3000, 2024, 0}};
    c.tris = {{{0, 1, 2}, {kNone, kNone, 1}, 0}, {{0, 2, 3}, {0, kNone, kNone}, 0}};
    Regrid(c);
    Mesh e;
    e.world = kWorldId, e.gx = 1, e.gy = 0;
    const float py = nearHigh ? 2024.0f - y : 1000.0f + y;  // y from the nearer end
    e.verts = {{4096, 2024, 0}, {4096, py, z}, {4096, 1000, 0}, {5000, py, 0}};
    e.tris = {{{0, 1, 3}, {kNone, 1, kNone}, 0}, {{1, 2, 3}, {kNone, kNone, 0}, 0}};
    Regrid(e);
    sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x800}, c), Nvmi({0x801}, e)});
    Run run(sky, kRunC);
    return !run.r.ok && run.r.code == "split_tjunction";
}

void TestFinSplitThresholds() {
    for (bool high : {false, true}) {
        CHECK(!SplitAsked(31.0f, 0, high));
        CHECK(SplitAsked(32.0f, 0, high));  // exactly 32: >= 32 splits
        CHECK(SplitAsked(33.0f, 0, high));
    }
    CHECK(SplitAsked(500.0f, 63.9f));
    CHECK(SplitAsked(500.0f, 64.0f));   // exactly 64: <= 64 splits
    CHECK(!SplitAsked(500.0f, 64.1f));
    // Two points on one edge: both are made, in order along the edge (2 vertices added, 2 triangles added).
    Sky sky(L"skqeedit_fin30");
    Mesh c = CMesh();
    Mesh e;
    e.world = kWorldId, e.gx = 1, e.gy = 0;
    e.verts = {{4096, 2000, 0}, {4096, 1700, 0}, {4096, 1300, 0}, {4096, 1000, 0}, {5000, 1500, 0}};
    e.tris = {{{0, 1, 4}, {kNone, 1, kNone}, 0}, {{1, 2, 4}, {kNone, 2, 0}, 0}, {{2, 3, 4}, {kNone, kNone, 1}, 0}};
    Regrid(e);
    sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x800}, c), Nvmi({0x801}, e)});
    Run run(sky, R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100","split-tjunctions":"yes"})");
    CHECK(run.r.ok);
    PNav pc = ReadNav(run.Out(), 0x800);
    CHECK(pc.found && pc.v.size() == 6 && pc.t.size() == 4 && pc.links.size() == 3);
    // The Creation Kit makes the point farthest from the edge's start first: it is vertex 4, the nearer one vertex 5.
    CHECK(pc.v.size() == 6 && pc.v[4] == (std::array<float, 3>{4096, 1700, 0}) && pc.v[5] == (std::array<float, 3>{4096, 1300, 0}));
}

// M6: --grid safe widens a cell by 0.01: a triangle 0.005 short of a cell edge is listed in the next cell only by safe.
void TestFinSafeGrid() {
    Mesh m;
    m.world = kWorldId, m.gx = 0, m.gy = 0;
    const float xs[9] = {0, 500, 1000, 1500, 1999.995f, 2500, 3000, 3500, 4000};
    for (int r = 0; r < 2; ++r)
        for (int c = 0; c < 9; ++c) m.verts.push_back({xs[c], r * 100.0f, 0});
    for (int c = 0; c < 8; ++c) {
        const uint16_t a = static_cast<uint16_t>(c), b = static_cast<uint16_t>(c + 1), d = static_cast<uint16_t>(c + 9), e2 = static_cast<uint16_t>(c + 10);
        m.tris.push_back({{a, b, e2}, {kNone, kNone, kNone}, 0});
        m.tris.push_back({{a, e2, d}, {kNone, kNone, kNone}, 0});
    }
    m.verts.push_back({3900, 150, 0});
    m.verts.push_back({3950, 100, 0});
    m.verts.push_back({3999, 140, 0});
    m.tris.push_back({{18, 19, 20}, {kNone, kNone, kNone}, 0});
    // 17 triangles: divisor 2, the cell edge at x = 2000.
    Regrid(m);
    CHECK(m.tris.size() == 17 && m.divisor == 2);
    // Triangles that use vertex 4 (x 1999.995): in the lower cell only for ck; safe also lists them in the upper cell (x from 2000 - 0.01).
    auto cellsOf = [&](const char* mode) {
        Sky sky(L"skqeedit_fin31");
        Mesh stored = m;
        stored.cells = {{0}};
        stored.divisor = 1;
        sky.Master({{0x100, 0, 0, {{0x800, stored}}, {}, {}}}, {Nvmi({0x800}, m)});
        Run run(sky, (std::string("{\"op\":\"finalize-navmesh\",\"cell\":\"Skyrim.esm:000100\",\"grid\":\"") + mode + "\"}").c_str());
        return ReadNav(run.Out(), 0x800);
    };
    PNav ck = cellsOf("ck"), safe = cellsOf("safe");
    CHECK(ck.found && safe.found && ck.cells == CellsOf(m));
    size_t ckTotal = 0, safeTotal = 0;
    for (const auto& c : ck.cells) ckTotal += c.size();
    for (const auto& c : safe.cells) safeTotal += c.size();
    CHECK(safeTotal > ckTotal);
    for (size_t i = 0; i < ck.cells.size() && i < safe.cells.size(); ++i)
        for (int t : ck.cells[i]) CHECK(std::find(safe.cells[i].begin(), safe.cells[i].end(), t) != safe.cells[i].end());  // safe is a superset
}

// M6: the door search stops at the first triangle under 40 from the marker; one at 40 or more goes on to a nearer one.
void TestFinDoorStop() {
    auto tri = [&](float markerZ, float upperZ) {
        Sky sky(L"skqeedit_fin32");
        Mesh c = CMesh(), e = EMesh();
        Portal(&c, &e);
        // Triangle 2 lies over triangle 0 at height upperZ.
        c.verts.push_back({3000, 1000, upperZ});
        c.verts.push_back({4096, 1000, upperZ});
        c.verts.push_back({4096, 2000, upperZ});
        c.tris.push_back({{4, 5, 6}, {kNone, kNone, 0}, 0});  // slot 2 names triangle 0 with no shared pair: an inconsistent edge, so the several disconnected parts are not refused
        Regrid(c);
        const Bytes d = Door(0x00000A00, 0x00000A01, 50000, 50000, 0);
        const Bytes p = Door(0x00000A01, 0x00000A00, 3900, 1200, markerZ);
        sky.Master({{0x100, 0, 0, {{0x800, c}}, d, {}}, {0x101, 1, 0, {{0x801, e}}, p, {}}}, {Nvmi({0x800}, c), Nvmi({0x801}, e)});
        Run run(sky, kRunC);
        return run.r.ok ? XndpOf(run.Out(), 0x00000A00).tri : -2;
    };
    CHECK(tri(39.9f, 39.9f) == 0);   // triangle 0 is 39.9 below the marker: under 40, taken at once
    CHECK(tri(40.1f, 40.1f) == 2);   // 40.1: goes on, and the exact one wins
    // The stop is -40 < dz <= 40: +40 stops at triangle 0 (the marker 40 above it), -40 does not (the marker 40 below it goes on; triangle 2 is
    // at the marker's height, so it is the nearer one).
    CHECK(tri(40.0f, 40.0f) == 0);
    CHECK(tri(-40.0f, -40.0f) == 2);
}

// M6 / L2: malformed navmeshes do not crash; an unchanged one with a bad slot is not rewritten.
void TestFinMalformed() {
    {
        Sky sky(L"skqeedit_fin33");
        Mesh c = CMesh(), e = EMesh();
        Portal(&c, &e);
        c.tris[1].n[1] = 60000;  // a neighbour that is not there
        sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x800, 0, {0x801}}, c), Nvmi({0x801, 0, {0x800}}, e)});
        Run run(sky, kRunC);
        CHECK(run.r.ok && Same(run.Out(), run.in));
        CHECK(WarnsAbout(run.r, "Skyrim.esm:000800", "out of range"));
    }
    {
        Sky sky(L"skqeedit_fin34");
        Mesh c = CMesh(), e = EMesh();
        c.tris[1].v[2] = 99;  // a vertex that is not there
        c.tris[0].word |= 1;  // a link bit with no table entry
        c.tris[0].n[0] = 40000;
        sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x800}, c), Nvmi({0x801}, e)});
        Run run(sky, kRunC);
        CHECK(run.r.ok || run.r.code == "not_decodable");
    }
    {
        // No triangles at all: no grid, info flag 0x08.
        Sky sky(L"skqeedit_fin35");
        Mesh c = CMesh();
        c.tris.clear();
        c.divisor = 0, c.gsx = c.gsy = 0, c.cells.clear();
        sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}}, {Nvmi({0x800}, c)});
        Run run(sky, R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100","empty-navmeshes":"keep"})");
        CHECK(run.r.ok);
        const auto navi = ReadNavi(run.Out());
        const NviRead* n = NaviOf(navi, 0x800);
        CHECK(!n || (n->flags & 8) == 8);
    }
}

// L8: --plugin and a positional plugin together are refused.
void TestFinCliBoth() {
    Sky sky(L"skqeedit_fin36");
    Mesh c = CMesh(), e = EMesh();
    sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x800}, c), Nvmi({0x801}, e)});
    auto temp = TestTemp() / L"skqeedit_fin36out";
    std::filesystem::create_directories(temp);
    WriteBytes(temp / L"A.esp", PluginWith(0, 0x900, Bytes{}));
    auto q = [](const std::filesystem::path& p) { return L"\"" + p.wstring() + L"\""; };
    RunSkqeedit(L"finalize-navmesh " + q(temp / L"A.esp") + L" --plugin " + q(temp / L"B.esp") + L" --cell Skyrim.esm:000100 --data " + q(sky.dir) + L" --out " + q(temp / L"Out.esp"));
    CHECK(!FinExists(temp / L"Out.esp") && !FinExists(temp / L"B.esp"));
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
}

// A mod's navmesh next to a vanilla one: the output names the mod as a master, the load order is honoured, the winner
// of a navmesh is the later plugin's.
void TestFinMods() {
    Sky sky(L"skqeedit_fin13");
    Mesh c = CMesh(), e = EMesh();
    sky.Master({{0x100, 0, 0, {}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x801}, e)});
    // Mod.esp: a new navmesh 01000800 in C (its own number is 00000800 + 0x01 << 24).
    Mesh mm = c;
    Bytes cell = Join({Sub("EDID", Str("Cell")), Sub("DATA", Bytes{0, 0}), Sub("XCLC", Xclc(0, 0))});
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 0, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    Bytes modGroups = Group(Label("WRLD"), 0, Join({Rec("WRLD", 0, 0x0000003C, Sub("EDID", Str("Tamriel"))), Group(0x0000003C, 1, Group(0, 4, Group(0, 5, Join({Rec("CELL", 0, 0x00000100, cell), Group(0x00000100, 6, Group(0x00000100, 9, Navm(0x01000800, mm)))}))))}));
    WriteBytes(sky.dir / L"Mod.esp", Join({Rec("TES4", 0, 0, tes4), modGroups}));
    RunLo lo(sky, kRunC, "*Mod.esp\r\n");
    Fixture& f = *lo.f;
    OpResult r = lo.r;
    CHECK(r.ok);
    if (!r.ok) printf("  %s: %s\n", r.code.c_str(), r.message.c_str());
    CHECK(f.ed->masters() == (std::vector<std::string>{"Skyrim.esm", "Mod.esp"}));
    Bytes out = f.Out();
    PNav pm = ReadNav(out, 0x01000800), pe = ReadNav(out, 0x00000801);
    CHECK(pm.found && pe.found);
    if (pm.found && pe.found) {
        CHECK(pm.links.size() == 1 && pm.links[0].nav == "Skyrim.esm:000801" && pm.links[0].tri == 0);
        CHECK(pe.links.size() == 1 && pe.links[0].nav == "Mod.esp:000800" && pe.links[0].tri == 0);
    }
}

// The last NAVI of the load order is copied and trimmed to the entries this plugin changes: a master that only the
// dropped entries named does not stay.
void TestFinNaviMasters() {
    Sky sky(L"skqeedit_fin17");
    Mesh c = CMesh(), e = EMesh();
    sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x800}, c), Nvmi({0x801}, e)});
    // Other.esm: a master of Skyrim.esm's; its NAVI holds an entry for a navmesh of its own (01000900), and is the last NAVI.
    Mesh o = EMesh();
    NviSpec spec;
    spec.nav = 0x01000900;
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 0, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    Bytes navi = Group(Label("NAVI"), 0, Rec("NAVI", 0, 0x00012FB4, Join({Sub("NVER", Bytes{12, 0, 0, 0}), Sub("NVMI", Nvmi(spec, o)), Sub("NVPP", Bytes(8, 0))})));
    WriteBytes(sky.dir / L"Other.esm", Join({Rec("TES4", 1, 0, tes4), navi}));
    RunLo lo(sky, kRunC, "*Other.esm\r\n");
    Fixture& f = *lo.f;
    OpResult r = lo.r;
    CHECK(r.ok);
    if (!r.ok) printf("  %s: %s\n", r.code.c_str(), r.message.c_str());
    CHECK(f.ed->masters() == (std::vector<std::string>{"Skyrim.esm"}));
    std::vector<NviRead> navi2 = ReadNavi(f.Out());
    CHECK(NaviOf(navi2, 0x800) != nullptr && NaviOf(navi2, 0x01000900) == nullptr);
}

// Errors: no data folder, a cell that is nowhere, a cell without navmeshes, the wrong shape.
void TestFinRefusals() {
    Bytes in = PluginWith(0, 0x900, Bytes{});
    Fixture f(in, "Out.esp");
    OpResult r = f.ed->Apply(Op(kRunC));
    CHECK(!r.ok && r.code == "needs_data" && Same(f.Out(), in));
    Sky sky(L"skqeedit_fin14");
    Mesh c = CMesh(), e = EMesh();
    sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {}, {}, {}}}, {Nvmi({0x800}, c)});
    auto code = [&](const char* json) {
        Fixture g(in, "Out.esp");
        g.ed->SetDataFolder(sky.dir.wstring());
        OpResult x = g.ed->Apply(Op(json));
        return x.ok ? std::string("ok") : x.code;
    };
    CHECK(code(R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000999"})") == "not_found");
    CHECK(code(R"({"op":"finalize-navmesh"})") == "bad_op");
    CHECK(code(R"({"op":"finalize-navmesh","cell":"nonsense"})") == "bad_op");
    CHECK(code(R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100","split-tjunctions":"maybe"})") == "bad_op");
    CHECK(code(R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000101"})") == "ok");  // no navmeshes: nothing to do
    CHECK(code(R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000200"})") == "bad_op");  // the persistent cell
}

// The confirm kind is known to the op's help and ConfirmKinds.
void TestFinListed() {
    bool known = false;
    for (const ConfirmKind& k : ConfirmKinds()) known = known || std::string(k.kind) == "split_tjunction";
    CHECK(known);
    CHECK(std::string(OpHelp()).find("finalize-navmesh") != std::string::npos);
}

// The command line: a new plugin, written next to the data folder's own.
void TestFinCli() {
    Sky sky(L"skqeedit_fin15");
    Mesh c = CMesh(), e = EMesh();
    sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x800}, c), Nvmi({0x801}, e)});
    auto temp = TestTemp() / L"skqeedit_fin15out";
    std::filesystem::create_directories(temp);
    auto q = [](const std::filesystem::path& p) { return L"\"" + p.wstring() + L"\""; };
    Value v = RunJson(L"finalize-navmesh --cell Skyrim.esm:000100 --data " + q(sky.dir) + L" --plugin " + q(temp / L"Fin.esp"));
    CHECK(v.Find("ok") && v.Find("ok")->AsBool());
    Bytes out = ReadBytes(temp / L"Fin.esp");
    PNav pc = ReadNav(out, 0x800, "Fin.esp");
    CHECK(pc.found && pc.links.size() == 1);
    // No --plugin and no --out: a dry run.
    v = RunJson(L"finalize-navmesh --cell Skyrim.esm:000100 --data " + q(sky.dir));
    CHECK(v.Find("ok") && v.Find("ok")->AsBool());
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
}

// --- the real data -------------------------------------------------------------------------------------------------------

// The real data is found through the environment, and the tests that need it are skipped without it:
// SKQE_FIN_MASTERS (a folder with the five Bethesda masters), SKQE_GAME_DATA (the Data folder of the load order the Creation Kit
// runs used), SKQE_FIN_CK_DIR (plugins\ and out\ of the Creation Kit runs), SKQE_FIN_BLACKBOX (the split runs).
std::wstring FinEnv(const wchar_t* name) {
    const wchar_t* v = _wgetenv(name);
    return v ? std::wstring(v) : std::wstring();
}
const std::wstring kFinMasters = FinEnv(L"SKQE_FIN_MASTERS");
const std::wstring kFinGameData = FinEnv(L"SKQE_GAME_DATA");
const std::wstring kFinCkDir = FinEnv(L"SKQE_FIN_CK_DIR");
const std::wstring kFinBlackbox = FinEnv(L"SKQE_FIN_BLACKBOX");

bool FinExists(const std::filesystem::path& p) {
    std::error_code ec;
    return !p.empty() && std::filesystem::exists(p, ec);
}

// SKQE_FIN_BLACKBOX names the folder of the black-box Creation Kit runs, one folder an item (01-split-crash, 02-split-thresholds, ...);
// a folder that itself holds inputs\ and outputs\ is taken as the folder of the item asked for.
std::filesystem::path BlackboxItem(const wchar_t* item) {
    if (kFinBlackbox.empty()) return {};
    const std::filesystem::path root(kFinBlackbox);
    if (FinExists(root / item)) return root / item;
    return FinExists(root / L"inputs") && root.filename() == item ? root : std::filesystem::path();
}

unsigned long long U64c(uint64_t v) { return static_cast<unsigned long long>(v); }

// Every NVNM and every NVMI of the Bethesda masters is read into the plain structures and written back to the same bytes.
void TestFinRoundTrip() {
    if (!FinExists(kFinMasters)) {
        printf("  (finalize round trip skipped: %ls not found)\n", kFinMasters.c_str());
        return;
    }
    uint64_t navs = 0, navBad = 0, infos = 0, infoBad = 0, cwTris = 0, allTris = 0;
    std::string first;
    for (const wchar_t* name : {L"Skyrim.esm", L"Update.esm", L"Dawnguard.esm", L"HearthFires.esm", L"Dragonborn.esm"}) {
        std::string err;
        auto p = Plugin::Open(kFinMasters + name, g_catalog, &err);
        if (!p) continue;
        const std::function<navfin::Handle(uint32_t)> toHandle = [](uint32_t v) { return static_cast<navfin::Handle>(v); };
        const std::function<bool(navfin::Handle, uint32_t*)> toStored = [](navfin::Handle h, uint32_t* s) {
            *s = h;
            return true;
        };
        for (const Record& r : p->records()) {
            if (r.type != "NAVM" && r.type != "NAVI") continue;
            std::vector<Plugin::RawSub> subs;
            if (!p->RawSubrecords(r, &subs)) continue;
            for (const auto& sub : subs) {
                if (r.type == "NAVM" && sub.sig == "NVNM") {
                    ++navs;
                    navfin::Nav nav;
                    Bytes out;
                    std::string why;
                    bool ok = sub.bytes.size() >= 16 && navfin::ParseNvnm(sub.bytes.data(), sub.bytes.size(), toHandle, &nav, &why) &&
                              navfin::SerializeNvnm(nav, sub.bytes.data(), toStored, &out, &why) && out == sub.bytes;
                    if (!ok && ++navBad == 1) first = p->FormKey(r.formId) + " " + why;
                    if (ok)
                        for (const navfin::Tri& t : nav.tris) {
                            const navfin::V3 &p0 = nav.verts[t.v[0]], &p1 = nav.verts[t.v[1]], &p2 = nav.verts[t.v[2]];
                            const double ar = (static_cast<double>(p1.x) - p0.x) * (static_cast<double>(p2.y) - p0.y) - (static_cast<double>(p2.x) - p0.x) * (static_cast<double>(p1.y) - p0.y);
                            ++allTris, cwTris += ar < 0;
                        }
                } else if (r.type == "NAVI" && sub.sig == "NVMI") {
                    ++infos;
                    navfin::Nvmi e;
                    Bytes out;
                    std::string why;
                    bool ok = navfin::ParseNvmi(sub.bytes.data(), sub.bytes.size(), toHandle, &e, &why) && navfin::SerializeNvmi(e, toStored, &out, &why) && out == sub.bytes;
                    if (!ok && ++infoBad == 1 && first.empty()) first = "NVMI " + p->FormKey(r.formId) + " " + why;
                }
            }
        }
    }
    printf("  finalize round trip: %llu NVNM (%llu differ), %llu NVMI (%llu differ) %s\n", static_cast<unsigned long long>(navs), static_cast<unsigned long long>(navBad),
           static_cast<unsigned long long>(infos), static_cast<unsigned long long>(infoBad), first.c_str());
    printf("  clockwise triangles (negative area seen from above) in the masters: %llu of %llu\n", U64c(cwTris), U64c(allTris));
    CHECK(navs > 19000 && navBad == 0);
    CHECK(infos > 19000 && infoBad == 0);
}

// --- the Creation Kit's own output -----------------------------------------------------------------------------------

struct CkCase {
    const char* name;
    const char* cell;
};

// The runs that finished (the two that crashed on a T-junction split have no output).
const CkCase kCkCases[] = {{"fck_DragonBridgeFarm", "Skyrim.esm:013A7E"},
                           {"fck_WhiterunJail02", "Skyrim.esm:0580A2"},
                           {"fck_Ansilvund01", "Skyrim.esm:0152C0"},
                           {"fck_RiftenMercerFreyHouse", "Skyrim.esm:037CC6"},
                           {"fck_FortFellhammerExterior", "Skyrim.esm:008FAA"},
                           {"fck_HonningbrewMeaderyExterior01", "Skyrim.esm:009656"},
                           {"fck_Riverwood02", "Skyrim.esm:009712"},
                           {"fck_Tamriel_1_7", "Skyrim.esm:0090E9"},
                           {"fck_mod_Karth", "Skyrim.esm:00707A"},
                           {"fck_mod_Angi", "Skyrim.esm:009CE2"},
                           {"fck_mod_DunExt", "Skyrim.esm:003DB1"},
                           {"fck_mod_DunExtEsl", "Skyrim.esm:003DB1"},
                           {"fck_HB_doorX", "Skyrim.esm:009656"},
                           {"fck_HB_doorXN", "Skyrim.esm:009637"},
                           {"fck_FF_xm7", "Skyrim.esm:008FAA"},
                           {"fck_FF_xm8", "Skyrim.esm:008FAA"},
                           {"fck_FF_xm9", "Skyrim.esm:008FAA"},
                           {"fck_FF_y15", "Skyrim.esm:008FAA"},
                           {"fck_FF_y16", "Skyrim.esm:008FAA"},
                           {"fck_FF_y17", "Skyrim.esm:008FAA"},
                           {"fck_FF_z63", "Skyrim.esm:008FAA"},
                           {"fck_FF_z64", "Skyrim.esm:008FAA"},
                           {"fck_FF_z65", "Skyrim.esm:008FAA"}};

// What a navmesh is, resolved: per triangle edge the neighbour or the link it holds.
struct EdgeKey {
    int tri, edge, type, target;
    std::string nav;
    bool operator<(const EdgeKey& o) const { return std::tie(tri, edge, type, target, nav) < std::tie(o.tri, o.edge, o.type, o.target, o.nav); }
    bool operator==(const EdgeKey& o) const { return !(*this < o) && !(o < *this); }
};

std::vector<EdgeKey> Resolved(const PNav& n) {
    std::vector<EdgeKey> out;
    for (size_t ti = 0; ti < n.t.size(); ++ti)
        for (int e = 0; e < 3; ++e) {
            if ((n.t[ti].flags >> e) & 1) {
                const int s = n.t[ti].n[e];
                if (s >= 0 && s < static_cast<int>(n.links.size())) out.push_back({static_cast<int>(ti), e, n.links[s].type, n.links[s].tri, n.links[s].nav});
                else out.push_back({static_cast<int>(ti), e, -1, s, "bad slot"});
            } else if (n.t[ti].n[e] != 0xFFFF) {
                out.push_back({static_cast<int>(ti), e, -2, n.t[ti].n[e], ""});
            }
        }
    return out;
}

struct CkTotals {
    uint64_t copies = 0, exact = 0, geometry = 0, links = 0, linkEdges = 0, linkOrder = 0, orderKept = 0, doors = 0, flags = 0, cover = 0, gridHeader = 0;
    uint64_t gridEntries = 0, gridDiff = 0, gridNavs = 0, gridNavsDiff = 0;
    uint64_t doorOrder = 0, doorOrderKept = 0;
    uint64_t infos = 0, infoLinks = 0, infoDoors = 0, infoApprox = 0, infoIsland = 0, infoMissing = 0, doorsSeen = 0, doorsBad = 0;
    // The black-box inputs carry hand-made grids that the Creation Kit rebuilds on every navmesh it saves; a navmesh this op does not write
    // keeps its input grid. With this set the grid of a navmesh that was not written is not compared.
    bool lenientGrid = false;
    // The comparison goes both ways: a navmesh or door record this op writes that the Creation Kit does not (it would have left it alone),
    // and a record one side saves as deleted and the other does not, are mismatches. A navmesh key in `skipKey` (lower case) is left out
    // (the disconnected part split: the report is compared by its own test).
    uint64_t oursOnly = 0, deletedBad = 0;
    std::string skipKey;
    // In an disconnected part-split run the Creation Kit also takes the neighbours' type-0 links into the triangles that moved (`moved`, original indices of the
    // split navmesh) and into those that stay but are renumbered out of them. This op does not split, so those links stay: that one difference is allowed, by taking exactly those links out of
    // our copy the way the Creation Kit does (the last entry moves into the hole), and nothing else.
    std::set<int> moved;
    std::map<int, int> remap;  // the split navmesh's triangles that stay: original index -> index after the others are taken out
    bool infoSubset = false;   // the Creation Kit writes only the info entries it needs: those both sides hold are compared, the others are not counted; noNvmi: the plugin must hold none for this navmesh
    std::string noNvmi;
    std::set<std::string> scrubbed;
    std::set<std::string> scrubbedGone;  // scrubbed navmeshes with no link into the split navmesh left: their info entry no longer lists it
};

// Takes the type-0 links into `moved` triangles of the navmesh `key` out of n; true when any went.
bool ScrubMoved(PNav* n, const std::string& key, const std::set<int>& moved, const std::map<int, int>& remap) {
    bool any = false;
    for (size_t i = 0; i < n->links.size();) {
        // A link into a triangle that moved to a new navmesh, or that stays but is renumbered (the last triangle moves into each hole), is taken out.
        auto renumbered = remap.find(n->links[i].tri);
        if (!(n->links[i].type == 0 && navfin::LowerKey(n->links[i].nav) == key && (moved.count(n->links[i].tri) || (renumbered != remap.end() && renumbered->second != n->links[i].tri)))) {
            ++i;
            continue;
        }
        for (auto& t : n->t)
            for (int e = 0; e < 3; ++e)
                if (((t.flags >> e) & 1) && t.n[e] == static_cast<int>(i)) t.flags &= ~(1u << e), t.n[e] = 0xFFFF;
        const size_t last = n->links.size() - 1;
        if (i != last) {
            n->links[i] = n->links[last];
            for (auto& t : n->t)
                for (int e = 0; e < 3; ++e)
                    if (((t.flags >> e) & 1) && t.n[e] == static_cast<int>(last)) t.n[e] = static_cast<int>(i);
        }
        n->links.pop_back();
        any = true;
    }
    return any;
}

std::map<std::string, std::pair<const Record*, PNav>> NavsOf(const Plugin& p) {
    std::map<std::string, std::pair<const Record*, PNav>> out;
    for (const Record& r : p.records())
        if (r.type == "NAVM" && !(r.flags & 0x20)) out[navfin::LowerKey(p.FormKey(r.formId))] = {&r, ReadNavRec(p, r)};
    return out;
}

std::string NameOf(const Value* v) {
    if (!v) return "";
    if (v->IsString()) return navfin::LowerKey(v->AsString());
    if (v->kind() == Value::Kind::Map)
        for (const auto& kv : v->Members())
            if (kv.second.IsString()) return navfin::LowerKey(kv.second.AsString());
    return "";
}

struct NviV {
    uint32_t flags = 0;
    double approx[3] = {0, 0, 0}, pct = 0;
    std::vector<std::string> edge, pref, doors;
    bool island = false;
};

std::map<std::string, NviV> NaviOfPlugin(const Plugin& p) {
    std::map<std::string, NviV> out;
    for (const Record& r : p.records()) {
        if (r.type != "NAVI") continue;
        for (const Field& f : p.Fields(r)) {
            if (f.sig != "NVMI" || f.value.kind() != Value::Kind::Map) continue;
            const Value& v = f.value;
            NviV e;
            e.flags = static_cast<uint32_t>(Num(v.Find("flags")));
            e.approx[0] = Num(v.Find("approx_x")), e.approx[1] = Num(v.Find("approx_y")), e.approx[2] = Num(v.Find("approx_z"));
            e.pct = Num(v.Find("preferred_pct"));
            if (const Value* l = v.Find("edge_links"))
                for (const Value& i : l->Items()) e.edge.push_back(NameOf(&i));
            if (const Value* l = v.Find("pref_edge_links"))
                for (const Value& i : l->Items()) e.pref.push_back(NameOf(&i));
            if (const Value* l = v.Find("door_links"))
                for (const Value& i : l->Items()) e.doors.push_back(NameOf(i.Find("door_ref")) + "/" + std::to_string(static_cast<uint64_t>(Num(i.Find("door_crc")))));
            if (const Value* h = v.Find("has_island_data")) e.island = h->kind() == Value::Kind::Bool && h->AsBool();
            out[NameOf(v.Find("navmesh"))] = e;
        }
    }
    return out;
}

// A door's XNDP as "navmesh/triangle" ("" none), by record key.
std::map<std::string, std::string> XndpsOf(const Plugin& p) {
    std::map<std::string, std::string> out;
    for (const Record& r : p.records()) {
        if (r.type != "REFR") continue;
        Plugin::SigFilter want = [](const std::string& s) { return s == "XNDP"; };
        for (const Field& f : p.Fields(r, nullptr, &want))
            if (f.sig == "XNDP" && f.value.kind() == Value::Kind::Map)
                out[navfin::LowerKey(p.FormKey(r.formId))] = NameOf(f.value.Find("navmesh")) + "/" + std::to_string(static_cast<int>(Num(f.value.Find("triangle"))));
    }
    return out;
}

// A door's XNDP as the load order has it ("navmesh/triangle", "" none, "?" no such door), by the merged view of the plugins.
std::string ViewXndp(const navfin::View& view, const std::string& key) {
    auto it = view.doors.find(key);
    if (it == view.doors.end()) return "?";
    const navfin::ScanDoor& d = view.Door(it->second);
    return d.hasXndp ? d.xndpKey + "/" + std::to_string(d.xndpTri) : "";
}

void CompareCk(const CkCase& c, const Bytes& input, const Bytes& ours, const Bytes& ck, CkTotals* t, std::string* firstDiff, const navfin::View& view) {
    std::string err;
    const std::string name = std::string(c.name) + ".esp";
    auto po = Plugin::FromMemory(ours.data(), ours.size(), name, g_catalog, &err);
    auto pi = Plugin::FromMemory(input.data(), input.size(), name, g_catalog, &err);
    auto pc = Plugin::FromMemory(ck.data(), ck.size(), name, g_catalog, &err);
    if (!po || !pi || !pc) {
        CHECK(false);
        return;
    }
    const auto navOurs = NavsOf(*po), navIn = NavsOf(*pi), navCk = NavsOf(*pc);
    for (const auto& [key, ckp] : navCk) {
        if (key == t->skipKey) continue;
        auto o = navOurs.find(key);
        PNav fromView;
        const PNav* ap = nullptr;
        bool written = false;
        if (o != navOurs.end()) {
            // Written here: the navmesh differs from the input's.
            auto was = navIn.find(key);
            written = was == navIn.end() || was->second.second.raw != o->second.second.raw;
            ap = &o->second.second;
        } else {
            // Not in the output plugin: the navmesh as the load order has it.
            auto vn = view.navs.find(key);
            if (vn == view.navs.end()) continue;
            const Record* rec = vn->second.file->plugin->Find(view.Nav(vn->second).stored);
            if (!rec) continue;
            fromView = ReadNavRec(*vn->second.file->plugin, *rec);
            ap = &fromView;
        }
        PNav scrubbed;
        if (!t->skipKey.empty() && !t->moved.empty()) {
            scrubbed = *ap;
            if (ScrubMoved(&scrubbed, t->skipKey, t->moved, t->remap)) {
                ap = &scrubbed, t->scrubbed.insert(key);
                bool left = false;
                for (const auto& l : scrubbed.links) left = left || navfin::LowerKey(l.nav) == t->skipKey;
                if (!left) t->scrubbedGone.insert(key);
            }
        }
        const PNav& a = *ap;
        const PNav& b = ckp.second;
        ++t->copies;
        bool same = true;
        auto note = [&](const char* what) {
            same = false;
            if (firstDiff->empty()) *firstDiff = std::string(c.name) + " " + key + ": " + what;
        };
        bool geom = a.v == b.v && a.t.size() == b.t.size();
        for (size_t i = 0; geom && i < a.t.size(); ++i) geom = std::equal(a.t[i].v, a.t[i].v + 3, b.t[i].v);
        if (!geom) ++t->geometry, note("vertices or triangles");
        const std::vector<EdgeKey> ra = Resolved(a), rb = Resolved(b);
        t->linkEdges += rb.size();
        if (ra != rb) ++t->links, note("resolved edges / links");
        auto lcmp = [](const PNav::L& x, const PNav::L& y) { return std::tie(x.type, x.nav, x.tri) < std::tie(y.type, y.nav, y.tri); };
        auto leq = [](const PNav::L& x, const PNav::L& y) { return x.type == y.type && x.nav == y.nav && x.tri == y.tri; };
        std::vector<PNav::L> la = a.links, lb = b.links;
        std::sort(la.begin(), la.end(), lcmp);
        std::sort(lb.begin(), lb.end(), lcmp);
        if (!(la.size() == lb.size() && std::equal(la.begin(), la.end(), lb.begin(), leq))) ++t->links, note("edge link table as a set");
        if (!(a.links.size() == b.links.size() && std::equal(a.links.begin(), a.links.end(), b.links.begin(), leq))) {
            if (written) ++t->linkOrder, note("edge link table order");
            else ++t->orderKept;
        }
        {
            const bool same = a.doors.size() == b.doors.size() && std::equal(a.doors.begin(), a.doors.end(), b.doors.begin(), [](const PNav::D& x, const PNav::D& y) { return x.tri == y.tri && x.door == y.door; });
            if (!same) ++(written ? t->doorOrder : t->doorOrderKept);
        }
        std::vector<PNav::D> da = a.doors, db = b.doors;
        auto dcmp = [](const PNav::D& x, const PNav::D& y) { return std::tie(x.tri, x.door) < std::tie(y.tri, y.door); };
        std::sort(da.begin(), da.end(), dcmp);
        std::sort(db.begin(), db.end(), dcmp);
        if (!(da.size() == db.size() && std::equal(da.begin(), da.end(), db.begin(), [](const PNav::D& x, const PNav::D& y) { return x.tri == y.tri && x.door == y.door; }))) ++t->doors, note("door links");
        bool fl = a.t.size() == b.t.size();
        for (size_t i = 0; fl && i < a.t.size(); ++i) fl = a.t[i].flags == b.t[i].flags;
        if (!fl) ++t->flags, note("triangle flags");
        if (a.cover != b.cover) ++t->cover, note("cover list");
        const bool skipGrid = t->lenientGrid && !written;
        const bool hdr = skipGrid || (a.divisor == b.divisor && a.gsx == b.gsx && a.gsy == b.gsy && std::equal(a.bmin, a.bmin + 3, b.bmin) && std::equal(a.bmax, a.bmax + 3, b.bmax));
        if (!hdr) ++t->gridHeader, note("grid header");
        uint64_t diff = 0, entries = 0;
        if (skipGrid) {
            // not compared
        } else if (a.cells.size() == b.cells.size()) {
            for (size_t i = 0; i < a.cells.size(); ++i) {
                std::set<int> x(a.cells[i].begin(), a.cells[i].end()), y(b.cells[i].begin(), b.cells[i].end());
                entries += y.size();
                for (int v : x) diff += y.count(v) ? 0 : 1;
                for (int v : y) diff += x.count(v) ? 0 : 1;
            }
        } else {
            diff = 1;
        }
        t->gridEntries += entries, t->gridDiff += diff, ++t->gridNavs;
        if (diff) ++t->gridNavsDiff;
        if (same && !diff) ++t->exact;
    }
    // The info entries we wrote, against the CK's.
    const auto niOurs = NaviOfPlugin(*po), niCk = NaviOfPlugin(*pc);
    const auto niIn = NaviOfPlugin(*pi);
    if (!t->noNvmi.empty() && niOurs.count(t->noNvmi)) ++t->infoMissing;
    for (const auto& [key, e] : niOurs) {
        if (key == t->skipKey) continue;
        if (t->infoSubset) {
            // Only the entries this op rewrote (they differ from the input's) are compared: the Creation Kit keeps the rest of the input list as it has it.
            auto was = niIn.find(key);
            if (was != niIn.end() && was->second.edge == e.edge && was->second.pref == e.pref && was->second.doors == e.doors && std::equal(e.approx, e.approx + 3, was->second.approx)) continue;
        }
        auto k = niCk.find(key);
        if (k == niCk.end()) {
            if (!t->infoSubset) ++t->infoMissing;
            continue;
        }
        ++t->infos;
        // A scrubbed neighbour's entry is compared with the split navmesh taken out of our list the way its links were (when none is left).
        std::vector<std::string> ourEdge = e.edge, ourPref = e.pref;
        if (t->scrubbedGone.count(key)) {
            ourEdge.erase(std::remove(ourEdge.begin(), ourEdge.end(), t->skipKey), ourEdge.end());
            ourPref.erase(std::remove(ourPref.begin(), ourPref.end(), t->skipKey), ourPref.end());
        }
        if (ourEdge == k->second.edge && ourPref == k->second.pref) ++t->infoLinks;
        else if (firstDiff->empty()) *firstDiff = std::string(c.name) + " NVMI " + key + ": edge links";
        if (e.doors == k->second.doors) {
            ++t->infoDoors;
        } else {
            std::string a, b;
            for (const auto& x : e.doors) a += " " + x;
            for (const auto& x : k->second.doors) b += " " + x;
            printf("    NVMI door links differ: %s %s: ours [%s ] CK [%s ]\n", c.name, key.c_str(), a.c_str(), b.c_str());
        }
        if (std::equal(e.approx, e.approx + 3, k->second.approx) && e.pct == k->second.pct) ++t->infoApprox;
        else if (firstDiff->empty()) *firstDiff = std::string(c.name) + " NVMI " + key + ": position or preferred percentage";
        if (e.island == k->second.island) ++t->infoIsland;
    }
    // The other way: every navmesh and door record that this op wrote (it differs from the input's copy, or is not in the input) and the CK
    // did not, and every record that is deleted on one side only.
    {
        auto bytesOf = [](const Plugin& pl, const Record& r) {
            std::string out = std::to_string(r.flags & 0x20) + ":";
            std::vector<Plugin::RawSub> subs;
            pl.RawSubrecords(r, &subs);
            for (const auto& x : subs) {
                out += x.sig;
                out.append(reinterpret_cast<const char*>(x.bytes.data()), x.bytes.size());
            }
            return out;
        };
        auto collect = [&](const Plugin& pl) {
            std::map<std::string, std::pair<std::string, bool>> m;  // key -> (bytes, deleted)
            for (const Record& r : pl.records())
                if (r.type == "NAVM" || r.type == "REFR") m[navfin::LowerKey(pl.FormKey(r.formId))] = {bytesOf(pl, r), (r.flags & 0x20) != 0};
            return m;
        };
        const auto mi = collect(*pi), mo = collect(*po), mc = collect(*pc);
        for (const auto& [key, v] : mo) {
            if (key == t->skipKey) continue;
            auto was = mi.find(key);
            if (was != mi.end() && was->second.first == v.first) continue;  // not written here
            auto ck2 = mc.find(key);
            if (ck2 == mc.end()) {
                ++t->oursOnly;
                if (firstDiff->empty()) *firstDiff = std::string(c.name) + " " + key + ": written here, not by the CK";
            } else if (ck2->second.second != v.second) {
                ++t->deletedBad;
                if (firstDiff->empty()) *firstDiff = std::string(c.name) + " " + key + ": deleted on one side only";
            }
        }
        for (const auto& [key, v] : mc) {
            if (!v.second || key == t->skipKey) continue;
            auto o = mo.find(key);
            if (o == mo.end() || !o->second.second) {
                ++t->deletedBad;
                if (firstDiff->empty()) *firstDiff = std::string(c.name) + " " + key + ": deleted by the CK, not here";
            }
        }
    }
    // Every door the CK wrote: its XNDP against ours (or against the master's when we did not write it).
    const auto xo = XndpsOf(*po), xc = XndpsOf(*pc);
    std::set<std::string> doorKeys;
    for (const Record& r : pc->records())
        if (r.type == "REFR") doorKeys.insert(navfin::LowerKey(pc->FormKey(r.formId)));
    for (const std::string& d : doorKeys) {
        auto kc = xc.find(d);
        const std::string ckv = kc == xc.end() ? "" : kc->second;
        std::string ours;
        auto ko = xo.find(d);
        bool have = false;
        for (const Record& r : po->records()) have = have || (r.type == "REFR" && navfin::LowerKey(po->FormKey(r.formId)) == d);
        if (have) ours = ko == xo.end() ? "" : ko->second;
        else ours = ViewXndp(view, d);
        if (ours == "?") continue;
        ++t->doorsSeen;
        if (ours != ckv) {
            ++t->doorsBad;
            if (firstDiff->empty()) *firstDiff = std::string(c.name) + " door " + d + ": XNDP " + ours + " (ours) against " + ckv + " (CK)";
        }
    }
}

// One input plugin run through the op, and the navmeshes the CK wrote compared with ours. The master scans are kept between runs.
struct CkRunner {
    std::map<std::string, std::pair<std::unique_ptr<Plugin>, std::shared_ptr<navfin::FileScan>>> files;
    std::unique_ptr<Fixture> keep;
    std::string firstDiff;
    // Runs the op on `in` (cell c.cell) and compares with the CK's output `ck`. False: a file is missing or the op refused.
    // `opExtra`: JSON members added to the op. `result`, `oursOut`: the op's result and the plugin it wrote.
    bool Run(const CkCase& c, const std::filesystem::path& in, const std::filesystem::path& ck, bool split, CkTotals* tot, uint64_t* ranCount, uint64_t* refusedCount, OpResult* result = nullptr, Bytes* oursOut = nullptr,
             const char* opExtra = "") {
        if (!FinExists(in) || !FinExists(ck)) return false;
        Bytes input = ReadBytes(in);
        Fixture f(input, (std::string(c.name) + ".esp").c_str());
        f.ed->SetDataFolder(kFinGameData);
        if (keep) f.ed->AdoptNavCache(*keep->ed);
        OpResult r = f.ed->Apply(Op((std::string("{\"op\":\"finalize-navmesh\",\"cell\":\"") + c.cell + "\"" + (split ? ",\"split-tjunctions\":\"yes\"" : "") + opExtra + "}").c_str()));
        if (!keep) keep = std::make_unique<Fixture>(input, "keep.esp"), keep->ed->SetDataFolder(kFinGameData), keep->ed->AdoptNavCache(*f.ed);
        if (result) *result = r;
        if (!r.ok) {
            ++*refusedCount;
            printf("  %s: %s: %s\n", c.name, r.code.c_str(), r.message.c_str());
            return false;
        }
        ++*ranCount;
        // The load order as the input plugin names it (its masters, each with its own masters first): the doors as they stand.
        std::vector<std::shared_ptr<navfin::FileScan>> scans;
        {
            std::string err;
            auto pin = Plugin::FromMemory(input.data(), input.size(), (std::string(c.name) + ".esp").c_str(), g_catalog, &err);
            for (const std::string& m : pin->mastersUtf8()) {
                auto it = files.find(m);
                if (it == files.end()) {
                    std::unique_ptr<Plugin> p = Plugin::Open((std::filesystem::path(kFinGameData) / std::filesystem::u8path(m)).wstring(), g_catalog, &err);
                    std::shared_ptr<navfin::FileScan> sc = p ? navfin::ScanFile(*p, m) : nullptr;
                    it = files.emplace(m, std::make_pair(std::move(p), sc)).first;
                }
                if (it->second.second) scans.push_back(it->second.second);
            }
        }
        const navfin::View view = navfin::BuildView(scans);
        if (oursOut) *oursOut = f.Out();
        if (!tot->skipKey.empty()) {
            Value v;
            std::string perr;
            const Value* isl = ParseJson(ResultJson(r), &v, &perr) && v.Find("finalize") ? v.Find("finalize")->Find("disconnected_parts") : nullptr;
            if (isl)
                for (const Value& i : isl->Items()) {
                    if (const Value* st = i.Find("stays"))
                        if (const Value* tr = st->Find("triangles"))
                            for (size_t j = 0; j < tr->Items().size(); ++j) tot->remap[static_cast<int>(Num(&tr->Items()[j]))] = static_cast<int>(j);
                    if (const Value* nn = i.Find("new_navmeshes"))
                        for (const Value& x : nn->Items())
                            if (const Value* tr = x.Find("triangles"))
                                for (const Value& ti : tr->Items()) tot->moved.insert(static_cast<int>(Num(&ti)));
                }
        }
        CompareCk(c, input, f.Out(), ReadBytes(ck), tot, &firstDiff, view);
        return true;
    }
};

unsigned long long U64(uint64_t v) { return static_cast<unsigned long long>(v); }

void PrintCkTotals(const char* what, uint64_t ran, uint64_t refused, const CkTotals& t) {
    printf("  %s: %llu runs (%llu refused), %llu navmeshes: %llu exact; geometry %llu, resolved links %llu (of %llu edges), table order where written %llu (kept as was %llu), doors %llu (table order where written %llu, kept as was %llu), flags %llu, cover %llu, grid header %llu;\n"
           "    grid entries %llu differ of %llu (%llu navmeshes of %llu); info entries %llu (links %llu, doors %llu, position %llu, island flag %llu; %llu with no CK entry); door XNDP %llu seen, %llu differ\n",
           what, U64(ran), U64(refused), U64(t.copies), U64(t.exact), U64(t.geometry), U64(t.links), U64(t.linkEdges), U64(t.linkOrder), U64(t.orderKept), U64(t.doors), U64(t.doorOrder), U64(t.doorOrderKept), U64(t.flags), U64(t.cover),
           U64(t.gridHeader), U64(t.gridDiff), U64(t.gridEntries), U64(t.gridNavsDiff), U64(t.gridNavs), U64(t.infos), U64(t.infoLinks), U64(t.infoDoors), U64(t.infoApprox), U64(t.infoIsland), U64(t.infoMissing), U64(t.doorsSeen), U64(t.doorsBad));
}

void TestFinCk() {
    if (!FinExists(kFinCkDir) || !FinExists(kFinGameData)) {
        printf("  (finalize against the Creation Kit skipped: SKQE_FIN_CK_DIR / SKQE_GAME_DATA not set)\n");
        return;
    }
    CkTotals t;
    CkRunner runner;
    uint64_t ran = 0, refused = 0;
    for (const CkCase& c : kCkCases)
        runner.Run(c, std::filesystem::path(kFinCkDir) / L"plugins" / (std::string(c.name) + ".esp"), std::filesystem::path(kFinCkDir) / L"out" / (std::string(c.name) + ".fin.esp"), false, &t, &ran, &refused);
    PrintCkTotals("finalize against the CK", ran, refused, t);
    if (!runner.firstDiff.empty()) printf("    first difference: %s\n", runner.firstDiff.c_str());
    CHECK(refused == 0 && ran >= 20);
    // What the Creation Kit made of the links, the doors, the flags and the cover list, and the grid's header, finalize makes too.
    CHECK(t.geometry == 0);
    CHECK(t.links == 0);
    CHECK(t.linkOrder == 0);
    CHECK(t.doors == 0);
    CHECK(t.flags == 0);
    CHECK(t.cover == 0);
    CHECK(t.gridHeader == 0);
    CHECK(t.doorsBad == 0);
    // The info entries made here agree with the Creation Kit's: links, position and percentage, bounds presence.
    CHECK(t.infos >= 15 && t.infoMissing == 0 && t.infoLinks == t.infos && t.infoApprox == t.infos && t.infoIsland == t.infos);
    // The grid's cells: the rule is the Creation Kit's to within degenerate touches (doc: S5, under 0.1% of the entries).
    CHECK(t.gridEntries > 10000 && t.gridDiff * 500 < t.gridEntries);
    // The two runs with T-junction splits (the hidden CK crashed on them until its tooling was fixed): ours splits the same edges.
    const std::filesystem::path bb = BlackboxItem(L"01-split-crash");
    if (FinExists(bb)) {
        CkTotals sp;
        uint64_t sran = 0, srefused = 0;
        const CkCase ff = {"ff_split", "Skyrim.esm:008FAA"}, mw = {"mixwater", "Skyrim.esm:0095E6"};
        runner.Run(ff, bb / L"inputs" / L"fck_FF_split.esp", bb / L"outputs" / L"ff_split.fin.esp", true, &sp, &sran, &srefused);
        runner.Run(mw, bb / L"inputs" / L"fck_MixwaterMillExterior.esp", bb / L"outputs" / L"mixwater.fin.esp", true, &sp, &sran, &srefused);
        PrintCkTotals("finalize with splits against the CK", sran, srefused, sp);
        CHECK(sran == 2 && srefused == 0);
        // Every field of every navmesh the CK wrote agrees but a few grid entries (degenerate touches), new vertex order included.
        CHECK(sp.copies >= 20 && sp.geometry == 0 && sp.links == 0 && sp.linkOrder == 0 && sp.doors == 0 && sp.flags == 0 && sp.cover == 0 && sp.gridHeader == 0);
        CHECK(sp.gridDiff * 500 < sp.gridEntries);
    }
}

// --- the black-box runs of the Creation Kit (one folder an item under SKQE_FIN_BLACKBOX) -------------------------------------

std::vector<std::string> CsvLine(const std::string& line) {
    std::vector<std::string> out;
    std::string cur;
    bool q = false;
    for (size_t i = 0; i < line.size(); ++i) {
        const char ch = line[i];
        if (q) {
            if (ch == '"' && i + 1 < line.size() && line[i + 1] == '"') cur += '"', ++i;
            else if (ch == '"') q = false;
            else cur += ch;
        } else if (ch == '"') {
            q = true;
        } else if (ch == ',') {
            out.push_back(cur);
            cur.clear();
        } else if (ch != '\r') {
            cur += ch;
        }
    }
    out.push_back(cur);
    return out;
}

struct BbVariant {
    std::string name, cell, mode, finStatus, plainStatus;
};

std::vector<BbVariant> BbVariants(const std::filesystem::path& dir) {
    std::vector<BbVariant> out;
    std::ifstream f(dir / L"runs.csv");
    std::string line;
    std::vector<std::string> head;
    while (std::getline(f, line)) {
        if (line.empty()) continue;
        std::vector<std::string> c = CsvLine(line);
        if (head.empty()) {
            head = c;
            continue;
        }
        auto col = [&](const char* n) -> std::string {
            for (size_t i = 0; i < head.size() && i < c.size(); ++i)
                if (head[i] == n) return c[i];
            return "";
        };
        BbVariant v;
        v.name = col("variant"), v.cell = col("cell"), v.mode = col("mode"), v.finStatus = col("finalize_status"), v.plainStatus = col("plain_status");
        out.push_back(v);
    }
    return out;
}

// The result of one variant: whether every navmesh the CK wrote (that we can compare) is the same, with what differs first.
struct BbResult {
    std::string name;
    bool ran = false, match = false;
    CkTotals t;
    std::string diff;
};

bool Matches(const CkTotals& t) {
    return t.copies > 0 && t.exact == t.copies && t.doorsBad == 0 && t.oursOnly == 0 && t.deletedBad == 0 && t.infoMissing == 0 && t.infoLinks == t.infos && t.infoApprox == t.infos && t.infoIsland == t.infos;
}

// Every variant of an item that has a CK output (the finalize output, or for a plain-resave-only run the plain one, which the CK
// results say is the same thing for the rules they test): finalize-navmesh on the input, against the output.
bool CkMadeNavmesh(const std::filesystem::path& ck);

std::vector<BbResult> RunBbItem(CkRunner& runner, const wchar_t* item, bool plainOk, const char* opExtra = "") {
    std::vector<BbResult> res;
    const std::filesystem::path dir = BlackboxItem(item);
    if (!FinExists(dir)) return res;
    const std::wstring only = FinEnv(L"SKQE_FIN_BB_ONLY");  // a part of a variant's name: run just those
    for (const BbVariant& v : BbVariants(dir)) {
        if (!only.empty() && std::filesystem::u8path(v.name).wstring().find(only) == std::wstring::npos) continue;
        std::filesystem::path out;
        const std::filesystem::path base = dir / L"outputs" / std::filesystem::u8path(v.name);
        if (v.finStatus == "OK") out = base.wstring() + L".fin.esp";
        else if (plainOk && v.mode == "plain" && v.plainStatus == "OK") out = base.wstring() + L".plain.esp";
        else continue;
        // The controls of 14b are live navmeshes: a plain resave is not a finalize for them.
        if (std::wstring(item) == L"14b-deleted-navmesh-navi" && (v.name.rfind("14b4", 0) == 0 || v.name.rfind("14b5", 0) == 0 || v.name.rfind("14b6", 0) == 0 || v.name.rfind("14b7", 0) == 0 || v.name.rfind("14b8", 0) == 0)) continue;
        BbResult r;
        r.name = v.name;
        r.t.lenientGrid = true;
        // 14b: the CK writes the info entries it needs, not the whole input list: only that the deleted navmesh has none is compared.
        if (std::wstring(item) == L"14b-deleted-navmesh-navi") r.t.infoSubset = true, r.t.noNvmi = "skyrim.esm:016688";
        // A save-rules run in which the Creation Kit split disconnected parts off: the navmesh that was split is compared by its report (below), the rest by field.
        if (std::wstring(item) == L"06-save-rules" && CkMadeNavmesh(out)) r.t.skipKey = "skyrim.esm:016688";
        const std::string cell = v.cell;
        const std::string nm = v.name;
        CkCase c = {nm.c_str(), cell.c_str()};
        const std::filesystem::path in = dir / L"inputs" / std::filesystem::u8path(v.name + ".esp");
        // A save-rules run in which the Creation Kit split disconnected parts off: skqeedit does not split and ignores multi-part navmeshes: the run succeeds, with no
        // refusal and no multi-part warning. (The analysis of what the Creation Kit made of them is compared by TestFinBlackboxParts.)
        if (!r.t.skipKey.empty()) {
            const Bytes input = ReadBytes(in);
            Fixture f(input, (v.name + ".esp").c_str());
            f.ed->SetDataFolder(kFinGameData);
            OpResult o = f.ed->Apply(Op((std::string("{\"op\":\"finalize-navmesh\",\"cell\":\"") + v.cell + "\"" + opExtra + "}").c_str()));
            r.ran = true;
            bool warned = false;
            for (const auto& w : o.warnings) warned = warned || w.find("disconnected part") != std::string::npos;
            r.match = o.ok && !warned;
            if (!r.match) r.diff = o.ok ? std::string("a multi-part warning was given") : o.code + ": " + o.message;
            res.push_back(r);
            continue;
        }
        uint64_t ran = 0, refused = 0;
        runner.firstDiff.clear();
        r.ran = runner.Run(c, in, out, true, &r.t, &ran, &refused, nullptr, nullptr, opExtra);
        if (!r.ran) {
            if (FinExists(in) && FinExists(out)) r.diff = "refused";
            else continue;
        }
        r.match = r.ran && Matches(r.t);
        if (r.ran && !r.match) {
            r.diff = runner.firstDiff.empty() ? "" : runner.firstDiff + "; ";
            char b[200];
            snprintf(b, sizeof(b), "copies %llu exact %llu, infos %llu (links %llu, approx %llu, island %llu, missing %llu), doorsBad %llu, written here only %llu, deleted on one side %llu", U64(r.t.copies), U64(r.t.exact), U64(r.t.infos), U64(r.t.infoLinks), U64(r.t.infoApprox),
                     U64(r.t.infoIsland), U64(r.t.infoMissing), U64(r.t.doorsBad), U64(r.t.oursOnly), U64(r.t.deletedBad));
            r.diff += b;
        }
        res.push_back(r);
    }
    return res;
}

// Item 14a: the Creation Kit's plain resave of a navmesh with clockwise triangles against `--clockwise rewind`. A plain resave is not a finalize (a finalize
// rebuilds the portals), so only what a save does to the triangle is compared: the vertices of every triangle, its flags and cover word but the link bits,
// the neighbour slots that are not links on either side, and the cover list.
struct RawTri {
    uint16_t v[3], n[3];
    uint32_t word;
};

std::vector<RawTri> RawTris(const Bytes& nvnm) {
    std::vector<RawTri> out;
    auto u32 = [&](size_t p) { return static_cast<uint32_t>(nvnm[p] | nvnm[p + 1] << 8 | nvnm[p + 2] << 16 | static_cast<uint32_t>(nvnm[p + 3]) << 24); };
    auto u16 = [&](size_t p) { return static_cast<uint16_t>(nvnm[p] | nvnm[p + 1] << 8); };
    if (nvnm.size() < 24) return out;
    size_t p = 16;
    p += 4 + 12 * u32(p);
    const uint32_t nt = u32(p);
    p += 4;
    for (uint32_t i = 0; i < nt && p + 16 <= nvnm.size(); ++i, p += 16) {
        RawTri t;
        for (int k = 0; k < 3; ++k) t.v[k] = u16(p + 2 * k), t.n[k] = u16(p + 6 + 2 * k);
        t.word = u32(p + 12);
        out.push_back(t);
    }
    return out;
}

void TestFinBlackbox14a() {
    const std::filesystem::path dir = BlackboxItem(L"14a-clockwise-slots");
    if (!FinExists(dir) || !FinExists(kFinGameData)) return;
    const std::wstring only = FinEnv(L"SKQE_FIN_BB_ONLY");
    CkRunner runner;
    size_t runs = 0, equal = 0, cwTris = 0;
    std::string first;
    for (const BbVariant& v : BbVariants(dir)) {
        if (v.plainStatus != "OK" || v.name.rfind("14a0", 0) == 0) continue;
        if (!only.empty() && std::filesystem::u8path(v.name).wstring().find(only) == std::wstring::npos) continue;
        const std::filesystem::path in = dir / L"inputs" / std::filesystem::u8path(v.name + ".esp");
        const std::filesystem::path ck = dir / L"outputs" / std::filesystem::u8path(v.name + ".plain.esp");
        if (!FinExists(in) || !FinExists(ck)) continue;
        CkTotals tot;
        uint64_t ran = 0, refused = 0;
        Bytes ours;
        const std::string cell = v.cell, nm = v.name;
        CkCase c = {nm.c_str(), cell.c_str()};
        if (!runner.Run(c, in, ck, true, &tot, &ran, &refused, nullptr, &ours, ",\"clockwise\":\"rewind\"")) continue;
        ++runs;
        std::string err;
        Bytes ckb = ReadBytes(ck);
        auto po = Plugin::FromMemory(ours.data(), ours.size(), "o.esp", g_catalog, &err);
        auto pc = Plugin::FromMemory(ckb.data(), ckb.size(), "c.esp", g_catalog, &err);
        const Record *ro = po ? po->Find(0x016688) : nullptr, *rc = pc ? pc->Find(0x016688) : nullptr;
        bool ok = ro && rc;
        std::string why = ok ? "" : "navmesh 016688 missing";
        if (ok) {
            const PNav a = ReadNavRec(*po, *ro), b = ReadNavRec(*pc, *rc);
            const std::vector<RawTri> ta = RawTris(a.raw), tb = RawTris(b.raw);
            ok = ta.size() == tb.size() && a.cover == b.cover;
            if (!ok) why = "triangle count or cover list";
            for (size_t i = 0; ok && i < ta.size(); ++i) {
                const RawTri &x = ta[i], &y = tb[i];
                bool same = std::equal(x.v, x.v + 3, y.v) && (x.word >> 3) == (y.word >> 3);
                for (int k = 0; k < 3; ++k)
                    if (!((x.word >> k) & 1) && !((y.word >> k) & 1) && x.n[k] != y.n[k]) same = false;
                if (!same) {
                    ok = false;
                    why = "triangle " + std::to_string(i);
                }
            }
        }
        // Clockwise triangles of the input: the number the Creation Kit turned over.
        Bytes inb = ReadBytes(in);
        auto pi = Plugin::FromMemory(inb.data(), inb.size(), "i.esp", g_catalog, &err);
        if (pi && pi->Find(0x016688)) {
            const PNav a = ReadNavRec(*pi, *pi->Find(0x016688));
            // The whole rule, link bits and portal slots included: the turn applied straight to the input's navmesh (what a plain resave does)
            // against the Creation Kit's output, every triangle field and the cover list. The run above skips the link half, because a finalize
            // makes the portals again.
            if (ok && pc && pc->Find(0x016688)) {
                const PNav b = ReadNavRec(*pc, *pc->Find(0x016688));
                const std::function<navfin::Handle(uint32_t)> same = [](uint32_t st) { return static_cast<navfin::Handle>(st); };
                navfin::Nav turned, theirs;
                std::string why2;
                if (navfin::ParseNvnm(a.raw.data(), a.raw.size(), same, &turned, &why2) && navfin::ParseNvnm(b.raw.data(), b.raw.size(), same, &theirs, &why2)) {
                    for (navfin::Tri& t : turned.tris) {
                        if (t.v[0] >= turned.verts.size() || t.v[1] >= turned.verts.size() || t.v[2] >= turned.verts.size()) continue;
                        const navfin::V3 &p0 = turned.verts[t.v[0]], &p1 = turned.verts[t.v[1]], &p2 = turned.verts[t.v[2]];
                        if ((p1.x - p0.x) * (p2.y - p0.y) - (p2.x - p0.x) * (p1.y - p0.y) < 0) navfin::TurnTriangleCk(t);
                    }
                    bool full = turned.tris.size() == theirs.tris.size() && navfin::CoverList(turned) == theirs.cover;
                    for (size_t i = 0; full && i < turned.tris.size(); ++i)
                        full = std::equal(turned.tris[i].v, turned.tris[i].v + 3, theirs.tris[i].v) && std::equal(turned.tris[i].slot, turned.tris[i].slot + 3, theirs.tris[i].slot) &&
                               turned.tris[i].word == theirs.tris[i].word;
                    if (!full) {
                        ok = false;
                        why = "the turn applied to the input differs from the CK's resave";
                    }
                }
            }
            for (size_t i = 0; i < a.t.size(); ++i) {
                const auto &p0 = a.v[static_cast<size_t>(a.t[i].v[0])], &p1 = a.v[static_cast<size_t>(a.t[i].v[1])], &p2 = a.v[static_cast<size_t>(a.t[i].v[2])];
                cwTris += (p1[0] - p0[0]) * (p2[1] - p0[1]) - (p2[0] - p0[0]) * (p1[1] - p0[1]) < 0;
            }
        }
        equal += ok;
        if (!ok && first.empty()) first = v.name + ": " + why;
    }
    printf("  black box 14a-clockwise-slots: %zu of %zu runs equal to the CK (%zu clockwise triangles in the inputs): vertices, flags and cover but the link bits, slots that are not links, cover list%s%s\n", equal, runs, cwTris,
           first.empty() ? "" : "; first difference: ", first.c_str());
    if (only.empty() && FinEnv(L"SKQE_FIN_BB_ITEMS").empty()) CHECK(runs >= 14 && equal == runs);
}

// Item 14b, a new empty navmesh: the Creation Kit does not save it at all (no record, no info entry, the next object id as in the input). A plain resave is not a
// finalize, so only that is compared.
void TestFinBlackbox14bNew() {
    const std::filesystem::path dir = BlackboxItem(L"14b-deleted-navmesh-navi");
    if (!FinExists(dir) || !FinExists(kFinGameData)) return;
    CkRunner runner;
    size_t runs = 0, equal = 0;
    std::string first;
    for (const BbVariant& v : BbVariants(dir)) {
        if (v.plainStatus != "OK" || !(v.name.rfind("14b6", 0) == 0 || v.name.rfind("14b7", 0) == 0 || v.name.rfind("14b8", 0) == 0)) continue;
        const std::filesystem::path in = dir / L"inputs" / std::filesystem::u8path(v.name + ".esp");
        const std::filesystem::path ck = dir / L"outputs" / std::filesystem::u8path(v.name + ".plain.esp");
        if (!FinExists(in) || !FinExists(ck)) continue;
        CkTotals tot;
        uint64_t ran = 0, refused = 0;
        Bytes ours;
        const std::string cell = v.cell, nm = v.name;
        CkCase c = {nm.c_str(), cell.c_str()};
        if (!runner.Run(c, in, ck, true, &tot, &ran, &refused, nullptr, &ours, ",\"empty-navmeshes\":\"delete\"")) continue;
        ++runs;
        std::string err;
        Bytes inb = ReadBytes(in), ckb = ReadBytes(ck);
        auto po = Plugin::FromMemory(ours.data(), ours.size(), "o.esp", g_catalog, &err);
        auto pi = Plugin::FromMemory(inb.data(), inb.size(), "i.esp", g_catalog, &err);
        auto pc = Plugin::FromMemory(ckb.data(), ckb.size(), "c.esp", g_catalog, &err);
        auto hasNew = [](const Plugin& p) {
            for (const Record& r : p.records())
                if (r.type == "NAVM" && (r.formId & 0xFFFFFF) == 0x5900) return true;
            return false;
        };
        auto nviNew = [](const Plugin& p) {
            for (const auto& kv : NaviOfPlugin(p))
                if (kv.first.size() >= 7 && kv.first.compare(kv.first.size() - 7, 7, ":005900") == 0) return true;
            return false;
        };
        const bool ok = po && pi && pc && hasNew(*pi) && !hasNew(*po) && !hasNew(*pc) && !nviNew(*po) && !nviNew(*pc) && po->info().nextObjectId == pi->info().nextObjectId && pc->info().nextObjectId == pi->info().nextObjectId;
        equal += ok;
        if (!ok && first.empty()) first = v.name;
    }
    printf("  black box 14b new empty navmesh: %zu of %zu runs: no record, no info entry, next object id unchanged, as the CK%s%s\n", equal, runs, first.empty() ? "" : "; first difference: ", first.c_str());
    if (FinEnv(L"SKQE_FIN_BB_ITEMS").empty() && FinEnv(L"SKQE_FIN_BB_ONLY").empty()) CHECK(runs == 3 && equal == runs);
}

// Item 16 of the black-box runs: the Creation Kit splits a navmesh's disconnected parts at save only if no edge of the navmesh is inconsistent; otherwise it writes the navmesh
// back as it is. For every run's input plugin: each navmesh with several disconnected parts is predicted (the gate, navfin::CheckSplitGate: analysis only) and compared with what the Creation Kit
// did (its triangle count changed: split; the same: kept, and then its vertices and triangles must be byte-equal).
bool NavmeshOf(const Plugin& p, const Record& r, navfin::Nav* nav) {
    std::vector<Plugin::RawSub> subs;
    if (!p.RawSubrecords(r, &subs)) return false;
    for (const auto& s : subs)
        if (s.sig == "NVNM") {
            std::string why;
            return navfin::ParseNvnm(s.bytes.data(), s.bytes.size(), [](uint32_t v) { return static_cast<navfin::Handle>(v); }, nav, &why);
        }
    return false;
}

void TestFinBlackbox16() {
    const std::filesystem::path dir = BlackboxItem(L"16-multi-island-navmeshes");
    if (!FinExists(dir) || !FinExists(kFinGameData)) {
        printf("  (multi-part runs skipped: SKQE_FIN_BLACKBOX / SKQE_GAME_DATA not set)\n");
        return;
    }
    const std::wstring only = FinEnv(L"SKQE_FIN_BB_ONLY");
    size_t runs = 0, navs = 0, right = 0, split = 0, kept = 0;
    std::string firstDiff;
    for (const BbVariant& v : BbVariants(dir)) {
        if (v.plainStatus != "OK" || (!only.empty() && std::filesystem::u8path(v.name).wstring().find(only) == std::wstring::npos)) continue;
        const std::filesystem::path in = dir / L"inputs" / std::filesystem::u8path(v.name + ".esp");
        const std::filesystem::path ck = dir / L"outputs" / std::filesystem::u8path(v.name + ".plain.esp");
        if (!FinExists(in) || !FinExists(ck)) continue;
        Bytes inb = ReadBytes(in), ckb = ReadBytes(ck);
        ++runs;
        std::string err;
        auto pi = Plugin::FromMemory(inb.data(), inb.size(), "i.esp", g_catalog, &err);
        auto pc = Plugin::FromMemory(ckb.data(), ckb.size(), "c.esp", g_catalog, &err);
        if (!pi || !pc) continue;
        std::set<std::string> seen;
        for (const Record& rec : pi->records()) {
            if (rec.type != "NAVM" || (rec.flags & 0x20)) continue;
            navfin::Nav a;
            if (!NavmeshOf(*pi, rec, &a) || navfin::DisconnectedParts(a).size() < 2) continue;
            const std::string key = navfin::LowerKey(pi->FormKey(rec.formId));
            const Record* out = pc->Find(rec.formId);
            navfin::Nav b;
            if (!out || !NavmeshOf(*pc, *out, &b)) continue;
            ++navs;
            const bool did = b.tris.size() != a.tris.size();  // the Creation Kit split it
            bool same = true;
            if (!did) same = a.verts.size() == b.verts.size() && a.tris.size() == b.tris.size() && std::equal(a.verts.begin(), a.verts.end(), b.verts.begin(), [](const navfin::V3& x, const navfin::V3& y) { return x.x == y.x && x.y == y.y && x.z == y.z; });
            const bool predictedSplit = navfin::CheckSplitGate(a).wouldSplit;  // the analysis alone (the gate): skqeedit does not split
            const bool ok = predictedSplit == did && same;
            right += ok;
            (did ? split : kept)++;
            if (!ok && firstDiff.empty()) firstDiff = v.name + " " + key + ": predicted " + (predictedSplit ? "split" : "kept") + ", the Creation Kit " + (did ? "split it" : "kept it");
        }
    }
    printf("  black box 16 multi-part navmeshes: %zu navmeshes in %zu runs, prediction equal on %zu (the Creation Kit split %zu, kept %zu)%s%s\n", navs, runs, right, split, kept, firstDiff.empty() ? "" : "; first difference: ", firstDiff.c_str());
    if (only.empty() && FinEnv(L"SKQE_FIN_BB_ITEMS").empty()) CHECK(runs >= 40 && navs >= 40 && right == navs);
}

// The gate on the Bethesda masters: the 27 vanilla multi-part navmeshes of the black-box scan have the gate counts the scan found (open slot with a shared pair, slot
// without pair, same direction), every edge counted once from its own triangle; and over every navmesh of the masters the gate fires exactly when the navmesh integrity
// rules for a shared pair without matching slots (C-NAVM-019, 020, 021, 022) find something.
void TestFinGateReal() {
    const std::filesystem::path scan = BlackboxItem(L"16-multi-island-navmeshes") / L"scan.csv";
    if (!FinExists(kFinMasters) || !FinExists(scan)) {
        printf("  (gate on the masters skipped: SKQE_FIN_MASTERS / SKQE_FIN_BLACKBOX not set)\n");
        return;
    }
    std::map<std::string, std::unique_ptr<Plugin>> plugins;
    auto open = [&](const std::string& name) -> Plugin* {
        auto it = plugins.find(name);
        if (it == plugins.end()) {
            std::string err;
            it = plugins.emplace(name, Plugin::Open(kFinMasters + std::filesystem::u8path(name).wstring(), g_catalog, &err)).first;
        }
        return it->second.get();
    };
    std::ifstream f(scan);
    std::string line;
    std::vector<std::string> head;
    size_t rows = 0, equal = 0;
    while (std::getline(f, line)) {
        std::vector<std::string> c = CsvLine(line);
        if (head.empty()) {
            head = c;
            continue;
        }
        auto col = [&](const char* n) -> std::string {
            for (size_t i = 0; i < head.size() && i < c.size(); ++i)
                if (head[i] == n) return c[i];
            return "";
        };
        if (col("source") != "vanilla") continue;
        const std::string form = col("formid");
        const std::string owner = form.substr(0, form.find(':'));
        Plugin* p = open(owner);
        if (!p) continue;
        const uint32_t id = static_cast<uint32_t>(std::stoul(form.substr(form.find(':') + 1), nullptr, 16));
        const Record* rec = nullptr;
        for (const Record& r : p->records())
            if (r.type == "NAVM" && (r.formId & 0xFFFFFF) == id) rec = &r;
        navfin::Nav nav;
        if (!rec || !NavmeshOf(*p, *rec, &nav)) continue;
        ++rows;
        const navfin::SplitGate g = navfin::CheckSplitGate(nav);
        equal += std::to_string(g.openSlotSharedPair) == col("gate_open_pair") && std::to_string(g.slotWithoutPair) == col("gate_slot_nopair") && std::to_string(g.sameDirection) == col("gate_same_dir");
    }
    // Every navmesh of the masters: the gate against the integrity rules.
    uint64_t navs = 0, gated = 0, ruled = 0, agree = 0;
    for (const char* name : {"Skyrim.esm", "Update.esm", "Dawnguard.esm", "HearthFires.esm", "Dragonborn.esm"}) {
        Plugin* p = open(name);
        if (!p) continue;
        for (const Record& r : p->records()) {
            navfin::Nav nav;
            if (r.type != "NAVM" || (r.flags & 0x20) || !NavmeshOf(*p, r, &nav) || nav.tris.empty()) continue;
            ++navs;
            const bool g = !navfin::CheckSplitGate(nav).wouldSplit;
            std::vector<navint::Issue> issues;
            navint::CheckMesh(nav, &issues);
            bool rule = false;
            for (const navint::Issue& i : issues) rule = rule || std::string(i.rule) == "C-NAVM-019" || std::string(i.rule) == "C-NAVM-020" || std::string(i.rule) == "C-NAVM-021" || std::string(i.rule) == "C-NAVM-022";
            gated += g, ruled += rule, agree += g == rule;
        }
    }
    printf("  split gate on the masters: %zu of %zu vanilla multi-part navmeshes with the scan's gate counts; over %llu navmeshes %llu gated, %llu with a C-NAVM-019..022 finding, the same on %llu\n", equal, rows, U64(navs), U64(gated), U64(ruled),
           U64(agree));
    CHECK(rows == 27 && equal == rows);
}

// Whether the CK's output holds a navmesh the plugin itself made (an disconnected part split off): the variants of the save-rules item that do are
// compared by TestFinBlackboxParts, not field by field (this op does not split).
bool CkMadeNavmesh(const std::filesystem::path& ck) {
    std::string err;
    Bytes b = ReadBytes(ck);
    auto p = Plugin::FromMemory(b.data(), b.size(), "ck.esp", g_catalog, &err);
    if (!p) return false;
    for (const Record& rec : p->records())
        if (rec.type == "NAVM" && (rec.formId >> 24) >= p->mastersUtf8().size()) return true;
    return false;
}

void TestFinBlackbox() {
    if (!FinExists(kFinGameData) || kFinBlackbox.empty()) {
        printf("  (finalize against the black-box runs skipped: SKQE_FIN_BLACKBOX / SKQE_GAME_DATA not set)\n");
        return;
    }
    CkRunner runner;
    // What each item must reach: every run with a CK output equal to ours (the save-rules item but the disconnected part splits), and at least this many runs.
    struct Want {
        const wchar_t* item;
        size_t runs;
    };
    for (const Want& want : {Want{L"01-split-crash", 2}, Want{L"02-split-thresholds", 43}, Want{L"03-grid-height", 121}, Want{L"04-door-search", 15}, Want{L"05-edge-tie-stripping", 27}, Want{L"06-save-rules", 17}, Want{L"14b-deleted-navmesh-navi", 3}, Want{L"14c-door-off-navmesh", 7}}) {
        const wchar_t* item = want.item;
        const std::wstring items = FinEnv(L"SKQE_FIN_BB_ITEMS");  // e.g. "02,04": only those items
        const bool filtered = !items.empty() || !FinEnv(L"SKQE_FIN_BB_ONLY").empty();
        if (!items.empty() && items.find(std::wstring(item).substr(0, 2)) == std::wstring::npos) continue;
        const bool save = std::wstring(item) == L"06-save-rules" || std::wstring(item) == L"14b-deleted-navmesh-navi";
        const std::vector<BbResult> r = RunBbItem(runner, item, std::wstring(item) == L"03-grid-height" || std::wstring(item) == L"14b-deleted-navmesh-navi",
                                                  save ? ",\"empty-navmeshes\":\"delete\",\"clockwise\":\"rewind\"" : ",\"clockwise\":\"rewind\"");
        size_t n = 0, m = 0;
        size_t allowed = 0;  // runs equal only after the one allowed difference (the neighbours' links into moved triangles) is taken out
        for (const BbResult& x : r) ++n, m += x.match, allowed += x.match && !x.t.scrubbed.empty();
        printf("  black box %ls: %zu of %zu runs equal to the CK, both ways (%zu strictly, %zu with the one allowed difference)%s\n", item, m, n, m - allowed, allowed, save ? " (the runs in which the CK split disconnected parts are refused here, the plugin untouched)" : "");
        for (const BbResult& x : r)
            if (!x.match) printf("    %s: %s\n", x.name.c_str(), x.diff.c_str());
        fflush(stdout);
        if (!filtered) {
            CHECK(n >= want.runs);
            // The disconnected part-split runs differ only in the neighbours' links into the triangles that moved (taken out of our copy before comparing).
            CHECK(m == n);
        }
    }
}

// The disconnected part variants of the save-rules item: the Creation Kit splits a navmesh with several disconnected parts into new navmeshes at every save. Nothing here does
// split; the analysis (navfin::MakePartsReport) says what would be made. It is compared with the navmeshes the Creation Kit wrote: how many new ones, the triangles of
// each (the same vertex coordinates, in the order the report gives), the vertices in order of first use, and the object ids.
struct PartTotals {
    int variants = 0, matched = 0, controls = 0, controlsOk = 0, newNavs = 0, newNavsOk = 0;
    std::string firstDiff;
};

void CompareParts(const std::string& variant, const std::filesystem::path& in, const std::filesystem::path& ck, const std::string& cell, PartTotals* t) {
    (void)cell;
    Bytes inBytes = ReadBytes(in);
    std::string err;
    auto pin = Plugin::FromMemory(inBytes.data(), inBytes.size(), variant + ".esp", g_catalog, &err);
    Bytes ckBytes = ReadBytes(ck);
    auto pck = Plugin::FromMemory(ckBytes.data(), ckBytes.size(), variant + ".esp", g_catalog, &err);
    if (!pin || !pck) {
        ++t->variants;
        if (t->firstDiff.empty()) t->firstDiff = variant + ": a plugin did not load";
        return;
    }
    // The input's navmeshes with several disconnected parts, by the analysis alone (navfin::MakePartsReport).
    std::vector<std::pair<uint32_t, navfin::PartsReport>> reports;
    for (const Record& rec : pin->records()) {
        if (rec.type != "NAVM" || (rec.flags & 0x20)) continue;
        navfin::Nav a;
        navfin::PartsReport pr;
        if (NavmeshOf(*pin, rec, &a) && navfin::MakePartsReport(rec.formId, a, &pr)) reports.push_back({rec.formId & 0xFFFFFF, std::move(pr)});
    }
    // The navmeshes the CK wrote that the input does not hold, by id.
    std::vector<std::pair<uint32_t, PNav>> fresh;
    std::map<uint32_t, PNav> ckNav;
    for (const Record& rec : pck->records()) {
        if (rec.type != "NAVM" || (rec.flags & 0x20)) continue;
        const bool own = (rec.formId >> 24) >= pck->mastersUtf8().size();  // a record the plugin itself makes, not an override
        if (own) fresh.push_back({rec.formId & 0xFFFFFF, ReadNavRec(*pck, rec)});
        else ckNav[rec.formId & 0xFFFFFF] = ReadNavRec(*pck, rec);
    }
    std::sort(fresh.begin(), fresh.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    const size_t reported = reports.size();
    if (fresh.empty()) {
        ++t->controls;
        if (reported == 0 || !reports[0].second.gate.wouldSplit) ++t->controlsOk;
        else if (t->firstDiff.empty()) t->firstDiff = variant + ": disconnected parts that the gate lets through, the CK made no new navmesh";
        return;
    }
    ++t->variants;
    // The input navmesh that was split: the one the analysis names.
    bool ok = reported == 1 && reports[0].second.gate.wouldSplit;
    if (ok) {
        const navfin::PartsReport& i0 = reports[0].second;
        const uint32_t id = reports[0].first;
        const Record* orig = nullptr;
        for (const Record& rec : pin->records())
            if (rec.type == "NAVM" && (rec.formId & 0xFFFFFF) == id) orig = &rec;
        PNav origNav = orig ? ReadNavRec(*pin, *orig) : PNav();
        ok = orig && i0.pieces.size() - 1 == fresh.size() && ckNav.count(id) && ckNav[id].t.size() == i0.pieces[0].size();
        auto coords = [](const PNav& n, int v) { return n.v[static_cast<size_t>(v)]; };
        // The CK's navmesh `c` is the triangles `tris` of `origNav` with the vertices `verts`.
        auto same = [&](const PNav& c, const std::vector<uint32_t>& tris, const std::vector<uint32_t>& verts) {
            if (c.t.size() != tris.size() || c.v.size() != verts.size()) return false;
            for (size_t j = 0; j < c.v.size(); ++j)
                if (c.v[j] != coords(origNav, static_cast<int>(verts[j]))) return false;
            for (size_t j = 0; j < c.t.size(); ++j) {
                const int ti = static_cast<int>(tris[j]);
                for (int k = 0; k < 3; ++k)
                    if (c.v[static_cast<size_t>(c.t[j].v[k])] != coords(origNav, origNav.t[static_cast<size_t>(ti)].v[k])) return false;
                if ((c.t[j].flags & 0x400) != (origNav.t[static_cast<size_t>(ti)].flags & 0x400)) return false;
            }
            return true;
        };
        if (!ok && t->firstDiff.empty())
            t->firstDiff = variant + ": counts: orig " + std::to_string(orig != nullptr) + " new " + std::to_string(i0.pieces.size() - 1) + " of " + std::to_string(fresh.size()) + ", CK stay triangles " +
                           std::to_string(ckNav.count(id) ? ckNav[id].t.size() : 0) + " against " + std::to_string(i0.pieces[0].size());
        if (ok) ok = same(ckNav[id], i0.pieces[0], i0.vertices[0]);
        if (!ok && t->firstDiff.empty()) t->firstDiff = variant + ": the navmesh that stays differs (vertices " + std::to_string(ckNav[id].v.size()) + " against " + std::to_string(i0.vertices[0].size()) + ")";
        for (size_t k = 0; ok && k < fresh.size(); ++k) {
            const bool geo = same(fresh[k].second, i0.pieces[k + 1], i0.vertices[k + 1]);
            // The id: the input's next object id + 0x5100 + k.
            const bool idOk = fresh[k].first == (pin->info().nextObjectId & 0xFFFFFF) + 0x5100 + k;
            ++t->newNavs;
            t->newNavsOk += geo && idOk;
            if (!(geo && idOk)) {
                ok = false;
                if (t->firstDiff.empty()) t->firstDiff = variant + ": new navmesh " + std::to_string(k) + (geo ? "" : " geometry") + (idOk ? "" : " object id");
            }
        }
    }
    if (ok) ++t->matched;
    else if (t->firstDiff.empty()) t->firstDiff = variant + ": disconnected parts differ from the CK";
}

void TestFinBlackboxParts() {
    const std::filesystem::path dir = BlackboxItem(L"06-save-rules");
    if (!FinExists(dir) || !FinExists(kFinGameData)) {
        printf("  (disconnected part report against the CK skipped: SKQE_FIN_BLACKBOX / SKQE_GAME_DATA not set)\n");
        return;
    }
    PartTotals t;
    for (const BbVariant& v : BbVariants(dir)) {
        if (v.name.rfind("6a", 0) != 0 || v.finStatus != "OK") continue;
        const std::filesystem::path in = dir / L"inputs" / std::filesystem::u8path(v.name + ".esp");
        const std::filesystem::path ck = dir / L"outputs" / std::filesystem::u8path(v.name + ".fin.esp");
        if (!FinExists(in) || !FinExists(ck)) continue;
        CompareParts(v.name, in, ck, v.cell, &t);
    }
    printf("  disconnected parts against the CK (06-save-rules): %d splitting variants, %d reports equal (%d of %d new navmeshes); %d controls with no split, %d reported none\n", t.variants, t.matched, t.newNavsOk, t.newNavs, t.controls,
           t.controlsOk);
    if (!t.firstDiff.empty()) printf("    first difference: %s\n", t.firstDiff.c_str());
    CHECK(t.variants >= 10 && t.matched == t.variants);
    CHECK(t.controls >= 2 && t.controlsOk == t.controls);
}

// --- the Bethesda masters ---------------------------------------------------------------------------------------------

struct CorpusRow {
    std::string cell, kind;
    int navs = 0, changed = 0, linksAdded = 0, linksRemoved = 0, doors = 0, entries = 0, splits = 0, parts = 0, oneWay = 0, noNav = 0, gridChanged = 0, coverChanged = 0, orderKept = 0, geometryChanged = 0;
    int flagsChanged = 0, newEntries = 0;
    std::map<std::string, int> infoDiffers;
    long long ms = 0;
    std::string status;
    bool stale() const { return linksAdded || linksRemoved; }
};

CorpusRow RunCorpusCell(Fixture& f, const std::string& cell, bool exterior) {
    CorpusRow row;
    row.cell = cell;
    row.kind = exterior ? "exterior" : "interior";
    const auto t0 = std::chrono::steady_clock::now();
    OpResult r = f.ed->Apply(Op(("{\"op\":\"finalize-navmesh\",\"cell\":\"" + cell + "\",\"plan\":true,\"split-tjunctions\":\"yes\"}").c_str()));
    row.ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    if (!r.ok) {
        row.status = r.code;
        return row;
    }
    row.status = "ok";
    Value v;
    std::string err;
    if (!ParseJson(ResultJson(r), &v, &err) || !v.Find("finalize")) return row;
    const Value& fin = *v.Find("finalize");
    auto count = [&](const char* k) { return fin.Find(k) ? static_cast<int>(fin.Find(k)->Items().size()) : 0; };
    row.navs = static_cast<int>(fin.Find("navmeshes_unchanged") ? fin.Find("navmeshes_unchanged")->Items().size() : 0);
    row.splits = count("splits"), row.parts = count("disconnected_parts"), row.oneWay = count("one_way_links_cleaned"), row.noNav = count("markers_on_no_navmesh");
    row.orderKept = count("link_order_only_kept_as_was"), row.doors = count("doors_changed");
    if (const Value* ni = fin.Find("navi")) {
        row.entries = ni->Find("entries") ? static_cast<int>(ni->Find("entries")->Items().size()) : 0;
        if (const Value* en = ni->Find("entries"))
            for (const Value& e : en->Items()) {
                if (e.Find("new") && e.Find("new")->AsBool()) ++row.newEntries;
                if (const Value* d = e.Find("differs"))
                    for (const Value& x : d->Items()) ++row.infoDiffers[x.AsString()];
            }
    }
    if (const Value* ch = fin.Find("navmeshes_changed")) {
        row.changed = static_cast<int>(ch->Items().size());
        for (const Value& n : ch->Items()) {
            row.linksAdded += n.Find("links_added") ? static_cast<int>(n.Find("links_added")->Items().size()) : 0;
            row.linksRemoved += n.Find("links_removed") ? static_cast<int>(n.Find("links_removed")->Items().size()) : 0;
            row.gridChanged += n.Find("grid_changed") && n.Find("grid_changed")->AsBool();
            row.coverChanged += n.Find("cover_changed") && n.Find("cover_changed")->AsBool();
            row.flagsChanged += n.Find("flags_changed") ? static_cast<int>(Num(n.Find("flags_changed"))) : 0;
            const Value* vs = n.Find("vertices");
            const Value* ts = n.Find("triangles");
            auto same = [](const Value* x) {
                if (!x || !x->IsString()) return true;
                const std::string& s = x->AsString();
                const size_t a = s.find(" -> ");
                return a == std::string::npos || s.substr(0, a) == s.substr(a + 4);
            };
            row.geometryChanged += !(same(vs) && same(ts));
            const int dl = (n.Find("door_links_added") ? static_cast<int>(n.Find("door_links_added")->Items().size()) : 0) + (n.Find("door_links_removed") ? static_cast<int>(n.Find("door_links_removed")->Items().size()) : 0);
            (void)dl;
        }
    }
    row.navs += row.changed;
    return row;
}

// The Bethesda masters: a sample of cells (the validation cells and every few hundredth cell), in plan mode. Interior
// cells come out unchanged; the report is checked for shape. SKQE_NAV_FINALIZE_CORPUS=<folder> runs every cell with navmeshes
// and writes the rows to <folder>\cells.tsv.
void TestFinCorpus() {
    if (!FinExists(kFinGameData)) {
        printf("  (finalize on the Bethesda masters skipped: SKQE_GAME_DATA not set)\n");
        return;
    }
    const char* base[] = {"Skyrim.esm", "Update.esm", "Dawnguard.esm", "HearthFires.esm", "Dragonborn.esm"};
    std::vector<std::shared_ptr<navfin::FileScan>> scans;
    std::vector<std::unique_ptr<Plugin>> keep;
    for (const char* n : base) {
        std::string err;
        keep.push_back(Plugin::Open((std::filesystem::path(kFinGameData) / n).wstring(), g_catalog, &err));
        if (!keep.back()) return;
        scans.push_back(navfin::ScanFile(*keep.back(), n));
    }
    const navfin::View view = navfin::BuildView(scans);
    std::vector<std::pair<std::string, bool>> cells;  // key (as text), exterior
    for (const auto& [ckey, navs] : view.navsOfCell) {
        auto it = view.cells.find(ckey);
        if (it == view.cells.end() || navs.empty()) continue;
        const navfin::ScanCell& sc = view.Cell(it->second);
        if (sc.deleted || (!sc.worldKey.empty() && (!sc.hasGrid || sc.persistent))) continue;
        std::string text = ckey;
        for (char& c : text)
            if (c >= 'a' && c <= 'f') c = static_cast<char>(c - 32);
        const size_t colon = text.find(':');
        // The owner keeps its spelling: the plugin the key came from.
        std::string owner = ckey.substr(0, colon);
        for (const char* b : base)
            if (navfin::LowerKey(b) == owner) owner = b;
        cells.push_back({owner + ":" + text.substr(colon + 1), !sc.worldKey.empty()});
    }
    std::sort(cells.begin(), cells.end());
    const wchar_t* full = _wgetenv(L"SKQE_NAV_FINALIZE_CORPUS");
    std::vector<std::pair<std::string, bool>> run;
    const wchar_t* only = _wgetenv(L"SKQE_NAV_FINALIZE_CELLS");  // a file of cells (Owner.esm:XXXXXX, one a line) to run, with the corpus folder
    if (full && only) {
        std::ifstream in{std::filesystem::path(only)};
        std::string line;
        while (std::getline(in, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            for (const auto& c : cells)
                if (c.first == line) run.push_back(c);
        }
    } else if (full) {
        run = cells;
    } else {
        const char* must[] = {"Skyrim.esm:013A7E", "Skyrim.esm:0580A2", "Skyrim.esm:0152C0", "Skyrim.esm:037CC6", "Skyrim.esm:008FAA", "Skyrim.esm:009656", "Skyrim.esm:009712", "Skyrim.esm:0090E9"};
        for (const char* m : must)
            for (const auto& c : cells)
                if (c.first == m) run.push_back(c);
        for (size_t i = 0; i < cells.size(); i += 900) run.push_back(cells[i]);
    }
    Bytes in = PluginWith(0, 0x900, Bytes{}, {"Skyrim.esm", "Update.esm", "Dawnguard.esm", "HearthFires.esm", "Dragonborn.esm"});
    Fixture f(in, "Corpus.esp");
    f.ed->SetDataFolder(kFinGameData);
    std::vector<CorpusRow> rows;
    for (const auto& c : run) {
        rows.push_back(RunCorpusCell(f, c.first, c.second));
        if (full && rows.size() % 250 == 0) {
            printf("  %zu of %zu cells\n", rows.size(), run.size());
            fflush(stdout);
        }
    }
    uint64_t ok = 0, changedCells = 0, staleCells = 0, gridOnly = 0, interiorChanged = 0, interiors = 0, exteriors = 0, extChanged = 0, entriesOnly = 0, failed = 0;
    for (const CorpusRow& r : rows) {
        if (r.status != "ok") {
            ++failed;
            continue;
        }
        ++ok;
        (r.kind == "interior" ? interiors : exteriors)++;
        if (r.changed) {
            ++changedCells;
            if (r.kind == "interior") ++interiorChanged;
            else ++extChanged;
            if (r.stale()) ++staleCells;
            else if (r.gridChanged) ++gridOnly;
        } else if (r.entries) {
            ++entriesOnly;
        }
    }
    printf("  finalize on the masters: %zu cells run, %llu ok (%llu exterior, %llu interior), %llu failed; navmeshes changed in %llu cells (%llu with portal changes, %llu only the grid; interiors %llu); info entries only: %llu\n", rows.size(),
           static_cast<unsigned long long>(ok), static_cast<unsigned long long>(exteriors), static_cast<unsigned long long>(interiors), static_cast<unsigned long long>(failed), static_cast<unsigned long long>(changedCells),
           static_cast<unsigned long long>(staleCells), static_cast<unsigned long long>(gridOnly), static_cast<unsigned long long>(interiorChanged), static_cast<unsigned long long>(entriesOnly));
    if (full) {
        std::filesystem::path outDir(full);
        std::error_code ec;
        std::filesystem::create_directories(outDir, ec);
        std::ofstream o(outDir / L"cells.tsv", std::ios::binary);
        o << "cell\tkind\tstatus\tnavmeshes\tchanged\tlinks_added\tlinks_removed\tgrid_changed\tcover_changed\tgeometry_changed\tdoors\tinfo_entries\tsplits\tislands\tone_way\tmarker_none\torder_kept\tms\ttriangle_flags_changed\tnew_entries\tinfo_position\tinfo_pct\tinfo_flags\tinfo_edge\tinfo_pref\tinfo_doors\tinfo_island\tinfo_key\n";
        for (const CorpusRow& r : rows) {
            o << r.cell << '\t' << r.kind << '\t' << r.status << '\t' << r.navs << '\t' << r.changed << '\t' << r.linksAdded << '\t' << r.linksRemoved << '\t' << r.gridChanged << '\t' << r.coverChanged << '\t' << r.geometryChanged << '\t'
              << r.doors << '\t' << r.entries << '\t' << r.splits << '\t' << r.parts << '\t' << r.oneWay << '\t' << r.noNav << '\t' << r.orderKept << '\t' << r.ms << '\t' << r.flagsChanged << '\t' << r.newEntries;
            for (const char* k : {"position", "preferred_pct", "flags", "edge_links", "pref_edge_links", "door_links", "island", "cell_key"}) {
                auto it = r.infoDiffers.find(k);
                o << '\t' << (it == r.infoDiffers.end() ? 0 : it->second);
            }
            o << '\n';
        }
    }
    CHECK(failed == 0);
    CHECK(ok > 0);
    // What came out of the masters, pinned: per cell (navmeshes changed, links added, links removed, doors changed, info entries) for the
    // sampled cells, and over every cell when the whole corpus is run (a change in the counts is a change in the rules).
    struct Pin {
        const char* cell;
        int changed, added, removed, doors, entries;
    };
    static const Pin pins[] = {{"Skyrim.esm:008FAA", 0, 0, 0, 0, 0}, {"Skyrim.esm:0090E9", 0, 0, 0, 0, 0}, {"Skyrim.esm:009656", 1, 0, 0, 0, 1}, {"Skyrim.esm:009712", 3, 6, 3, 0, 1}, {"Skyrim.esm:013A7E", 0, 0, 0, 0, 0}, {"Skyrim.esm:0152C0", 0, 0, 0, 0, 0}, {"Skyrim.esm:037CC6", 0, 0, 0, 0, 0}, {"Skyrim.esm:0580A2", 0, 0, 0, 0, 0}};
    for (const CorpusRow& r : rows)
        for (const Pin& pin : pins)
            if (r.cell == pin.cell) CHECK(r.status == "ok" && r.changed == pin.changed && r.linksAdded == pin.added && r.linksRemoved == pin.removed && r.doors == pin.doors && r.entries == pin.entries);
    if (full && !only) {
        int cellsChanged = 0, added = 0, removed = 0, doors = 0, entries = 0, exteriors = 0, interiors = 0;
        for (const CorpusRow& r : rows) {
            cellsChanged += r.changed > 0, added += r.linksAdded, removed += r.linksRemoved, doors += r.doors, entries += r.entries;
            (r.kind == "exterior" ? exteriors : interiors) += 1;
        }
        CHECK(rows.size() == 8405 && exteriors == 7665 && interiors == 740);
        CHECK(cellsChanged == 794 && added == 916 && removed == 248 && doors == 38 && entries == 310);
    }
    if (!full) {
        // The interior validation cells came out of the Creation Kit unchanged, and do here.
        for (const CorpusRow& r : rows)
            if (r.cell == "Skyrim.esm:013A7E" || r.cell == "Skyrim.esm:0580A2" || r.cell == "Skyrim.esm:0152C0" || r.cell == "Skyrim.esm:037CC6") CHECK(r.status == "ok" && r.changed == 0);
    }
}

// add-sub and remove-sub of a whole NVNM are guarded like the raw NVNM edit is: refused unless forced.
void TestFinNvnmGuards() {
    Bytes in = FileOf(Grid());
    CHECK(Refused(in, R"({"op":"remove-sub","form":"Test.esp:000800","sig":"NVNM"})", "navmesh_geometry"));
    CHECK(Refused(in, R"({"op":"add-sub","form":"Test.esp:000800","sig":"NVNM","raw":"00"})", "navmesh_geometry"));
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"NVNM","force":true})"));
    CHECK(r.ok && BytesOf(f.Out(), 0x01000800, "NVNM").empty());
    CHECK(HasWarning(r, "NVNM removed"));
    // A navmesh with no NVNM takes one with force, and the bytes are the ones given.
    Bytes bare = PluginWith(0, 0x900, Group(Label("NAVM"), 0, Rec("NAVM", 0, 0x01000800, Sub("EDID", Str("Bare")))));
    const Bytes nv = Nvnm(Grid());
    std::string hex;
    for (uint8_t c : nv) {
        char b[4];
        snprintf(b, sizeof(b), "%02X", c);
        hex += b;
    }
    const std::string add = "{\"op\":\"add-sub\",\"form\":\"Test.esp:000800\",\"sig\":\"NVNM\",\"raw\":\"" + hex + "\"";
    CHECK(Refused(bare, (add + "}").c_str(), "navmesh_geometry"));
    Fixture g(bare);
    r = g.ed->Apply(Op((add + ",\"force\":true}").c_str()));
    CHECK(r.ok && BytesOf(g.Out(), 0x01000800, "NVNM") == nv && HasWarning(r, "NVNM added"));
    // Other subrecords of a navmesh are not guarded.
    Fixture h(in);
    r = h.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"EDID","value":"Nav"})"));
    CHECK(r.ok);
}

// One neighbour vertex that ends two neighbour border edges splits the edge once; two vertices at the same spot split it twice (the
// Creation Kit dedupes by vertex, not by position).
void TestFinSplitDedupe() {
    auto splitCounts = [&](bool coincident) {
        Sky sky(coincident ? L"skqeedit_fin44" : L"skqeedit_fin45");
        Mesh c = CMesh();
        Mesh e;
        e.world = kWorldId, e.gx = 1, e.gy = 0;
        if (coincident) {
            e.verts = {{4096, 2000, 0}, {4096, 1500, 0}, {4096, 1000, 0}, {5000, 1500, 0}, {4096, 1500, 0}};
            e.tris = {{{0, 1, 3}, {kNone, kNone, 1}, 0}, {{4, 2, 3}, {kNone, kNone, kNone}, 0}};  // slot 2 names triangle 1, which does not share the pair: an inconsistent edge, so the two parts are not refused
        } else {
            e.verts = {{4096, 2000, 0}, {4096, 1500, 0}, {4096, 1000, 0}, {5000, 1500, 0}};
            e.tris = {{{0, 1, 3}, {kNone, 1, kNone}, 0}, {{1, 2, 3}, {kNone, kNone, 0}, 0}};
        }
        Regrid(e);
        sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x800}, c), Nvmi({0x801}, e)});
        Run run(sky, R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100","split-tjunctions":"yes"})");
        PNav pc = ReadNav(run.Out(), 0x800);
        return std::make_pair(pc.v.size(), pc.t.size());
    };
    const auto shared = splitCounts(false), apart = splitCounts(true);
    CHECK(shared.first == 5 && shared.second == 3);   // one vertex, one split
    CHECK(apart.first == 6 && apart.second == 4);     // two vertices at one spot, two splits
}

// A navmesh with no triangles: the Creation Kit saves it as a deleted record and removes the links to it. The question comes first. Only a
// navmesh the output plugin holds as an override is touched (the runs of the Creation Kit are all that); one held elsewhere is left alone, and
// one the plugin made is refused.
void TestFinEmpty() {
    auto build = [&](Sky& sky) {
        Mesh c;  // no vertices, no triangles
        c.world = kWorldId, c.gx = 0, c.gy = 0;
        Mesh e = EMesh();
        // E's triangle 0, edge 0 holds a portal to the empty navmesh.
        e.tris[0].n[0] = 0;
        e.tris[0].word |= 1;
        e.links.push_back({0, 0x00000800, 0});
        sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x801, 0, {0x800}}, e)});
    };
    // The output plugin holds the empty navmesh: an override of the master's.
    auto holding = [&](Sky& sky) {
        std::string copy = "{\"op\":\"copy-as-override\",\"from\":\"" + std::filesystem::path(sky.dir / L"Skyrim.esm").u8string() + "\",\"form\":\"Skyrim.esm:000800\"}";
        for (size_t i = copy.find('\\'); i != std::string::npos; i = copy.find('\\', i + 2)) copy.insert(i, "\\");
        return std::make_unique<Run>(sky, copy.c_str());
    };
    auto apply = [&](Run& run, const char* json) { run.r = run.f->ed->Apply(Op(json)); };
    {
        Sky sky(L"skqeedit_fin40");
        build(sky);
        auto run = holding(sky);
        CHECK(run->r.ok);
        const Bytes before = run->Out();
        apply(*run, kRunC);
        CHECK(!run->r.ok && run->r.code == "empty_navmesh" && run->r.confirm == "empty_navmesh");
        CHECK(Same(run->Out(), before));
    }
    {
        Sky sky(L"skqeedit_fin41");
        build(sky);
        auto run = holding(sky);
        apply(*run, R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100","empty-navmeshes":"keep"})");
        CHECK(run->r.ok);
        std::string err;
        const Bytes out = run->Out();
        auto p = Plugin::FromMemory(out.data(), out.size(), "Out.esp", g_catalog, &err);
        CHECK(p && p->Find(0x800) && !(p->Find(0x800)->flags & 0x20));
    }
    {
        Sky sky(L"skqeedit_fin42");
        build(sky);
        auto run = holding(sky);
        // A first finalize with keep writes an info entry for the empty navmesh; delete takes it out again.
        apply(*run, R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100","empty-navmeshes":"keep"})");
        apply(*run, R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100","empty-navmeshes":"delete"})");
        CHECK(run->r.ok);
        std::string err;
        const Bytes out = run->Out();
        auto p = Plugin::FromMemory(out.data(), out.size(), "Out.esp", g_catalog, &err);
        CHECK(p && p->Find(0x800) && (p->Find(0x800)->flags & 0x20));
        CHECK(BytesOf(out, 0x800, "NVNM").empty());
        const auto naviOut = ReadNavi(out);
        CHECK(!NaviOf(naviOut, 0x800));
        // E no longer links to it: its triangle's slot and link bit are clear and its link table is empty.
        PNav pe = ReadNav(out, 0x801);
        CHECK(pe.found && pe.links.empty() && pe.t.size() == 2 && pe.t[0].n[0] == 0xFFFF && (pe.t[0].flags & 1) == 0);
        // Run again on the result: nothing more to do.
        const Bytes once = run->Out();
        apply(*run, R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100","empty-navmeshes":"delete"})");
        CHECK(run->r.ok && Same(run->Out(), once));
    }
    {
        // The navmesh is the master's, not the plugin's: delete leaves it alone (a warning), writes no deleted override and adds no master.
        Sky sky(L"skqeedit_fin46");
        build(sky);
        Run run(sky, R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100","empty-navmeshes":"delete"})");
        CHECK(run.r.ok);
        bool said = false;
        for (const auto& w : run.r.warnings) said = said || w.find("is left alone") != std::string::npos;
        CHECK(said);
        std::string err;
        const Bytes out = run.Out();
        auto p = Plugin::FromMemory(out.data(), out.size(), "Out.esp", g_catalog, &err);
        CHECK(p && (!p->Find(0x800) || !(p->Find(0x800)->flags & 0x20)));
    }
}

// A navmesh with no triangles that the output plugin made (not an override): the Creation Kit does not save it at all. In the finalized cell it is the
// empty_navmesh question, and delete drops it (no record, not even a deleted one); in a neighbour cell a warning, and only delete drops it.
void TestFinEmptyNew() {
    auto runWith = [&](int gx, const char* opts) {
        Sky sky(gx == 0 ? L"skqeedit_fin50" : L"skqeedit_fin51");
        Mesh c = CMesh(), e = EMesh();
        Portal(&c, &e);
        sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x800, 0, {0x801}}, c), Nvmi({0x801, 0, {0x800}}, e)});
        Mesh empty;  // no vertices, no triangles
        empty.world = kWorldId, empty.gx = gx, empty.gy = 0;
        // The plugin overrides the cell (in its world) and holds a navmesh of its own there.
        const CellDef cell = gx == 0 ? CellDef{0x100, 0, 0, {{0x01000800, empty}}, {}, {}} : CellDef{0x101, 1, 0, {{0x01000800, empty}}, {}, {}};
        Bytes in = PluginWith(0, 0x900, Wrld({cell}), {"Skyrim.esm"});
        auto f = std::make_unique<Fixture>(in, "Out.esp");
        f->ed->SetDataFolder(sky.dir.wstring());
        const std::string op = std::string("{\"op\":\"finalize-navmesh\",\"cell\":\"Skyrim.esm:000100\"") + opts + "}";
        OpResult r = f->ed->Apply(Op(op.c_str()));
        return std::make_tuple(r, in, f->Out());
    };
    {
        // In the finalized cell: the question (it is not saved at all by the Creation Kit), nothing written.
        auto [r, in, out] = runWith(0, "");
        CHECK(!r.ok && r.code == "empty_navmesh");
    }
    {
        // delete: the navmesh is dropped, no record (not a deleted one).
        auto [r, in, out] = runWith(0, ",\"empty-navmeshes\":\"delete\"");
        CHECK(r.ok);
        CHECK(!HasRec(out, 0x01000800));
    }
    {
        auto [r, in, out] = runWith(0, ",\"empty-navmeshes\":\"keep\"");
        CHECK(r.ok && HasRec(out, 0x01000800));
    }
    {
        // In a neighbour cell: a warning, the finalize goes on, the navmesh stays; delete drops it.
        auto [r, in, out] = runWith(1, "");
        CHECK(r.ok && HasRec(out, 0x01000800));
        bool said = false;
        for (const auto& w : r.warnings) said = said || (w.find("new in Out.esp") != std::string::npos && w.find("neighbour") != std::string::npos);
        CHECK(said);
        auto [r2, in2, out2] = runWith(1, ",\"empty-navmeshes\":\"delete\"");
        CHECK(r2.ok && !HasRec(out2, 0x01000800));
    }
}

// A navmesh the output plugin made and no longer saves (empty, delete) may still be named by a plugin later in the load order (a placeholder it
// fills with geometry): with --load-order that plugin is named in a warning; without a later plugin there is none.
void TestFinEmptyNewDependent() {
    auto runWith = [&](bool later) {
        Sky sky(later ? L"skqeedit_fin54" : L"skqeedit_fin55");
        Mesh c = CMesh(), e = EMesh();
        Portal(&c, &e);
        sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x800, 0, {0x801}}, c), Nvmi({0x801, 0, {0x800}}, e)});
        // Later.esp has Out.esp as its master and a record that names Out.esp:000800 in a field.
        Bytes nameIt = Sub("DATA", Bytes{0x00, 0x08, 0x00, 0x00});
        WriteStub(sky.dir / L"Later.esp", 0, {"Out.esp"}, Group(Label("ACTI"), 0, Rec("ACTI", 0, 0x01000801, nameIt)));
        WriteStub(sky.dir / L"Out.esp", 0, {"Skyrim.esm"});  // the output plugin is in the data folder, so the load order places it
        WriteText(sky.dir / L"plugins.txt", later ? "*Out.esp\r\n*Later.esp\r\n" : "*Out.esp\r\n");
        Mesh empty;
        empty.world = kWorldId, empty.gx = 0, empty.gy = 0;
        Bytes in = PluginWith(0, 0x900, Wrld({CellDef{0x100, 0, 0, {{0x01000800, empty}}, {}, {}}}), {"Skyrim.esm"});
        auto f = std::make_unique<Fixture>(in, "Out.esp");
        f->ed->SetDataFolder(sky.dir.wstring());
        f->ed->SetLoadOrderPath((sky.dir / L"plugins.txt").wstring());
        OpResult r = f->ed->Apply(Op(R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100","empty-navmeshes":"delete"})"));
        return std::make_pair(r, f->Out());
    };
    {
        auto [r, out] = runWith(true);
        CHECK(r.ok && !HasRec(out, 0x01000800));
        CHECK(WarnsAbout(r, "Later.esp comes later", "ACTI"));
    }
    {
        auto [r, out] = runWith(false);
        CHECK(r.ok && !HasRec(out, 0x01000800));
        CHECK(!WarnsAbout(r, "comes later"));
    }
}

// The plugin's own copy of a navmesh that is the same as the one before it in the load order keeps the info entry the masters have (here a stale
// position) and none is written for it; a copy that differs gets its entry made again.
void TestFinOwnCopyUnchanged() {
    auto run = [&](bool change) {
        Sky sky(change ? L"skqeedit_fin53" : L"skqeedit_fin52");
        Mesh c = CMesh(), e = EMesh();
        Portal(&c, &e);
        Mesh f;  // a second navmesh of E's cell, far from the border
        f.world = kWorldId, f.gx = 1, f.gy = 0;
        f.verts = {{4600, 1100, 0}, {4700, 1100, 0}, {4700, 1200, 0}};
        f.tris = {{{0, 1, 2}, {kNone, kNone, kNone}, 0}};
        Regrid(f);
        // F's info entry in the master is stale: it holds E's position.
        sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}, {0x802, f}}, {}, {}}}, {Nvmi({0x800, 0, {0x801}}, c), Nvmi({0x801, 0, {0x800}}, e), Nvmi({0x802}, e)});
        std::string copy = "{\"op\":\"copy-as-override\",\"from\":\"" + std::filesystem::path(sky.dir / L"Skyrim.esm").u8string() + "\",\"form\":\"Skyrim.esm:000802\"}";
        for (size_t i = copy.find('\\'); i != std::string::npos; i = copy.find('\\', i + 2)) copy.insert(i, "\\");
        Run run(sky, copy.c_str());
        CHECK(run.r.ok);
        if (change) run.r = run.f->ed->Apply(Op(R"({"op":"move-vertex","form":"Skyrim.esm:000802","index":2,"x":4700,"y":1200,"z":9})"));
        run.r = run.f->ed->Apply(Op(kRunC));
        CHECK(run.r.ok);
        const auto navi = ReadNavi(run.Out());
        const NviRead* n = NaviOf(navi, 0x802);
        return std::make_pair(n != nullptr, n ? n->approx[0] : 0.0f);
    };
    const auto same = run(false);
    CHECK(!same.first);  // an unchanged copy gets no entry in the output plugin: the masters' stale one (E's position) is left as it is
    const auto changed = run(true);
    CHECK(changed.first && changed.second > 4650.0f && changed.second < 4700.0f);  // made again: F's own (4666.7)
}

// The copy right before the plugin's own decides, and a deleted one counts as different: a plugin in between that deleted the navmesh, then this plugin's
// copy (equal to the master's) is a different navmesh from what the load order had, so its info entry is made again. Without the plugin in between
// the entry stays.
void TestFinOwnCopyAfterDeleted() {
    auto run = [&](bool deletedBetween) {
        Sky sky(deletedBetween ? L"skqeedit_fin56" : L"skqeedit_fin57");
        Mesh c = CMesh(), e = EMesh();
        Portal(&c, &e);
        Mesh f;
        f.world = kWorldId, f.gx = 1, f.gy = 0;
        f.verts = {{4600, 1100, 0}, {4700, 1100, 0}, {4700, 1200, 0}};
        f.tris = {{{0, 1, 2}, {kNone, kNone, kNone}, 0}};
        Regrid(f);
        sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}, {0x802, f}}, {}, {}}}, {Nvmi({0x800, 0, {0x801}}, c), Nvmi({0x801, 0, {0x800}}, e), Nvmi({0x802}, e)});
        // Mod.esp deletes F (or only touches another cell's navmesh E's neighbour: here it holds nothing of F).
        const Bytes deleted = Rec("NAVM", 0x20, 0x00000802, Bytes{});
        const CellDef cell = deletedBetween ? CellDef{0x101, 1, 0, {}, deleted, {}} : CellDef{0x100, 0, 0, {}, {}, {}};
        WriteStub(sky.dir / L"Mod.esp", 0, {"Skyrim.esm"}, Wrld({cell}));
        std::string copy = "{\"op\":\"copy-as-override\",\"from\":\"" + std::filesystem::path(sky.dir / L"Skyrim.esm").u8string() + "\",\"form\":\"Skyrim.esm:000802\"}";
        for (size_t i = copy.find('\\'); i != std::string::npos; i = copy.find('\\', i + 2)) copy.insert(i, "\\");
        RunLo run(sky, copy.c_str(), "*Mod.esp\r\n");
        CHECK(run.r.ok);
        run.r = run.f->ed->Apply(Op(kRunC));
        CHECK(run.r.ok);
        const auto navi = ReadNavi(run.Out());
        const NviRead* n = NaviOf(navi, 0x802);
        return std::make_pair(n != nullptr, n ? n->approx[0] : 0.0f);
    };
    const auto kept = run(false);
    CHECK(!kept.first);  // same: nothing is written for it
    const auto again = run(true);
    CHECK(again.first && again.second > 4650.0f && again.second < 4700.0f);  // made again: F's own (4666.7)
}

// Whether the Creation Kit would split: only a navmesh whose every edge is consistent. A quad linked to itself and a lone triangle splits; an unlinked pair, a slot
// that names a triangle with no shared pair, or two triangles that run a shared edge the same way each keep the disconnected parts, and the report names the edge.
void TestFinSplitGate() {
    auto report = [&](const char* variant, std::vector<Tri> tris) {
        Sky sky(L"skqeedit_fin60");
        Mesh m;
        m.world = kWorldId, m.gx = 0, m.gy = 0;
        m.verts = {{100, 100, 0}, {1000, 100, 0}, {1000, 1000, 0}, {100, 1000, 0}, {2000, 100, 0}, {3000, 100, 0}, {3000, 1000, 0}};
        m.tris = tris;
        Regrid(m);
        sky.Master({{0x100, 0, 0, {{0x800, m}}, {}, {}}}, {Nvmi({0x800}, m)});
        Run run(sky, kRunC);
        CHECK(run.r.ok);
        Value rep;
        std::string err;
        ParseJson(ResultJson(run.r), &rep, &err);
        const Value* isl = rep.Find("finalize") ? rep.Find("finalize")->Find("disconnected_parts") : nullptr;
        (void)variant;
        return std::make_pair(rep, isl && isl->Items().size() == 1 ? isl->Items()[0] : Value());
    };
    auto counts = [&](const Value& i, const char* k) { return i.Find("blocking_counts") && i.Find("blocking_counts")->Find(k) ? static_cast<int>(Num(i.Find("blocking_counts")->Find(k))) : -1; };
    const Tri single = {{4, 5, 6}, {kNone, kNone, kNone}, 0};
    {
        auto [rep, i] = report("clean", {{{0, 1, 2}, {kNone, kNone, 1}, 0}, {{0, 2, 3}, {0, kNone, kNone}, 0}, single});
        CHECK(i.Find("ck_would_split") && i.Find("ck_would_split")->AsBool() && !i.Find("blocking_edges"));
    }
    {
        // The quad's two triangles share a vertex pair and their slots are open.
        auto [rep, i] = report("open", {{{0, 1, 2}, {kNone, kNone, kNone}, 0}, {{0, 2, 3}, {kNone, kNone, kNone}, 0}, single});
        CHECK(i.Find("ck_would_split") && !i.Find("ck_would_split")->AsBool());
        CHECK(counts(i, "open_slot_shared_pair") == 2 && counts(i, "slot_without_pair") == 0 && counts(i, "same_direction") == 0);
        const Value* be = i.Find("blocking_edges");
        CHECK(be && be->Items().size() == 2 && be->Items()[0].Find("rule") && be->Items()[0].Find("kind")->AsString() == "open_slot_shared_pair" && Num(be->Items()[0].Find("triangle")) == 0 && Num(be->Items()[0].Find("edge")) == 2);
    }
    {
        // The lone triangle's first slot names the quad's triangle, which has no such edge.
        auto [rep, i] = report("nopair", {{{0, 1, 2}, {kNone, kNone, 1}, 0}, {{0, 2, 3}, {0, kNone, kNone}, 0}, {{4, 5, 6}, {0, kNone, kNone}, 0}});
        CHECK(i.Find("ck_would_split") && !i.Find("ck_would_split")->AsBool() && counts(i, "slot_without_pair") == 1 && counts(i, "open_slot_shared_pair") == 0);
    }
    {
        // The second triangle runs the shared edge the same way as the first.
        auto [rep, i] = report("samedir", {{{0, 1, 2}, {kNone, kNone, 1}, 0}, {{0, 3, 2}, {kNone, kNone, 0}, 0}, single});
        CHECK(i.Find("ck_would_split") && !i.Find("ck_would_split")->AsBool() && counts(i, "same_direction") == 2);
    }
}

// The turn of one triangle, link half included: a portal in slot 0 (link bit 0) moves to slot 1 (link bit 1) with the cover fields of the two edges swapped
// and turned; the link in slot 1 goes to slot 0; slot 2, link bit 2 and the other bits stay.
void TestFinTurnTriangle() {
    navfin::Tri t;
    t.v[0] = 5, t.v[1] = 6, t.v[2] = 7;
    t.slot[0] = 3, t.slot[1] = 0xFFFF, t.slot[2] = 9;
    // Edge 0: link bit set, cover field N=2, S=1 (0x12) in bits 16-21; edge 1: field N=3, S=2 (0x23) in bits 22-27; bit 2 (a link) and bit 9 stay.
    t.word = 1u | 4u | 0x200u | (0x12u << 16) | (0x23u << 22);
    navfin::TurnTriangleCk(t);
    CHECK(t.v[0] == 6 && t.v[1] == 5 && t.v[2] == 7);
    CHECK(t.slot[0] == 0xFFFF && t.slot[1] == 3 && t.slot[2] == 9);
    CHECK((t.word & 3u) == 2u && (t.word & 4u) == 4u && (t.word & 0x200u) == 0x200u);
    CHECK(((t.word >> 16) & 0x3F) == navfin::TurnedCover(0x23) && ((t.word >> 22) & 0x3F) == navfin::TurnedCover(0x12));
    // Turning twice is the input again (N and S swap back; S is zero for N 0 or 1, none here).
    navfin::TurnTriangleCk(t);
    CHECK(t.v[0] == 5 && t.slot[0] == 3 && (t.word & 3u) == 1u && ((t.word >> 16) & 0x3F) == 0x12 && ((t.word >> 22) & 0x3F) == 0x23);
}

// A clockwise triangle: listed and left as it is by default; "clockwise":"rewind" turns over the one case the Creation Kit's output shows (only
// third slot open, no cover bits): the first two vertices swap and so do the first two slots. Any other case stays, with a warning.
void TestFinRewind() {
    auto run = [&](bool slotZero, const char* mode, bool slot2 = false) {
        Sky sky(slotZero ? L"skqeedit_fin43" : slot2 ? L"skqeedit_fin49" : L"skqeedit_fin47");
        Mesh c = CMesh(), e = EMesh();
        // C's triangle 1 (v0 v2 v3) is turned clockwise: (v2 v0 v3) has negative area.
        c.tris[1].v[0] = 2, c.tris[1].v[1] = 0;
        c.tris[1].n[0] = slotZero ? 0 : kNone;
        c.tris[1].n[1] = slotZero ? kNone : 0;
        c.tris[0].n[2] = kNone;
        c.tris[1].n[2] = slot2 ? 0 : kNone;
        Regrid(c);
        sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x800}, c), Nvmi({0x801}, e)});
        const std::string op = std::string("{\"op\":\"finalize-navmesh\",\"cell\":\"Skyrim.esm:000100\"") + mode + "}";
        Run r(sky, op.c_str());
        CHECK(r.r.ok);
        bool warned = false;
        for (const auto& w : r.r.warnings) warned = warned || w.find("clockwise triangle") != std::string::npos;
        CHECK(warned);
        Value rep;
        std::string err;
        ParseJson(ResultJson(r.r), &rep, &err);
        const Value* cw = rep.Find("finalize") ? rep.Find("finalize")->Find("clockwise_triangles") : nullptr;
        CHECK(cw && cw->Items().size() == 1 && Num(cw->Items()[0].Find("triangle")) == 1);
        return ReadNav(r.Out(), 0x800);
    };
    // Default: reported, not changed.
    PNav a = run(false, "");
    CHECK(a.found && a.t[1].v[0] == 2 && a.t[1].v[1] == 0 && a.t[1].n[1] == 0);
    // Rewind, the observed case (only slot 1 set): turned over, the slot in position 0.
    PNav b = run(false, ",\"clockwise\":\"rewind\"");
    CHECK(b.found && b.t[1].v[0] == 0 && b.t[1].v[1] == 2 && b.t[1].v[2] == 3 && b.t[1].n[0] == 0 && b.t[1].n[1] == 0xFFFF);
    // Rewind, slot 0 set: the first two slots swap too (the d-order-reversed run: neighbours in slots 0 and 1).
    PNav c = run(true, ",\"clockwise\":\"rewind\"");
    CHECK(c.found && c.t[1].v[0] == 0 && c.t[1].v[1] == 2 && c.t[1].n[1] == 0 && c.t[1].n[0] == 0xFFFF);
    // Slot 2 set: it stays where it is, the rest is swapped as before.
    PNav d = run(false, ",\"clockwise\":\"rewind\"", true);
    CHECK(d.found && d.t[1].v[0] == 0 && d.t[1].v[1] == 2 && d.t[1].n[0] == 0 && d.t[1].n[2] == 0);
}

// All splits are found once, from the border as it is before any split: the vertices a split makes do not split the neighbour's edges.
void TestFinSplitOnce() {
    Sky sky(L"skqeedit_fin48");
    Mesh c = CMesh();
    Mesh e;
    e.world = kWorldId, e.gx = 1, e.gy = 0;
    // One long border edge w0 -> w1 (y 2000 to 1000), and a short one p -> p2 (1500 to 1450) beside it. p and p2 split C's edge; the two new
    // vertices of C then lie along w0 -> w1, which a second look at the borders would split.
    e.verts = {{4096, 2000, 0}, {4096, 1000, 0}, {5000, 1500, 0}, {4096, 1500, 0}, {4096, 1450, 0}, {5000, 1450, 0}};
    e.tris = {{{0, 1, 2}, {kNone, kNone, 1}, 0}, {{3, 4, 5}, {kNone, kNone, kNone}, 0}};  // slot 2 names triangle 1 with no shared pair: an inconsistent edge, so the two parts are not refused
    Regrid(e);
    sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x800}, c), Nvmi({0x801}, e)});
    Run run(sky, R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100","split-tjunctions":"yes"})");
    CHECK(run.r.ok);
    PNav pc = ReadNav(run.Out(), 0x800), pe = ReadNav(run.Out(), 0x801);
    CHECK(pc.found && pc.v.size() == 6 && pc.t.size() == 4);
    // The neighbour's long edge is not split (it is written only when it changes: no record, or the same sizes).
    CHECK(!pe.found || (pe.v.size() == 6 && pe.t.size() == 2));
}

// ---- crash rules: the doors finalize-navmesh writes (XNDP) --------------------------------------------------------------------

// A door body with the patrol data of a finding (XPRD and XPPA, no topic) when `finding` is set.
Bytes DoorBody(uint32_t partner, float px, float py, float pz, bool finding) {
    Bytes x;
    U32(&x, partner);
    F32(&x, px), F32(&x, py), F32(&x, pz);
    for (int i = 0; i < 3; ++i) F32(&x, 0.0f);
    x.push_back(0), x.push_back(0), x.push_back(0), x.push_back(0);
    Bytes body = Join({Sub("NAME", Bytes{0x00, 0x09, 0x00, 0x00}), Sub("XTEL", x)});
    if (finding) body = Join({body, Sub("XPRD", Bytes(12, 0)), Sub("XPPA", Bytes{})});
    return Join({body, Sub("DATA", Bytes(24, 0))});
}

// The door finalize writes an XNDP into holds a finding of the input (R-REFR-005): it is the input's, not the op's. A half-built
// group made on the door in the session is still refused.
void TestFinDoorsCrashFindings() {
    // (b) a master's door with a finding, no master added: the override is new to the plugin, its finding is the master's
    {
        Sky sky(L"skqeedit_fincrash1");
        Mesh c = CMesh(), e = EMesh();
        Portal(&c, &e);
        const Bytes d = Rec("REFR", 0, 0x00000A00, DoorBody(0x00000A01, 50000, 50000, 0, true));
        const Bytes p = Door(0x00000A01, 0x00000A00, 3900, 1200, 5);
        sky.Master({{0x100, 0, 0, {{0x800, c}}, d, {}}, {0x101, 1, 0, {{0x801, e}}, p, {}}}, {Nvmi({0x800, 0, {0x801}, {}, {}}, c), Nvmi({0x801, 0, {0x800}}, e)});
        Run run(sky, kRunC);
        CHECK(run.r.ok);
        if (!run.r.ok) printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
        CHECK(XndpOf(run.Out(), 0x00000A00).has);
        if (!run.f->ed->CrashProblems().empty()) printf("  finalize refused the master door's finding: %s\n", run.f->ed->CrashProblems()[0].c_str());
        CHECK(run.f->ed->CrashProblems().empty());
    }
    // ... and a group made on a clean master door in the session is still refused
    {
        Sky sky(L"skqeedit_fincrash2");
        Mesh c = CMesh(), e = EMesh();
        Portal(&c, &e);
        const Bytes d = Rec("REFR", 0, 0x00000A00, DoorBody(0x00000A01, 50000, 50000, 0, false));
        const Bytes p = Door(0x00000A01, 0x00000A00, 3900, 1200, 5);
        sky.Master({{0x100, 0, 0, {{0x800, c}}, d, {}}, {0x101, 1, 0, {{0x801, e}}, p, {}}}, {Nvmi({0x800, 0, {0x801}, {}, {}}, c), Nvmi({0x801, 0, {0x800}}, e)});
        Bytes in = PluginWith(0, 0x900, Bytes{}, {"Skyrim.esm"});
        Fixture f(in, "Out.esp");
        f.ed->SetDataFolder(sky.dir.wstring());
        const std::string from = std::string(R"("from":")") + JsonPath(sky.dir / L"Skyrim.esm") + R"(")";
        OpResult co = f.ed->Apply(Op((std::string(R"({"op":"copy-as-override",)") + from + R"(,"form":"Skyrim.esm:000A00"})").c_str()));
        if (!co.ok) printf("  copy-as-override of the door: %s %s\n", co.code.c_str(), co.message.c_str());
        CHECK(co.ok);
        CHECK(f.ed->Apply(Op(R"({"op":"add-sub","form":"Skyrim.esm:000A00","sig":"XPRD","raw":"000000000000000000000000"})")).ok);
        CHECK(f.ed->Apply(Op(R"({"op":"add-sub","form":"Skyrim.esm:000A00","sig":"XPPA","raw":""})")).ok);
        OpResult r = f.ed->Apply(Op(kRunC));
        CHECK(!r.ok || !f.ed->CrashProblems().empty());
    }
    // (a) the plugin's own door with a finding, a master added by the op (Mod.esp holds the cell's navmesh)
    for (int session = 0; session < 2; ++session) {
        Sky sky(L"skqeedit_fincrash3");
        Mesh c = CMesh(), e = EMesh();
        sky.Master({{0x100, 0, 0, {}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x801}, e)});
        Bytes cell = Join({Sub("EDID", Str("Cell")), Sub("DATA", Bytes{0, 0}), Sub("XCLC", Xclc(0, 0))});
        Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 0, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
        Bytes modGroups = Group(Label("WRLD"), 0, Join({Rec("WRLD", 0, 0x0000003C, Sub("EDID", Str("Tamriel"))), Group(0x0000003C, 1, Group(0, 4, Group(0, 5, Join({Rec("CELL", 0, 0x00000100, cell), Group(0x00000100, 6, Group(0x00000100, 9, Navm(0x01000800, c)))}))))}));
        WriteBytes(sky.dir / L"Mod.esp", Join({Rec("TES4", 0, 0, tes4), modGroups}));
        WriteText(sky.dir / L"plugins.txt", "*Mod.esp\r\n");
        // Out.esp: its own interior cell with the door (000802) and its partner (000803); the partner's XTEL marks a spot of the cell
        const bool finding = session == 0;
        Bytes door = Rec("REFR", 0, 0x01000802, DoorBody(0x01000803, 50000, 50000, 0, finding));
        Bytes partner = Rec("REFR", 0, 0x01000803, DoorBody(0x01000802, 3900, 1200, 5, false));
        // (its doors sit in the cell of the master's world that Mod.esp's navmesh is in: an override of it, holding the new references)
        Bytes otes4 = Join({Sub("HEDR", Hedr(1.71f, 10, 0x804)), Sub("CNAM", Str("me")), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
        Bytes in = Join({Rec("TES4", 0, 0, otes4), Wrld({{0x100, 0, 0, {}, Join({door, partner}), {}}})});
        Fixture f(in, "Out.esp");
        f.ed->SetDataFolder(sky.dir.wstring());
        f.ed->SetLoadOrderPath((sky.dir / L"plugins.txt").wstring());
        if (!finding) {  // a group made in the session on the clean door
            CHECK(f.ed->Apply(Op(R"({"op":"add-sub","form":"Out.esp:000802","sig":"XPRD","raw":"000000000000000000000000"})")).ok);
            CHECK(f.ed->Apply(Op(R"({"op":"add-sub","form":"Out.esp:000802","sig":"XPPA","raw":""})")).ok);
        }
        OpResult r = f.ed->Apply(Op(kRunC));
        if (!r.ok) printf("  finalize with an own door (%s): %s %s\n", finding ? "input finding" : "session group", r.code.c_str(), r.message.c_str());
        if (finding) {
            CHECK(r.ok);
            CHECK(f.ed->masters() == (std::vector<std::string>{"Skyrim.esm", "Mod.esp"}));
            CHECK(XndpOf(f.Out(), 0x02000802).has);  // the door was written: it is the case
            if (!f.ed->CrashProblems().empty()) printf("  finalize refused the own door's finding: %s\n", f.ed->CrashProblems()[0].c_str());
            CHECK(f.ed->CrashProblems().empty());
        } else {
            CHECK(!r.ok || !f.ed->CrashProblems().empty());
        }
    }
}

// A door the op writes from a mod that is not a master of the output: the mod's copy is the record before.
void TestFinDoorsOverrideSources() {
    // (1) Mod.esp overrides the master's door D with a patrol that has no topic; Mod.esp is not added as a master
    for (int session = 0; session < 2; ++session) {
        Sky sky(L"skqeedit_fincrash4");
        Mesh c = CMesh(), e = EMesh();
        Portal(&c, &e);
        const Bytes d = Rec("REFR", 0, 0x00000A00, DoorBody(0x00000A01, 50000, 50000, 0, false));
        const Bytes p = Door(0x00000A01, 0x00000A00, 3900, 1200, 5);
        sky.Master({{0x100, 0, 0, {{0x800, c}}, d, {}}, {0x101, 1, 0, {{0x801, e}}, p, {}}}, {Nvmi({0x800, 0, {0x801}, {}, {}}, c), Nvmi({0x801, 0, {0x800}}, e)});
        Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 0, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
        const Bytes modDoor = Rec("REFR", 0, 0x00000A00, DoorBody(0x00000A01, 50000, 50000, 0, true));
        WriteBytes(sky.dir / L"Mod.esp", Join({Rec("TES4", 0, 0, tes4), Wrld({{0x100, 0, 0, {}, modDoor, {}}})}));
        WriteText(sky.dir / L"plugins.txt", "*Mod.esp\r\n");
        Bytes in = PluginWith(0, 0x900, Bytes{});
        Fixture f(in, "Out.esp");
        f.ed->SetDataFolder(sky.dir.wstring());
        f.ed->SetLoadOrderPath((sky.dir / L"plugins.txt").wstring());
        if (session == 1) {  // a bare XCZC made in the session on the override is still refused
            const std::string from = std::string(R"("from":")") + JsonPath(sky.dir / L"Mod.esp") + R"(")";
            CHECK(f.ed->Apply(Op((std::string(R"({"op":"copy-as-override",)") + from + R"(,"form":"Skyrim.esm:000A00"})").c_str())).ok);
            CHECK(f.ed->Apply(Op(R"({"op":"add-sub","form":"Skyrim.esm:000A00","sig":"XCZC","raw":"01000000"})")).ok);
        }
        OpResult r = f.ed->Apply(Op(kRunC));
        if (!r.ok) printf("  finalize with a mod's door (%d): %s %s\n", session, r.code.c_str(), r.message.c_str());
        if (session == 0) {
            CHECK(r.ok);
            CHECK(f.ed->masters() == (std::vector<std::string>{"Skyrim.esm"}));
            CHECK(XndpOf(f.Out(), 0x00000A00).has);
            if (!f.ed->CrashProblems().empty()) printf("  refused the mod door's finding: %s\n", f.ed->CrashProblems()[0].c_str());
            CHECK(f.ed->CrashProblems().empty());
            CHECK(WarnsAbout(r, "carries findings", "R-REFR-005"));
        } else {
            CHECK(!r.ok || !f.ed->CrashProblems().empty());
        }
    }
}

// The added master's door has the object ID of one of the plugin's own records: it is not that record, and its finding is the
// master's.
void TestFinCollidingDoorId() {
    {
        Sky sky(L"skqeedit_fincrash5");
        Mesh c = CMesh(), e = EMesh();
        sky.Master({{0x100, 0, 0, {}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x801}, e)});
        Bytes cell = Join({Sub("EDID", Str("Cell")), Sub("DATA", Bytes{0, 0}), Sub("XCLC", Xclc(0, 0))});
        Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 0, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
        Bytes modDoor = Rec("REFR", 0, 0x01000802, DoorBody(0x01000803, 50000, 50000, 0, true));
        Bytes modPartner = Rec("REFR", 0, 0x01000803, DoorBody(0x01000802, 3900, 1200, 5, false));
        Bytes modGroups = Group(Label("WRLD"), 0, Join({Rec("WRLD", 0, 0x0000003C, Sub("EDID", Str("Tamriel"))), Group(0x0000003C, 1, Group(0, 4, Group(0, 5, Join({Rec("CELL", 0, 0x00000100, cell), Group(0x00000100, 6, Group(0x00000100, 9, Join({Navm(0x01000800, c), modDoor, modPartner})))}))))}));
        WriteBytes(sky.dir / L"Mod.esp", Join({Rec("TES4", 0, 0, tes4), modGroups}));
        WriteText(sky.dir / L"plugins.txt", "*Mod.esp\r\n");
        // Out.esp: its own clean reference with the same object ID (000802) in a cell of its own
        Bytes own = Rec("REFR", 0, 0x01000802, Join({Sub("NAME", Bytes{0x00, 0x09, 0x00, 0x00}), Sub("DATA", Bytes(24, 0))}));
        Bytes icell = Join({Sub("EDID", Str("OwnCell")), Sub("DATA", Bytes{1, 0})});
        const uint32_t cellId = 0x01000801;
        Bytes interior = Group(Label("CELL"), 0, Group(1, 2, Group(0, 3, Join({Rec("CELL", 0, cellId, icell), Group(cellId, 6, Group(cellId, 9, own))}))));
        Bytes otes4 = Join({Sub("HEDR", Hedr(1.71f, 10, 0x804)), Sub("CNAM", Str("me")), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
        Fixture f(Join({Rec("TES4", 0, 0, otes4), interior}), "Out.esp");
        f.ed->SetDataFolder(sky.dir.wstring());
        f.ed->SetLoadOrderPath((sky.dir / L"plugins.txt").wstring());
        OpResult r = f.ed->Apply(Op(kRunC));
        if (!r.ok) printf("  finalize with a colliding door ID: %s %s\n", r.code.c_str(), r.message.c_str());
        CHECK(r.ok);
        CHECK(f.ed->masters() == (std::vector<std::string>{"Skyrim.esm", "Mod.esp"}));
        CHECK(XndpOf(f.Out(), 0x01000802).has);  // the door of Mod.esp, written into the override of it
        if (!f.ed->CrashProblems().empty()) printf("  refused: %s\n", f.ed->CrashProblems()[0].c_str());
        CHECK(f.ed->CrashProblems().empty());
    }
}

// The parent a copied door brings (its persistent cell, its world) is taken as the Creation Kit takes it: from the winning copy among
// the plugins finalize reads (the last of the selection, the whole active load order with --load-order), not from the door's own
// plugin. Mod.esp holds the door and a copy of the world and the cell (with the height data before DATA, R-CELL-001, when `finding`);
// Mod2.esp holds a later copy of the world and that cell only (its editor IDs tell it apart).
enum class Mod2Kind { Clean, Localized, Deleted, DeletedWorld, AddsMaster, MissingMaster };

struct ParentCase {
    bool finding = false;
    std::string plugins;  // plugins.txt; empty with noLoadOrder
    Mod2Kind mod2 = Mod2Kind::Clean;
    bool force = false;
    bool noLoadOrder = false;
    int outDeleted = 0;  // the output already holds the cell (1) or the world (2) as a deleted record
    std::vector<const char*> outMasters = {"Skyrim.esm"};
};

struct ParentOut {
    bool ok = false;
    std::string code, message, warnings;
    bool problems = false;
    bool carriedWarning = false;
    Bytes edid, mhdt, worldEdid;
    uint32_t cellFlags = 0;
    std::vector<std::string> masters;
};

ParentOut RunParentCase(const wchar_t* tag, const ParentCase& pc) {
    Sky sky(tag);
    Mesh c = CMesh(), e = EMesh();
    Portal(&c, &e);
    const Bytes d = Rec("REFR", 0x400, 0x00000A00, DoorBody(0x00000A01, 50000, 50000, 0, false));
    const Bytes p = Door(0x00000A01, 0x00000A00, 3900, 1200, 5);
    sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, p, {}}}, {Nvmi({0x800, 0, {0x801}, {}, {}}, c), Nvmi({0x801, 0, {0x800}}, e)}, {}, d);
    const char* const auxName = pc.mod2 == Mod2Kind::MissingMaster ? "Missing.esp" : "Aux.esp";
    auto tes4 = [&](bool aux) {
        Bytes t = Join({Sub("HEDR", Hedr(1.71f, 0, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
        if (aux) t = Join({t, Sub("MAST", Str(auxName)), Sub("DATA", Bytes(8, 0))});
        return Join({t, Sub("INTV", Bytes{1, 0, 0, 0})});
    };
    Bytes modBody = Join({Sub("EDID", Str("Persistent")), pc.finding ? Sub("MHDT", Bytes(1028, 0)) : Bytes{}, Sub("DATA", Bytes{0, 0}), Sub("XCLC", Xclc(0, 0))});
    Bytes modDoor = Rec("REFR", 0x400, 0x00000A00, DoorBody(0x00000A01, 50000, 50000, 0, false));
    Bytes modWrld = Group(Label("WRLD"), 0, Join({Rec("WRLD", 0, kWorldId, Sub("EDID", Str("Tamriel"))),
                                                   Group(kWorldId, 1, Join({Rec("CELL", 0x400, 0x000200, modBody), Group(0x000200, 6, Group(0x000200, 8, modDoor))}))}));
    WriteBytes(sky.dir / L"Mod.esp", Join({Rec("TES4", 0, 0, tes4(false)), modWrld}));
    WriteBytes(sky.dir / L"Aux.esp", Join({Rec("TES4", 0, 0, tes4(false)), Bytes{}}));
    const bool aux = pc.mod2 == Mod2Kind::AddsMaster || pc.mod2 == Mod2Kind::MissingMaster;
    Bytes cleanBody = Join({Sub("EDID", Str("Persistent2")), aux ? Sub("XOWN", U32Bytes(0x01000900)) : Bytes{}, Sub("DATA", Bytes{0, 0}), Sub("XCLC", Xclc(0, 0))});
    Bytes cell2 = pc.mod2 == Mod2Kind::Deleted ? Rec("CELL", 0x420, 0x000200, Bytes{}) : Rec("CELL", 0x400, 0x000200, cleanBody);
    Bytes mod2WrldRec = pc.mod2 == Mod2Kind::DeletedWorld ? Rec("WRLD", 0x20, kWorldId, Bytes{}) : Rec("WRLD", 0, kWorldId, Sub("EDID", Str("Tamriel2")));
    Bytes mod2Wrld = Group(Label("WRLD"), 0, Join({mod2WrldRec, Group(kWorldId, 1, cell2)}));
    WriteBytes(sky.dir / L"Mod2.esp", Join({Rec("TES4", pc.mod2 == Mod2Kind::Localized ? 0x80 : 0, 0, tes4(aux)), mod2Wrld}));
    Bytes in = PluginWith(0, 0x900, Bytes{}, {});
    if (pc.noLoadOrder) {
        Bytes t = Sub("HEDR", Hedr(1.71f, 0, 0x900));
        for (const char* m : pc.outMasters) t = Join({t, Sub("MAST", Str(m)), Sub("DATA", Bytes(8, 0))});
        in = Join({Rec("TES4", 0, 0, t), Bytes{}});
    } else {
        WriteText(sky.dir / L"plugins.txt", pc.plugins);
        in = PluginWith(0, 0x900, Bytes{});
    }
    if (pc.outDeleted) {
        Bytes t = Join({Sub("HEDR", Hedr(1.71f, 0, 0x900)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
        Bytes w = pc.outDeleted == 2 ? Rec("WRLD", 0x20, kWorldId, Bytes{}) : Rec("WRLD", 0, kWorldId, Sub("EDID", Str("Tamriel")));
        Bytes c = pc.outDeleted == 1 ? Rec("CELL", 0x420, 0x000200, Bytes{}) : Rec("CELL", 0x400, 0x000200, Sub("EDID", Str("Own")));
        in = Join({Rec("TES4", 0, 0, t), Group(Label("WRLD"), 0, Join({w, Group(kWorldId, 1, c)}))});
    }
    Fixture f(in, "Out.esp");
    f.ed->SetDataFolder(sky.dir.wstring());
    if (!pc.noLoadOrder) f.ed->SetLoadOrderPath((sky.dir / L"plugins.txt").wstring());
    OpResult r = f.ed->Apply(Op(pc.force ? R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100","force":true})" : kRunC));
    ParentOut o;
    o.ok = r.ok;
    o.code = r.code;
    o.message = r.message;
    for (const std::string& w : r.warnings) o.warnings += w + "\n";
    o.problems = !f.ed->CrashProblems().empty();
    o.carriedWarning = HasWarning(r, "carries findings its source record holds");
    if (r.ok) {
        const Bytes out = f.Out();
        o.edid = BytesOf(out, 0x00000200, "EDID");
        o.mhdt = BytesOf(out, 0x00000200, "MHDT");
        o.worldEdid = BytesOf(out, kWorldId, "EDID");
        std::string err;
        if (auto dd = Document::FromMemory(out.data(), out.size(), "Out.esp", &err))
            if (const auto* fd = dd->Find(0x00000200); fd && !fd->empty()) o.cellFlags = dd->At((*fd)[0])->flags();
    }
    o.masters = f.ed->masters();
    return o;
}

void TestFinParentOfCopiedDoor() {
    // only Mod.esp is selected: its cell is the winner, its finding comes along (accepted, said in a warning)
    {
        ParentCase pc;
        pc.finding = true;
        pc.plugins = "*Mod.esp\r\n";
        ParentOut o = RunParentCase(L"skqeedit_fincrash6", pc);
        CHECK(o.ok && !o.problems);
        CHECK(o.carriedWarning);
        CHECK(o.edid == Str("Persistent"));
        CHECK(o.mhdt.size() == 1028);
        CHECK(o.worldEdid == Str("Tamriel"));
    }
    // F7: Mod2.esp is selected after Mod.esp and wins the cell and the world: its copies are written, no finding, nothing carried
    {
        ParentCase pc;
        pc.finding = true;
        pc.plugins = "*Mod.esp\r\n*Mod2.esp\r\n";
        ParentOut o = RunParentCase(L"skqeedit_fincrash7", pc);
        CHECK(o.ok && !o.problems);
        CHECK(!o.carriedWarning);
        CHECK(o.edid == Str("Persistent2"));
        CHECK(o.mhdt.empty());
        CHECK(o.worldEdid == Str("Tamriel2"));  // a world parent: the winner's too
    }
    // F6: the same with no finding anywhere: still the winner's cell
    {
        ParentCase pc;
        pc.plugins = "*Mod.esp\r\n*Mod2.esp\r\n";
        ParentOut o = RunParentCase(L"skqeedit_fincrash8", pc);
        CHECK(o.ok && !o.problems);
        CHECK(!o.carriedWarning);
        CHECK(o.edid == Str("Persistent2"));
    }
    // the load order lists Mod2.esp first: Mod.esp wins, and its finding is carried as in the first case
    {
        ParentCase pc;
        pc.finding = true;
        pc.plugins = "*Mod2.esp\r\n*Mod.esp\r\n";
        ParentOut o = RunParentCase(L"skqeedit_fincrash9", pc);
        CHECK(o.ok && !o.problems);
        CHECK(o.carriedWarning);
        CHECK(o.edid == Str("Persistent"));
    }
    // a selection of masters only (no load order): the last of the output's masters that holds the parent wins
    {
        ParentCase pc;
        pc.noLoadOrder = true;
        pc.outMasters = {"Skyrim.esm", "Mod.esp", "Mod2.esp"};
        ParentOut o = RunParentCase(L"skqeedit_fincrash10", pc);
        CHECK(o.ok);
        CHECK(o.edid == Str("Persistent2") && o.worldEdid == Str("Tamriel2"));
        pc.outMasters = {"Skyrim.esm", "Mod2.esp", "Mod.esp"};
        ParentOut o2 = RunParentCase(L"skqeedit_fincrash11", pc);
        CHECK(o2.ok);
        CHECK(o2.edid == Str("Persistent"));
    }
    // a winner whose cell names a form of its own master adds that master to the output
    {
        ParentCase pc;
        pc.plugins = "*Mod.esp\r\n*Mod2.esp\r\n";
        pc.mod2 = Mod2Kind::AddsMaster;
        ParentOut o = RunParentCase(L"skqeedit_fincrash12", pc);
        if (!o.ok) printf("  winner that adds a master: %s %s\n", o.code.c_str(), o.message.c_str());
        CHECK(o.ok && o.edid == Str("Persistent2"));
        CHECK(std::find(o.masters.begin(), o.masters.end(), "Aux.esp") != o.masters.end());
    }
    // a winner whose parent needs a master that is not in the Data folder: master_not_found, naming the winner, the parent and the master
    {
        ParentCase pc;
        pc.plugins = "*Mod.esp\r\n*Mod2.esp\r\n";
        pc.mod2 = Mod2Kind::MissingMaster;
        ParentOut o = RunParentCase(L"skqeedit_fincrash17", pc);
        if (o.ok || o.code != "master_not_found") printf("  winner with a missing master: ok=%d %s %s\n", o.ok, o.code.c_str(), o.message.c_str());
        CHECK(!o.ok && o.code == "master_not_found");
        CHECK(o.message.find("Mod2.esp wins Skyrim.esm:000200") != std::string::npos);
        CHECK(o.message.find("needs a master that is not available") != std::string::npos);
        CHECK(o.message.find("Missing.esp") != std::string::npos);
    }
    // a localized winner whose strings are not found: refused unforced, naming it and the copy that would be written;
    // forced, the next copy (Mod.esp's, finding included) is written and the same text is a warning
    {
        ParentCase pc;
        pc.finding = true;
        pc.plugins = "*Mod.esp\r\n*Mod2.esp\r\n";
        pc.mod2 = Mod2Kind::Localized;
        ParentOut o = RunParentCase(L"skqeedit_fincrash13", pc);
        if (o.ok || o.code != "parent_unreadable") printf("  localized winner: ok=%d %s %s\n", o.ok, o.code.c_str(), o.message.c_str());
        CHECK(!o.ok && o.code == "parent_unreadable");
        CHECK(o.message.find("Mod2.esp wins Skyrim.esm:00003C but could not be read") != std::string::npos);
        CHECK(o.message.find("Mod.esp's copy would be written") != std::string::npos);
        pc.force = true;
        ParentOut f = RunParentCase(L"skqeedit_fincrash14", pc);
        CHECK(f.ok);
        CHECK(f.edid == Str("Persistent") && f.mhdt.size() == 1028);
        CHECK(f.warnings.find("Mod2.esp wins Skyrim.esm:00003C but could not be read") != std::string::npos);
    }
    // a winner that deletes the cell or the world: refused (parent_deleted), forced too, naming the plugin and the form and warned as well;
    // when the deleting plugin is not in the selection the next winner is written
    for (const bool world : {false, true}) {
        for (const bool force : {false, true}) {
            ParentCase pc;
            pc.plugins = "*Mod.esp\r\n*Mod2.esp\r\n";
            pc.mod2 = world ? Mod2Kind::DeletedWorld : Mod2Kind::Deleted;
            pc.force = force;
            ParentOut o = RunParentCase(world ? (force ? L"skqeedit_fincrash18" : L"skqeedit_fincrash19") : (force ? L"skqeedit_fincrash15" : L"skqeedit_fincrash20"), pc);
            if (o.ok || o.code != "parent_deleted") printf("  deleted %s winner: ok=%d %s %s\n", world ? "world" : "cell", o.ok, o.code.c_str(), o.message.c_str());
            CHECK(!o.ok && o.code == "parent_deleted");
            const std::string what = world ? "Mod2.esp deletes Skyrim.esm:00003C, the world this door's navmesh needs" : "Mod2.esp deletes Skyrim.esm:000200, the cell this door's navmesh needs";
            CHECK(o.message.find(what) != std::string::npos);
            CHECK(o.message.find(world ? "a door in a deleted world" : "a door in a deleted cell") != std::string::npos);
            CHECK(o.warnings.find(what) != std::string::npos);
        }
    }
    {
        ParentCase pc;
        pc.plugins = "*Mod.esp\r\n";
        pc.mod2 = Mod2Kind::Deleted;
        ParentOut o = RunParentCase(L"skqeedit_fincrash21", pc);
        CHECK(o.ok && !o.problems);
        CHECK(o.edid == Str("Persistent") && (o.cellFlags & 0x20) == 0);
    }
    // the output's own copy of the cell or the world is deleted: refused too, naming the output plugin, force or not
    for (const int what : {1, 2}) {
        for (const bool force : {false, true}) {
            ParentCase pc;
            pc.plugins = "*Mod.esp\r\n";
            pc.outDeleted = what;
            pc.force = force;
            ParentOut o = RunParentCase(what == 1 ? (force ? L"skqeedit_fincrash22" : L"skqeedit_fincrash23") : (force ? L"skqeedit_fincrash24" : L"skqeedit_fincrash25"), pc);
            if (o.ok || o.code != "parent_deleted") printf("  deleted %s in the output: ok=%d %s %s\n", what == 1 ? "cell" : "world", o.ok, o.code.c_str(), o.message.c_str());
            CHECK(!o.ok && o.code == "parent_deleted");
            const std::string text = what == 1 ? "Out.esp deletes Skyrim.esm:000200, the cell this door's navmesh needs" : "Out.esp deletes Skyrim.esm:00003C, the world this door's navmesh needs";
            CHECK(o.message.find(text) != std::string::npos);
            CHECK(o.warnings.find(text) != std::string::npos);
        }
    }
}

// A navmesh's cell (the cell E sits in) comes from its winner too: Nav.esp overrides the navmesh, Cell.esp later overrides the cell.
void TestFinParentOfNavmeshCell() {
    for (int cellLast = 0; cellLast < 2; ++cellLast) {
        Sky sky(L"skqeedit_fincrash16");
        Mesh c = CMesh(), e = EMesh();
        sky.Master({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}}, {Nvmi({0x800}, c), Nvmi({0x801}, e)});
        auto mod = [&](const char* edid, const Bytes& nav) {
            Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 0, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
            Bytes cell = Join({Sub("EDID", Str(edid)), Sub("DATA", Bytes{0, 0}), Sub("XCLC", Xclc(1, 0))});
            Bytes kids = nav.empty() ? Bytes{} : Group(0x101, 6, Group(0x101, 9, nav));
            Bytes all = Join({Rec("CELL", 0, 0x101, cell), kids});
            return Join({Rec("TES4", 0, 0, tes4), Group(Label("WRLD"), 0, Join({Rec("WRLD", 0, 0x0000003C, Sub("EDID", Str("Tamriel"))), Group(0x0000003C, 1, Group(0, 4, Group(0, 5, all)))}))});
        };
        WriteBytes(sky.dir / L"Nav.esp", mod("NavCell", Navm(0x801, e)));
        WriteBytes(sky.dir / L"Cell.esp", mod("LaterCell", Bytes{}));
        WriteText(sky.dir / L"plugins.txt", cellLast ? "*Nav.esp\r\n*Cell.esp\r\n" : "*Cell.esp\r\n*Nav.esp\r\n");
        Fixture f(PluginWith(0, 0x900, Bytes{}), "Out.esp");
        f.ed->SetDataFolder(sky.dir.wstring());
        f.ed->SetLoadOrderPath((sky.dir / L"plugins.txt").wstring());
        OpResult r = f.ed->Apply(Op(R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000100"})"));
        if (!r.ok) printf("  finalize with a navmesh override: %s %s\n", r.code.c_str(), r.message.c_str());
        CHECK(r.ok);
        const Bytes edid = BytesOf(f.Out(), 0x00000101, "EDID");
        CHECK(!edid.empty());
        CHECK(edid == Str(cellLast ? "LaterCell" : "NavCell"));
    }
}

void RunNavFinalizeTests() {
    TestFinPortals();
    TestFinTolerances();
    TestFinStrip();
    TestFinOneWay();
    TestFinOrderOnly();
    TestFinNothingChanged();
    TestFinSplit();
    TestFinDoors();
    TestFinDoorHeights();
    TestFinInterior();
    TestFinGrid();
    TestFinBounds();
    TestFinInfoStale();
    TestFinParts();
    TestFinMods();
    TestFinDoorsCrashFindings();
    TestFinDoorsOverrideSources();
    TestFinCollidingDoorId();
    TestFinParentOfCopiedDoor();
    TestFinParentOfNavmeshCell();
    TestFinNaviMasters();
    TestFinRefusals();
    TestFinListed();
    TestFinCli();
    TestFinLoadOrder();
    TestFinLoadOrderMasterGroupDoc();
    TestFinDoorOverrides();
    TestFinNvsi();
    TestFinOverlapBounds();
    TestFinSplitReferences();
    TestFinUnreadTargets();
    TestFinSplitThresholds();
    TestFinSafeGrid();
    TestFinDoorStop();
    TestFinMalformed();
    TestFinCliBoth();
    TestFinSplitDedupe();
    TestFinEmpty();
    TestFinSplitGate();
    TestFinEmptyNew();
    TestFinEmptyNewDependent();
    TestFinOwnCopyUnchanged();
    TestFinOwnCopyAfterDeleted();
    TestFinTurnTriangle();
    TestFinRewind();
    TestFinSplitOnce();
    TestFinRoundTrip();
    TestFinCk();
    TestFinBlackbox();
    TestFinBlackbox14a();
    TestFinBlackbox14bNew();
    TestFinBlackbox16();
    TestFinGateReal();
    TestFinBlackboxParts();
    TestFinCorpus();
}

}  // namespace navfin_tests
