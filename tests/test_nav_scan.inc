// The navmesh rules that look beyond one navmesh (nav_scan.h), through `check`: portals, the navmesh info map (NAVI), doors,
// the navmeshes of one cell, and the same navmesh in two master files. The world is the finalize test's: Tamriel with the
// exterior cells C (0, 0) 000100 and E (1, 0) 000101, an interior cell, the navmeshes 000800 (in C) and 000801 (in E).
// Every test file is a plugin without masters named Skyrim.esm, so its own forms are 0000xxxx.

namespace navscan_tests {

using namespace navgeom_tests;
using namespace navfin_tests;

Bytes Plain(uint32_t flags, const Bytes& groups, std::initializer_list<const char*> masters = {}) {
    Bytes tes4 = Sub("HEDR", Hedr(1.71f, 0, 0x900));
    for (const char* m : masters) tes4 = Join({tes4, Sub("MAST", Str(m)), Sub("DATA", Bytes(8, 0))});
    return Join({Rec("TES4", flags, 0, tes4), groups});
}

size_t Rule(const Bytes& file, const char* id, const char* name = "Skyrim.esm", const std::wstring& data = L"") {
    return CountCode(validation_tests::Validate(file, {id}, name, data), id);
}

// C and E with the portal between them, and their info entries as finalize writes them.
struct Pair {
    Mesh c = CMesh(), e = EMesh();
    NviSpec nc{0x800, 0, {0x801}}, ne{0x801, 0, {0x800}};
    Bytes extraCellC;                 // raw records of cell C after its navmeshes
    std::vector<std::pair<uint32_t, Mesh>> moreInC;
    std::vector<Bytes> moreNvmi;
    Bytes intCell;
    Pair() { Portal(&c, &e); }
    Bytes File(bool navi = true) const {
        CellDef cc{0x100, 0, 0, {{0x800, c}}, extraCellC, {}};
        for (const auto& m : moreInC) cc.navs.push_back(m);
        CellDef ce{0x101, 1, 0, {{0x801, e}}, {}, {}};
        std::vector<Bytes> nv = {Nvmi(nc, c), Nvmi(ne, e)};
        for (const Bytes& b : moreNvmi) nv.push_back(b);
        return Plain(1, Join({navi ? Navi(nv) : Bytes{}, Wrld({cc, ce}), intCell}));
    }
};

void TestScanPortals() {
    Pair ok;
    for (const char* id : {"C-NAVM-023", "C-NAVM-024", "C-NAVM-025", "C-NAVM-026", "C-NAVM-027", "C-NAVM-028", "C-NAVM-029", "C-NAVM-030", "C-NAVM-031", "C-NAVM-032", "C-NAVM-039", "C-NAVM-040"})
        CHECK(Rule(ok.File(), id) == 0);
    // The target navmesh is 0, or has no info entry.
    Pair p;
    p.c.links[0].navmesh = 0;
    CHECK(Rule(p.File(), "C-NAVM-024") == 1);
    p = Pair();
    p.c.links[0].navmesh = 0x00000999;
    CHECK(Rule(p.File(), "C-NAVM-024") == 1);
    // The target triangle is 0xFFFF.
    p = Pair();
    p.c.links[0].tri = 0xFFFF;
    CHECK(Rule(p.File(), "C-NAVM-025") == 1 && Rule(p.File(), "C-NAVM-027") == 0);
    // The target triangle does not exist.
    p = Pair();
    p.c.links[0].tri = 5;
    CHECK(Rule(p.File(), "C-NAVM-027") == 1);
    // The target navmesh is deleted (its info entry stays).
    p = Pair();
    p.extraCellC = Bytes{};
    {
        CellDef cc{0x100, 0, 0, {{0x800, p.c}}, Bytes{}, {}};
        CellDef ce{0x101, 1, 0, {}, Rec("NAVM", 0x20, 0x801, Bytes{}), {}};
        Bytes file = Plain(1, Join({Navi({Nvmi(p.nc, p.c), Nvmi(p.ne, p.e)}), Wrld({cc, ce})}));
        CHECK(Rule(file, "C-NAVM-026") == 1);
    }
    // The target navmesh is in another worldspace (an interior cell counts as none).
    p = Pair();
    Mesh in = EMesh();
    in.world = 0, in.cell = 0x300;
    p.intCell = IntCell(0x300, {{0x802, in}}, Bytes{});
    p.c.links[0].navmesh = 0x00000802;
    p.moreNvmi.push_back(Nvmi(NviSpec{0x802}, in));
    p.nc.edge = {0x802};
    CHECK(Rule(p.File(), "C-NAVM-028") == 1);
    // Two interior cells are one worldspace (none): no finding.
    Mesh a = in, b = in;
    a.cell = 0x300, b.cell = 0x301;
    a.links = {{0, 0x802, 0}};
    a.tris[0].word |= 1, a.tris[0].n[0] = 0;
    Bytes two = Plain(1, Join({Navi({Nvmi(NviSpec{0x801, 0, {0x802}}, a), Nvmi(NviSpec{0x802}, b)}), IntCell(0x300, {{0x801, a}}, Bytes{}), IntCell(0x301, {{0x802, b}}, Bytes{})}));
    CHECK(Rule(two, "C-NAVM-028") == 0 && Rule(two, "C-NAVM-024") == 0);
}

void TestScanInfoMap() {
    // A connection to a navmesh with no info entry, or to 0.
    Pair p;
    p.nc.edge = {0x801, 0x999};
    CHECK(Rule(p.File(), "C-NAVM-029") == 1);
    p = Pair();
    p.nc.edge = {0x801, 0};
    CHECK(Rule(p.File(), "C-NAVM-029") == 1);
    // A connection to a navmesh the navmesh has no portal to.
    p = Pair();
    Mesh farMesh = EMesh();
    farMesh.gx = 0, farMesh.gy = 1;
    p.moreNvmi.push_back(Nvmi(NviSpec{0x802}, farMesh));
    p.moreInC.push_back({0x802, farMesh});
    p.nc.edge = {0x801, 0x802};
    CHECK(Rule(p.File(), "C-NAVM-030") == 1);
    // Only the edge list is judged: a preferred connection with no portal is not a finding.
    p.nc.edge = {0x801};
    p.nc.pref = {0x802};
    CHECK(Rule(p.File(), "C-NAVM-030") == 0);
    // An entry flagged as having no triangles is left out of the map: a connection to it names no navmesh.
    p = Pair();
    p.moreInC.push_back({0x802, farMesh});
    p.moreNvmi.push_back(Nvmi(NviSpec{0x802, 0x08}, farMesh));
    p.nc.edge = {0x801, 0x802};
    CHECK(Rule(p.File(), "C-NAVM-029") == 1);
    p.moreNvmi.back() = Nvmi(NviSpec{0x802}, farMesh);
    CHECK(Rule(p.File(), "C-NAVM-029") == 0);
    // A portal the info entry does not list (the cells are neighbours).
    p = Pair();
    p = Pair();
    p.nc.edge = {};
    CHECK(Rule(p.File(), "C-NAVM-031") == 1);
    p.nc.pref = {0x801};  // the preferred list counts as listed
    CHECK(Rule(p.File(), "C-NAVM-031") == 0);
    // Door links: in the navmesh and not the info entry, and the other way.
    p = Pair();
    p.c.doors = {{0, 3834344435u, 0x00000A00}};
    CHECK(Rule(p.File(), "C-NAVM-039") == 1);
    p.nc.doors = {{3834344435u, 0x00000A00}};
    CHECK(Rule(p.File(), "C-NAVM-039") == 0);
    p = Pair();
    p.nc.doors = {{3834344435u, 0x00000A00}};
    CHECK(Rule(p.File(), "C-NAVM-039") == 1);
    // A door link to a door reference that is deleted (the door lists agree).
    p = Pair();
    p.c.doors = {{0, 3834344435u, 0x00000A00}};
    p.nc.doors = {{3834344435u, 0x00000A00}};
    p.extraCellC = Rec("REFR", 0x20, 0xA00, Bytes{});
    CHECK(Rule(p.File(), "C-NAVM-039") == 1);
    p.extraCellC = navfin_tests::Door(0xA00, 0, 3500, 1500, 0);
    CHECK(Rule(p.File(), "C-NAVM-039") == 0);
    // A door with an XNDP and no teleport data is a door the navmesh may link (interior doors that open have no XTEL).
    p.extraCellC = navfin_tests::XndpOnlyRef(0xA00, navfin_tests::Xndp(0x800, 0));
    CHECK(Rule(p.File(), "C-NAVM-039") == 0);
    // A portal to itself is no connection to list.
    p = Pair();
    p.c.links.push_back({0, 0x00000800, 1});
    p.c.tris[1].word |= 1, p.c.tris[1].n[0] = 1;
    p.nc.edge = {0x801};
    CHECK(Rule(p.File(), "C-NAVM-031") == 0);
    // An info entry with no navmesh.
    p = Pair();
    p.moreNvmi.push_back(Nvmi(NviSpec{0x00000900}, p.e));
    CHECK(Rule(p.File(), "C-NAVM-040") == 1);
    // An info entry whose navmesh has no triangles is dropped by the Creation Kit: reported once, nothing else judged.
    p = Pair();
    p.c.tris.clear(), p.c.verts.clear(), p.c.links.clear(), p.c.cells = {}, p.c.divisor = 0;
    p.nc.doors = {{3834344435u, 0x00000A00}};
    p.nc.edge = {};
    CHECK(Rule(p.File(), "C-NAVM-040") == 1 && Rule(p.File(), "C-NAVM-039") == 0 && Rule(p.File(), "C-NAVM-031") == 0);
    // Two navmeshes in a cell, neither with bounds: the cell should be refinalized. One with bounds is enough.
    p = Pair();
    p.moreInC.push_back({0x802, CMesh()});
    p.moreNvmi.push_back(Nvmi(NviSpec{0x802}, CMesh()));
    CHECK(Rule(p.File(), "C-NAVM-032") == 1);
    p.moreNvmi.back() = Nvmi(NviSpec{0x802, 0x20, {}, {}, {}, true, {0, 0, 0, 1, 1, 1}}, CMesh());
    CHECK(Rule(p.File(), "C-NAVM-032") == 0);
}

void TestScanDoors() {
    // A door that names a triangle the navmesh has no door link on.
    Pair p;
    p.extraCellC = navfin_tests::Door(0xA00, 0, 3500, 1500, 0, Xndp(0x800, 1));
    CHECK(Rule(p.File(), "C-NAVM-033") == 1);
    p = Pair();
    p.c.doors = {{1, 3834344435u, 0x00000A00}};
    p.nc.doors = {{3834344435u, 0x00000A00}};
    p.extraCellC = navfin_tests::Door(0xA00, 0, 3500, 1500, 0, Xndp(0x800, 1));
    CHECK(Rule(p.File(), "C-NAVM-033") == 0);
    // No XNDP: nothing to judge. A navmesh that does not exist: not this message.
    p = Pair();
    p.extraCellC = navfin_tests::Door(0xA00, 0, 3500, 1500, 0);
    CHECK(Rule(p.File(), "C-NAVM-033") == 0);
    p.extraCellC = navfin_tests::Door(0xA00, 0, 3500, 1500, 0, Xndp(0x999, 1));
    CHECK(Rule(p.File(), "C-NAVM-033") == 0);
}

void TestScanCellPairs() {
    // Two navmeshes on the same ground: each lies over the other.
    Pair p;
    p.moreInC.push_back({0x802, CMesh()});
    p.moreNvmi.push_back(Nvmi(NviSpec{0x802, 0x20, {}, {}, {}, true, {0, 0, 0, 1, 1, 1}}, CMesh()));
    CHECK(Rule(p.File(), "C-NAVM-035") == 2);
    // Side by side: no overlap, and no open edges at one place.
    p = Pair();
    Mesh side = CMesh();
    for (auto& v : side.verts) v[1] += 2000;  // above the first one
    p.moreInC.push_back({0x802, side});
    p.moreNvmi.push_back(Nvmi(NviSpec{0x802, 0x20, {}, {}, {}, true, {0, 0, 0, 1, 1, 1}}, side));
    CHECK(Rule(p.File(), "C-NAVM-035") == 0 && Rule(p.File(), "C-NAVM-042") == 0);
    // Touching along an edge of each, not linked: coincident open edges between the two navmeshes (the first one's top
    // edge is 3000..4096 at y = 2000, the second one's bottom edge, reversed).
    p = Pair();
    Mesh upper = CMesh();
    upper.verts = {{3000, 2000, 0}, {4096, 2000, 0}, {4096, 3000, 0}, {3000, 3000, 0}};
    p.moreInC.push_back({0x802, upper});
    p.moreNvmi.push_back(Nvmi(NviSpec{0x802, 0x20, {}, {}, {}, true, {0, 0, 0, 1, 1, 1}}, upper));
    CHECK(Rule(p.File(), "C-NAVM-042") == 1);
}

void TestScanTwoMasters() {
    // The same navmesh in two master files that do not know each other: the second is reported; a master chain is not.
    Sky sky(L"navscan_two");
    Pair p;
    p.nc.edge = {};
    p.ne.edge = {};
    Bytes base = Plain(1, Join({Wrld({CellDef{0x100, 0, 0, {{0x800, CMesh()}}, {}, {}}})}));
    WriteBytes(sky.dir / L"Skyrim.esm", base);
    auto over = [&](const char* master) {
        Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 0, 0x801)), Sub("MAST", Str(master)), Sub("DATA", Bytes(8, 0))});
        Mesh m = CMesh();
        m.verts[0][2] = 5;
        return Join({Rec("TES4", 1, 0, tes4), Group(Label("WRLD"), 0, Join({Rec("WRLD", 0, 0x3C, Bytes{}), Group(0x3C, 1, Group(0, 4, Group(0, 5, Join({Rec("CELL", 0, 0x100, Join({Sub("EDID", Str("C")), Sub("DATA", Bytes{0, 0}), Sub("XCLC", navfin_tests::Xclc(0, 0))})), Group(0x100, 6, Group(0x100, 9, Navm(0x800, m)))}))))}))});
    };
    WriteBytes(sky.dir / L"A.esm", over("Skyrim.esm"));
    WriteBytes(sky.dir / L"B.esm", over("Skyrim.esm"));
    WriteBytes(sky.dir / L"C.esm", over("A.esm"));
    navscan::NavCache cache(g_catalog, {sky.dir.wstring()});
    std::string why;
    auto count = [&](std::vector<const char*> names, size_t at) {
        std::vector<navscan::NavCache::Loaded*> members;
        for (const char* n : names) members.push_back(cache.Get(n, &why));
        navscan::NavWorld w(cache, members);
        navscan::Options o;
        o.enabled = [](const std::string& id) { return id == "C-NAVM-036"; };
        std::vector<navscan::Finding> out;
        w.CheckMember(at, o, &out);
        return out.size();
    };
    CHECK(count({"Skyrim.esm", "A.esm", "B.esm"}, 2) == 1);
    CHECK(count({"Skyrim.esm", "A.esm", "B.esm"}, 1) == 0);
    CHECK(count({"Skyrim.esm", "A.esm", "C.esm"}, 2) == 0);  // C lists A as its master
}

