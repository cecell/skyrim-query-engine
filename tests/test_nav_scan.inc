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
    // A connection to an id with no info entry gives the "no triangle portal" line (030), not 029 (the black-box runs P4 and P4b); only id 0 is 029's.
    Pair p;
    p.nc.edge = {0x801, 0x999};
    CHECK(Rule(p.File(), "C-NAVM-030") == 1 && Rule(p.File(), "C-NAVM-029") == 0);
    p.nc.edge = {0x801};
    p.nc.pref = {0x999};
    CHECK(Rule(p.File(), "C-NAVM-030") == 1 && Rule(p.File(), "C-NAVM-029") == 0);
    p = Pair();
    p.nc.edge = {0x801, 0};
    CHECK(Rule(p.File(), "C-NAVM-029") == 1 && Rule(p.File(), "C-NAVM-030") == 0);
    // A connection to a navmesh the navmesh has no portal to.
    p = Pair();
    Mesh farMesh = EMesh();
    farMesh.gx = 0, farMesh.gy = 1;
    p.moreNvmi.push_back(Nvmi(NviSpec{0x802}, farMesh));
    p.moreInC.push_back({0x802, farMesh});
    p.nc.edge = {0x801, 0x802};
    CHECK(Rule(p.File(), "C-NAVM-030") == 1);
    // Both lists are walked: a preferred connection with no portal is the same finding (the black-box runs P2 and P3).
    p.nc.edge = {0x801};
    p.nc.pref = {0x802};
    CHECK(Rule(p.File(), "C-NAVM-030") == 1);
    // A target in both lists is one finding.
    p.nc.edge = {0x801, 0x802};
    CHECK(Rule(p.File(), "C-NAVM-030") == 1);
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
    p.nc.pref = {0x801};  // listed in the preferred list: a portal that is listed (the vanilla NAVI has many such)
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
    // one, a navmesh of two stacked disconnected parts, a copy of a navmesh.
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
    CHECK(get("i4.multi_part") == 1 && get("i4.multi_part_portals0") == 1);
    CHECK(get("i4.multi_part_ck_would_split") == 1 && get("i4.multi_part_ck_would_not_split") == 0 && get("i4.single_part_blocked") == 0);
    CHECK(get("i5.part_pairs_checked") == 1 && get("i5.part_pair.stacked_layer") == 1);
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


// --- review fixes ------------------------------------------------------------------------------------------------------

Mesh Quad(float x0, float y0, float x1, float y1, float z) {
    Mesh m;
    m.world = kWorldId, m.gx = 0, m.gy = 0;
    m.verts = {{x0, y0, z}, {x1, y0, z}, {x1, y1, z}, {x0, y1, z}};
    m.tris = {{{0, 1, 2}, {kNone, kNone, 1}, 0}, {{0, 2, 3}, {0, kNone, kNone}, 0}};
    Regrid(m);
    return m;
}

std::map<std::string, uint64_t> ReportOf(const wchar_t* name, const Bytes& file) {
    Sky sky(name);
    WriteBytes(sky.dir / L"Skyrim.esm", file);
    navscan::NavCache cache(g_catalog, {sky.dir.wstring()});
    navreport::Config cfg;
    cfg.outDir = (sky.dir / L"out").wstring();
    cfg.rules = false;
    navreport::Report rep(cache, cfg);
    std::string why;
    CHECK(rep.ok() && rep.AddPlugin((sky.dir / L"Skyrim.esm").wstring(), &why));
    return rep.totals();
}

uint64_t Tot(const std::map<std::string, uint64_t>& t, const char* k) {
    auto it = t.find(k);
    return it == t.end() ? 0 : it->second;
}

