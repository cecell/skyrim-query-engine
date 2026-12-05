// drop-navmesh, undelete-navmesh, delete-navmesh. Synthetic worlds in a temporary data folder (Skyrim.esm with a world, cells,
// navmeshes, doors and a NAVI record; Update.esm and others overriding parts of it), a plugins.txt, and the ops run on an
// empty patch plugin (or on the plugin that holds the navmesh). The world (cells are 4096 units wide):
//
//   cell C (0, 0) 000100: navmesh 000800 (a quad of two triangles x 3000..4096, y 1000..2000; vertex 3 is 100 above the rest)
//   cell E (1, 0) 000101: navmesh 000801
//   cells W (-1, 0) 000102, N (0, 1) 000103, S (0, -1) 000104 exist with no navmesh (when a test asks for them)
//   door base 000900 (a DOOR); persistent door 000500 stands in C at (3400, 1500) and leads to door 000501 in the interior cell 000300;
//   persistent door 000502 stands in cell (3, 3) and leads to door 000503 in the same interior cell; door 000504 in E leads to 000505
//   in the interior cell 000301. Door 000501's teleport marker, at (3500, 1500, 0), is on C's navmesh.


namespace navops_tests {

using namespace navfin_tests;
namespace fs = std::filesystem;

// --- the pure parts ---------------------------------------------------------------------------------------------------

void TestNavOpsName() {
    using skqe::edit::navops::PatchName;
    using skqe::edit::navops::BaseName;
    CHECK(BaseName("Some Mod.esp") == "Some Mod" && BaseName("a.b.esm") == "a.b" && BaseName("plain") == "plain");
    // Short names are used as they are.
    CHECK(PatchName("Skyrim", "Update", false).name == "Skyrim-Update patch.esp");
    CHECK(PatchName("Skyrim", "", false).name == "Skyrim patch.esp");
    CHECK(PatchName("Skyrim", "Update", true).name == "Skyrim LO NAVM patch.esp");
    CHECK(PatchName("A Mod With Spaces", "Other One", false).name == "A Mod With Spaces-Other One patch.esp");
    // Exactly 80 characters stays; one more is camel cased (the " patch" of the name loses its space: that is the one).
    {
        const std::string d(60, 'a'), o(9, 'b');  // 60 + 1 + 9 + 6 + 4 = 80
        const auto r = PatchName(d, o, false);
        CHECK(r.ok && r.name.size() == 80 && !r.camelCased && r.name == d + "-" + o + " patch.esp");
        const auto r2 = PatchName(d, o + "b", false);  // 81
        CHECK(r2.ok && r2.camelCased && r2.truncatedBy == 0);
        CHECK(r2.name == "A" + std::string(59, 'a') + "-B" + std::string(9, 'b') + "Patch.esp" && r2.name.size() == 80);
        // 82: camel case is 81, one off each base name.
        const auto r3 = PatchName(std::string(62, 'a'), o, false);
        CHECK(r3.ok && r3.camelCased && r3.truncatedBy == 1);
        CHECK(r3.name == "A" + std::string(60, 'a') + "-B" + std::string(7, 'b') + "Patch.esp" && r3.name.size() == 79);
    }
    // Camel case alone is enough, or not.
    {
        const std::string d = std::string(32, 'a') + " " + std::string(26, 'b');
        const auto r = PatchName(d, "x y", false);  // 59 + 1 + 3 + 6 + 4 = 73
        CHECK(r.ok && !r.camelCased && r.name == d + "-x y patch.esp");
        const auto r2 = PatchName(d + " " + std::string(18, 'c'), "one two three", false);  // 78 + 1 + 13 + 10 = 102
        const std::string dc = "A" + std::string(31, 'a') + "B" + std::string(25, 'b') + "C" + std::string(17, 'c');  // 76; the name is 97, 9 off each
        CHECK(r2.ok && r2.camelCased && r2.truncatedBy == 9);
        CHECK(r2.name == dc.substr(0, 67) + "-On" + "Patch.esp" && r2.name.find(' ') == std::string::npos && r2.name.size() == 79);
    }
    // Two long names: camel case, then the same number of characters off each.
    {
        const auto r = PatchName("Alpha Beta Gamma Delta Epsilon Zeta Eta Theta", "One Two Three Four Five Six Seven Eight Nine", false);
        CHECK(r.ok && r.camelCased && r.truncatedBy == 2);
        CHECK(r.name == "AlphaBetaGammaDeltaEpsilonZetaEtaThe-OneTwoThreeFourFiveSixSevenEightNiPatch.esp" && r.name.size() == 80);
    }
    // Load-order scope has one base name.
    {
        const auto r = PatchName(std::string(70, 'q'), "ignored", true);  // 88; camel 85: 5 off
        CHECK(r.ok && r.camelCased && r.truncatedBy == 5 && r.name == "Q" + std::string(64, 'q') + "LONAVMPatch.esp" && r.name.size() == 80);
    }
    // A base name that already ends in " patch" does not say it twice.
    CHECK(PatchName("Skyrim", "JKs Ryns - CC Tundra patch", false).name == "Skyrim-JKs Ryns - CC Tundra patch.esp");
    CHECK(PatchName("A Patch", "B patch", false).name == "A-B patch.esp");
    CHECK(PatchName("X patch", "", false).name == "X patch.esp" && PatchName("patch", "", false).name == "patch patch.esp");
    // Nothing left of a base name: refused.
    {
        const auto r = PatchName(std::string(200, 'z'), "x", false);
        CHECK(!r.ok && !r.why.empty());
    }
}

void TestNavOpsPure() {
    using namespace skqe::edit::navops;
    using navfin::Nav;
    // Dropping keeps the shape: every z moves by the same amount and the lowest is at -29999 exactly.
    Nav n;
    n.verts = {{0, 0, 10}, {1, 0, 40}, {2, 0, 25}, {3, 0, 10.5f}};
    float shift = 0, lowest = 0;
    CHECK(DropToFloor(&n, &shift, &lowest));
    CHECK(lowest == 10.0f && shift == -30009.0f);
    CHECK(n.verts[0].z == kDropZ && n.verts[1].z == 40.0f - 30009.0f && n.verts[2].z == 25.0f - 30009.0f && n.verts[3].z == 10.5f - 30009.0f);
    CHECK(n.verts[1].x == 1 && n.verts[3].x == 3);
    CHECK(DropToFloor(&n, &shift, &lowest) && shift == 0.0f && lowest == kDropZ);  // already there
    Nav empty;
    CHECK(!DropToFloor(&empty, &shift, &lowest));
    // The same on NVNM bytes: only the z floats change.
    {
        Mesh m = CMesh();
        m.verts[3][2] = 100;
        Bytes raw = Nvnm(m);
        const Bytes before = raw;
        size_t verts = 0;
        CHECK(DropNvnmBytes(&raw, &shift, &lowest, &verts) && verts == 4 && lowest == 0.0f && shift == kDropZ);
        size_t diff = 0;
        for (size_t i = 0; i < raw.size(); ++i) diff += raw[i] != before[i];
        CHECK(diff > 0 && diff <= 4 * 4);
        float z0, z3;
        std::memcpy(&z0, raw.data() + 20 + 8, 4);
        std::memcpy(&z3, raw.data() + 20 + 3 * 12 + 8, 4);
        CHECK(z0 == kDropZ && z3 == kDropZ + 100.0f);
    }
    // The arithmetic is done in double and rounded once: the lowest vertex is exactly -29999 and none is below it, even for heights a float
    // shift would round under (a z a few ulps above the lowest).
    {
        uint32_t seed = 12345;
        auto rnd = [&seed]() {
            seed = seed * 1664525u + 1013904223u;
            return seed >> 8;
        };
        bool exact = true, noneBelow = true;
        for (int i = 0; i < 20000; ++i) {
            const float lo = 100.0f + static_cast<float>(rnd() % 90000) / 10.0f + static_cast<float>(rnd() % 1000) / 1000.0f;
            float z1 = lo, z2 = lo;
            for (unsigned k = 0, n = 1 + rnd() % 40; k < n; ++k) z1 = std::nextafter(z1, 1e9f);
            for (unsigned k = 0, n = 1 + rnd() % 4000; k < n; ++k) z2 = std::nextafter(z2, 1e9f);
            Nav m;
            m.verts = {{0, 0, z1}, {1, 0, lo}, {2, 0, z2}, {3, 0, lo + 20000.0f}};
            float sh = 0, lw = 0;
            DropToFloor(&m, &sh, &lw);
            exact = exact && m.verts[1].z == kDropZ;
            for (const auto& v : m.verts) noneBelow = noneBelow && v.z >= kDropZ;
            // Monotonic: a higher vertex never ends lower.
            noneBelow = noneBelow && (z1 > z2 || m.verts[0].z <= m.verts[2].z) && m.verts[2].z <= m.verts[3].z;
            // The byte form gives the same numbers.
            Mesh mm = CMesh();
            mm.verts[0][2] = z1, mm.verts[1][2] = lo, mm.verts[2][2] = z2, mm.verts[3][2] = lo + 20000.0f;
            Bytes raw = Nvnm(mm);
            size_t cnt = 0;
            float sh2 = 0, lw2 = 0;
            DropNvnmBytes(&raw, &sh2, &lw2, &cnt);
            for (int v = 0; v < 4; ++v) {
                float zb;
                std::memcpy(&zb, raw.data() + 20 + v * 12 + 8, 4);
                exact = exact && zb == m.verts[static_cast<size_t>(v)].z;
            }
        }
        CHECK(exact && noneBelow);
    }
    // Grid cells.
    CHECK(GridOf(0) == 0 && GridOf(4095.9f) == 0 && GridOf(4096) == 1 && GridOf(-0.5f) == -1 && GridOf(-4096) == -1 && GridOf(-4097) == -2);
    // Edge links to a navmesh go the way finalize removes one: the last takes the place.
    {
        Nav a;
        a.tris.resize(3);
        a.links = {{0, 7, 0}, {1, 8, 0}, {0, 7, 1}};
        a.tris[0].word = 1, a.tris[0].slot[0] = 0;
        a.tris[1].word = 1, a.tris[1].slot[0] = 1;
        a.tris[2].word = 1, a.tris[2].slot[0] = 2;
        CHECK(RemoveLinksTo(&a, 7) == 2);
        CHECK(a.links.size() == 1 && a.links[0].nav == 8);
        CHECK(a.tris[0].word == 0 && a.tris[0].slot[0] == 0xFFFF && a.tris[2].word == 0 && a.tris[2].slot[0] == 0xFFFF);
        CHECK(a.tris[1].word == 1 && a.tris[1].slot[0] == 0);
    }
    // A path list names a navmesh in a path or as a road marker.
    {
        Bytes p;
        U32(&p, 2);
        U32(&p, 2), U32(&p, 0x800), U32(&p, 0x801);
        U32(&p, 1), U32(&p, 0x802);
        U32(&p, 1), U32(&p, 0x803), U32(&p, 0);
        CHECK(NvppNames(p.data(), p.size(), 0x801) && NvppNames(p.data(), p.size(), 0x802) && NvppNames(p.data(), p.size(), 0x803));
        CHECK(!NvppNames(p.data(), p.size(), 0x804) && !NvppNames(p.data(), p.size(), 0));
        CHECK(!NvppNames(p.data(), 3, 0x800));
    }
    // Door markers: one on the dropped navmesh with no live one under it is reported; one that a live navmesh also holds is not.
    {
        Mesh m = CMesh();
        m.verts[3][2] = 100;
        Regrid(m);
        navfin::Nav dropped, live;
        std::string why;
        Bytes raw = Nvnm(m);
        CHECK(navfin::ParseNvnm(raw.data(), raw.size(), [](uint32_t) { return navfin::Handle(0); }, &dropped, &why));
        CHECK(navfin::ParseNvnm(raw.data(), raw.size(), [](uint32_t) { return navfin::Handle(0); }, &live, &why));
        MarkerDoor on{"door1", "partner1", {3500, 1500, 0}}, off{"door2", "partner2", {100000, 0, 0}};
        const auto none = MarkersLeftOnNothing({on, off}, dropped, {});
        CHECK(none.size() == 1 && none[0].door == "door1" && none[0].partner == "partner1");
        CHECK(MarkersLeftOnNothing({on, off}, dropped, {&live}).empty());
    }
}

// --- the data folder ----------------------------------------------------------------------------------------------------

struct NopsWorld {
    fs::path dir;
    explicit NopsWorld(const wchar_t* name) {
        dir = TestTemp() / name;
        std::error_code ec;
        fs::remove_all(dir, ec);
        fs::create_directories(dir);
    }
    ~NopsWorld() {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    void LoadOrder(std::initializer_list<const char*> active) {
        std::ofstream f(dir / L"plugins.txt", std::ios::binary | std::ios::trunc);
        for (const char* n : active) f << "*" << n << "\r\n";
    }
};

Bytes Xtel(uint32_t partner, float x, float y, float z) {
    Bytes b;
    U32(&b, partner);
    F32(&b, x), F32(&b, y), F32(&b, z);
    for (int i = 0; i < 3; ++i) F32(&b, 0.0f);
    U32(&b, 0);
    return b;
}

// A door reference at a position, with its teleport (partner, marker position) and optionally an XNDP.
Bytes DoorAt(uint32_t id, uint32_t partner, float mx, float my, float mz, float px, float py, float pz, const Bytes& xndp = {}, uint32_t flags = 0, uint32_t base = 0x900) {
    Bytes data;
    F32(&data, px), F32(&data, py), F32(&data, pz);
    for (int i = 0; i < 3; ++i) F32(&data, 0.0f);
    Bytes nm;
    U32(&nm, base);
    Bytes body = Join({Sub("NAME", nm), Sub("XTEL", Xtel(partner, mx, my, mz))});
    if (!xndp.empty()) body = Join({body, Sub("XNDP", xndp)});
    body = Join({body, Sub("DATA", data)});
    return Rec("REFR", flags, id, body);
}

Mesh MeshC() {
    Mesh m = CMesh();
    m.verts[3][2] = 100;
    Regrid(m);
    return m;
}

struct SkyOpts {
    bool neighbours = false;      // cells W, N and S exist (no navmeshes)
    bool noDoors = false;
    bool replacement = false;     // a second navmesh 000802 in C that covers the door marker
    bool navi = true;
    bool noDoorLink = false;      // C's navmesh has no door link for the persistent door (its XNDP still names the navmesh)
    bool originalAway = false;    // Skyrim.esm's copy of C's navmesh lies far from the door marker (a later plugin's copy covers it)
    bool nvpp = false;            // the navmesh info map's path list has one path through 000800 and 000801, and 000800 is a road marker
    bool markerFix = false;       // what the door-marker procedure needs: a box on the door base, land in C, a navmesh 000803 east of the marker
    bool portalDoor = false;      // the door base is a walk-into (portal-type) door: the Automatic Door flag and an AutoLoadMarker model
    bool noLand = false;          // with markerFix: no LAND record in C, so no step has ground (every step of the marker search ends no_land)
    bool noLiveNav = false;       // with markerFix: no navmesh 000803 east of the marker (the land is there, but no live navmesh in the search's range)
    bool dirtyParts = false;      // with cleanParts: the navmesh 000804 has an inconsistent edge instead (the Creation Kit would not split it)
    bool cleanParts = false;      // a navmesh 000804 in C of two disconnected parts, every edge consistent, with a stale portal into E (so finalize changes it)
};

Mesh Flat(float z, float dx = 0) {
    Mesh m = CMesh();
    for (auto& v : m.verts) v[2] = z, v[0] += dx;
    Regrid(m);
    return m;
}

// East of the door marker (3500, 1500): x 3600..4000.
Mesh EastMesh() {
    Mesh g = CMesh();
    g.verts = {{3600, 1000, 0}, {4000, 1000, 0}, {4000, 2000, 0}, {3600, 2000, 0}};
    Regrid(g);
    return g;
}

Bytes LandRec(uint32_t id) {
    Bytes v;
    F32(&v, 0.0f);
    v.insert(v.end(), 33 * 33 + 3, 0);
    return Rec("LAND", 0, id, Sub("VHGT", v));
}

Bytes ObndBytes(int x1, int y1, int z1, int x2, int y2, int z2) {
    Bytes b;
    for (int v : {x1, y1, z1, x2, y2, z2}) U16(&b, static_cast<uint16_t>(static_cast<int16_t>(v)));
    return b;
}

// Two quads that share nothing (two disconnected parts, every edge consistent), in cell C away from the other navmeshes, and a portal of the first into E's
// navmesh 000801 that nothing answers: the finalize of the cell strips it, so the navmesh is one the run writes.
Mesh PartsMesh(bool dirty = false) {
    Mesh m = CMesh();
    m.verts = {{100, 100, 0}, {1000, 100, 0}, {1000, 1000, 0}, {100, 1000, 0}, {1500, 100, 0}, {2500, 100, 0}, {2500, 1000, 0}, {1500, 1000, 0}};
    m.tris = {{{0, 1, 2}, {0, 0xFFFF, 1}, 0}, {{0, 2, 3}, {0, 0xFFFF, 0xFFFF}, 0}, {{4, 5, 6}, {0xFFFF, 0xFFFF, 3}, 0}, {{4, 6, 7}, {2, 0xFFFF, 0xFFFF}, 0}};
    m.links = {{0, 0x801, 0}};
    m.tris[0].word |= 1;
    if (dirty) m.tris[1].n[0] = 0xFFFF;  // an inconsistent edge: triangle 0 names triangle 1 across an edge that triangle 1 does not name back
    m.doors.clear();
    Regrid(m);
    return m;
}

// Skyrim.esm: the world above.
void WriteSky(NopsWorld& w, const SkyOpts& o = {}) {
    Mesh c = o.originalAway ? Flat(0, -2500) : MeshC(), e = EMesh();
    if (!o.noDoors && !o.noDoorLink && !o.originalAway) c.doors.push_back({1, 3834344435u, 0x500}), c.tris[1].word |= 0x400;
    std::vector<CellDef> cells;
    CellDef cc{0x100, 0, 0, {{0x800, c}}, {}, {}};
    Mesh g = CMesh();  // the replacement: flat, same place
    if (o.replacement) cc.navs.push_back({0x802, g});
    const Mesh east = EastMesh();
    if (o.markerFix) {
        if (!o.noLiveNav) cc.navs.push_back({0x803, east});
        if (!o.noLand) cc.refs = LandRec(0x150);
    }
    if (o.cleanParts) cc.navs.push_back({0x804, PartsMesh(o.dirtyParts)});
    CellDef ce{0x101, 1, 0, {{0x801, e}}, {}, {}};
    if (!o.noDoors) ce.refs = DoorAt(0x504, 0x505, 5200, 1500, 0, 4500, 1500, 0);
    cells.push_back(cc);
    cells.push_back(ce);
    if (o.neighbours) {
        cells.push_back({0x102, -1, 0, {}, {}, {}});
        cells.push_back({0x103, 0, 1, {}, {}, {}});
        cells.push_back({0x104, 0, -1, {}, {}, {}});
    }
    Bytes persist;
    if (!o.noDoors) persist = Join({DoorAt(0x500, 0x501, 100, 100, 0, 3400, 1500, 0, Xndp(0x800, 1), 0x400), DoorAt(0x502, 0x503, 100, 100, 0, 3 * 4096 + 10, 3 * 4096 + 10, 0, {}, 0x400)});
    Bytes interior;
    if (!o.noDoors) {
        Bytes cell1 = Join({Sub("EDID", Str("Inside")), Sub("DATA", Bytes{1, 0})});
        Bytes cell2 = Join({Sub("EDID", Str("Inside2")), Sub("DATA", Bytes{1, 0})});
        Bytes temp1 = Join({DoorAt(0x501, 0x500, 3500, 1500, 0, 100, 100, 0), DoorAt(0x503, 0x502, 3 * 4096 + 30, 3 * 4096 + 30, 0, 120, 120, 0)});
        Bytes temp2 = DoorAt(0x505, 0x504, 4500, 1500, 0, 100, 100, 0);
        interior = Join({Group(Label("CELL"), 0, Group(0, 2, Group(0, 3, Join({Rec("CELL", 0, 0x300, cell1), Group(0x300, 6, Group(0x300, 9, temp1))})))),
                         Group(Label("CELL"), 0, Group(0, 2, Group(0, 3, Join({Rec("CELL", 0, 0x301, cell2), Group(0x301, 6, Group(0x301, 9, temp2))}))))});
    }
    // The first Group(Label("CELL")) is a top group: two of them are written; the second holds the other interior cell.
    std::vector<Bytes> nvmi{Nvmi({0x800}, c), Nvmi({0x801}, e)};
    if (o.replacement) nvmi.push_back(Nvmi({0x802}, g));
    if (o.markerFix && !o.noLiveNav) nvmi.push_back(Nvmi({0x803}, east));
    if (o.cleanParts) nvmi.push_back(Nvmi({0x804}, PartsMesh(o.dirtyParts)));
    Bytes doorBody = Sub("EDID", Str("TestDoor"));
    if (o.markerFix) doorBody = Join({doorBody, Sub("OBND", ObndBytes(-5, -50, 0, 5, 50, 200))});
    if (o.portalDoor) doorBody = Join({doorBody, Sub("MODL", Str("AutoLoadMarker01.nif")), Sub("FNAM", Bytes{2})});
    Bytes door = Group(Label("DOOR"), 0, Rec("DOOR", 0, 0x900, doorBody));
    Bytes navi = o.navi ? Navi(nvmi, false) : Bytes{};
    if (o.navi && o.nvpp) {
        Bytes body = Sub("NVER", Bytes{12, 0, 0, 0});
        for (const Bytes& en : nvmi) body = Join({body, Sub("NVMI", en)});
        Bytes paths;
        U32(&paths, 1);
        U32(&paths, 2), U32(&paths, 0x800), U32(&paths, 0x801);
        U32(&paths, 1);
        U32(&paths, 0x800), U32(&paths, 0);
        navi = Group(Label("NAVI"), 0, Rec("NAVI", 0, 0x00012FB4, Join({body, Sub("NVPP", paths)})));
    }
    Bytes groups = Join({door, navi, Wrld(cells, persist), interior});
    WriteStub(w.dir / L"Skyrim.esm", 1, {}, groups);
}

// A plugin that overrides the navmeshes given (cell id, grid position, navmesh id, mesh) of the master's world.
void WriteOverride(NopsWorld& w, const wchar_t* file, uint32_t flags, std::initializer_list<const char*> masters, const std::vector<CellDef>& cells, const Bytes& extra = {}) {
    WriteStub(w.dir / file, flags, masters, Join({Wrld(cells), extra}));
}

// The empty patch the op fills: a plugin with a header only.
Bytes EmptyPatch() { return PluginWith(0, 0x800, Bytes{}, std::initializer_list<const char*>{}); }

struct NopRun {
    std::unique_ptr<Fixture> f;
    OpResult r;
    Value rep;
    NopRun(NopsWorld& w, const std::string& opJson, const Bytes& in = EmptyPatch(), const char* docName = "skqeedit-patch.esp") {
        f = std::make_unique<Fixture>(in, docName);
        f->ed->SetDataFolder(w.dir.wstring());
        f->ed->SetLoadOrderPath((w.dir / L"plugins.txt").wstring());
        r = f->ed->Apply(Op(opJson.c_str()));
        std::string err;
        Value all;
        if (ParseJson(ResultJson(r), &all, &err))
            if (const Value* v = all.Find("navmesh_op")) rep = *v;
    }
    Bytes Out() { return f->Out(); }
    const Value* Get(const char* key) const { return rep.Find(key); }
    std::vector<std::string> List(const char* key) const {
        std::vector<std::string> out;
        if (const Value* v = rep.Find(key))
            if (v->kind() == Value::Kind::List)
                for (const Value& x : v->Items())
                    if (x.IsString()) out.push_back(x.AsString());
        return out;
    }
    std::string Str(const char* key) const {
        const Value* v = rep.Find(key);
        return v && v->IsString() ? v->AsString() : std::string();
    }
};

bool Has(const std::vector<std::string>& v, const char* s) { return std::find(v.begin(), v.end(), s) != v.end(); }

float MinZ(const PNav& n) {
    float lo = 1e30f;
    for (const auto& v : n.v) lo = std::min(lo, v[2]);
    return lo;
}

// The plugin's masters, from its bytes.
std::vector<std::string> MastersOfBytes(const Bytes& b) {
    std::string err;
    auto p = Plugin::FromMemory(b.data(), b.size(), "Out.esp", g_catalog, &err);
    return p ? p->mastersUtf8() : std::vector<std::string>();
}

const char* const kDrop = R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes"})";

// --- the questions --------------------------------------------------------------------------------------------------------

void TestNavOpsQuestions() {
    NopsWorld w(L"skqeedit_nops1");
    WriteSky(w);
    w.LoadOrder({});
    // The first question: a patch or not. Nothing is written.
    NopRun a(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800"})");
    CHECK(!a.r.ok && a.r.code == "navmesh_patch" && a.r.confirm == "navmesh_patch");
    CHECK(a.r.message.find("patch yes") != std::string::npos && a.r.message.find("patch no") != std::string::npos);
    CHECK(Same(a.Out(), EmptyPatch()));
    // "What is involved?" lists the steps and writes nothing.
    NopRun ex(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"explain"})");
    CHECK(ex.r.ok && Same(ex.Out(), EmptyPatch()) && ex.r.changes.empty());
    const Value* steps = ex.Get("steps");
    CHECK(steps && steps->kind() == Value::Kind::List && steps->Items().size() >= 10);
    // Confirming the question answers yes.
    NopRun c(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","confirm":["navmesh_patch"]})");
    CHECK(c.r.ok && c.Str("patch") == "yes");
    // A bad answer.
    NopRun bad(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"maybe"})");
    CHECK(!bad.r.ok && bad.r.code == "bad_op");
    NopRun nonav(w, R"({"op":"drop-navmesh","patch":"yes"})");
    CHECK(!nonav.r.ok && nonav.r.code == "bad_op");
    // The data folder and the load order are needed.
    {
        Fixture f(EmptyPatch(), "skqeedit-patch.esp");
        OpResult r = f.ed->Apply(Op(kDrop));
        CHECK(!r.ok && r.code == "needs_data");
    }
    // A navmesh that is nowhere.
    NopRun nf(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000999","patch":"yes"})");
    CHECK(!nf.r.ok && nf.r.code == "not_found");
    // The patch is made in an empty plugin only.
    {
        NopRun first(w, kDrop);
        CHECK(first.r.ok);
        OpResult again = first.f->ed->Apply(Op(kDrop));
        CHECK(!again.ok && again.code == "patch_not_empty");
    }
    // The names: an existing patch name asks for a number; a given name that exists is refused.
    {
        std::ofstream(w.dir / L"Skyrim patch.esp") << "x";
        NopRun e1(w, kDrop);
        CHECK(!e1.r.ok && e1.r.code == "patch_name_numbered" && e1.r.confirm == "patch_name_numbered");
        NopRun e2(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","confirm":["patch_name_numbered"]})");
        CHECK(e2.r.ok && e2.Str("patch_name") == "Skyrim patch 2.esp" && e2.r.outputName == "Skyrim patch 2.esp");
        NopRun e3(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","name":"Skyrim patch.esp"})");
        CHECK(!e3.r.ok && e3.r.code == "patch_name_exists");
        NopRun e4(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","name":"My Patch"})");
        CHECK(e4.r.ok && e4.Str("patch_name") == "My Patch.esp");
        NopRun e4b(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","name":"Mine.v2"})");
        CHECK(e4b.r.ok && e4b.Str("patch_name") == "Mine.v2.esp");
        NopRun e4c(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","name":"Mine.ESM"})");
        CHECK(e4c.r.ok && e4c.Str("patch_name") == "Mine.ESM");
        NopRun e4d(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","name":"..\\Mine.esp"})");
        CHECK(!e4d.r.ok && e4d.r.code == "bad_op");
        NopRun e4e(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","name":"sub/Mine.esp"})");
        CHECK(!e4e.r.ok && e4e.r.code == "bad_op");
        NopRun e5(w, std::string(R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","name":")") + std::string(90, 'n') + R"(.esp"})");
        CHECK(!e5.r.ok && e5.r.code == "patch_name_too_long");
        // The output folder counts too.
        fs::create_directories(w.dir / L"out");
        std::ofstream(w.dir / L"out" / L"Skyrim patch 2.esp") << "x";
        NopRun e6(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","confirm":["patch_name_numbered"],"out-dir":")" + JsonPath(w.dir / L"out") + R"("})");
        CHECK(e6.r.ok && e6.Str("patch_name") == "Skyrim patch 3.esp");
    }
    // Everything the confirm list may name is a known question.
    {
        NopRun u(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","confirm":["no_such_question"]})");
        CHECK(!u.r.ok && u.r.code == "bad_op");
        bool all = true;
        for (const char* k : {"navmesh_patch", "patch_scope", "patch_name_numbered", "nvpp_route"}) {
            bool found = false;
            for (const ConfirmKind& ck : ConfirmKinds()) found = found || std::string(ck.kind) == k;
            all = all && found;
        }
        CHECK(all);
    }
}

// --- the drop in a patch -----------------------------------------------------------------------------------------------------

// The patch of a navmesh Update.esm overrides: scope 2.4 (nothing else holds records there), the dropped navmesh comes from
// Skyrim.esm, the drop keeps the shape, the doors and cells come with it.
void TestNavOpsDropPatch() {
    NopsWorld w(L"skqeedit_nops2");
    SkyOpts so;
    so.neighbours = true;
    WriteSky(w, so);
    // Update.esm overrides C's navmesh with another shape (flat at 50, moved 5 east) and nothing else.
    WriteOverride(w, L"Update.esm", 1, {"Skyrim.esm"}, {{0x100, 0, 0, {{0x800, Flat(50, 5)}}, {}, {}}});
    w.LoadOrder({});
    NopRun run(w, kDrop);
    CHECK(run.r.ok);
    if (!run.r.ok) printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
    if (!run.r.ok) return;
    CHECK(run.Str("dropped_plugin") == "Skyrim.esm" && run.Str("override_plugin") == "Update.esm");
    CHECK(run.Str("scope_branch") == "2.4" && run.Str("scope") == "pair");
    CHECK(run.Str("patch_name") == "Skyrim-Update patch.esp" && run.r.outputName == "Skyrim-Update patch.esp");
    // The Compiled Masters: the base masters that are there, the Dropped NAVM Plugin and the Override Plugin, in load order.
    CHECK((run.List("compiled_masters") == std::vector<std::string>{"Skyrim.esm", "Update.esm"}));
    // Relevant CELLs: C, and the three neighbours that exist (E, W, N, S: all four).
    {
        auto cells = run.List("relevant_cells");
        CHECK(cells.size() == 5 && cells[0] == "skyrim.esm:000100");
        for (const char* c : {"skyrim.esm:000101", "skyrim.esm:000102", "skyrim.esm:000103", "skyrim.esm:000104"}) CHECK(Has(cells, c));
    }
    // Necessary Records: C's and E's navmeshes; the doors that stand in C or E by position (the persistent one in C, the
    // temporary one in E), not the persistent one three cells away; their partners and the cells they lead to.
    const Value* nr = run.Get("necessary_records");
    CHECK(nr != nullptr);
    if (nr) {
        auto list = [&](const char* k) {
            std::vector<std::string> out;
            if (const Value* v = nr->Find(k))
                for (const Value& x : v->Items()) out.push_back(x.AsString());
            return out;
        };
        CHECK(list("navmeshes").size() == 2 && list("navmeshes")[0] == "skyrim.esm:000800" && Has(list("navmeshes"), "skyrim.esm:000801"));
        CHECK(Has(list("load_doors"), "skyrim.esm:000500") && Has(list("load_doors"), "skyrim.esm:000504") && !Has(list("load_doors"), "skyrim.esm:000502"));
        CHECK(Has(list("partner_doors"), "skyrim.esm:000501") && Has(list("partner_doors"), "skyrim.esm:000505") && !Has(list("partner_doors"), "skyrim.esm:000503"));
    }
    {
        auto dest = run.List("destination_cells");
        CHECK(Has(dest, "skyrim.esm:000300") && Has(dest, "skyrim.esm:000301"));
    }
    Bytes out = run.Out();
    // The dropped navmesh is Skyrim.esm's (x 3000..4096, z 0..100), not Update.esm's (x moved 5, z 50): shape kept, lowest at -29999.
    PNav f = ReadNav(out, 0x800);
    CHECK(f.found && f.v.size() == 4 && f.t.size() == 2);
    if (f.found && f.v.size() == 4) {
        CHECK(MinZ(f) == -29999.0f);
        CHECK(f.v[0][0] == 3000.0f && f.v[1][0] == 4096.0f && f.v[3][0] == 3000.0f);
        CHECK(f.v[0][2] == -29999.0f && f.v[1][2] == -29999.0f && f.v[2][2] == -29999.0f && f.v[3][2] == -29999.0f + 100.0f);
        CHECK(f.bmin[2] == -29999.0f && f.bmax[2] == -29899.0f);  // the finalize rebuilt the grid on the new heights
    }
    // The drop and the finalize report: Update.esm's navmesh is not here (no other record of it).
    CHECK(run.Get("drop") && run.Get("drop")->Find("shift") && run.Get("drop")->Find("lowest_before") && run.Get("drop")->Find("lowest_before")->AsFloat() == 0.0);
    // The door: its XNDP went with the navmesh (the marker lands on nothing), and it is the door that kept the cell in the patch.
    if (!HasRec(out, 0x500)) puts(("DBG " + ResultJson(run.r)).c_str());
    CHECK(HasRec(out, 0x500));
    CHECK(!XndpOf(out, 0x500).has);
    // Doors whose marker lies in the dropped navmesh's cell and now land on no live navmesh: the procedure runs for them; this world's
    // door base has no box, so there is no place to put a marker and the door goes to manual handling, with the reason.
    {
        const Value* d = run.Get("doors_needing_marker_fix");
        CHECK(d && d->kind() == Value::Kind::List && d->Items().size() == 1);
        if (d && d->Items().size() == 1) {
            const Value& x = d->Items()[0];
            CHECK(x.Find("door") && x.Find("door")->AsString() == "Skyrim.esm:000500" && x.Find("partner") && x.Find("partner")->AsString() == "Skyrim.esm:000501");
            const Value* m = x.Find("marker");
            CHECK(m && m->Items().size() == 3 && m->Items()[0].AsFloat() == 3500.0 && m->Items()[1].AsFloat() == 1500.0 && m->Items()[2].AsFloat() == 0.0);
        }
        const Value* man = run.Get("doors_for_manual_handling");
        CHECK(man && man->Items().size() == 1);
        if (man && man->Items().size() == 1) {
            const Value* why = man->Items()[0].Find("reason");
            CHECK(why && why->AsString().find("OBND") != std::string::npos);
            CHECK(man->Items()[0].Find("door") && man->Items()[0].Find("door")->AsString() == "Skyrim.esm:000500");
        }
        const Value* mv = run.Get("door_markers_moved");
        CHECK(mv && mv->Items().empty());
        bool warned = false;
        for (const std::string& s : run.r.warnings) warned = warned || (s.find("teleport marker") != std::string::npos && s.find("no place for a new one") != std::string::npos);
        CHECK(warned);
        // door-markers report: the doors are listed and left alone.
        NopRun rp(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","door-markers":"report"})");
        CHECK(rp.r.ok);
        const Value* d2 = rp.Get("doors_needing_marker_fix");
        CHECK(d2 && d2->Items().size() == 1);
        const Value* man2 = rp.Get("doors_for_manual_handling");
        CHECK(man2 && man2->Items().empty());
        bool warned2 = false;
        for (const std::string& s : rp.r.warnings) warned2 = warned2 || (s.find("no longer lands") != std::string::npos);
        CHECK(warned2);
        NopRun bad(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","door-markers":"move"})");
        CHECK(!bad.r.ok && bad.r.code == "bad_op");
        NopRun bad2(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","door-marker-ignore-box-over":-1})");
        CHECK(!bad2.r.ok && bad2.r.code == "bad_op");
        NopRun ok2(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","door-marker-ignore-box-over":0})");
        CHECK(ok2.r.ok);
    }
    // Clean: the records that equal the load order's are gone, masters nothing points at are gone.
    CHECK(!HasRec(out, 0x801));  // E's navmesh: unchanged by the finalize (nothing links to it any more)
    // Its info entry left with it (the Creation Kit's resave drops the entry of a navmesh the cleaning removed; it never adds one).
    {
        std::vector<NviRead> navi = ReadNavi(out);
        CHECK(NaviOf(navi, 0x801) == nullptr);
        CHECK(run.Get("navi_entries_dropped") && run.Get("navi_entries_dropped")->AsInt() >= 0);
    }
    CHECK(!HasRec(out, 0x501) && !HasRec(out, 0x300));  // the partner door and the interior cell: context only
    // The Override Plugin (named Update.esm here) holds a different copy of the navmesh the patch overrides, but a base master's order is forced
    // (it loads first whatever the list says), so rule 2 keeps nothing for it: it goes.
    auto masters = MastersOfBytes(out);
    CHECK((masters == std::vector<std::string>{"Skyrim.esm"}));
    CHECK(Has(run.List("masters_removed"), "Update.esm"));
    // ESL-flagged: the patch holds overrides only.
    CHECK(run.Get("esl_flagged") && run.Get("esl_flagged")->AsBool());
    {
        std::string err;
        auto p = Plugin::FromMemory(out.data(), out.size(), "x.esp", g_catalog, &err);
        CHECK(p && p->info().esl);
    }
    // esl no.
    {
        NopRun n(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","esl":"no"})");
        CHECK(n.r.ok && n.Get("esl_flagged") && !n.Get("esl_flagged")->AsBool());
        std::string err;
        Bytes o2 = n.Out();
        auto p = Plugin::FromMemory(o2.data(), o2.size(), "x.esp", g_catalog, &err);
        CHECK(p && !p->info().esl);
    }
    // The same inputs give the same patch.
    {
        const Bytes first = out;
        NopRun again(w, kDrop);
        CHECK(again.r.ok && Same(again.Out(), first));
    }
}

// A replacement navmesh that holds the door marker: nothing to report, the door links to it.
void TestNavOpsReplacement() {
    NopsWorld w(L"skqeedit_nops3");
    SkyOpts so;
    so.replacement = true;
    WriteSky(w, so);
    w.LoadOrder({});
    NopRun run(w, kDrop);
    CHECK(run.r.ok);
    if (!run.r.ok) printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
    if (!run.r.ok) return;
    CHECK(run.Str("override_plugin").empty() && run.Str("scope_branch") == "2.4");
    CHECK(run.Str("patch_name") == "Skyrim patch.esp");
    const Value* d = run.Get("doors_needing_marker_fix");
    CHECK(d && d->kind() == Value::Kind::List && d->Items().empty());
    Bytes out = run.Out();
    XndpRead x = XndpOf(out, 0x500);
    CHECK(x.has && x.nav == 0x802);  // the replacement holds the marker now
    PNav f = ReadNav(out, 0x800), g = ReadNav(out, 0x802);
    CHECK(f.found && MinZ(f) == -29999.0f);
    CHECK(g.found && g.doors.size() == 1);
}

// Scopes: only Update.esm / Skyrim.esm hold records (2.4); a plugin that is a Compiled Master holds one (2.4-compiled, nothing asked);
// another plugin holds one (2.5: asked, pair and load-order).
void TestNavOpsScope() {
    // 2.4-compiled: Update.esm (a base master: among the Compiled Masters) holds E's navmesh; Skyrim.esm holds F and ModC.esp overrides it.
    {
        NopsWorld w(L"skqeedit_nops4");
        WriteSky(w);
        WriteOverride(w, L"Update.esm", 1, {"Skyrim.esm"}, {{0x101, 1, 0, {{0x801, EMesh()}}, {}, {}}});
        WriteOverride(w, L"ModC.esp", 0, {"Skyrim.esm"}, {{0x100, 0, 0, {{0x800, Flat(30)}}, {}, {}}});
        w.LoadOrder({"ModC.esp"});
        NopRun run(w, kDrop);
        CHECK(run.r.ok);
        if (!run.r.ok) printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
        CHECK(run.Str("scope_branch") == "2.4-compiled" && run.Str("scope") == "pair" && Has(run.List("lo_winning_plugins"), "Update.esm"));
        // ModC.esp (not a base master) is the Override Plugin: it stays a master of the patch.
        CHECK(Has(MastersOfBytes(run.Out()), "ModC.esp") && Has(MastersOfBytes(run.Out()), "Skyrim.esm"));
        CHECK(run.Str("patch_name") == "Skyrim-ModC patch.esp");
        // The Compiled Masters, in load order: Skyrim, Update (a base master), ModC.
        CHECK((run.List("compiled_masters") == std::vector<std::string>{"Skyrim.esm", "Update.esm", "ModC.esp"}));
    }
    // 2.5: Other.esp holds E's navmesh and is not a master of either: patch_scope is asked.
    {
        NopsWorld w(L"skqeedit_nops5");
        WriteSky(w);
        WriteOverride(w, L"Update.esm", 1, {"Skyrim.esm"}, {{0x100, 0, 0, {{0x800, Flat(30)}}, {}, {}}});
        WriteOverride(w, L"Other.esp", 0, {"Skyrim.esm"}, {{0x101, 1, 0, {{0x801, EMesh()}}, {}, {}}});
        w.LoadOrder({"Other.esp"});
        NopRun ask(w, kDrop);
        CHECK(!ask.r.ok && ask.r.code == "patch_scope" && ask.r.confirm == "patch_scope");
        CHECK(ask.r.message.find("Other.esp") != std::string::npos && ask.r.message.find("scope pair") != std::string::npos);
        CHECK(Same(ask.Out(), EmptyPatch()));
        NopRun pair(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","scope":"pair"})");
        CHECK(pair.r.ok && pair.Str("scope_branch") == "2.5" && pair.Str("scope") == "pair");
        CHECK(pair.Str("patch_name") == "Skyrim-Update patch.esp");
        CHECK((pair.List("scoped_plugins") == std::vector<std::string>{"Skyrim.esm", "Update.esm"}));
        auto m = MastersOfBytes(pair.Out());
        CHECK(std::find(m.begin(), m.end(), "Other.esp") == m.end());
        NopRun lo(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","scope":"load-order"})");
        CHECK(lo.r.ok && lo.Str("scope") == "load-order" && lo.Str("patch_name") == "Skyrim LO NAVM patch.esp");
        CHECK((lo.List("scoped_plugins") == std::vector<std::string>{"Skyrim.esm", "Update.esm", "Other.esp"}));
        CHECK(Has(lo.List("lo_winning_plugins"), "Other.esp"));
        // Confirming the question answers load-order.
        NopRun conf(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","confirm":["patch_scope"]})");
        CHECK(conf.r.ok && conf.Str("scope") == "load-order");
        // The world and the cell the dropped navmesh sits in come from their own winners in the load order, not from the file the navmesh
        // is copied from (Skyrim.esm) nor from the cell's plugin: CellMod.esp overrides the cell (with a world record of its own), WorldMod.esp,
        // listed after it, overrides the world only.
        {
            Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 0, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
            Bytes cell = Join({Sub("EDID", Str("CellModCell")), Sub("DATA", Bytes{0, 0}), Sub("XCLC", navfin_tests::Xclc(0, 0))});
            Bytes cellWrld = Group(Label("WRLD"), 0, Join({Rec("WRLD", 0, kWorldId, Sub("EDID", Str("CellModWorld"))), Group(kWorldId, 1, Group(0, 4, Group(0, 5, Rec("CELL", 0, 0x100, cell))))}));
            WriteBytes(w.dir / L"CellMod.esp", Join({Rec("TES4", 0, 0, tes4), cellWrld}));
            WriteBytes(w.dir / L"WorldMod.esp", Join({Rec("TES4", 0, 0, tes4), Group(Label("WRLD"), 0, Rec("WRLD", 0, kWorldId, Sub("EDID", Str("WorldModWorld"))))}));
            w.LoadOrder({"Other.esp", "CellMod.esp", "WorldMod.esp"});
            NopRun win(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","scope":"load-order"})");
            if (!win.r.ok) printf("  drop with winners for the parents: %s %s\n", win.r.code.c_str(), win.r.message.c_str());
            CHECK(win.r.ok);
            CHECK(BytesOf(win.Out(), 0x00000100, "EDID") == Str("CellModCell"));
            CHECK(BytesOf(win.Out(), kWorldId, "EDID") == Str("WorldModWorld"));
            w.LoadOrder({"Other.esp"});
        }
        NopRun badScope(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","scope":"galaxy"})");
        CHECK(!badScope.r.ok && badScope.r.code == "bad_op");
    }
    // Compiled Masters in load order, with masters of masters: Dropped = ModB (masters ModA), Override = ModC.
    {
        NopsWorld w(L"skqeedit_nops6");
        WriteSky(w);
        WriteOverride(w, L"ModA.esp", 0, {"Skyrim.esm"}, {{0x102, -1, 0, {}, {}, {}}});
        WriteOverride(w, L"ModB.esp", 0, {"Skyrim.esm", "ModA.esp"}, {{0x100, 0, 0, {{0x800, Flat(20)}}, {}, {}}});
        WriteOverride(w, L"ModC.esp", 0, {"Skyrim.esm", "Update.esm"}, {{0x100, 0, 0, {{0x800, Flat(40)}}, {}, {}}});
        WriteOverride(w, L"Update.esm", 1, {"Skyrim.esm"}, {{0x104, 0, -1, {}, {}, {}}});
        w.LoadOrder({"ModA.esp", "ModB.esp", "ModC.esp"});
        NopRun run(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","from":"ModB.esp"})");
        CHECK(run.r.ok);
        if (!run.r.ok) printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
        CHECK(run.Str("dropped_plugin") == "ModB.esp" && run.Str("override_plugin") == "ModC.esp");
        CHECK((run.List("compiled_masters") == std::vector<std::string>{"Skyrim.esm", "Update.esm", "ModA.esp", "ModB.esp", "ModC.esp"}));
        CHECK(run.Str("patch_name") == "ModB-ModC patch.esp");
        // The dropped navmesh is ModB's: flat at 20 -> all at -29999.
        PNav f = ReadNav(run.Out(), 0x800);
        CHECK(f.found && MinZ(f) == -29999.0f);
        // A plugin that is not in the load order is refused.
        NopRun nol(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","from":"Nope.esp"})");
        CHECK(!nol.r.ok && nol.r.code == "not_in_load_order");
        NopRun nrec(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","from":"ModA.esp"})");
        CHECK(!nrec.r.ok && nrec.r.code == "not_found");
    }
}

// Interior cells: the cell only, and the doors in it.
void TestNavOpsInterior() {
    NopsWorld w(L"skqeedit_nops7");
    // An interior cell 000300 with a navmesh 000810 and a door 000510 whose partner stands outside.
    Mesh m;
    m.world = 0;
    m.cell = 0x300;
    m.verts = {{0, 0, 5}, {1000, 0, 5}, {1000, 1000, 5}, {0, 1000, 5}};
    m.tris = {{{0, 1, 2}, {kNone, kNone, 1}, 0}, {{0, 2, 3}, {0, kNone, kNone}, 0}};
    Regrid(m);
    Bytes cell = Join({Sub("EDID", Str("Inside")), Sub("DATA", Bytes{1, 0})});
    Bytes temp = Join({Navm(0x810, m), DoorAt(0x510, 0x511, 3600, 1500, 0, 500, 500, 5), DoorAt(0x512, 0x511, 100, 100, 0, 9000, 9000, 0)});
    Bytes interior = Group(Label("CELL"), 0, Group(0, 2, Group(0, 3, Join({Rec("CELL", 0, 0x300, cell), Group(0x300, 6, Group(0x300, 9, temp))}))));
    Mesh c = MeshC();
    Bytes outside = DoorAt(0x511, 0x510, 500, 500, 5, 3600, 1500, 0);
    Bytes groups = Join({Group(Label("DOOR"), 0, Rec("DOOR", 0, 0x900, Sub("EDID", Str("D")))), Navi({Nvmi({0x800}, c), Nvmi({0x810}, m)}), Wrld({{0x100, 0, 0, {{0x800, c}}, outside, {}}}), interior});
    WriteStub(w.dir / L"Skyrim.esm", 1, {}, groups);
    w.LoadOrder({});
    NopRun run(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000810","patch":"yes"})");
    CHECK(run.r.ok);
    if (!run.r.ok) printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
    if (!run.r.ok) return;
    CHECK((run.List("relevant_cells") == std::vector<std::string>{"skyrim.esm:000300"}));
    const Value* nr = run.Get("necessary_records");
    std::vector<std::string> nav, doors, partners;
    if (nr) {
        for (const Value& x : nr->Find("navmeshes")->Items()) nav.push_back(x.AsString());
        for (const Value& x : nr->Find("load_doors")->Items()) doors.push_back(x.AsString());
        for (const Value& x : nr->Find("partner_doors")->Items()) partners.push_back(x.AsString());
    }
    CHECK(nav == std::vector<std::string>{"skyrim.esm:000810"});
    CHECK(Has(doors, "skyrim.esm:000510") && Has(doors, "skyrim.esm:000512"));  // both stand in the cell
    CHECK(Has(partners, "skyrim.esm:000511"));
    PNav f = ReadNav(run.Out(), 0x810);
    CHECK(f.found && MinZ(f) == -29999.0f && f.v[0][0] == 0.0f && f.v[1][0] == 1000.0f);
    // No other cell's navmesh is in the patch.
    CHECK(!HasRec(run.Out(), 0x800));
}

// The patch reads the doors by position wherever they are stored: a persistent reference under the world's persistent
// cell is found, one in the next cell over (a neighbour) too, and the partner and its cell come with them.
void TestNavOpsDoorsByPosition() {
    NopsWorld w(L"skqeedit_nops8");
    WriteSky(w);
    w.LoadOrder({});
    NopRun run(w, kDrop);
    CHECK(run.r.ok);
    if (!run.r.ok) return;
    const Value* nr = run.Get("necessary_records");
    std::vector<std::string> doors;
    if (nr)
        for (const Value& x : nr->Find("load_doors")->Items()) doors.push_back(x.AsString());
    CHECK(Has(doors, "skyrim.esm:000500"));   // persistent, stored under the persistent cell, standing in C
    CHECK(Has(doors, "skyrim.esm:000504"));   // temporary, in E
    CHECK(!Has(doors, "skyrim.esm:000502"));  // persistent, standing three cells away
    // Moved by a later plugin: the position of the winning copy counts. Update.esm moves 000502 into C.
    {
        NopsWorld w2(L"skqeedit_nops8b");
        WriteSky(w2);
        Bytes moved = Group(Label("CELL"), 0, Bytes{});
        // The override of the persistent door, still under the persistent cell, now at (3100, 1100).
        Bytes persist = DoorAt(0x502, 0x503, 100, 100, 0, 3100, 1100, 0, {}, 0x400);
        WriteStub(w2.dir / L"Update.esm", 1, {"Skyrim.esm"}, Wrld({}, persist));
        w2.LoadOrder({});
        NopRun r2(w2, kDrop);
        CHECK(r2.r.ok);
        std::vector<std::string> d2;
        if (const Value* n2 = r2.Get("necessary_records"))
            for (const Value& x : n2->Find("load_doors")->Items()) d2.push_back(x.AsString());
        CHECK(Has(d2, "skyrim.esm:000502") && Has(d2, "skyrim.esm:000500"));
        CHECK(r2.Str("override_plugin").empty());  // Update.esm does not override the navmesh
        CHECK(Has(r2.List("lo_winning_plugins"), "Update.esm"));
    }
}

// Fewer neighbours: a cell at the edge of the known world.
void TestNavOpsCells() {
    // Only C and E exist: one neighbour.
    {
        NopsWorld w(L"skqeedit_nops9");
        WriteSky(w);
        w.LoadOrder({});
        NopRun run(w, kDrop);
        CHECK(run.r.ok);
        CHECK((run.List("relevant_cells") == std::vector<std::string>{"skyrim.esm:000100", "skyrim.esm:000101"}));
    }
    // Two neighbours (E and N): the ones that exist, in the order east, west, north, south.
    {
        NopsWorld w(L"skqeedit_nops10");
        Mesh c = MeshC(), e = EMesh();
        Bytes groups = Join({Navi({Nvmi({0x800}, c), Nvmi({0x801}, e)}), Wrld({{0x100, 0, 0, {{0x800, c}}, {}, {}}, {0x101, 1, 0, {{0x801, e}}, {}, {}}, {0x103, 0, 1, {}, {}, {}}, {0x105, 5, 5, {}, {}, {}}})});
        WriteStub(w.dir / L"Skyrim.esm", 1, {}, groups);
        w.LoadOrder({});
        NopRun run(w, kDrop);
        CHECK(run.r.ok);
        CHECK((run.List("relevant_cells") == std::vector<std::string>{"skyrim.esm:000100", "skyrim.esm:000101", "skyrim.esm:000103"}));
    }
    // The cell of E itself: its neighbour is C only (and the diagonal ones do not count).
    {
        NopsWorld w(L"skqeedit_nops11");
        SkyOpts so;
        so.neighbours = true;
        WriteSky(w, so);
        w.LoadOrder({});
        NopRun run(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000801","patch":"yes"})");
        CHECK(run.r.ok);
        auto cells = run.List("relevant_cells");
        CHECK(cells.size() == 2 && cells[0] == "skyrim.esm:000101" && cells[1] == "skyrim.esm:000100");
    }
}

// --- undelete -------------------------------------------------------------------------------------------------------------------

Bytes DeletedNavm(uint32_t id) { return Rec("NAVM", 0x20, id, Bytes{}); }

void TestNavOpsUndelete() {
    NopsWorld w(L"skqeedit_nops12");
    WriteSky(w);
    // Update.esm deletes C's navmesh. (A deleted navmesh holds no data.)
    {
        Bytes cell = Join({Sub("EDID", Str("Cell")), Sub("DATA", Bytes{0, 0}), Sub("XCLC", navfin_tests::Xclc(0, 0))});
        Bytes c = Join({Rec("CELL", 0, 0x100, cell), Group(0x100, 6, Group(0x100, 9, DeletedNavm(0x800)))});
        Bytes pc = Rec("CELL", 0x400, 0x200, Join({Sub("EDID", Str("Persistent")), Sub("DATA", Bytes{0, 0}), Sub("XCLC", navfin_tests::Xclc(0, 0))}));
        Bytes world = Group(Label("WRLD"), 0, Join({Rec("WRLD", 0, kWorldId, Sub("EDID", Str("Tamriel"))), Group(kWorldId, 1, Join({pc, Group(0, 4, Group(0, 5, c))}))}));
        WriteStub(w.dir / L"Update.esm", 1, {"Skyrim.esm"}, world);
    }
    w.LoadOrder({});
    NopRun run(w, R"({"op":"undelete-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes"})");
    CHECK(run.r.ok);
    if (!run.r.ok) printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
    if (!run.r.ok) return;
    CHECK(run.Str("dropped_plugin") == "Update.esm" && run.Str("undeleted_from") == "Skyrim.esm");
    Bytes out = run.Out();
    PNav f = ReadNav(out, 0x800);
    CHECK(f.found && f.v.size() == 4 && f.t.size() == 2);
    if (f.found && f.v.size() == 4) {
        // Skyrim.esm's shape, dropped.
        CHECK(MinZ(f) == -29999.0f && f.v[3][2] == -29999.0f + 100.0f && f.v[1][0] == 4096.0f);
    }
    {
        std::string err;
        auto p = Plugin::FromMemory(out.data(), out.size(), "x.esp", g_catalog, &err);
        const Record* r = p ? p->Find(0x800) : nullptr;
        CHECK(r && (r->flags & 0x20) == 0);
    }
    // Not deleted: refused.
    NopRun nd(w, R"({"op":"undelete-navmesh","navmesh":"Skyrim.esm:000801","patch":"yes"})");
    CHECK(!nd.r.ok && nd.r.code == "not_deleted");
    // A drop of a deleted navmesh points at undelete.
    NopRun dd(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","from":"Update.esm"})");
    CHECK(!dd.r.ok && dd.r.code == "deleted_navmesh");
    // Patch no: the document is the plugin that deletes it.
    {
        Bytes upd;
        {
            std::ifstream in(w.dir / L"Update.esm", std::ios::binary);
            upd.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        NopRun no(w, R"({"op":"undelete-navmesh","navmesh":"Skyrim.esm:000800","patch":"no"})", upd, "Update.esm");
        CHECK(no.r.ok);
        if (!no.r.ok) printf("  %s: %s\n", no.r.code.c_str(), no.r.message.c_str());
        PNav g = ReadNav(no.Out(), 0x800, "Update.esm");
        CHECK(g.found && g.v.size() == 4 && MinZ(g) == -29999.0f);
        CHECK(no.Str("undeleted_from") == "Skyrim.esm");
    }
    // A navmesh that is new in the plugin that deletes it has nothing to be filled from.
    {
        NopsWorld w2(L"skqeedit_nops12b");
        WriteSky(w2);
        Bytes cell = Join({Sub("EDID", Str("Cell")), Sub("DATA", Bytes{0, 0}), Sub("XCLC", navfin_tests::Xclc(0, 0))});
        Bytes c = Join({Rec("CELL", 0, 0x100, cell), Group(0x100, 6, Group(0x100, 9, DeletedNavm(0x01000850)))});
        Bytes pc = Rec("CELL", 0x400, 0x200, Join({Sub("EDID", Str("Persistent")), Sub("DATA", Bytes{0, 0}), Sub("XCLC", navfin_tests::Xclc(0, 0))}));
        Bytes world = Group(Label("WRLD"), 0, Join({Rec("WRLD", 0, kWorldId, Sub("EDID", Str("Tamriel"))), Group(kWorldId, 1, Join({pc, Group(0, 4, Group(0, 5, c))}))}));
        WriteStub(w2.dir / L"Update.esm", 1, {"Skyrim.esm"}, world);
        w2.LoadOrder({});
        NopRun r2(w2, R"({"op":"undelete-navmesh","navmesh":"Update.esm:000850","patch":"yes"})");
        CHECK(!r2.r.ok && r2.r.code == "no_master_copy");
        CHECK(r2.r.message.find("delete-navmesh") != std::string::npos);
        CHECK(Same(r2.Out(), EmptyPatch()));
    }
}

// --- patch no -----------------------------------------------------------------------------------------------------------------

void TestNavOpsNoPatch() {
    NopsWorld w(L"skqeedit_nops13");
    SkyOpts so;
    so.replacement = true;
    WriteSky(w, so);
    // Update.esm holds an override of C's navmesh; the plugin is the document, read from the data folder.
    WriteOverride(w, L"Update.esm", 1, {"Skyrim.esm"}, {{0x100, 0, 0, {{0x800, Flat(7)}}, {}, {}}});
    w.LoadOrder({});
    Bytes upd;
    {
        std::ifstream in(w.dir / L"Update.esm", std::ios::binary);
        upd.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    NopRun no(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"no"})", upd, "Update.esm");
    CHECK(no.r.ok);
    if (!no.r.ok) printf("  %s: %s\n", no.r.code.c_str(), no.r.message.c_str());
    if (!no.r.ok) return;
    PNav f = ReadNav(no.Out(), 0x800, "Update.esm");
    CHECK(f.found && f.v.size() == 4 && MinZ(f) == -29999.0f);
    // Flat at 7 stays flat (shape kept).
    CHECK(f.v[0][2] == f.v[3][2]);
    // Finalize ran: the grid follows the new heights, and the navmesh info entry is in the plugin's NAVI.
    CHECK(f.bmin[2] == -29999.0f);
    CHECK(HasRec(no.Out(), 0x12FB4));
    CHECK(no.Get("finalize") != nullptr);
    // A plugin without the navmesh: refused.
    NopRun nf(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000801","patch":"no"})", upd, "Update.esm");
    CHECK(!nf.r.ok && nf.r.code == "not_found");
}

// --- delete -----------------------------------------------------------------------------------------------------------------------

// Mine.esp (master Skyrim.esm) makes a navmesh 01000800 in cell E (next to C), links C's navmesh override to it (a portal), names it in
// a door's XNDP and holds its entry and list entries in a NAVI.
struct MineSpec {
    bool nvpp = false;
};
Bytes MineBytes(const MineSpec& spec, Mesh* xOut = nullptr) {
    Mesh c = MeshC();
    c.tris[0].n[1] = 0;
    c.tris[0].word |= 2;
    c.links.push_back({0, 0x01000800, 0});
    // X: a quad in E, with the portal back.
    Mesh x = EMesh();
    x.tris[0].n[0] = 0;
    x.tris[0].word |= 1;
    x.links.push_back({0, 0x00000800, 0});
    if (xOut) *xOut = x;
    Bytes cellE = Join({Sub("EDID", Str("Cell")), Sub("DATA", Bytes{0, 0}), Sub("XCLC", navfin_tests::Xclc(1, 0))});
    Bytes cellC = Join({Sub("EDID", Str("Cell")), Sub("DATA", Bytes{0, 0}), Sub("XCLC", navfin_tests::Xclc(0, 0))});
    Bytes cc = Join({Rec("CELL", 0, 0x100, cellC), Group(0x100, 6, Group(0x100, 9, Navm(0x800, c)))});
    Bytes ce = Join({Rec("CELL", 0, 0x101, cellE), Group(0x101, 6, Group(0x101, 9, Navm(0x01000800, x)))});
    Bytes pc = Rec("CELL", 0x400, 0x200, Join({Sub("EDID", Str("Persistent")), Sub("DATA", Bytes{0, 0}), Sub("XCLC", navfin_tests::Xclc(0, 0))}));
    // The persistent door 000500 (an override) names X in its XNDP.
    Bytes door = DoorAt(0x500, 0x501, 100, 100, 0, 3400, 1500, 0, Xndp(0x01000800, 0), 0x400);
    pc = Join({pc, Group(0x200, 6, Group(0x200, 8, door))});
    Bytes world = Group(Label("WRLD"), 0, Join({Rec("WRLD", 0, kWorldId, Sub("EDID", Str("Tamriel"))), Group(kWorldId, 1, Join({pc, Group(0, 4, Group(0, 5, Join({cc, ce})))}))}));
    // The NAVI: C's entry lists X, X's entry lists C; a path list with a route through X when asked.
    Bytes ec = Nvmi({0x800, 0, {0x01000800}}, c);
    Bytes ex = Nvmi({0x01000800, 0, {0x800}}, x);
    Bytes body = Join({Sub("NVER", Bytes{12, 0, 0, 0}), Sub("NVMI", ec), Sub("NVMI", ex)});
    Bytes nvpp;
    if (spec.nvpp) {
        U32(&nvpp, 1);
        U32(&nvpp, 2), U32(&nvpp, 0x800), U32(&nvpp, 0x01000800);
        U32(&nvpp, 0);
    } else {
        nvpp = Bytes(8, 0);
    }
    body = Join({body, Sub("NVPP", nvpp)});
    Bytes navi = Group(Label("NAVI"), 0, Rec("NAVI", 0, 0x00012FB4, body));
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 0, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    return Join({Rec("TES4", 0, 0, tes4), navi, world});
}

uint32_t NextIdOf(const Bytes& file) {
    std::string err;
    auto p = Plugin::FromMemory(file.data(), file.size(), "Mine.esp", g_catalog, &err);
    return p ? p->info().nextObjectId : 0;
}

void TestNavOpsDelete() {
    NopsWorld w(L"skqeedit_nops14");
    SkyOpts so;
    so.replacement = true;
    WriteSky(w, so);
    // Ext.esp (masters Skyrim.esm and Mine.esp) holds what points at X from outside: a door whose XNDP names it, an override of C's navmesh
    // with an edge link to it, and a navmesh info entry that lists it. It is in the load order, so the op finds and lists each.
    {
        Mesh cl = MeshC();
        cl.tris[0].n[1] = 0;
        cl.tris[0].word |= 2;
        cl.links.push_back({0, 0x01000800, 0});
        Bytes door = DoorAt(0x02000500, 0, 0, 0, 0, 100, 100, 0, Xndp(0x01000800, 0), 0x400);
        Bytes groups = Join({Navi({Nvmi({0x800, 0, {0x01000800}}, cl)}, false), Wrld({{0x100, 0, 0, {{0x800, cl}}, {}, {}}}, door)});
        WriteStub(w.dir / L"Ext.esp", 0, {"Skyrim.esm", "Mine.esp"}, groups);
    }
    const Bytes mine = MineBytes({});
    {
        std::ofstream o(w.dir / L"Mine.esp", std::ios::binary);
        o.write(reinterpret_cast<const char*>(mine.data()), static_cast<std::streamsize>(mine.size()));
    }
    w.LoadOrder({"Mine.esp", "Ext.esp"});
    const std::string del = R"({"op":"delete-navmesh","navmesh":"Mine.esp:000800"})";
    NopRun run(w, del, mine, "Mine.esp");
    CHECK(run.r.ok);
    if (!run.r.ok) printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
    if (!run.r.ok) return;
    Bytes out = run.Out();
    // No record left, no deleted record, and the next object ID as it was.
    {
        std::string err;
        auto p = Plugin::FromMemory(out.data(), out.size(), "Mine.esp", g_catalog, &err);
        CHECK(p && p->Find(0x01000800) == nullptr);
        CHECK(NextIdOf(out) == NextIdOf(mine) && NextIdOf(out) == 0x801);
    }
    // Every reference in the plugin is gone: C's portal to it, the door's XNDP, its info entry and the list entry naming it.
    PNav c = ReadNav(out, 0x800, "Mine.esp");
    if (!c.found) puts(("DBG " + ResultJson(run.r)).c_str());
    // (the finalize of the cell makes the portal to E's own navmesh, 000801, that borders it)
    CHECK(c.found);
    for (const auto& l : c.links) CHECK(l.nav != "Mine.esp:000800");
    CHECK(c.found && c.links.size() == 1 && c.links[0].nav == "Skyrim.esm:000801");
    CHECK(HasRec(out, 0x500) && !XndpOf(out, 0x500).has);
    {
        std::vector<NviRead> navi = ReadNavi(out);
        CHECK(NaviOf(navi, 0x01000800) == nullptr);
        const NviRead* ic = NaviOf(navi, 0x800);
        CHECK(ic && std::find(ic->edge.begin(), ic->edge.end(), 0x01000800u) == ic->edge.end());
        CHECK(run.Get("links_removed") && run.Get("links_removed")->AsInt() == 1);
    }
    // What another plugin holds is listed, not edited: the door's XNDP, the edge link in C's navmesh, the info entry that lists it.
    {
        auto ext = run.List("external_references");
        bool door = false, link = false, info = false;
        for (const std::string& line : ext) {
            door = door || (line.find("ext.esp:000500") != std::string::npos && line.find("XNDP names it") != std::string::npos);
            link = link || (line.find("navmesh skyrim.esm:000800 in Ext.esp") != std::string::npos && line.find("1 edge link(s) to it") != std::string::npos);
            info = info || (line.find("Ext.esp") != std::string::npos && line.find("lists it") != std::string::npos);
        }
        CHECK(door && link && info);
        if (!(door && link && info)) {
            printf("  external_references (%zu):\n", ext.size());
            for (const std::string& line : ext) printf("    %s\n", line.c_str());
        }
        CHECK(ext.size() == 3);
    }
    // An override of a master's navmesh is not deleted: drop-navmesh is the way.
    NopRun ov(w, R"({"op":"delete-navmesh","navmesh":"Skyrim.esm:000800"})", mine, "Mine.esp");
    CHECK(!ov.r.ok && ov.r.code == "not_owned" && ov.r.message.find("drop-navmesh") != std::string::npos);
    NopRun nf(w, R"({"op":"delete-navmesh","navmesh":"Mine.esp:000999"})", mine, "Mine.esp");
    CHECK(!nf.r.ok && nf.r.code == "not_found");
    NopRun nn(w, R"({"op":"delete-navmesh"})", mine, "Mine.esp");
    CHECK(!nn.r.ok && nn.r.code == "bad_op");
    // A route through it in the path list: a question; confirmed, the routes are left.
    {
        const Bytes routed = MineBytes({true});
        NopRun q(w, del, routed, "Mine.esp");
        CHECK(!q.r.ok && q.r.code == "nvpp_route" && q.r.confirm == "nvpp_route");
        CHECK(Same(q.Out(), routed));
        NopRun yes(w, R"({"op":"delete-navmesh","navmesh":"Mine.esp:000800","confirm":["nvpp_route"]})", routed, "Mine.esp");
        CHECK(yes.r.ok);
        CHECK(yes.Get("nvpp_routes_left") && yes.Get("nvpp_routes_left")->AsBool());
    }
}

// --- the review's findings ----------------------------------------------------------------------------------------------------

float FloatAt(const Bytes& b, size_t at) {
    float f = 0;
    if (at + 4 <= b.size()) std::memcpy(&f, b.data() + at, 4);
    return f;
}

bool Warned(const OpResult& r, const char* a, const char* b = "") {
    for (const std::string& w : r.warnings)
        if (w.find(a) != std::string::npos && w.find(b) != std::string::npos) return true;
    return false;
}

// The door-marker procedure: the door's marker (3500, 1500) lay on the navmesh that is dropped; the live navmesh 000803 starts at x 3600.
// The partner door's XTEL moves to the first step on it (3400 + 8 x 25 = 3600), facing away from the door (east), the door links to 000803.
void TestNavOpsDoorMarkerFix() {
    NopsWorld w(L"skqeedit_nops15");
    SkyOpts so;
    so.markerFix = true;
    WriteSky(w, so);
    w.LoadOrder({});
    NopRun run(w, kDrop);
    CHECK(run.r.ok);
    if (!run.r.ok) printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
    if (!run.r.ok) return;
    const Value* need = run.Get("doors_needing_marker_fix");
    CHECK(need && need->Items().size() == 1);
    const Value* mv = run.Get("door_markers_moved");
    CHECK(mv && mv->Items().size() == 1);
    const Value* man = run.Get("doors_for_manual_handling");
    CHECK(man && man->Items().empty());
    if (mv && mv->Items().size() == 1) {
        const Value& m = mv->Items()[0];
        CHECK(m.Find("door")->AsString() == "Skyrim.esm:000500" && m.Find("partner")->AsString() == "Skyrim.esm:000501");
        const Value* b = m.Find("before");
        const Value* a = m.Find("after");
        CHECK(b && a && b->Find("pos")->Items()[0].AsFloat() == 3500.0 && b->Find("pos")->Items()[1].AsFloat() == 1500.0);
        CHECK(a && std::fabs(a->Find("pos")->Items()[0].AsFloat() - 3600.0) < 1e-3 && std::fabs(a->Find("pos")->Items()[1].AsFloat() - 1500.0) < 1e-3);
        CHECK(a && std::fabs(a->Find("heading")->AsFloat() - 1.5707963) < 1e-4);
        CHECK(std::fabs(m.Find("distance")->AsFloat() - 100.0) < 1e-2 && m.Find("steps")->AsInt() == 8);
    }
    const Bytes out = run.Out();
    // The partner door is in the patch with the new marker; the door links to the live navmesh.
    const Bytes xtel = BytesOf(out, 0x501, "XTEL");
    CHECK(xtel.size() >= 28 && std::fabs(FloatAt(xtel, 4) - 3600.0f) < 1e-3 && std::fabs(FloatAt(xtel, 8) - 1500.0f) < 1e-3);
    CHECK(xtel.size() >= 28 && std::fabs(FloatAt(xtel, 24) - 1.5707963f) < 1e-4);
    const XndpRead x = XndpOf(out, 0x500);
    CHECK(x.has && x.nav == 0x803);
    PNav g = ReadNav(out, 0x803);
    CHECK(g.found && g.doors.size() == 1);
    PNav f = ReadNav(out, 0x800);
    CHECK(f.found && MinZ(f) == -29999.0f);
    CHECK(Warned(run.r, "no longer lands") == false);
    CHECK(run.r.warnings.empty() || !Warned(run.r, "Place it by hand"));
    // report: the same world, nothing moved.
    NopRun rp(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","door-markers":"report"})");
    CHECK(rp.r.ok);
    CHECK(rp.Get("door_markers_moved") && rp.Get("door_markers_moved")->Items().empty());
    CHECK(rp.Get("doors_needing_marker_fix") && rp.Get("doors_needing_marker_fix")->Items().size() == 1);
    CHECK(!HasRec(rp.Out(), 0x501) || FloatAt(BytesOf(rp.Out(), 0x501, "XTEL"), 4) == 3500.0f);
    // A box over the limit is left out: a big box on the way blocks the first free step unless "door-marker-ignore-box-over" skips it.
    // (Nothing big stands in this world: the same answer with the limit off.)
    NopRun lim(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","door-marker-ignore-box-over":0})");
    CHECK(lim.r.ok && lim.Get("door_markers_moved") && lim.Get("door_markers_moved")->Items().size() == 1);
}

// A portal-type (walk-into) load door is never placed by the procedure: it is reported in doors_for_manual_handling with the reason portal_door (the user's rule for these is pending).
void TestNavOpsPortalDoor() {
    NopsWorld w(L"skqeedit_nops15p");
    SkyOpts so;
    so.markerFix = true;
    so.portalDoor = true;
    WriteSky(w, so);
    w.LoadOrder({});
    NopRun run(w, kDrop);
    CHECK(run.r.ok);
    if (!run.r.ok) {
        printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
        return;
    }
    CHECK(run.Get("doors_needing_marker_fix") && run.Get("doors_needing_marker_fix")->Items().size() == 1);
    CHECK(run.Get("door_markers_moved") && run.Get("door_markers_moved")->Items().empty());
    const Value* man = run.Get("doors_for_manual_handling");
    CHECK(man && man->Items().size() == 1);
    if (man && man->Items().size() == 1) {
        CHECK(man->Items()[0].Find("reason") && man->Items()[0].Find("reason")->AsString() == "portal_door");
        CHECK(man->Items()[0].Find("door") && man->Items()[0].Find("door")->AsString() == "Skyrim.esm:000500");
        CHECK(man->Items()[0].Find("detail") && man->Items()[0].Find("detail")->AsString().find("walk-into") != std::string::npos);
    }
    CHECK(Warned(run.r, "portal-type", "Place it by hand"));
    // The partner door's marker was not touched.
    CHECK(!HasRec(run.Out(), 0x501) || FloatAt(BytesOf(run.Out(), 0x501, "XTEL"), 4) == 3500.0f);
}

// A door with no ground in front of it: no step of the marker search (12 steps of 25 units, 300 units out from the door) has a floor, so no marker is placed and the
// door is refused with the range named, in doors_for_manual_handling with the reason no_floor_in_range. The op itself succeeds; the partner door is not touched.
void TestNavOpsNoFloorInRange() {
    NopsWorld w(L"skqeedit_nops15n");
    SkyOpts so;
    so.markerFix = true;
    so.noLand = true;
    WriteSky(w, so);
    w.LoadOrder({});
    NopRun run(w, kDrop);
    CHECK(run.r.ok);
    if (!run.r.ok) {
        printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
        return;
    }
    CHECK(run.Get("doors_needing_marker_fix") && run.Get("doors_needing_marker_fix")->Items().size() == 1);
    CHECK(run.Get("door_markers_moved") && run.Get("door_markers_moved")->Items().empty());
    const Value* man = run.Get("doors_for_manual_handling");
    CHECK(man && man->Items().size() == 1);
    if (man && man->Items().size() == 1) {
        const Value& m = man->Items()[0];
        CHECK(m.Find("reason") && m.Find("reason")->AsString() == "no_floor_in_range");
        CHECK(m.Find("door") && m.Find("door")->AsString() == "Skyrim.esm:000500");
        CHECK(m.Find("detail") && m.Find("detail")->AsString().find("no floor within 300 units in front of the door") != std::string::npos);
        CHECK(m.Find("range_units") && std::fabs(m.Find("range_units")->AsFloat() - 300.0) < 1e-3);
    }
    CHECK(Warned(run.r, "no floor within 300 units in front of the door", "Place it by hand"));
    CHECK(!HasRec(run.Out(), 0x501) || FloatAt(BytesOf(run.Out(), 0x501, "XTEL"), 4) == 3500.0f);
}

// Land in front of the door but no live navmesh anywhere in the search's range: not "no floor" (there is ground) but no_live_navmesh_in_range, the range named; refused for
// this door, listed in doors_for_manual_handling with range_units, the partner door untouched.
void TestNavOpsNoLiveNavmeshInRange() {
    NopsWorld w(L"skqeedit_nops15m");
    SkyOpts so;
    so.markerFix = true;
    so.noLiveNav = true;
    WriteSky(w, so);
    w.LoadOrder({});
    NopRun run(w, kDrop);
    CHECK(run.r.ok);
    if (!run.r.ok) {
        printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
        return;
    }
    CHECK(run.Get("door_markers_moved") && run.Get("door_markers_moved")->Items().empty());
    const Value* man = run.Get("doors_for_manual_handling");
    CHECK(man && man->Items().size() == 1);
    if (man && man->Items().size() == 1) {
        const Value& m = man->Items()[0];
        CHECK(m.Find("reason") && m.Find("reason")->AsString() == "no_live_navmesh_in_range");
        CHECK(m.Find("detail") && m.Find("detail")->AsString().find("no live navmesh within 300 units in front of the door: there is a floor") != std::string::npos);
        CHECK(m.Find("range_units") && std::fabs(m.Find("range_units")->AsFloat() - 300.0) < 1e-3);
    }
    CHECK(Warned(run.r, "no live navmesh within 300 units in front of the door", "Place it by hand"));
    CHECK(!HasRec(run.Out(), 0x501) || FloatAt(BytesOf(run.Out(), 0x501, "XTEL"), 4) == 3500.0f);
}

// island_data_box_only_for and the box-only warning name only the navmeshes whose island section finalize wrote as a box only: a drop in a cell where nothing
// overlaps (here the cell's only other navmesh is far away) says nothing of the kind.
void TestNavOpsBoxOnlyOnlyWhenTaken() {
    NopsWorld w(L"skqeedit_nops_l2");
    WriteSky(w);
    w.LoadOrder({});
    NopRun run(w, kDrop);
    CHECK(run.r.ok);
    if (!run.r.ok) {
        printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
        return;
    }
    CHECK(run.Get("island_data_box_only_for") == nullptr);
    bool boxWarned = false;
    for (const std::string& m : run.r.warnings) boxWarned = boxWarned || m.find("box only") != std::string::npos;
    CHECK(!boxWarned);
    // finalize's own report lists the navmeshes that took the path (none here).
    const Value* fin = run.Get("finalize");
    const Value* navi = fin ? fin->Find("navi") : nullptr;
    CHECK(navi && navi->Find("island_box_only") && navi->Find("island_box_only")->Items().empty());
}

// A cell holding a navmesh of two disconnected parts (every edge consistent, or with an inconsistent edge) that the finalize of the drop would write: multi-part navmeshes
// are ignored by the ops (user decision), so the drop succeeds with no refusal and no multi-part warning, the neighbour 000804 written as it is. skqeedit does not split.
void TestNavOpsIgnoresMultiPart() {
    for (int dirty = 0; dirty < 2; ++dirty) {
        const std::wstring tag = dirty ? L"d" : L"c";
        NopsWorld w((L"skqeedit_nops_cp" + tag).c_str());
        SkyOpts so;
        so.cleanParts = true;
        so.dirtyParts = dirty != 0;
        WriteSky(w, so);
        w.LoadOrder({});
        NopRun run(w, kDrop);
        CHECK(run.r.ok);
        if (!run.r.ok) {
            printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
            continue;
        }
        CHECK(!Warned(run.r, "disconnected part") && run.Get("dropped_navmesh_has_clean_disconnected_parts") == nullptr);
        // The changed neighbour is in the patch, both parts together, not split.
        PNav n4 = ReadNav(run.Out(), 0x804);
        CHECK(n4.found && n4.t.size() == 4);
        // Patch no (the plugin itself is the document, here Update.esm with an override of C's navmesh): the same.
        NopsWorld w2((L"skqeedit_nops_cp2" + tag).c_str());
        SkyOpts so2;
        so2.cleanParts = true;
        so2.dirtyParts = dirty != 0;
        WriteSky(w2, so2);
        WriteOverride(w2, L"Update.esm", 1, {"Skyrim.esm"}, {{0x100, 0, 0, {{0x800, Flat(7)}}, {}, {}}});
        w2.LoadOrder({});
        Bytes upd;
        {
            std::ifstream in(w2.dir / L"Update.esm", std::ios::binary);
            upd.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        NopRun no(w2, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"no"})", upd, "Update.esm");
        CHECK(no.r.ok && !Warned(no.r, "disconnected part"));
        if (!no.r.ok) printf("  %s: %s\n", no.r.code.c_str(), no.r.message.c_str());
        // undelete-navmesh goes through the same finalize: Update.esm deletes C's navmesh, the undelete (a drop of it) writes 000804 (its stale portal).
        NopsWorld w3((L"skqeedit_nops_cp3" + tag).c_str());
        SkyOpts so3;
        so3.cleanParts = true;
        so3.dirtyParts = dirty != 0;
        WriteSky(w3, so3);
        {
            Bytes cell = Join({Sub("EDID", Str("Cell")), Sub("DATA", Bytes{0, 0}), Sub("XCLC", navfin_tests::Xclc(0, 0))});
            Bytes c = Join({Rec("CELL", 0, 0x100, cell), Group(0x100, 6, Group(0x100, 9, DeletedNavm(0x800)))});
            Bytes pc = Rec("CELL", 0x400, 0x200, Join({Sub("EDID", Str("Persistent")), Sub("DATA", Bytes{0, 0}), Sub("XCLC", navfin_tests::Xclc(0, 0))}));
            Bytes world = Group(Label("WRLD"), 0, Join({Rec("WRLD", 0, kWorldId, Sub("EDID", Str("Tamriel"))), Group(kWorldId, 1, Join({pc, Group(0, 4, Group(0, 5, c))}))}));
            WriteStub(w3.dir / L"Update.esm", 1, {"Skyrim.esm"}, world);
        }
        w3.LoadOrder({});
        NopRun un(w3, R"({"op":"undelete-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes"})");
        CHECK(un.r.ok && !Warned(un.r, "disconnected part"));
        if (!un.r.ok) printf("  %s: %s\n", un.r.code.c_str(), un.r.message.c_str());
        // The dropped navmesh itself, multi-part: ignored the same way (it goes to the bottom of the world with all its parts).
        NopsWorld w4((L"skqeedit_nops_cp4" + tag).c_str());
        SkyOpts so4;
        so4.cleanParts = true;
        so4.dirtyParts = dirty != 0;
        WriteSky(w4, so4);
        w4.LoadOrder({});
        NopRun dr(w4, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000804","patch":"yes","door-markers":"report"})");
        CHECK(dr.r.ok);
        if (!dr.r.ok) {
            printf("  %s: %s\n", dr.r.code.c_str(), dr.r.message.c_str());
            continue;
        }
        CHECK(!Warned(dr.r, "disconnected part") && dr.Get("dropped_navmesh_has_clean_disconnected_parts") == nullptr);
        PNav f = ReadNav(dr.Out(), 0x804);
        CHECK(f.found && MinZ(f) <= -29000.0f);
        // The same drop with patch no (Update.esm holds an override of the navmesh and is the document).
        WriteOverride(w4, L"Update.esm", 1, {"Skyrim.esm"}, {{0x100, 0, 0, {{0x804, PartsMesh(dirty != 0)}}, {}, {}}});
        Bytes upd4;
        {
            std::ifstream in(w4.dir / L"Update.esm", std::ios::binary);
            upd4.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        NopRun no4(w4, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000804","patch":"no","door-markers":"report"})", upd4, "Update.esm");
        CHECK(no4.r.ok && !Warned(no4.r, "disconnected part"));
        if (!no4.r.ok) printf("  %s: %s\n", no4.r.code.c_str(), no4.r.message.c_str());
    }
}

// A door whose XNDP names the dropped navmesh keeps no pointer at it: the original navmesh has no door link for it, the Override
// Plugin's winning copy of the door does name it, and the patch takes the winner.
void TestNavOpsStaleXndp() {
    NopsWorld w(L"skqeedit_nops16");
    SkyOpts so;
    so.noDoorLink = true;
    WriteSky(w, so);
    Mesh c2 = Flat(50, 5);
    c2.doors.push_back({1, 3834344435u, 0x500}), c2.tris[1].word |= 0x400;
    // Update.esm: its navmesh holds the door link, and its copy of the door names triangle 0 of it.
    {
        Bytes persist = DoorAt(0x500, 0x501, 100, 100, 0, 3400, 1500, 0, Xndp(0x800, 0), 0x400);
        WriteStub(w.dir / L"Update.esm", 1, {"Skyrim.esm"}, Wrld({{0x100, 0, 0, {{0x800, c2}}, {}, {}}}, persist));
    }
    w.LoadOrder({});
    NopRun run(w, kDrop);
    CHECK(run.r.ok);
    if (!run.r.ok) printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
    if (!run.r.ok) return;
    CHECK(Has(run.List("doors_naming_dropped_navmesh"), "skyrim.esm:000500"));
    const Bytes out = run.Out();
    CHECK(HasRec(out, 0x500) && !XndpOf(out, 0x500).has);
    CHECK(Has(run.List("doors_xndp_cleared"), "Skyrim.esm:000500"));
    // No door in the patch names the dropped navmesh.
    {
        std::string err;
        auto p = Plugin::FromMemory(out.data(), out.size(), "Out.esp", g_catalog, &err);
        bool names = false;
        if (p)
            for (const Record& r : p->records()) {
                if (r.type != "REFR") continue;
                for (const auto& sub : SubsOf(out, r.formId))
                    if (sub.first == "XNDP" && sub.second.size() >= 4 && (sub.second[0] | sub.second[1] << 8) == 0x800) names = true;
            }
        CHECK(p && !names);
    }
    CHECK(!Has(MastersOfBytes(out), "Update.esm"));  // a base master: its order is forced, rule 2 keeps it for nothing
}

// The winner of a Relevant CELL is an LO Winning Plugin: it is asked about, and a pair patch says its cells are older.
void TestNavOpsCellWinners() {
    NopsWorld w(L"skqeedit_nops17");
    SkyOpts so;
    so.neighbours = true;
    WriteSky(w, so);
    WriteOverride(w, L"Cellr.esp", 0, {"Skyrim.esm"}, {{0x100, 0, 0, {}, {}, {}}});
    w.LoadOrder({"Cellr.esp"});
    NopRun ask(w, kDrop);
    CHECK(!ask.r.ok && ask.r.code == "patch_scope" && ask.r.message.find("Cellr.esp") != std::string::npos);
    NopRun pair(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","scope":"pair"})");
    CHECK(pair.r.ok && Has(pair.List("lo_winning_plugins"), "Cellr.esp"));
    bool older = false;
    for (const std::string& l : pair.List("cells_older_than_load_order")) older = older || (l.find("Skyrim.esm:000100") != std::string::npos && l.find("Cellr.esp") != std::string::npos);
    CHECK(older && Warned(pair.r, "older than the load order"));
    NopRun lo(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","scope":"load-order"})");
    CHECK(lo.r.ok && Has(lo.List("scoped_plugins"), "Cellr.esp") && lo.List("cells_older_than_load_order").empty());
}

// The door-marker check judges against the copy the game uses (the winner), not the Dropped NAVM Plugin's.
void TestNavOpsWinningCopy() {
    NopsWorld w(L"skqeedit_nops18");
    SkyOpts so;
    so.originalAway = true;
    WriteSky(w, so);
    WriteOverride(w, L"Update.esm", 1, {"Skyrim.esm"}, {{0x100, 0, 0, {{0x800, MeshC()}}, {}, {}}});
    w.LoadOrder({});
    NopRun run(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","door-markers":"report"})");
    CHECK(run.r.ok);
    if (!run.r.ok) printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
    const Value* d = run.Get("doors_needing_marker_fix");
    CHECK(d && d->Items().size() == 1);
}

// A record the patch holds that is the very copy its masters give it goes, even when that copy is not the defining master's.
void TestNavOpsIdentical() {
    NopsWorld w(L"skqeedit_nops19");
    WriteSky(w);
    // Update.esm moves door 000504's marker: the winning copy differs from Skyrim.esm's, so it is no ITM of its master.
    WriteOverride(w, L"Update.esm", 1, {"Skyrim.esm"}, {{0x101, 1, 0, {}, DoorAt(0x504, 0x505, 5300, 1500, 0, 4500, 1500, 0), {}}});
    w.LoadOrder({});
    NopRun run(w, kDrop);
    CHECK(run.r.ok);
    if (!run.r.ok) printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
    if (!run.r.ok) return;
    const Value* nr = run.Get("necessary_records");
    bool copied = false;
    if (nr)
        for (const Value& x : nr->Find("load_doors")->Items()) copied = copied || x.AsString() == "skyrim.esm:000504";
    CHECK(copied);
    CHECK(!HasRec(run.Out(), 0x504));
    CHECK(Has(run.List("identical_removed"), "REFR skyrim.esm:000504"));
}

// A localized source followed by a plain one in the same op: the plain one's text is copied as it is (the text rules of the first source
// must not carry over).
Bytes StringsTable(uint32_t id, const std::string& text) {
    Bytes b;
    U32(&b, 1);
    U32(&b, static_cast<uint32_t>(text.size() + 1));
    U32(&b, id);
    U32(&b, 0);
    b.insert(b.end(), text.begin(), text.end());
    b.push_back(0);
    return b;
}

Bytes InteriorCellWith(uint32_t id, const Bytes& full) {
    Bytes cell = Join({Sub("EDID", Str("Inside")), Sub("FULL", full), Sub("DATA", Bytes{1, 0})});
    return Group(Label("CELL"), 0, Group(0, 2, Group(0, 3, Rec("CELL", 0, id, cell))));
}

void TestNavOpsLocalizedSources() {
    NopsWorld w(L"skqeedit_nops20");
    fs::create_directories(w.dir / L"Strings");
    {
        Bytes t = StringsTable(1, "Lunar Hall");
        std::ofstream o(w.dir / L"Strings" / L"Loc_english.STRINGS", std::ios::binary);
        o.write(reinterpret_cast<const char*>(t.data()), static_cast<std::streamsize>(t.size()));
    }
    WriteStub(w.dir / L"Loc.esm", 0x81, {}, InteriorCellWith(0x800, Bytes{1, 0, 0, 0}));
    WriteStub(w.dir / L"Plain.esp", 0, {}, InteriorCellWith(0x800, Str("Plain Hall")));
    Fixture f(EmptyPatch(), "P.esp");
    f.ed->SetDataFolder(w.dir.wstring());
    const std::string a = R"({"op":"copy-as-override","from":")" + JsonPath(w.dir / L"Loc.esm") + R"(","form":"Loc.esm:000800"})";
    const std::string b = R"({"op":"copy-as-override","from":")" + JsonPath(w.dir / L"Plain.esp") + R"(","form":"Plain.esp:000800"})";
    OpResult r1 = f.ed->Apply(Op(a.c_str()));
    CHECK(r1.ok);
    if (!r1.ok) printf("  %s: %s\n", r1.code.c_str(), r1.message.c_str());
    OpResult r2 = f.ed->Apply(Op(b.c_str()));
    CHECK(r2.ok);
    if (!r2.ok) printf("  %s: %s\n", r2.code.c_str(), r2.message.c_str());
    const Bytes out = f.Out();
    std::string err;
    auto p = Plugin::FromMemory(out.data(), out.size(), "P.esp", g_catalog, &err);
    CHECK(p != nullptr);
    if (!p) return;
    auto fullOf = [&](uint32_t id) {
        const Record* r = p->Find(id);
        if (!r) return std::string("(no record)");
        for (const Field& fl : p->Fields(*r))
            if (fl.sig == "FULL" && fl.value.IsString()) return fl.value.AsString();
        return std::string("(no FULL)");
    };
    CHECK(fullOf(0x00000800) == "Lunar Hall");
    CHECK(fullOf(0x01000800) == "Plain Hall");
}

// A failed copy names the plugin and the form.
void TestNavOpsCopyRefusalNamesSource() {
    NopsWorld w(L"skqeedit_nops21");
    WriteSky(w);
    // A localized plugin whose cell text is inline (damage): the op's refusal says which plugin and form.
    // A localized, string-less source cannot give its text: strings_missing, naming the source.
    NopsWorld w2(L"skqeedit_nops21b");
    WriteSky(w2);
    {
        // Update.esm flagged localized, with a cell that has a 4-byte text: no strings table beside it.
        Bytes cell = Join({Sub("EDID", Str("C")), Sub("FULL", Bytes{7, 0, 0, 0}), Sub("DATA", Bytes{0, 0}), Sub("XCLC", navfin_tests::Xclc(0, 0))});
        Bytes c = Join({Rec("CELL", 0, 0x100, cell), Group(0x100, 6, Group(0x100, 9, Navm(0x800, Flat(30))))});
        Bytes pc = Rec("CELL", 0x400, 0x200, Join({Sub("EDID", Str("Persistent")), Sub("DATA", Bytes{0, 0}), Sub("XCLC", navfin_tests::Xclc(0, 0))}));
        Bytes world = Group(Label("WRLD"), 0, Join({Rec("WRLD", 0, kWorldId, Sub("EDID", Str("Tamriel"))), Group(kWorldId, 1, Join({pc, Group(0, 4, Group(0, 5, c))}))}));
        WriteStub(w2.dir / L"Update.esm", 0x81, {"Skyrim.esm"}, world);
    }
    w2.LoadOrder({});
    NopRun bad(w2, kDrop);
    CHECK(!bad.r.ok);
    CHECK(bad.r.message.find("Update.esm") != std::string::npos && bad.r.message.find("copying") != std::string::npos);
}

// undelete: the plugin's list of deleted navmeshes (NVSI) loses the entry; the record comes back as the master has it.
void TestNavOpsUndeleteNvsi() {
    NopsWorld w(L"skqeedit_nops22");
    WriteSky(w);
    {
        Bytes cell = Join({Sub("EDID", Str("Cell")), Sub("DATA", Bytes{0, 0}), Sub("XCLC", navfin_tests::Xclc(0, 0))});
        Bytes c = Join({Rec("CELL", 0, 0x100, cell), Group(0x100, 6, Group(0x100, 9, DeletedNavm(0x800)))});
        Bytes pc = Rec("CELL", 0x400, 0x200, Join({Sub("EDID", Str("Persistent")), Sub("DATA", Bytes{0, 0}), Sub("XCLC", navfin_tests::Xclc(0, 0))}));
        Bytes world = Group(Label("WRLD"), 0, Join({Rec("WRLD", 0, kWorldId, Sub("EDID", Str("Tamriel"))), Group(kWorldId, 1, Join({pc, Group(0, 4, Group(0, 5, c))}))}));
        Bytes body = Join({Sub("NVER", Bytes{12, 0, 0, 0}), Sub("NVPP", Bytes(8, 0)), Sub("NVSI", Bytes{0x00, 0x08, 0x00, 0x00, 0x77, 0x07, 0x00, 0x00})});
        Bytes navi = Group(Label("NAVI"), 0, Rec("NAVI", 0, 0x00012FB4, body));
        WriteStub(w.dir / L"Update.esm", 1, {"Skyrim.esm"}, Join({navi, world}));
    }
    w.LoadOrder({});
    Bytes upd;
    {
        std::ifstream in(w.dir / L"Update.esm", std::ios::binary);
        upd.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    CHECK(BytesOf(upd, 0x12FB4, "NVSI").size() == 8);
    NopRun no(w, R"({"op":"undelete-navmesh","navmesh":"Skyrim.esm:000800","patch":"no"})", upd, "Update.esm");
    CHECK(no.r.ok);
    if (!no.r.ok) printf("  %s: %s\n", no.r.code.c_str(), no.r.message.c_str());
    if (!no.r.ok) return;
    const Bytes nvsi = BytesOf(no.Out(), 0x12FB4, "NVSI");
    // 0x800 (this navmesh) is off the list; the other entry stays.
    CHECK(nvsi.size() == 4 && nvsi[0] == 0x77 && nvsi[1] == 0x07);
    std::string err;
    Bytes o2 = no.Out();
    auto p = Plugin::FromMemory(o2.data(), o2.size(), "Update.esm", g_catalog, &err);
    const Record* r = p ? p->Find(0x800) : nullptr;
    CHECK(r && (r->flags & 0x20) == 0);
}

// undelete, patch no: the plugin's own door names the navmesh in its XNDP, but the master copy the navmesh is filled from has no door
// link for it (the door is the plugin's). After the drop and the finalize no door of the plugin names the dropped navmesh.
void TestNavOpsUndeleteOwnDoorXndp() {
    NopsWorld w(L"skqeedit_nops31");
    SkyOpts so;
    so.noDoorLink = true;
    WriteSky(w, so);
    {
        Bytes cell = Join({Sub("EDID", Str("Cell")), Sub("DATA", Bytes{0, 0}), Sub("XCLC", navfin_tests::Xclc(0, 0))});
        Bytes c = Join({Rec("CELL", 0, 0x100, cell), Group(0x100, 6, Group(0x100, 9, DeletedNavm(0x800)))});
        Bytes pc = Rec("CELL", 0x400, 0x200, Join({Sub("EDID", Str("Persistent")), Sub("DATA", Bytes{0, 0}), Sub("XCLC", navfin_tests::Xclc(0, 0))}));
        pc = Join({pc, Group(0x200, 6, Group(0x200, 8, DoorAt(0x500, 0x501, 100, 100, 0, 3400, 1500, 0, Xndp(0x800, 1), 0x400)))});
        Bytes world = Group(Label("WRLD"), 0, Join({Rec("WRLD", 0, kWorldId, Sub("EDID", Str("Tamriel"))), Group(kWorldId, 1, Join({pc, Group(0, 4, Group(0, 5, c))}))}));
        WriteStub(w.dir / L"Update.esm", 1, {"Skyrim.esm"}, world);
    }
    w.LoadOrder({});
    Bytes upd;
    {
        std::ifstream in(w.dir / L"Update.esm", std::ios::binary);
        upd.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    CHECK(XndpOf(upd, 0x500).has);
    NopRun no(w, R"({"op":"undelete-navmesh","navmesh":"Skyrim.esm:000800","patch":"no","door-markers":"report"})", upd, "Update.esm");
    CHECK(no.r.ok);
    if (!no.r.ok) printf("  %s: %s\n", no.r.code.c_str(), no.r.message.c_str());
    if (!no.r.ok) return;
    const Bytes out = no.Out();
    PNav g = ReadNav(out, 0x800, "Update.esm");
    CHECK(g.found && MinZ(g) == -29999.0f && g.doors.empty());
    CHECK(HasRec(out, 0x500) && !XndpOf(out, 0x500).has);
    CHECK(Has(no.List("doors_xndp_cleared"), "Skyrim.esm:000500"));
    // A plain drop (patch no) of a navmesh that is not deleted does the same.
    {
        NopsWorld w2(L"skqeedit_nops31b");
        WriteSky(w2, so);
        Bytes persist = DoorAt(0x500, 0x501, 100, 100, 0, 3400, 1500, 0, Xndp(0x800, 1), 0x400);
        WriteStub(w2.dir / L"Update.esm", 1, {"Skyrim.esm"}, Wrld({{0x100, 0, 0, {{0x800, MeshC()}}, {}, {}}}, persist));
        w2.LoadOrder({});
        Bytes upd2;
        {
            std::ifstream in(w2.dir / L"Update.esm", std::ios::binary);
            upd2.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        NopRun d(w2, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"no","door-markers":"report"})", upd2, "Update.esm");
        CHECK(d.r.ok);
        if (d.r.ok) {
            CHECK(!XndpOf(d.Out(), 0x500).has);
            CHECK(Has(d.List("doors_xndp_cleared"), "Skyrim.esm:000500"));
        }
    }
}

// patch no changes the copy of the plugin it is run on: when a later plugin's copy wins, the result says so.
void TestNavOpsNoPatchNotWinner() {
    NopsWorld w(L"skqeedit_nops23");
    WriteSky(w);
    WriteOverride(w, L"Update.esm", 1, {"Skyrim.esm"}, {{0x100, 0, 0, {{0x800, Flat(7)}}, {}, {}}});
    w.LoadOrder({});
    Bytes sky;
    {
        std::ifstream in(w.dir / L"Skyrim.esm", std::ios::binary);
        sky.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    NopRun no(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"no"})", sky, "Skyrim.esm");
    CHECK(no.r.ok);
    CHECK(Warned(no.r, "Update.esm's copy", "changes nothing in the game"));
}


// --- after the black-box comparison with the Creation Kit -------------------------------------------------------------------

// The island section of one navmesh's info entry: whether it has one, the box (min xyz, max xyz) and the triangle and vertex counts.
struct IslandRead {
    bool found = false, has = false;
    float box[6] = {0, 0, 0, 0, 0, 0};
    uint32_t tris = 0, verts = 0;
};

IslandRead IslandOf(const Bytes& file, uint32_t nav) {
    IslandRead r;
    auto u32 = [](const Bytes& b, size_t p) { return static_cast<uint32_t>(b[p] | b[p + 1] << 8 | b[p + 2] << 16 | static_cast<uint32_t>(b[p + 3]) << 24); };
    for (const auto& sub : SubsOf(file, 0x00012FB4)) {
        if (sub.first != "NVMI") continue;
        const Bytes& b = sub.second;
        if (u32(b, 0) != nav) continue;
        r.found = true;
        size_t p = 24;
        p += 4 + 4 * u32(b, p);
        p += 4 + 4 * u32(b, p);
        p += 4 + 8 * u32(b, p);
        r.has = b[p] != 0;
        if (r.has) {
            ++p;
            for (int k = 0; k < 6; ++k) {
                const uint32_t u = u32(b, p + 4 * static_cast<size_t>(k));
                std::memcpy(&r.box[k], &u, 4);
            }
            p += 24;
            r.tris = u32(b, p);
            r.verts = u32(b, p + 4 + 6 * r.tris);
        }
    }
    return r;
}

// The path list of the info map (pure): how many paths name a navmesh.
void TestNavOpsIslandPure() {
    // The path list of the info map: how many paths name a navmesh, and as how many road markers.
    Bytes p;
    U32(&p, 2);
    U32(&p, 3), U32(&p, 0x801), U32(&p, 0x802), U32(&p, 0x801);
    U32(&p, 1), U32(&p, 0x803);
    U32(&p, 1);
    U32(&p, 0x801), U32(&p, 0);
    const navops::NvppUse u1 = navops::NvppPathsNaming(p.data(), p.size(), 0x801), u3 = navops::NvppPathsNaming(p.data(), p.size(), 0x803), u9 = navops::NvppPathsNaming(p.data(), p.size(), 0x809);
    CHECK(u1.paths == 1 && u1.roadMarkers == 1);
    CHECK(u3.paths == 1 && u3.roadMarkers == 0);
    CHECK(u9.paths == 0 && u9.roadMarkers == 0);
}

// The drop makes the island data of the dropped navmesh stale (it says where the navmesh was): finalize computes it again from the navmesh at the
// bottom of the world. The cell here has two navmeshes that overlap, so the island section is a real one.
void TestNavOpsIslandAfterDrop() {
    NopsWorld w(L"skqeedit_nops_b3a");
    SkyOpts so;
    so.replacement = true;  // a second navmesh 000802 in the same cell, over the first
    so.markerFix = true;    // and a third, 000803, over the second: the two still overlap when the first is gone, so the island sections are real ones
    WriteSky(w, so);
    w.LoadOrder({});
    NopRun run(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","door-markers":"report"})");
    CHECK(run.r.ok);
    if (!run.r.ok) printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
    if (!run.r.ok) return;
    const IslandRead d = IslandOf(run.Out(), 0x800);
    CHECK(d.found && d.has);
    if (d.found && d.has) {
        CHECK(d.box[2] == -29999.0f && d.box[5] == -29899.0f);  // the navmesh's own box at the new height (its vertex 3 is 100 above the rest)
        CHECK(d.box[0] == 3000.0f && d.box[3] == 4096.0f);
        CHECK(d.tris == 0 && d.verts == 0);  // the box only: the outline is not reproduced
    }
    CHECK(Has(run.List("island_data_box_only_for"), "Skyrim.esm:000800"));
    {
        const Value* fin = run.Get("finalize");
        const Value* nv = fin ? fin->Find("navi") : nullptr;
        CHECK(nv && nv->Find("island_box_only") && nv->Find("island_box_only")->Items().size() == 1 && nv->Find("island_box_only")->Items()[0].AsString() == "Skyrim.esm:000800");
    }
    bool boxWarned = false;
    for (const std::string& m : run.r.warnings) boxWarned = boxWarned || m.find("box only") != std::string::npos;
    CHECK(boxWarned);
    // The other navmesh of the cell kept what it had (nothing).
    const IslandRead o = IslandOf(run.Out(), 0x802);
    CHECK(!o.has);
}

// A link from one navmesh of an interior cell to another navmesh that has no link back is a one-way leftover; finalize removes it whatever its
// type (removed by the Creation Kit's finalize in the interior case and the planted-portal runs that were observed). One the other navmesh answers stays.
void TestNavOpsOneWayLedge() {
    auto build = [&](bool back, const wchar_t* dir) {
        Sky sky(dir);
        Mesh a, b;
        for (Mesh* m : {&a, &b}) {
            m->world = 0;
            m->cell = 0x300;
            m->verts = {{0, 0, 5}, {1000, 0, 5}, {1000, 1000, 5}, {0, 1000, 5}};
            m->tris = {{{0, 1, 2}, {kNone, kNone, 1}, 0}, {{0, 2, 3}, {0, kNone, kNone}, 0}};
            Regrid(*m);
        }
        for (auto& v : b.verts) v[0] += 2000;
        a.tris[0].n[0] = 0, a.tris[0].word |= 1;
        a.links.push_back({1, 0x811, 0});
        if (back) b.tris[0].n[0] = 0, b.tris[0].word |= 1, b.links.push_back({2, 0x810, 0});
        sky.Master({{0x100, 0, 0, {}, {}, {}}}, {}, IntCell(0x300, {{0x810, a}, {0x811, b}}, {}), {}, true);
        Run run(sky, R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000300"})");
        CHECK(run.r.ok);
        if (!run.r.ok) printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
        const PNav out = run.r.ok ? ReadNav(run.Out(), 0x810) : PNav();
        return std::make_pair(run.r.ok ? ResultJson(run.r) : std::string(), out);
    };
    {
        auto [json, nav] = build(false, L"skqeedit_nops_b3b");
        CHECK(json.find("one_way_links_cleaned\":[{") != std::string::npos);
        CHECK(nav.found && nav.links.empty());
        CHECK(nav.found && nav.t.size() == 2 && nav.t[0].n[0] == 0xFFFF && (nav.t[0].flags & 1) == 0);
    }
    {
        auto [json, nav] = build(true, L"skqeedit_nops_b3c");
        CHECK(json.find("one_way_links_cleaned\":[]") != std::string::npos);
        CHECK(!nav.found || nav.links.size() == 1);  // unchanged: the navmesh is not even written
    }
}

// Masters: a plugin that only holds a copy of the world, the navmesh info map or a cell is not kept; the one that holds a navmesh the patch
// copied is, and the result says it is kept for that (masters_kept_for_overrides).
void TestNavOpsMastersKept() {
    NopsWorld w(L"skqeedit_nops_b3d");
    WriteSky(w);
    // Base.esp holds the world and cell C (no navmesh); Over.esp, which has it as a master, overrides the navmesh and wins the cell.
    WriteOverride(w, L"Base.esp", 0, {"Skyrim.esm"}, {{0x100, 0, 0, {}, {}, {}}});
    WriteOverride(w, L"Over.esp", 0, {"Skyrim.esm", "Base.esp"}, {{0x100, 0, 0, {{0x800, Flat(50, 5)}}, {}, {}}});
    // CellOnly.esp wins the cell but holds no navmesh the patch changes: a context cell keeps no master (that would only sort the patch later).
    WriteOverride(w, L"CellOnly.esp", 0, {"Skyrim.esm"}, {{0x100, 0, 0, {}, {}, {}}});
    w.LoadOrder({"Base.esp", "Over.esp", "CellOnly.esp"});
    NopRun run(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","scope":"load-order"})");
    CHECK(run.r.ok);
    if (!run.r.ok) printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
    if (!run.r.ok) return;
    const std::vector<std::string> masters = MastersOfBytes(run.Out());
    CHECK(Has(masters, "Skyrim.esm") && Has(masters, "Over.esp"));
    CHECK(!Has(masters, "Base.esp") && !Has(masters, "CellOnly.esp"));
    CHECK(Has(run.List("masters_removed"), "Base.esp"));
    // Over.esp stays only because the patch patches for it: nothing in the patch points at it.
    CHECK(Has(run.List("masters_kept_for_overrides"), "Over.esp") && !Has(run.List("masters_kept_for_overrides"), "Skyrim.esm"));
    // The report says which rule kept it: the patch's navmesh overrides one whose winning copy before it is Over.esp's (rule 2).
    {
        bool rule2 = false;
        if (const Value* kept = run.Get("masters_kept"))
            for (const Value& k : kept->Items())
                if (k.Find("master") && k.Find("master")->AsString() == "Over.esp") rule2 = k.Find("rule")->AsInt() == 2 && !k.Find("example")->AsString().empty();
        CHECK(rule2);
    }
    // A plain clean-masters on the patch keeps it too: it cannot break the patch.
    {
        Fixture f(run.Out(), "skqeedit-patch.esp");
        f.ed->SetDataFolder(w.dir.wstring());
        f.ed->SetLoadOrderPath((w.dir / L"plugins.txt").wstring());
        OpResult r = f.ed->Apply(Op(R"({"op":"clean-masters"})"));
        CHECK(r.ok && MastersOfBytes(f.Out()) == masters);
    }
}

// --- clean-masters: the masters a plugin needs without a FormID pointing at them ------------------------------------------------
// Skyrim.esm has the world above; A.esp overrides C's navmesh 000800 (flat at 50) and is loaded after it. A patch with masters
// Skyrim.esm and A.esp holds the records given. Rule 1: a FormID of the master; 2: an override whose winning copy before the patch is the
// master's; 3: edge links or path steps into a navmesh whose winner is the master's.
struct McResult {
    OpResult r;
    std::vector<std::string> masters;
};

McResult McClean(NopsWorld& w, const Bytes& patch, bool data, bool lo, const char* opJson = R"({"op":"clean-masters"})") {
    Fixture f(patch, "skqeedit-patch.esp");
    if (data) f.ed->SetDataFolder(w.dir.wstring());
    if (data && lo) f.ed->SetLoadOrderPath((w.dir / L"plugins.txt").wstring());
    McResult m;
    m.r = f.ed->Apply(Op(opJson));
    m.masters = MastersOfBytes(f.Out());
    return m;
}

bool McNote(const OpResult& r, const char* a, const char* b) {
    for (const std::string& n : r.notes)
        if (n.find(a) != std::string::npos && n.find(b) != std::string::npos) return true;
    return false;
}

Bytes McPatch(const Bytes& groups) { return PluginWith(0, 0x800, groups, {"Skyrim.esm", "A.esp"}); }

// E's navmesh 000801 with an edge link into C's 000800 (triangle 0), as the patch holds it.
Bytes McPatchEdgeLink(bool link) {
    Mesh e = EMesh();
    if (link) {
        e.tris[0].n[0] = 0;
        e.tris[0].word |= 1;
        e.links.push_back({0, 0x00000800, 0});
    }
    return McPatch(Wrld({{0x101, 1, 0, {{0x801, e}}, {}, {}}}));
}

void TestCleanMastersWinners() {
    using V = std::vector<std::string>;
    NopsWorld w(L"skqeedit_mcw");
    WriteSky(w);
    WriteOverride(w, L"A.esp", 0, {"Skyrim.esm"}, {{0x100, 0, 0, {{0x800, Flat(50, 5)}}, {}, {}}});
    w.LoadOrder({"A.esp"});
    // Rule 3: the patch's navmesh links into 000800 (triangle indexes of the copy A.esp wins with): A.esp stays, nothing points at it.
    {
        McResult m = McClean(w, McPatchEdgeLink(true), true, true);
        CHECK(m.r.ok && m.masters == (V{"Skyrim.esm", "A.esp"}));
        CHECK(McNote(m.r, "A.esp", "rule 3"));
        // Without the link nothing depends on it: A.esp goes (the world, cell and persistent cell copies are the same as A.esp's, so they do not keep it).
        McResult n = McClean(w, McPatchEdgeLink(false), true, true);
        CHECK(n.r.ok && n.masters == (V{"Skyrim.esm"}));
        // Masters only (no load order): the same answers.
        McResult m2 = McClean(w, McPatchEdgeLink(true), true, false);
        CHECK(m2.r.ok && m2.masters == (V{"Skyrim.esm", "A.esp"}));
        McResult n2 = McClean(w, McPatchEdgeLink(false), true, false);
        CHECK(n2.r.ok && n2.masters == (V{"Skyrim.esm"}));
    }
    // Rule 2: the patch overrides 000800 with its own geometry; A.esp holds the winning copy before it.
    {
        McResult m = McClean(w, McPatch(Wrld({{0x100, 0, 0, {{0x800, Flat(60, 5)}}, {}, {}}})), true, true);
        CHECK(m.r.ok && m.masters == (V{"Skyrim.esm", "A.esp"}));
        CHECK(McNote(m.r, "A.esp", "rule 2"));
        // The very copy A.esp wins with: nothing to patch over.
        McResult same = McClean(w, McPatch(Wrld({{0x100, 0, 0, {{0x800, Flat(50, 5)}}, {}, {}}})), true, true);
        CHECK(same.r.ok && same.masters == (V{"Skyrim.esm"}));
    }
    // A path list step is not rule 3 (user's decision, 2026-11-30; the catalogue's NVPP has navmesh FormIDs and marker numbers, no triangle index): the patch's NAVI has a path
    // through 000800, which A.esp wins, and a road marker on it; nothing of A.esp is named by FormID, so A.esp goes (the step keeps Skyrim.esm by rule 1 only).
    {
        Bytes paths;
        U32(&paths, 1);
        U32(&paths, 1), U32(&paths, 0x800);
        U32(&paths, 0);
        Bytes navi = Group(Label("NAVI"), 0, Rec("NAVI", 0, 0x00012FB4, Join({Sub("NVER", Bytes{12, 0, 0, 0}), Sub("NVPP", paths)})));
        McResult m = McClean(w, McPatch(navi), true, true);
        CHECK(m.r.ok && m.masters == (V{"Skyrim.esm"}));
        CHECK(!McNote(m.r, "A.esp", "rule 3"));
        Bytes none = Group(Label("NAVI"), 0, Rec("NAVI", 0, 0x00012FB4, Join({Sub("NVER", Bytes{12, 0, 0, 0}), Sub("NVPP", Bytes(8, 0))})));
        McResult n = McClean(w, McPatch(none), true, true);
        CHECK(n.r.ok && n.masters == (V{"Skyrim.esm"}));
    }
    // No data: a plugin where rules 2 and 3 could matter is refused (needs_data) and nothing is removed; a plugin with nothing to judge is cleaned
    // as before; "winners":false judges by FormIDs only.
    {
        McResult m = McClean(w, McPatchEdgeLink(true), false, false);
        CHECK(!m.r.ok && m.r.code == "needs_data" && m.masters == (V{"Skyrim.esm", "A.esp"}));
        McResult over = McClean(w, McPatch(Wrld({{0x100, 0, 0, {{0x800, Flat(60, 5)}}, {}, {}}})), false, false);
        CHECK(!over.r.ok && over.r.code == "needs_data");
        McResult off = McClean(w, McPatchEdgeLink(true), false, false, R"({"op":"clean-masters","winners":false})");
        CHECK(off.r.ok && off.masters == (V{"Skyrim.esm"}));
        McResult plain = McClean(w, McPatch(Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x02000800, Sub("EDID", Str("W"))))), false, false);
        CHECK(plain.r.ok && plain.masters.empty() && plain.r.warnings.empty());
    }
    // A conflict patch keeps the masters it patches for whether or not their copy is the one winning before the patch: Skyrim.esm's
    // MISC 000800 has copies in A.esp and B.esp (B loads later). A patch copy that is the very copy of one of them is context taken from it
    // (nothing is kept for the other); a merged copy equal to none of them keeps both.
    {
        NopsWorld w5(L"skqeedit_mcw5");
        WriteSky(w5);
        auto misc = [](const char* edid) { return Group(Label("MISC"), 0, Rec("MISC", 0, 0x00000800, Sub("EDID", Str(edid)))); };
        WriteStub(w5.dir / L"A.esp", 0, {"Skyrim.esm"}, misc("FromA"));
        WriteStub(w5.dir / L"B.esp", 0, {"Skyrim.esm"}, misc("FromB"));
        w5.LoadOrder({"A.esp", "B.esp"});
        auto patchOf = [&](const char* edid) { return PluginWith(0, 0x800, misc(edid), {"Skyrim.esm", "A.esp", "B.esp"}); };
        for (bool lo : {true, false}) {
            // Equal to B's copy while A changed the record and B does not load after A: the plugin reverts A, so A stays (B adds nothing).
            McResult m = McClean(w5, patchOf("FromB"), true, lo);
            CHECK(m.r.ok && m.masters == (V{"Skyrim.esm", "A.esp"}));
            // A copy of its own differs from both: both stay.
            McResult both = McClean(w5, patchOf("FromC"), true, lo);
            CHECK(both.r.ok && both.masters == (V{"Skyrim.esm", "A.esp", "B.esp"}));
            CHECK(McNote(both.r, "A.esp", "rule 2") && McNote(both.r, "A.esp", "differs"));
            // The very copy of A.esp and of B.esp (they are the same record here): neither stays.
        }
        WriteStub(w5.dir / L"B.esp", 0, {"Skyrim.esm"}, misc("FromA"));
        McResult none = McClean(w5, patchOf("FromA"), true, true);
        CHECK(none.r.ok && none.masters == (V{"Skyrim.esm"}));
        // B loads after A (A is B's master): a copy equal to B's is context taken from B, A is covered.
        WriteStub(w5.dir / L"B.esp", 0, {"Skyrim.esm", "A.esp"}, misc("FromB"));
        McResult covered = McClean(w5, patchOf("FromB"), true, true);
        CHECK(covered.r.ok && covered.masters == (V{"Skyrim.esm"}));
        // The five base masters are never kept by rule 2 (they load first anyway): Update.esm holds a different copy, the patch's own differs from it.
        WriteStub(w5.dir / L"Update.esm", 0, {"Skyrim.esm"}, misc("FromU"));
        w5.LoadOrder({"A.esp", "B.esp"});
        McResult base = McClean(w5, PluginWith(0, 0x800, misc("FromC"), {"Skyrim.esm", "Update.esm"}), true, true);
        CHECK(base.r.ok && base.masters == (V{"Skyrim.esm"}));
    }
    // A master whose file is not in the data folder cannot be judged: kept with a warning.
    {
        NopsWorld w2(L"skqeedit_mcw2");
        WriteSky(w2);
        w2.LoadOrder({});
        McResult m = McClean(w2, McPatchEdgeLink(false), true, true);
        CHECK(m.r.ok && Has(m.masters, "A.esp") && HasWarning(m.r, "A.esp is kept"));
    }
    // A master only an identical-to-master (ITM) record needed goes once the ITMs are gone: A.esp's MISC 01000800, copied unchanged.
    {
        NopsWorld w3(L"skqeedit_mcw3");
        WriteSky(w3);
        Bytes misc = Group(Label("MISC"), 0, Rec("MISC", 0, 0x01000800, Sub("EDID", Str("Thing"))));
        WriteStub(w3.dir / L"A.esp", 0, {"Skyrim.esm"}, misc);
        w3.LoadOrder({"A.esp"});
        Bytes patch = McPatch(Group(Label("MISC"), 0, Rec("MISC", 0, 0x01000800, Sub("EDID", Str("Thing")))));
        Fixture f(patch, "skqeedit-patch.esp");
        f.ed->SetDataFolder(w3.dir.wstring());
        f.ed->SetLoadOrderPath((w3.dir / L"plugins.txt").wstring());
        // Before the cleaning the record points at A.esp (rule 1).
        OpResult r1 = f.ed->Apply(Op(R"({"op":"clean-masters"})"));
        CHECK(r1.ok && MastersOfBytes(f.Out()) == (V{"A.esp"}));
        OpResult r2 = f.ed->Apply(Op(R"({"op":"clean-itm"})"));
        CHECK(r2.ok);
        OpResult r3 = f.ed->Apply(Op(R"({"op":"clean-masters"})"));
        CHECK(r3.ok && MastersOfBytes(f.Out()).empty());
    }
    // A path list, copied as the winning one has it or with one path more, keeps no master by rule 3: A.esp (the winner of 000800) is not kept for it either way.
    {
        NopsWorld w4(L"skqeedit_mcw4");
        SkyOpts o;
        o.nvpp = true;
        WriteSky(w4, o);
        WriteOverride(w4, L"A.esp", 0, {"Skyrim.esm"}, {{0x100, 0, 0, {{0x800, Flat(50, 5)}}, {}, {}}});
        w4.LoadOrder({"A.esp"});
        Bytes paths;
        U32(&paths, 1);
        U32(&paths, 2), U32(&paths, 0x800), U32(&paths, 0x801);
        U32(&paths, 1);
        U32(&paths, 0x800), U32(&paths, 0);
        Bytes navi = Group(Label("NAVI"), 0, Rec("NAVI", 0, 0x00012FB4, Join({Sub("NVER", Bytes{12, 0, 0, 0}), Sub("NVPP", paths)})));
        McResult same = McClean(w4, McPatch(navi), true, true);
        CHECK(same.r.ok && same.masters == (V{"Skyrim.esm"}));
        // One path more than the winner's: still no rule 3 (a step holds no triangle index).
        Bytes more;
        U32(&more, 2);
        U32(&more, 2), U32(&more, 0x800), U32(&more, 0x801);
        U32(&more, 1), U32(&more, 0x800);
        U32(&more, 1);
        U32(&more, 0x800), U32(&more, 0);
        Bytes navi2 = Group(Label("NAVI"), 0, Rec("NAVI", 0, 0x00012FB4, Join({Sub("NVER", Bytes{12, 0, 0, 0}), Sub("NVPP", more)})));
        McResult add = McClean(w4, McPatch(navi2), true, true);
        CHECK(add.r.ok && add.masters == (V{"Skyrim.esm"}) && !McNote(add.r, "A.esp", "rule 3"));
    }
}

// A master is written as the load order spells it, not as the file system does (the file here is in lower case).
void TestNavOpsMasterCase() {
    NopsWorld w(L"skqeedit_nops_b3e");
    WriteSky(w);
    WriteOverride(w, L"mod.esp", 0, {"Skyrim.esm"}, {{0x100, 0, 0, {{0x800, Flat(50, 5)}}, {}, {}}});
    w.LoadOrder({"Mod.esp"});
    NopRun run(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes"})");
    CHECK(run.r.ok);
    if (!run.r.ok) printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
    if (!run.r.ok) return;
    const std::vector<std::string> masters = MastersOfBytes(run.Out());
    CHECK(Has(masters, "Mod.esp") && !Has(masters, "mod.esp"));
}

// A plugin that is in plugins.txt but not in the data folder (the one being edited): the load order is cut at it, and it is not reported as missing.
void TestNavOpsDocNotInData() {
    NopsWorld w(L"skqeedit_nops_b3f");
    SkyOpts so;
    so.navi = true;
    WriteSky(w, so);
    // Later.esp comes after Doc.esp in plugins.txt and holds a navmesh info map of its own.
    {
        Mesh c = MeshC();
        WriteStub(w.dir / L"Later.esp", 0, {"Skyrim.esm"}, Join({Navi({Nvmi({0x800}, c)}, false), Wrld({{0x100, 0, 0, {{0x800, Flat(9)}}, {}, {}}})}));
    }
    // Doc.esp is written, read, and removed from the folder.
    WriteOverride(w, L"Doc.esp", 0, {"Skyrim.esm"}, {{0x100, 0, 0, {{0x800, Flat(7)}}, {}, {}}});
    Bytes doc;
    {
        std::ifstream in(w.dir / L"Doc.esp", std::ios::binary);
        doc.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    std::error_code ec;
    fs::remove(w.dir / L"Doc.esp", ec);
    w.LoadOrder({"Doc.esp", "Later.esp"});
    NopRun no(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"no"})", doc, "Doc.esp");
    CHECK(no.r.ok);
    if (!no.r.ok) printf("  %s: %s\n", no.r.code.c_str(), no.r.message.c_str());
    if (!no.r.ok) return;
    const std::string json = ResultJson(no.r);
    CHECK(json.find("Doc.esp is in the load order but not in the data folder") == std::string::npos);
    // The path list is copied from the last navmesh info map the plugin's own load order has: Skyrim.esm's, not Later.esp's.
    CHECK(json.find("copied from Later.esp") == std::string::npos);
}

// NAVI is judged on the active plugin: a plugin with no NAVI of its own takes the path list (and the info entries it compares with) from the winner among its masters, never
// from a plugin that is not its master, even when that plugin loads before it (U.esp stands for a patch like the unofficial one: it holds a NAVI, and Doc.esp does not have it as a master).
void TestNavOpsNaviNotFromNonMaster() {
    NopsWorld w(L"skqeedit_nops_h2");
    SkyOpts so;
    so.navi = true;
    so.nvpp = true;
    WriteSky(w, so);
    {
        // U.esp: master Skyrim.esm, a NAVI whose path list is one path through 000801 only (it differs from Skyrim.esm's), and an info entry for 000801.
        Bytes body = Sub("NVER", Bytes{12, 0, 0, 0});
        body = Join({body, Sub("NVMI", Nvmi({0x801}, EMesh()))});
        Bytes paths;
        U32(&paths, 1);
        U32(&paths, 1), U32(&paths, 0x801);
        U32(&paths, 0);
        body = Join({body, Sub("NVPP", paths)});
        WriteStub(w.dir / L"U.esp", 0, {"Skyrim.esm"}, Group(Label("NAVI"), 0, Rec("NAVI", 0, 0x00012FB4, body)));
    }
    WriteOverride(w, L"Doc.esp", 0, {"Skyrim.esm"}, {{0x100, 0, 0, {{0x800, Flat(7)}}, {}, {}}});
    Bytes doc;
    {
        std::ifstream in(w.dir / L"Doc.esp", std::ios::binary);
        doc.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    w.LoadOrder({"U.esp", "Doc.esp"});
    NopRun no(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"no","confirm":["nvpp_route"]})", doc, "Doc.esp");
    CHECK(no.r.ok);
    if (!no.r.ok) printf("  %s: %s\n", no.r.code.c_str(), no.r.message.c_str());
    if (!no.r.ok) return;
    const std::string json = ResultJson(no.r);
    CHECK(json.find("copied from U.esp") == std::string::npos);
    CHECK(json.find("copied from Skyrim.esm") != std::string::npos);
    // The masters stay what the plugin had: U.esp is not added by a copy of its NAVI.
    CHECK(MastersOfBytes(no.Out()) == std::vector<std::string>({"Skyrim.esm"}));
}

// The path list is copied as it was; the result says how many paths the dropped navmesh is on and warns.
void TestNavOpsNvppNote() {
    NopsWorld w(L"skqeedit_nops_b3g");
    SkyOpts so;
    so.nvpp = true;
    WriteSky(w, so);
    w.LoadOrder({});
    // The dropped navmesh is a road marker with a path through it and a neighbour: a question (nvpp_route); confirmed, the marker and its path go.
    NopRun ask(w, kDrop);
    CHECK(!ask.r.ok && ask.r.code == "nvpp_route" && ask.r.confirm == "nvpp_route");
    NopRun run(w, R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","confirm":["nvpp_route"]})");
    CHECK(run.r.ok);
    if (!run.r.ok) printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
    if (!run.r.ok) return;
    CHECK(run.Get("nvpp_paths_naming_navmesh") && run.Get("nvpp_paths_naming_navmesh")->AsInt() == 1);
    CHECK(run.Get("nvpp_road_markers_naming_navmesh") && run.Get("nvpp_road_markers_naming_navmesh")->AsInt() == 1);
    CHECK(ResultJson(run.r).find("road marker(s) and 1 path(s) removed") != std::string::npos);
    // A navmesh that is on no path: no warning.
    NopsWorld w2(L"skqeedit_nops_b3h");
    WriteSky(w2);
    w2.LoadOrder({});
    NopRun quiet(w2, kDrop);
    CHECK(quiet.r.ok && quiet.Get("nvpp_paths_naming_navmesh") && quiet.Get("nvpp_paths_naming_navmesh")->AsInt() == 0);
}

// --- against the Creation Kit's runs (17-navmesh-ops), on the real data ----------------------------------------------------------
// SKQE_NAVOPS_BLACKBOX names the 17-navmesh-ops folder (inputs\, outputs\, skqeedit\lo\) and SKQE_GAME_DATA the Data folder of the load order
// they ran on; without them these tests are skipped.

const Record* RecByKey(const Plugin& p, const std::string& key) {
    for (const Record& r : p.records())
        if (r.type != "TES4" && p.FormKey(r.formId) == key) return &r;
    return nullptr;
}

PNav NavByKey(const Bytes& file, const std::string& key) {
    std::string err;
    auto p = Plugin::FromMemory(file.data(), file.size(), "x.esp", g_catalog, &err);
    if (!p) return PNav();
    const Record* r = RecByKey(*p, key);
    return r ? ReadNavRec(*p, *r) : PNav();
}

// The island section of the info entry of `key` (Owner:XXXXXX) in a plugin whose NAVI names it by its own master list.
IslandRead IslandByKey(const Bytes& file, const std::string& key) {
    IslandRead r;
    std::string err;
    auto p = Plugin::FromMemory(file.data(), file.size(), "x.esp", g_catalog, &err);
    if (!p) return r;
    uint32_t want = 0;
    bool have = false;
    const std::vector<std::string> ms = p->mastersUtf8();
    const size_t colon = key.rfind(':');
    for (size_t i = 0; i < ms.size() && !have; ++i)
        if (navfin::LowerKey(ms[i]) == navfin::LowerKey(key.substr(0, colon))) want = static_cast<uint32_t>(i) << 24 | (static_cast<uint32_t>(strtoul(key.c_str() + colon + 1, nullptr, 16)) & 0xFFFFFF), have = true;
    if (!have) return r;
    return IslandOf(file, want);
}

bool SameNavData(const PNav& a, const PNav& b) {
    if (!a.found || !b.found || a.v != b.v || a.t.size() != b.t.size() || a.links.size() != b.links.size() || a.doors.size() != b.doors.size()) return false;
    for (size_t i = 0; i < a.t.size(); ++i) {
        if (a.t[i].flags != b.t[i].flags) return false;
        for (int k = 0; k < 3; ++k)
            if (a.t[i].v[k] != b.t[i].v[k] || a.t[i].n[k] != b.t[i].n[k]) return false;
    }
    for (size_t i = 0; i < a.links.size(); ++i)
        if (a.links[i].type != b.links[i].type || navfin::LowerKey(a.links[i].nav) != navfin::LowerKey(b.links[i].nav) || a.links[i].tri != b.links[i].tri) return false;
    for (size_t i = 0; i < a.doors.size(); ++i)
        if (a.doors[i].tri != b.doors[i].tri || navfin::LowerKey(a.doors[i].door) != navfin::LowerKey(b.doors[i].door)) return false;
    return a.cover == b.cover && a.divisor == b.divisor && a.cells == b.cells;
}

struct RealRun {
    std::unique_ptr<Fixture> f;
    OpResult r;
    Value rep;
    RealRun(const std::wstring& data, const fs::path& lo, const std::string& opJson, const Bytes& in, const char* docName) {
        f = std::make_unique<Fixture>(in, docName);
        f->ed->SetDataFolder(data);
        f->ed->SetLoadOrderPath(lo.wstring());
        r = f->ed->Apply(Op(opJson.c_str()));
        std::string err;
        Value all;
        if (ParseJson(ResultJson(r), &all, &err))
            if (const Value* v = all.Find("navmesh_op")) rep = *v;
    }
    Bytes Out() { return f->Out(); }
    std::vector<std::string> List(const char* key) const {
        std::vector<std::string> out;
        if (const Value* v = rep.Find(key))
            if (v->kind() == Value::Kind::List)
                for (const Value& x : v->Items())
                    if (x.IsString()) out.push_back(x.AsString());
        return out;
    }
};

Bytes ReadAll(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return Bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void TestNavOpsBlackbox17() {
    const std::wstring dataEnv = navfin_tests::FinEnv(L"SKQE_GAME_DATA"), bbEnv = navfin_tests::FinEnv(L"SKQE_NAVOPS_BLACKBOX");
    if (dataEnv.empty() || bbEnv.empty() || !navfin_tests::FinExists(bbEnv) || !navfin_tests::FinExists(dataEnv)) {
        printf("  (drop / delete / undelete against the Creation Kit skipped: SKQE_NAVOPS_BLACKBOX / SKQE_GAME_DATA not set)\n");
        return;
    }
    const fs::path bb(bbEnv), data(dataEnv), lo = bb / L"skqeedit" / L"lo";
    // N1: Penitus_Oculatus.esp, 102F39 dropped in place (patch no).
    {
        const Bytes in = ReadAll(data / L"Penitus_Oculatus.esp");
        const Bytes ck = ReadAll(bb / L"outputs" / L"N1" / L"Penitus_Oculatus.esp");
        RealRun run(dataEnv, lo / L"N1.plugins.txt", R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:102F39","patch":"no","door-markers":"report"})", in, "Penitus_Oculatus.esp");
        CHECK(run.r.ok);
        if (!run.r.ok) printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
        if (run.r.ok && !ck.empty()) {
            const Bytes ours = run.Out();
            // The dropped navmesh and its four neighbours are the Creation Kit's, field by field.
            for (const char* k : {"Skyrim.esm:102F39", "Skyrim.esm:101D1D", "Skyrim.esm:101D1E", "Skyrim.esm:102F40", "Skyrim.esm:102F53"}) CHECK(SameNavData(NavByKey(ours, k), NavByKey(ck, k)));
            // Its info entry: the island data is made again from the navmesh at the bottom of the world: the box is the Creation Kit's to the bit;
            // only the box is written (the outline is not reproduced).
            const IslandRead a = IslandByKey(ours, "Skyrim.esm:102F39"), c = IslandByKey(ck, "Skyrim.esm:102F39");
            CHECK(a.has && c.has && a.box[2] == -29999.0f && a.box[2] == c.box[2] && a.box[5] == c.box[5]);
            CHECK(a.tris == 0 && a.verts == 0);
        }
    }
    // N2: the one-way link of an interior cell that the Creation Kit's Finalize removes (no drop needed).
    {
        const Bytes in = ReadAll(data / L"Landscape and Water Fixes.esp");
        const Bytes ck = ReadAll(bb / L"outputs" / L"N2b" / L"Landscape and Water Fixes.esp");
        RealRun run(dataEnv, lo / L"N2.plugins.txt", R"({"op":"finalize-navmesh","cell":"Skyrim.esm:0152A7"})", in, "Landscape and Water Fixes.esp");
        CHECK(run.r.ok);
        if (run.r.ok && !ck.empty()) {
            CHECK(SameNavData(NavByKey(run.Out(), "Skyrim.esm:06B0C5"), NavByKey(ck, "Skyrim.esm:06B0C5")));
        }
    }
    // U1: the plugin is in plugins.txt but not in the data folder; the load order is cut at it, so the finalize does not see the plugins after it.
    {
        const Bytes in = ReadAll(bb / L"inputs" / L"U1.esp");
        RealRun run(dataEnv, lo / L"U1.real.plugins.txt", R"({"op":"undelete-navmesh","navmesh":"Skyrim.esm:102F39","patch":"no","door-markers":"report"})", in, "U1.esp");
        CHECK(run.r.ok);
        if (!run.r.ok) printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
        if (run.r.ok) {
            const Bytes out = run.Out();
            const IslandRead a = IslandByKey(out, "Skyrim.esm:102F39");
            CHECK(a.has && a.box[2] == -29999.0f);
            // The plugin's own door U1.esp:00FAF1 named triangle 31 of the navmesh; the USSEP copy it is filled from has no door link for it.
            // After the drop no door of the plugin names the navmesh (as the Creation Kit's output: the XNDP is gone).
            CHECK(Has(run.List("doors_xndp_cleared"), "U1.esp:00FAF1"));
            std::string err;
            auto p = Plugin::FromMemory(out.data(), out.size(), "U1.esp", g_catalog, &err);
            bool names = false;
            if (p)
                for (const Record& r : p->records()) {
                    if (r.type != "REFR") continue;
                    for (const auto& sub : SubsOf(out, r.formId))
                        if (sub.first == "XNDP" && sub.second.size() >= 4 && (static_cast<uint32_t>(sub.second[0]) | static_cast<uint32_t>(sub.second[1]) << 8 | static_cast<uint32_t>(sub.second[2]) << 16 | static_cast<uint32_t>(sub.second[3]) << 24) == 0x00102F39u) names = true;
                }
            CHECK(p && !names);
        }
    }
    // Y1: a patch with the CC Tundra patch's copy of the navmesh. It used to fail now and then with a bad allocation; the masters are spelled as
    // the load order spells them.
    {
        const Bytes in = EmptyPatch();
        size_t failed = 0;
        std::vector<std::string> masters, kept;
        bool routeKept = false;
        for (int i = 0; i < 12; ++i) {
            RealRun run(dataEnv, lo / L"Y1.plugins.txt",
                        R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:0E8687","from":"JKs Ryns Whiterun Exterior - CC Tundra Homestead patch.esp","patch":"yes","scope":"pair","door-markers":"report","esl":"no","name":"NavDropPatchY1.esp"})",
                        in, "skqeedit-patch.esp");
            if (!run.r.ok) {
                ++failed;
                printf("  Y1 run %d: %s: %s\n", i, run.r.code.c_str(), run.r.message.c_str());
                continue;
            }
            if (masters.empty()) {
                masters = MastersOfBytes(run.Out());
                if (const Value* mk = run.rep.Find("masters_kept"))
                    for (const Value& k : mk->Items()) {
                        const Value* rule = k.Find("rule");
                        const Value* why = k.Find("reason");
                        kept.push_back(k.Find("master")->AsString() + " (rule " + std::to_string(rule ? rule->AsInt() : 0) + (why ? ", " + why->AsString() : std::string()) + ")");
                        if (why && why->AsString() == "nvpp_route") routeKept = true;
                    }
            }
        }
        CHECK(failed == 0);
        for (const std::string& k : kept) printf("  Y1 kept: %s\n", k.c_str());
        CHECK(!routeKept && masters.size() == 6);  // the path list's route needs no master here: the two that go are masters of masters the patch keeps
        CHECK(Has(masters, "ccEEJSSE001-Hstead.esm") && !Has(masters, "cceejsse001-hstead.esm"));
        // The plugins whose copies of the patched navmeshes the patch's links were made against stay masters (the patch patches for them):
        // without them a check that reads the masters only sees Skyrim.esm's neighbours, whose triangle counts the links do not fit.
        // Update.esm stays for the door Update.esm:002F3C whose XNDP the patch removes. The navmesh info map (NAVI) never counts for rule 2; the
        // re-routed paths of its NVPP have steps on navmeshes that Dawnguard.esm and JK's Whiterun's Outskirts win, but an NVPP step holds no triangle
        // index, so it keeps no master by rule 3 (user's decision, 2026-11-30: only a FormID the master owns does). Dawnguard.esm and JK's Whiterun's Outskirts.esp go because they are
        // masters of masters the patch keeps (Dawnguard.esm of ccEEJSSE001-Hstead.esm, RynsWhiterunCityLimits.esp and both JKs plugins; JK's Whiterun's Outskirts.esp of
        // JKs Ryns Whiterun Exterior.esp), so the view the route was built in is the same without them (no nvpp_route keep); HearthFires.esm and Dragonborn.esm go as before.
        CHECK(Has(masters, "RynsWhiterunCityLimits.esp") && Has(masters, "JKs Ryns Whiterun Exterior.esp") &&
              Has(masters, "JKs Ryns Whiterun Exterior - CC Tundra Homestead patch.esp") && Has(masters, "Update.esm"));
        CHECK(!Has(masters, "Dawnguard.esm") && !Has(masters, "JK's Whiterun's Outskirts.esp") && !Has(masters, "HearthFires.esm") && !Has(masters, "Dragonborn.esm"));
    }
}

void RunNavOpsTests() {
    TestNavOpsName();
    TestNavOpsPure();
    TestNavOpsQuestions();
    TestNavOpsDropPatch();
    TestNavOpsReplacement();
    TestNavOpsScope();
    TestNavOpsInterior();
    TestNavOpsDoorsByPosition();
    TestNavOpsCells();
    TestNavOpsUndelete();
    TestNavOpsNoPatch();
    TestNavOpsDelete();
    TestNavOpsDoorMarkerFix();
    TestNavOpsPortalDoor();
    TestNavOpsNoFloorInRange();
    TestNavOpsNoLiveNavmeshInRange();
    TestNavOpsBoxOnlyOnlyWhenTaken();
    TestNavOpsIgnoresMultiPart();
    TestNavOpsStaleXndp();
    TestNavOpsCellWinners();
    TestNavOpsWinningCopy();
    TestNavOpsIdentical();
    TestNavOpsLocalizedSources();
    TestNavOpsCopyRefusalNamesSource();
    TestNavOpsUndeleteNvsi();
    TestNavOpsUndeleteOwnDoorXndp();
    TestNavOpsNoPatchNotWinner();
    TestNavOpsIslandPure();
    TestNavOpsIslandAfterDrop();
    TestNavOpsOneWayLedge();
    TestNavOpsMastersKept();
    TestCleanMastersWinners();
    TestNavOpsMasterCase();
    TestNavOpsDocNotInData();
    TestNavOpsNaviNotFromNonMaster();
    TestNavOpsNvppNote();
    TestNavOpsBlackbox17();
}

}  // namespace navops_tests
