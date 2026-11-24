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
};

// Skyrim.esm: the world above.
void WriteSky(NopsWorld& w, const SkyOpts& o = {}) {
    Mesh c = MeshC(), e = EMesh();
    if (!o.noDoors) c.doors.push_back({1, 3834344435u, 0x500}), c.tris[1].word |= 0x400;
    std::vector<CellDef> cells;
    CellDef cc{0x100, 0, 0, {{0x800, c}}, {}, {}};
    Mesh g = CMesh();  // the replacement: flat, same place
    if (o.replacement) cc.navs.push_back({0x802, g});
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
    Bytes door = Group(Label("DOOR"), 0, Rec("DOOR", 0, 0x900, Sub("EDID", Str("TestDoor"))));
    Bytes groups = Join({door, o.navi ? Navi(nvmi, false) : Bytes{}, Wrld(cells, persist), interior});
    WriteStub(w.dir / L"Skyrim.esm", 1, {}, groups);
}

// A plugin that overrides the navmeshes given (cell id, grid position, navmesh id, mesh) of the master's world.
void WriteOverride(NopsWorld& w, const wchar_t* file, uint32_t flags, std::initializer_list<const char*> masters, const std::vector<CellDef>& cells, const Bytes& extra = {}) {
    WriteStub(w.dir / file, flags, masters, Join({Wrld(cells), extra}));
}

Mesh Flat(float z, float dx = 0) {
    Mesh m = CMesh();
    for (auto& v : m.verts) v[2] = z, v[0] += dx;
    Regrid(m);
    return m;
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
    // Doors whose marker lies in the dropped navmesh's cell and now land on no live navmesh are reported, not moved.
    {
        const Value* d = run.Get("doors_needing_marker_fix");
        CHECK(d && d->kind() == Value::Kind::List && d->Items().size() == 1);
        if (d && d->Items().size() == 1) {
            const Value& x = d->Items()[0];
            CHECK(x.Find("door") && x.Find("door")->AsString() == "Skyrim.esm:000500" && x.Find("partner") && x.Find("partner")->AsString() == "Skyrim.esm:000501");
            const Value* m = x.Find("marker");
            CHECK(m && m->Items().size() == 3 && m->Items()[0].AsFloat() == 3500.0 && m->Items()[1].AsFloat() == 1500.0 && m->Items()[2].AsFloat() == 0.0);
        }
        bool warned = false;
        for (const std::string& s : run.r.warnings) warned = warned || (s.find("teleport marker") != std::string::npos && s.find("no longer lands") != std::string::npos);
        CHECK(warned);
    }
    // Clean: the records that equal the load order's are gone, masters nothing points at are gone.
    CHECK(!HasRec(out, 0x801));  // E's navmesh: unchanged by the finalize (nothing links to it any more)
    CHECK(!HasRec(out, 0x501) && !HasRec(out, 0x300));  // the partner door and the interior cell: context only
    auto masters = MastersOfBytes(out);
    CHECK(!masters.empty() && masters[0] == "Skyrim.esm");
    CHECK(std::find(masters.begin(), masters.end(), "Update.esm") == masters.end());
    CHECK(!run.List("masters_removed").empty());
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
    // Run again on its own result: nothing more to do (the navmesh is dropped already).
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

// Scopes: only Update.esm / Skyrim.esm hold records (2.4); a plugin that is a Compiled Master holds one (2.6, nothing asked);
// another plugin holds one (2.5: asked, pair and load-order).
void TestNavOpsScope() {
    // 2.6: Update.esm (a base master: among the Compiled Masters) holds E's navmesh; Skyrim.esm holds F and ModC.esp overrides it.
    {
        NopsWorld w(L"skqeedit_nops4");
        WriteSky(w);
        WriteOverride(w, L"Update.esm", 1, {"Skyrim.esm"}, {{0x101, 1, 0, {{0x801, EMesh()}}, {}, {}}});
        WriteOverride(w, L"ModC.esp", 0, {"Skyrim.esm"}, {{0x100, 0, 0, {{0x800, Flat(30)}}, {}, {}}});
        w.LoadOrder({"ModC.esp"});
        NopRun run(w, kDrop);
        CHECK(run.r.ok);
        if (!run.r.ok) printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
        CHECK(run.Str("scope_branch") == "2.6" && run.Str("scope") == "pair" && Has(run.List("lo_winning_plugins"), "Update.esm"));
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
    // Ext.esp (master Mine.esp) has a door that names X in its XNDP: another plugin's reference, only listed.
    {
        Bytes door = DoorAt(0x01000500, 0, 0, 0, 0, 100, 100, 0, Xndp(0x00000800, 0));
        Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 0, 0x801)), Sub("MAST", Str("Mine.esp")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
        Bytes file = Join({Rec("TES4", 0, 0, tes4)});
        std::ofstream o(w.dir / L"Ext.esp", std::ios::binary);
        o.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
    }
    const Bytes mine = MineBytes({});
    {
        std::ofstream o(w.dir / L"Mine.esp", std::ios::binary);
        o.write(reinterpret_cast<const char*>(mine.data()), static_cast<std::streamsize>(mine.size()));
    }
    w.LoadOrder({"Mine.esp"});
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
    // What another plugin holds is listed, not edited.
    {
        auto ext = run.List("external_references");
        bool door = false;
        for (const std::string& s : ext) door = door || (s.find("Ext.esp") != std::string::npos && s.find("XNDP") != std::string::npos);
        CHECK(door || ext.empty());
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
}

}  // namespace navops_tests