void TestScanPathIdentity() {
    // Two files of one name in two folders: each is read from its own path, never swapped for the one a master lookup cached.
    Sky sky(L"navscan_ident");
    const std::filesystem::path dd = sky.dir / L"data", od = sky.dir / L"other";
    std::filesystem::create_directories(dd);
    std::filesystem::create_directories(od);
    WriteBytes(dd / L"M.esm", Plain(1, Wrld({CellDef{0x100, 0, 0, {{0x800, CMesh()}}, {}, {}}})));
    WriteBytes(od / L"M.esm", Plain(1, Wrld({CellDef{0x100, 0, 0, {{0x800, CMesh()}, {0x802, CMesh()}, {0x803, CMesh()}}, {}, {}}})));
    WriteBytes(dd / L"X.esp", Plain(0, Bytes{}, {"M.esm"}));
    WriteBytes(od / L"Y.esp", Plain(0, Bytes{}, {"M.esm"}));
    navscan::NavCache cache(g_catalog, {dd.wstring()});
    navreport::Config cfg;
    cfg.outDir = (sky.dir / L"out").wstring();
    cfg.rules = false;
    navreport::Report rep(cache, cfg);
    std::string why;
    CHECK(rep.AddPlugin((dd / L"X.esp").wstring(), &why));  // pulls data\M.esm in as a master
    CHECK(rep.AddPlugin((od / L"M.esm").wstring(), &why));  // the listed one is other\M.esm: 3 navmeshes, not data\M.esm's 1
    CHECK(Tot(rep.totals(), "own.navmeshes") == 3);
    // A plugin whose master name exists as two different files (the fixed folder and its own folder) is reported, not judged.
    CHECK(rep.AddPlugin((od / L"Y.esp").wstring(), &why));
    CHECK(Tot(rep.totals(), "plugins_ambiguous") == 1 && Tot(rep.totals(), "own.navmeshes") == 3);
    // Two list entries of one name: the world is ambiguous and says so.
    navscan::NavCache c2(g_catalog, {});
    auto* a = c2.Open((dd / L"M.esm").wstring(), &why);
    auto* b = c2.Open((od / L"M.esm").wstring(), &why);
    CHECK(a && b && a != b);
    navscan::NavWorld w(c2, {a, b});
    CHECK(!w.ambiguity().empty());
}

void TestScanDeletedCellKeepsGrid() {
    // The plugin holds a deleted copy of cell E (no grid in it): E is still at (1, 0), from the master's copy.
    Sky sky(L"navscan_delcell");
    Pair p;
    WriteBytes(sky.dir / L"Skyrim.esm", p.File());
    Mesh c = CMesh();
    Portal(&c, &p.e);
    CellDef cc{0x100, 0, 0, {{0x800, c}}, {}, {}};
    Bytes wrld = Group(Label("WRLD"), 0, Join({Rec("WRLD", 0, kWorldId, Bytes{}), Group(kWorldId, 1, Group(0, 4, Group(0, 5, Join({navfin_tests::ExtCell(cc), Rec("CELL", 0x20, 0x101, Bytes{})}))))}));
    WriteBytes(sky.dir / L"Mod.esp", Plain(0, wrld, {"Skyrim.esm"}));
    navscan::NavCache cache(g_catalog, {sky.dir.wstring()});
    std::string why;
    auto chain = cache.Chain(cache.Open((sky.dir / L"Mod.esp").wstring(), &why), nullptr);
    navscan::NavWorld w(cache, chain);
    int gx = -9, gy = -9;
    CHECK(w.CellGrid("skyrim.esm:000101", &gx, &gy) && gx == 1 && gy == 0);
    CHECK(w.CellText("skyrim.esm:000101").find("grid 1,0") != std::string::npos);
    const auto* ref = w.Ref("skyrim.esm:000801");
    CHECK(ref && ref->gridKnown && ref->gx == 1);
    navreport::Config cfg;
    cfg.outDir = (sky.dir / L"out").wstring();
    cfg.rules = false;
    navreport::Report rep(cache, cfg);
    CHECK(rep.AddPlugin((sky.dir / L"Mod.esp").wstring(), &why));
    CHECK(Tot(rep.totals(), "i2.adjoining_orth") == 1 && Tot(rep.totals(), "i2.same_cell") == 0 && Tot(rep.totals(), "i2.unknown_position") == 0);
}