void TestReportTables() {
    // Item 1 and 2: portals and connections between an exterior and an interior navmesh; items 3 to 5: an empty navmesh, a deleted
    // one, a navmesh of two stacked islands, a copy of a navmesh.
    Sky sky(L"navreport");
    Pair p;
    Mesh in = EMesh();
    in.world = 0, in.cell = 0x300;
    p.intCell = IntCell(0x300, {{0x802, in}}, Bytes{});
    p.c.links[0].navmesh = 0x00000802;
    p.moreNvmi.push_back(Nvmi(NviSpec{0x802}, in));
    p.nc.edge = {0x802};
    Mesh empty = CMesh();
    empty.verts.clear(), empty.tris.clear(), empty.links.clear(), empty.doors.clear();
    empty.divisor = 0, empty.cells.clear();
    Mesh two = CMesh();
    two.verts = {{3000, 1000, 0}, {4096, 1000, 0}, {3000, 2000, 0}, {3000, 1000, 100}, {4096, 1000, 100}, {3000, 2000, 100}};
    two.links.clear();
    two.tris = {{{0, 1, 2}, {kNone, kNone, kNone}, 0}, {{3, 4, 5}, {kNone, kNone, kNone}, 0}};
    Regrid(two);
    p.moreInC.push_back({0x803, empty});
    p.moreInC.push_back({0x804, two});
    p.moreInC.push_back({0x806, CMesh()});  // a copy of the first one's ground (C-NAVM-035 too)
    p.extraCellC = Rec("NAVM", 0x20, 0x805, Bytes{});
    WriteBytes(sky.dir / L"Skyrim.esm", p.File());
    navscan::NavCache cache(g_catalog, {sky.dir.wstring()});
    navreport::Config cfg;
    cfg.outDir = (sky.dir / L"out").wstring();
    navreport::Report rep(cache, cfg);
    std::string why;
    CHECK(rep.ok() && rep.AddPlugin((sky.dir / L"Skyrim.esm").wstring(), &why));
    rep.Finish();
    const auto& t = rep.totals();
    auto get = [&](const char* k) -> uint64_t {
        auto it = t.find(k);
        return it == t.end() ? 0 : it->second;
    };
    CHECK(get("own.navmeshes") == 7 && get("own.live_navmeshes") == 6);
    CHECK(get("i1.interior_exterior") == 1 && get("i1.adjoining_orth") == 1);  // C lists the interior one, E lists C
    CHECK(get("i2.interior_exterior") == 1 && get("i2.adjoining_orth") == 1);
    CHECK(get("i3.deleted") == 1 && get("i3.zero_vertices") == 1 && get("i3.zero_triangles") == 1);
    CHECK(get("i4.multi_island") == 1 && get("i4.multi_island_portals0") == 1);
    CHECK(get("i5.island_pairs_checked") == 1 && get("i5.island_pair.stacked_layer") == 1);
    CHECK(get("i5.nav_pair.exact_copy") == 1);  // 0x800 and 0x806
    CHECK(get("rule.C-NAVM-035") >= 2);
    CHECK(std::filesystem::exists(sky.dir / L"out" / L"item5_overlaps.csv") && std::filesystem::exists(sky.dir / L"out" / L"totals.csv"));
}

void TestScanDeletedTwice() {
    // The same navmesh in the deleted-navmesh list of two NAVIs: the later plugin is reported, not the master alone.
    Sky sky(L"navscan_nvsi");
    WriteBytes(sky.dir / L"Skyrim.esm", Plain(1, Navi({}, true)));
    Bytes mod = Plain(0, Navi({}, true), {"Skyrim.esm"});
    CHECK(Rule(mod, "C-NAVM-034", "Mod.esp", sky.dir.wstring()) == 1);
    Bytes none = Plain(0, Navi({}, false), {"Skyrim.esm"});
    CHECK(Rule(none, "C-NAVM-034", "Mod.esp", sky.dir.wstring()) == 0);
    CHECK(Rule(Plain(1, Navi({}, true)), "C-NAVM-034") == 0);
}

void RunNavScanTests() {
    TestScanPortals();
    TestScanInfoMap();
    TestScanDoors();
    TestScanCellPairs();
    TestScanTwoMasters();
    TestScanDeletedTwice();
    TestReportTables();
}

}  // namespace navscan_tests
