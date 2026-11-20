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

Bytes Navi(const std::vector<Bytes>& entries) {
    Bytes body = Sub("NVER", Bytes{12, 0, 0, 0});
    for (const Bytes& e : entries) body = Join({body, Sub("NVMI", e)});
    body = Join({body, Sub("NVPP", Bytes(8, 0))});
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
};

PNav ReadNavRec(const Plugin& pl, const Record& rec) {
    PNav out;
    const Plugin* p = &pl;
    const Record* r = &rec;
    {
    for (const Field& f : p->Fields(*r)) {
        if (f.sig != "NVNM" || f.value.kind() != Value::Kind::Map) continue;
        out.found = true;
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
        Bytes groups = Join({noNavi ? Bytes{} : Navi(nvmi), Wrld(cells, persistRefs), intCell});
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
    const NviRead* ic = NaviOf(ReadNavi(out), 0x800);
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
    WriteBytes(sky.dir / L"plugins.txt", Bytes{'M', 'o', 'd', '.', 'e', 's', 'p', '\r', '\n'});
    Bytes in = PluginWith(0, 0x900, Bytes{});
    Fixture f(in, "Out.esp");
    f.ed->SetDataFolder(sky.dir.wstring());
    f.ed->SetLoadOrder({"Mod.esp"});
    OpResult r = f.ed->Apply(Op(kRunC));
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
    TestFinMods();
    TestFinRefusals();
    TestFinListed();
    TestFinCli();
    TestFinNvnmGuards();
}

}  // namespace navfin_tests