void TestScanScratchCell() {
    // A navmesh with flag 0x80000000 is filed under the scratch cell: its portal into Tamriel is in a different worldspace; at triangle 0, edge 1.
    Pair p;
    CellDef cc{0x100, 0, 0, {}, Rec("NAVM", 0x80000000, 0x800, Sub("NVNM", Nvnm(p.c))), {}};
    CellDef ce{0x101, 1, 0, {{0x801, p.e}}, {}, {}};
    Bytes f = Plain(1, Join({Navi({Nvmi(p.nc, p.c), Nvmi(p.ne, p.e)}), Wrld({cc, ce})}));
    CheckReport r = validation_tests::Validate(f, {"C-NAVM-028"}, "Skyrim.esm");
    // Both directions: C (filed under the scratch cell) to E, and E to C (the target is filed there too).
    CHECK(CountCode(r, "C-NAVM-028") == 2);
    bool fromC = false, fromE = false;
    for (const auto& x : r.findings) {
        fromC = fromC || (x.code == "C-NAVM-028" && x.form == "Skyrim.esm:000800" && x.value == "triangle 0 edge 1");
        fromE = fromE || (x.code == "C-NAVM-028" && x.form == "Skyrim.esm:000801" && x.value == "triangle 0 edge 0");
    }
    CHECK(fromC && fromE);
    // A target filed there too: a portal from Tamriel to it is judged the same way.
    Pair q;
    CellDef c2{0x100, 0, 0, {{0x800, q.c}}, {}, {}};
    CellDef e2{0x101, 1, 0, {}, Rec("NAVM", 0x80000000, 0x801, Sub("NVNM", Nvnm(q.e))), {}};
    Bytes g = Plain(1, Join({Navi({Nvmi(q.nc, q.c), Nvmi(q.ne, q.e)}), Wrld({c2, e2})}));
    CHECK(CountCode(validation_tests::Validate(g, {"C-NAVM-028"}, "Skyrim.esm"), "C-NAVM-028") >= 1);
}

void TestScanSaveFlipInWorld() {
    // A clockwise triangle that is index-consistent with its neighbour: only the downfacing line at load; after the save turn, the link lines too.
    Sky sky(L"navscan_flip");
    Mesh cw = CMesh();
    cw.verts[3] = {4096, 1500, 0};
    WriteBytes(sky.dir / L"Skyrim.esm", Plain(1, Wrld({CellDef{0x100, 0, 0, {{0x800, cw}}, {}, {}}})));
    navscan::NavCache cache(g_catalog, {sky.dir.wstring()});
    std::string why;
    auto* l = cache.Get("Skyrim.esm", &why);
    navscan::NavWorld w(cache, {l});
    auto count = [&](bool flip, const char* rule) {
        navscan::Options o;
        o.keepMirrors = true;
        o.simulateSaveFlip = flip;
        o.enabled = [](const std::string& id) { return id == "C-NAVM-018" || id == "C-NAVM-019" || id == "C-NAVM-021" || id == "C-NAVM-022"; };
        std::vector<navscan::Finding> out;
        w.CheckMember(0, o, &out);
        size_t n = 0;
        for (const auto& f : out) n += f.rule == rule;
        return n;
    };
    CHECK(count(false, "C-NAVM-018") == 1 && count(false, "C-NAVM-019") + count(false, "C-NAVM-021") + count(false, "C-NAVM-022") == 0);
    CHECK(count(true, "C-NAVM-018") == 1 && count(true, "C-NAVM-019") + count(true, "C-NAVM-021") + count(true, "C-NAVM-022") > 0);
}

void TestScanLeftOutEntries() {
    // An info entry the map leaves out (flag 0x08) is judged for nothing: no door list difference, no 031.
    Pair p;
    p.c.doors = {{0, 3834344435u, 0x00000A00}};
    p.nc.flags = 0x08;
    CHECK(Rule(p.File(), "C-NAVM-039") == 0 && Rule(p.File(), "C-NAVM-031") == 0 && Rule(p.File(), "C-NAVM-040") == 0);
    p.nc.flags = 0;
    CHECK(Rule(p.File(), "C-NAVM-039") == 1);
}

void TestScanReportClasses() {
    // Items 1 and 2: the classes of target cells. C (0, 0) with portals and info connections to (1, 1), (3, 0) and (1, 0).
    Mesh c = CMesh();
    Mesh d = Quad(4096 + 100, 4096 + 100, 4096 + 900, 4096 + 900, 0), f = Quad(3 * 4096 + 100, 100, 3 * 4096 + 900, 900, 0), g = EMesh();
    d.gx = 1, d.gy = 1, f.gx = 3, f.gy = 0, g.gx = 1, g.gy = 0;
    c.links = {{0, 0x802, 0}, {0, 0x803, 0}, {0, 0x804, 0}};
    CellDef cc{0x100, 0, 0, {{0x800, c}}, {}, {}}, cd{0x102, 1, 1, {{0x802, d}}, {}, {}}, cf{0x103, 3, 0, {{0x803, f}}, {}, {}}, cg{0x101, 1, 0, {{0x804, g}}, {}, {}};
    Bytes file = Plain(1, Join({Navi({Nvmi(NviSpec{0x800, 0, {0x802, 0x803, 0x804}}, c), Nvmi(NviSpec{0x802}, d), Nvmi(NviSpec{0x803}, f), Nvmi(NviSpec{0x804}, g)}), Wrld({cc, cd, cf, cg})}));
    const auto t = ReportOf(L"navreport_classes", file);
    CHECK(Tot(t, "i1.diagonal") == 1 && Tot(t, "i1.dist2plus") == 1 && Tot(t, "i1.adjoining_orth") == 1 && Tot(t, "i1.entries_with_nonadjoining") == 1);
    CHECK(Tot(t, "i2.diagonal") == 1 && Tot(t, "i2.dist2plus") == 1 && Tot(t, "i2.adjoining_orth") == 1 && Tot(t, "i2.navmeshes_with_nonadjoining") == 1);
}

void TestScanOverlapClasses() {
    auto classes = [&](const wchar_t* name, const Mesh& b) {
        return ReportOf(name, Plain(1, Wrld({CellDef{0x100, 0, 0, {{0x800, Quad(3000, 1000, 4000, 2000, 0)}, {0x801, b}}, {}, {}}})));
    };
    CHECK(Tot(classes(L"ov_exact", Quad(3000, 1000, 4000, 2000, 0)), "i5.nav_pair.exact_copy") == 1);
    CHECK(Tot(classes(L"ov_near", Quad(3000, 1000, 4000, 2000, 1)), "i5.nav_pair.near_duplicate") == 1);
    CHECK(Tot(classes(L"ov_part", Quad(2500, 1000, 3500, 2000, 0)), "i5.nav_pair.partial_overlap") == 1);
    CHECK(Tot(classes(L"ov_stack", Quad(3000, 1000, 4000, 2000, 100)), "i5.nav_pair.stacked_layer") == 1);
    CHECK(Tot(classes(L"ov_touch", Quad(3000, 2000, 4000, 3000, 0)), "i5.nav_pair.touching") == 1);
    // Strips crossing like a plus sign: no vertex of either over the other, and still a partial overlap.
    const auto cross = classes(L"ov_cross", Quad(3400, 1000, 3600, 2000, 0));
    // (the first mesh is the horizontal one in the helper: make the crossing pair directly)
    const auto plus = ReportOf(L"ov_plus", Plain(1, Wrld({CellDef{0x100, 0, 0, {{0x800, Quad(3000, 1400, 4000, 1600, 0)}, {0x801, Quad(3400, 1000, 3600, 2000, 0)}}, {}, {}}})));
    CHECK(Tot(plus, "i5.nav_pairs_flagged") == 1 && Tot(plus, "i5.nav_pair.partial_overlap") == 1);
    (void)cross;
    // Neighbours at a height step above 64 that only share a border are touching, not stacked.
    CHECK(Tot(classes(L"ov_step", Quad(3000, 2000, 4000, 3000, 200)), "i5.nav_pair.stacked_layer") == 0);
}

void TestScanCapKeepsCounts() {
    // 2,502 vertices at one place in one navmesh: the findings file lists at most --cap rows but the counter is exact.
    Mesh m = Quad(3000, 1000, 4000, 2000, 0);
    for (int i = 0; i < 2501; ++i) m.verts.push_back({3000, 1000, 0});
    Sky sky(L"navreport_cap");
    WriteBytes(sky.dir / L"Skyrim.esm", Plain(1, Wrld({CellDef{0x100, 0, 0, {{0x800, m}}, {}, {}}})));
    navscan::NavCache cache(g_catalog, {sky.dir.wstring()});
    navreport::Config cfg;
    cfg.outDir = (sky.dir / L"out").wstring();
    cfg.findingCap = 10;
    navreport::Report rep(cache, cfg);
    std::string why;
    CHECK(rep.AddPlugin((sky.dir / L"Skyrim.esm").wstring(), &why));
    CHECK(Tot(rep.totals(), "rule.C-NAVM-045") == 2501);
}

void TestScanIdenticalMastersAndNoData() {
    // Byte-identical copies of a master in two folders are not ambiguous; a different file of the same name is.
    Sky sky(L"navscan_same");
    const std::filesystem::path dd = sky.dir / L"data", od = sky.dir / L"other", od2 = sky.dir / L"other2";
    for (const auto& d : {dd, od, od2}) std::filesystem::create_directories(d);
    const Bytes m = Plain(1, Wrld({CellDef{0x100, 0, 0, {{0x800, CMesh()}}, {}, {}}}));
    WriteBytes(dd / L"M.esm", m);
    WriteBytes(od / L"M.esm", m);
    WriteBytes(od2 / L"M.esm", Plain(1, Wrld({CellDef{0x100, 0, 0, {{0x800, CMesh()}, {0x802, CMesh()}}, {}, {}}})));
    WriteBytes(od / L"Y.esp", Plain(0, Bytes{}, {"M.esm"}));
    WriteBytes(od2 / L"Z.esp", Plain(0, Bytes{}, {"M.esm"}));
    navscan::NavCache cache(g_catalog, {dd.wstring()});
    navreport::Config cfg;
    cfg.outDir = (sky.dir / L"out").wstring();
    cfg.rules = false;
    navreport::Report rep(cache, cfg);
    std::string why;
    CHECK(rep.AddPlugin((od / L"Y.esp").wstring(), &why));
    CHECK(Tot(rep.totals(), "plugins_ambiguous") == 0);
    CHECK(rep.AddPlugin((od2 / L"Z.esp").wstring(), &why));
    CHECK(Tot(rep.totals(), "plugins_ambiguous") == 1);
    // Two identical list entries of one name are one file twice, not an ambiguity; two different ones are.
    navscan::NavCache c2(g_catalog, {});
    auto* a = c2.Open((dd / L"M.esm").wstring(), &why);
    auto* b = c2.Open((od / L"M.esm").wstring(), &why);
    auto* c = c2.Open((od2 / L"M.esm").wstring(), &why);
    CHECK(navscan::NavWorld(c2, {a, b}).ambiguity().empty() && !navscan::NavWorld(c2, {a, c}).ambiguity().empty());
    // No fixed folder (no --data): each plugin finds its masters in its own folder only, never in the folder of the first plugin listed.
    WriteBytes(dd / L"N.esm", m);
    WriteBytes(dd / L"P.esp", Plain(0, Bytes{}, {"N.esm"}));
    WriteBytes(od / L"Q.esp", Plain(0, Bytes{}, {"N.esm"}));
    navscan::NavCache c3(g_catalog, {});
    navreport::Config cfg3 = cfg;
    cfg3.outDir = (sky.dir / L"out3").wstring();
    navreport::Report rep3(c3, cfg3);
    CHECK(rep3.ok());
    CHECK(rep3.AddPlugin((dd / L"P.esp").wstring(), &why) && Tot(rep3.totals(), "plugins_with_missing_masters") == 0);
    CHECK(rep3.AddPlugin((od / L"Q.esp").wstring(), &why) && Tot(rep3.totals(), "plugins_with_missing_masters") == 1);
}

void TestScanFlaggedNavmeshIsNoPartner() {
    // A navmesh flagged 0x80000000 is filed under the scratch cell: it is not an overlap or open-edge partner for 035 and 042 to 044.
    Mesh upper = CMesh();
    upper.verts = {{3000, 2000, 0}, {4096, 2000, 0}, {4096, 3000, 0}, {3000, 3000, 0}};
    CellDef plain{0x100, 0, 0, {{0x800, CMesh()}, {0x802, upper}}, {}, {}};
    CellDef flaggedOther{0x100, 0, 0, {{0x800, CMesh()}}, Rec("NAVM", 0x80000000, 0x802, Sub("NVNM", Nvnm(upper))), {}};
    CHECK(Rule(Plain(1, Wrld({plain})), "C-NAVM-042") == 1);
    CHECK(Rule(Plain(1, Wrld({flaggedOther})), "C-NAVM-042") == 0);
    CellDef flaggedFirst{0x100, 0, 0, {{0x802, upper}}, Rec("NAVM", 0x80000000, 0x800, Sub("NVNM", Nvnm(CMesh()))), {}};
    CHECK(Rule(Plain(1, Wrld({flaggedFirst})), "C-NAVM-042") == 0);
    CellDef twin{0x100, 0, 0, {{0x800, CMesh()}}, Rec("NAVM", 0x80000000, 0x802, Sub("NVNM", Nvnm(CMesh()))), {}};
    CellDef twinPlain{0x100, 0, 0, {{0x800, CMesh()}, {0x802, CMesh()}}, {}, {}};
    CHECK(Rule(Plain(1, Wrld({twinPlain})), "C-NAVM-035") == 2 && Rule(Plain(1, Wrld({twin})), "C-NAVM-035") == 0);
}

// C-NAVM-055: a navmesh of several disconnected parts with every edge consistent is one the Creation Kit would split at its next save.
void TestScanCleanParts() {
    auto parts = [&](bool blocked, bool oneQuad) {
        Mesh m = CMesh();
        m.verts = {{100, 100, 0}, {1000, 100, 0}, {1000, 1000, 0}, {100, 1000, 0}, {1500, 100, 0}, {2500, 100, 0}, {2500, 1000, 0}, {1500, 1000, 0}};
        m.tris = {{{0, 1, 2}, {kNone, kNone, 1}, 0}, {{0, 2, 3}, {0, kNone, kNone}, 0}, {{4, 5, 6}, {kNone, kNone, 3}, 0}, {{4, 6, 7}, {2, kNone, kNone}, 0}};
        if (oneQuad) m.tris = {m.tris[0], m.tris[1]}, m.verts.resize(4);
        if (blocked) m.tris[0].n[0] = 1;  // a slot naming a triangle that does not have edge 0's vertices: an inconsistent edge
        Regrid(m);
        Pair p;
        p.moreInC.push_back({0x802, m});
        p.moreNvmi.push_back(Nvmi({0x802}, m));
        return p.File();
    };
    CHECK(Rule(parts(false, false), "C-NAVM-055") == 1);
    CHECK(Rule(parts(true, false), "C-NAVM-055") == 0);   // an inconsistent edge: the Creation Kit does not split it
    CHECK(Rule(parts(false, true), "C-NAVM-055") == 0);   // one disconnected part
    // The rule is information only (severity info), never a warning or an error.
    {
        const CheckReport rep = validation_tests::Validate(parts(false, false), {"C-NAVM-055"}, "Skyrim.esm");
        size_t n = 0;
        for (const auto& f : rep.findings)
            if (f.code == "C-NAVM-055") {
                ++n;
                CHECK(f.severity == "info");
            }
        CHECK(n == 1);
        CheckOptions o;
        o.validation.rules = &validation_tests::ShippedRules();
        o.validation.lowest = 1;  // the default: warnings and errors only
        o.validation.only = {"C-NAVM-055"};
        const Bytes f = parts(false, false);
        CHECK(CountCode(CheckBytes(f.data(), f.size(), "Skyrim.esm", g_data, o), "C-NAVM-055") == 0);
    }
    Pair none;
    CHECK(Rule(none.File(), "C-NAVM-055") == 0);
}

void RunNavScanTests() {
    TestScanPortals();
    TestScanInfoMap();
    TestScanDoors();
    TestScanCellPairs();
    TestScanTwoMasters();
    TestScanDeletedTwice();
    TestReportTables();
    TestScanPathIdentity();
    TestScanDeletedCellKeepsGrid();
    TestScanScratchCell();
    TestScanSaveFlipInWorld();
    TestScanLeftOutEntries();
    TestScanReportClasses();
    TestScanOverlapClasses();
    TestScanCapKeepsCounts();
    TestScanIdenticalMastersAndNoData();
    TestScanFlaggedNavmeshIsNoPartner();
    TestScanCleanParts();
}

}  // namespace navscan_tests
