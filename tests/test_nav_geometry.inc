// Navmesh geometry (NAVM NVNM): the decoded shape (vertices as {x, y, z}, cover triangles and grid cell entries as
// numbers), the ops move-vertex / move-edge / snap-edge-to-cell-border, and the rules for broken geometry.
// The test mesh is a 3 x 2 grid of points in the exterior cell (0, 0):
//
//   v3(0,1000)  v4(1000,1000)  v5(2000,1000)
//   v0(0,0)     v1(1000,0)     v2(2000,0)
//
// with four triangles t0 (v0 v1 v4), t1 (v0 v4 v3), t2 (v1 v2 v5), t3 (v1 v5 v4), one edge link (on t2, edge 0) and
// one door link (on t3).

#include <array>
#include <cmath>
#include <cstring>

namespace navgeom_tests {

struct Tri {
    uint16_t v[3];
    uint16_t n[3];
    uint32_t word;  // flags in the low 16 bits, cover in the high 16
};
struct Link {
    uint32_t type, navmesh;
    uint16_t tri;
};
struct Door {
    uint16_t tri;
    uint32_t crc, door;
};

struct Mesh {
    uint32_t world = 0x3C;  // 0: an interior navmesh (parent cell below)
    int16_t gx = 0, gy = 0;
    uint32_t cell = 0x01000801;
    std::vector<std::array<float, 3>> verts;
    std::vector<Tri> tris;
    std::vector<Link> links;
    std::vector<Door> doors;
    std::vector<uint16_t> cover;
    uint32_t divisor = 1;
    float gsx = 2000, gsy = 1000;
    float bmin[3] = {0, 0, 0}, bmax[3] = {2000, 1000, 0};
    std::vector<std::vector<uint16_t>> cells = {{0, 1, 2, 3}};
};

void F32(Bytes* b, float f) {
    uint32_t u;
    std::memcpy(&u, &f, 4);
    U32(b, u);
}

Bytes Nvnm(const Mesh& m) {
    Bytes b;
    U32(&b, 12);
    U32(&b, 0xA5E9A03C);
    U32(&b, m.world);
    if (m.world) {
        U16(&b, static_cast<uint16_t>(m.gy));
        U16(&b, static_cast<uint16_t>(m.gx));
    } else {
        U32(&b, m.cell);
    }
    U32(&b, static_cast<uint32_t>(m.verts.size()));
    for (const auto& v : m.verts)
        for (float c : v) F32(&b, c);
    U32(&b, static_cast<uint32_t>(m.tris.size()));
    for (const Tri& t : m.tris) {
        for (int i = 0; i < 3; ++i) U16(&b, t.v[i]);
        for (int i = 0; i < 3; ++i) U16(&b, t.n[i]);
        U32(&b, t.word);
    }
    U32(&b, static_cast<uint32_t>(m.links.size()));
    for (const Link& l : m.links) {
        U32(&b, l.type);
        U32(&b, l.navmesh);
        U16(&b, l.tri);
    }
    U32(&b, static_cast<uint32_t>(m.doors.size()));
    for (const Door& d : m.doors) {
        U16(&b, d.tri);
        U32(&b, d.crc);
        U32(&b, d.door);
    }
    U32(&b, static_cast<uint32_t>(m.cover.size()));
    for (uint16_t c : m.cover) U16(&b, c);
    U32(&b, m.divisor);
    F32(&b, m.gsx);
    F32(&b, m.gsy);
    for (float f : m.bmin) F32(&b, f);
    for (float f : m.bmax) F32(&b, f);
    for (const auto& c : m.cells) {
        U32(&b, static_cast<uint32_t>(c.size()));
        for (uint16_t e : c) U16(&b, e);
    }
    return b;
}

const uint16_t kNone = 0xFFFF;

Mesh Grid() {
    Mesh m;
    m.verts = {{0, 0, 0}, {1000, 0, 0}, {2000, 0, 0}, {0, 1000, 0}, {1000, 1000, 0}, {2000, 1000, 0}};
    m.tris = {{{0, 1, 4}, {kNone, 3, 1}, 0},   // t0: edge 1 (v1 v4) meets t3, edge 2 (v4 v0) meets t1
              {{0, 4, 3}, {0, kNone, kNone}, 0},  // t1
              {{1, 2, 5}, {0, kNone, 3}, 1},       // t2: edge 0 (v1 v2) is edge link 0 (flag bit 0)
              {{1, 5, 4}, {2, kNone, 0}, 0}};      // t3
    m.links = {{0, 0x01000900, 5}};
    m.doors = {{3, 3834344435u, 0x01000A00}};
    return m;
}

Bytes FileOf(const Mesh& m, uint32_t id = 0x01000800) {
    return PluginWith(0, 0x900, Group(Label("NAVM"), 0, Rec("NAVM", 0, id, Sub("NVNM", Nvnm(m)))));
}
Bytes FileOfNvnm(const Bytes& nvnm, uint32_t id = 0x01000800) {
    return PluginWith(0, 0x900, Group(Label("NAVM"), 0, Rec("NAVM", 0, id, Sub("NVNM", nvnm))));
}

double Num(const Value* v) {
    if (!v) return std::nan("");
    int64_t i;
    if (v->kind() == Value::Kind::Float) return v->AsFloat();
    return v->ToInt(&i) ? static_cast<double>(i) : std::nan("");
}

Value NvnmOf(const Bytes& file, uint32_t id = 0x01000800) {
    Fixture f(file);
    for (const auto& fd : f.FieldsOf(file, id))
        if (fd.sig == "NVNM") return fd.value;
    return Value();
}

// A vertex read from the NVNM bytes themselves (header 16 bytes, the count, then 12 bytes each).
std::array<float, 3> VertexBytes(const Bytes& file, size_t i, uint32_t id = 0x01000800) {
    Bytes n = BytesOf(file, id, "NVNM");
    std::array<float, 3> v{std::nanf(""), std::nanf(""), std::nanf("")};
    if (n.size() < 20 + 12 * (i + 1)) return v;
    std::memcpy(v.data(), n.data() + 20 + 12 * i, 12);
    return v;
}

bool VertexIs(const Bytes& file, size_t i, float x, float y, float z) {
    auto v = VertexBytes(file, i);
    return v[0] == x && v[1] == y && v[2] == z;
}

Value StaleOf(const OpResult& r) {
    Value v;
    std::string err;
    if (!ParseJson(ResultJson(r), &v, &err)) return Value();
    const Value* s = v.Find("stale");
    return s ? *s : Value();
}

std::vector<int64_t> IntList(const Value* v) {
    std::vector<int64_t> out;
    if (!v || v->kind() != Value::Kind::List) return out;
    for (const Value& i : v->Items()) {
        int64_t n;
        if (i.ToInt(&n)) out.push_back(n);
    }
    return out;
}

// --- decoding ------------------------------------------------------------------------------------

void TestNavDecodeShape() {
    Mesh m = Grid();
    m.cover = {1, 3};
    Value nv = NvnmOf(FileOf(m));
    const Value* verts = nv.Find("vertices");
    CHECK(verts && verts->kind() == Value::Kind::List && verts->Items().size() == 6);
    if (verts && verts->Items().size() == 6) {
        const Value& v = verts->Items()[4];
        CHECK(v.kind() == Value::Kind::Map && Num(v.Find("x")) == 1000 && Num(v.Find("y")) == 1000 && Num(v.Find("z")) == 0);
        const Value& w = verts->Items()[2];
        CHECK(Num(w.Find("x")) == 2000 && Num(w.Find("y")) == 0);
    }
    const Value* tris = nv.Find("triangles");
    CHECK(tris && tris->Items().size() == 4);
    if (tris && tris->Items().size() == 4) {
        const Value& t = tris->Items()[2];
        CHECK(Num(t.Find("v0")) == 1 && Num(t.Find("v1")) == 2 && Num(t.Find("v2")) == 5);
        CHECK(Num(t.Find("n01")) == 0 && Num(t.Find("n12")) == 0xFFFF && Num(t.Find("n20")) == 3 && Num(t.Find("flags")) == 1);
    }
    const Value* links = nv.Find("edge_links");
    CHECK(links && links->Items().size() == 1);
    if (links && links->Items().size() == 1) CHECK(Num(links->Items()[0].Find("type")) == 0 && Num(links->Items()[0].Find("triangle")) == 5);
    const Value* doors = nv.Find("door_links");
    CHECK(doors && doors->Items().size() == 1);
    if (doors && doors->Items().size() == 1) CHECK(Num(doors->Items()[0].Find("triangle")) == 3 && Num(doors->Items()[0].Find("crc_hash")) == 3834344435.0);
    // Cover triangles and grid entries are numbers, not byte pairs.
    CHECK(IntList(nv.Find("cover_triangles")) == (std::vector<int64_t>{1, 3}));
    CHECK(Num(nv.Find("divisor")) == 1 && Num(nv.Find("grid_size_x")) == 2000 && Num(nv.Find("bounds_max_y")) == 1000);
    const Value* cells = nv.Find("cells");
    CHECK(cells && cells->Items().size() == 1);
    if (cells && cells->Items().size() == 1) CHECK(IntList(cells->Items()[0].Find("cell_entries")) == (std::vector<int64_t>{0, 1, 2, 3}));
}

// A vanilla navmesh against the Bethesda masters' values (ground_truth.db, read only): Skyrim.esm NAVM 000E15.
const wchar_t* const kBethDir = L"C:\\projects\\creation-kit\\plugins\\";
const char* const kGroundTruth = "file:C:/skqe/data/test_assets/ground_truth/ground_truth.db?mode=ro";

std::string GtValue(sqlite3* db, const char* form, const char* path) {
    std::string out;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT value FROM ground_truth WHERE plugin='Skyrim.esm' AND record_type='NAVM' AND formid=? AND path=?", -1, &st, nullptr) != SQLITE_OK) return out;
    sqlite3_bind_text(st, 1, form, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, path, -1, SQLITE_STATIC);
    if (sqlite3_step(st) == SQLITE_ROW) out = reinterpret_cast<const char*>(sqlite3_column_text(st, 0));
    sqlite3_finalize(st);
    return out;
}

std::string HexBytesSpaced(const uint8_t* p, size_t n) {
    std::string s;
    char b[4];
    for (size_t i = 0; i < n; ++i) {
        snprintf(b, sizeof(b), "%02X", p[i]);
        s += (i ? " " : "") + std::string(b);
    }
    return s;
}

void TestNavDecodeVanilla() {
    std::filesystem::path skyrim = std::filesystem::path(kBethDir) / L"Skyrim.esm";
    sqlite3* db = nullptr;
    if (!std::filesystem::exists(skyrim) || sqlite3_open_v2(kGroundTruth, &db, SQLITE_OPEN_READONLY | SQLITE_OPEN_URI, nullptr) != SQLITE_OK) {
        printf("  (vanilla navmesh decode skipped: Skyrim.esm or ground_truth.db not found)\n");
        if (db) sqlite3_close(db);
        return;
    }
    std::string err;
    auto p = Plugin::Open(skyrim.wstring(), g_catalog, &err);
    CHECK(p != nullptr);
    const Record* rec = p ? p->Find(0x00000E15) : nullptr;
    CHECK(rec != nullptr);
    if (!rec) {
        sqlite3_close(db);
        return;
    }
    Value nv;
    for (const auto& fd : p->Fields(*rec))
        if (fd.sig == "NVNM") nv = fd.value;
    const char* form = "00000E15";
    CHECK(Num(nv.Find("vertex_count")) == 648 && Num(nv.Find("version")) == 12);
    const Value* verts = nv.Find("vertices");
    CHECK(verts && verts->Items().size() == 648);
    if (verts && verts->Items().size() == 648) {
        // The values in the database are the vertex's twelve bytes: the three floats put back give them.
        for (size_t i : {size_t(0), size_t(1), size_t(35), size_t(647)}) {
            const Value& v = verts->Items()[i];
            float c[3] = {static_cast<float>(Num(v.Find("x"))), static_cast<float>(Num(v.Find("y"))), static_cast<float>(Num(v.Find("z")))};
            std::string path = "NVNM - Geometry \\ Vertices \\ Vertex #" + std::to_string(i);
            std::string want = GtValue(db, form, path.c_str());
            CHECK(!want.empty() && HexBytesSpaced(reinterpret_cast<const uint8_t*>(c), 12) == want);
        }
        const Value& v0 = verts->Items()[0];  // 83 E4 CE 45 / C4 F4 A9 C5 / E4 8E 1E C5
        CHECK(std::fabs(Num(v0.Find("x")) - 6620.56396484375) < 1e-6);
    }
    const Value* tris = nv.Find("triangles");
    CHECK(tris && tris->Items().size() > 421);
    if (tris && tris->Items().size() > 421) {
        const Value& t = tris->Items()[0];  // 00 00 01 00 02 00 01 00 05 00 08 00 00 08 00 00
        CHECK(Num(t.Find("v0")) == 0 && Num(t.Find("v1")) == 1 && Num(t.Find("v2")) == 2);
        CHECK(Num(t.Find("n01")) == 1 && Num(t.Find("n12")) == 5 && Num(t.Find("n20")) == 8 && Num(t.Find("flags")) == 0x800);
    }
    const Value* links = nv.Find("edge_links");
    CHECK(links && !links->Items().empty());
    if (links && !links->Items().empty()) {
        CHECK(Num(links->Items()[0].Find("triangle")) == std::atof(GtValue(db, form, "NVNM - Geometry \\ Edge Links \\ Edge Link #0 \\ Triangle").c_str()));
        CHECK(Num(links->Items()[0].Find("triangle")) == 370 && Num(links->Items()[0].Find("type")) == 2);  // Ledge Down
    }
    const Value* doors = nv.Find("door_links");
    CHECK(doors && doors->Items().size() == 1);
    if (doors && doors->Items().size() == 1) CHECK(Num(doors->Items()[0].Find("triangle")) == 421);
    CHECK(Num(nv.Find("divisor")) == 12);
    auto closeTo = [&](const char* id, const char* path) {
        double want = std::atof(GtValue(db, form, path).c_str());
        return std::fabs(Num(nv.Find(id)) - want) < 1e-4;
    };
    CHECK(closeTo("grid_size_x", "NVNM - Geometry \\ Navmesh Grid \\ Grid Size \\ X"));
    CHECK(closeTo("grid_size_y", "NVNM - Geometry \\ Navmesh Grid \\ Grid Size \\ Y"));
    CHECK(closeTo("bounds_min_x", "NVNM - Geometry \\ Navmesh Grid \\ Navmesh Bounds \\ Min \\ X"));
    CHECK(closeTo("bounds_max_z", "NVNM - Geometry \\ Navmesh Grid \\ Navmesh Bounds \\ Max \\ Z"));
    const Value* cells = nv.Find("cells");
    CHECK(cells && cells->Items().size() == 144);
    if (cells && cells->Items().size() == 144) {
        std::vector<int64_t> e = IntList(cells->Items()[8].Find("cell_entries"));
        CHECK(!e.empty() && e[0] == 0x0295);  // Cell #8, Triangle #0 = 95 02
    }
    const Value* cover = nv.Find("cover_triangles");
    CHECK(cover && !cover->Items().empty() && Num(&cover->Items()[0]) == 1);  // Triangle #0 = 01 00
    sqlite3_close(db);
}

// Every NAVM of the Bethesda masters and the other 75 plugins of the corpus: the decoded values put back give the
// subrecord's bytes exactly (each value encoded into its own bytes; no byte outside a value).
void TestNavBethRoundTrip() {
    std::error_code ec;
    if (!std::filesystem::exists(kBethDir, ec)) {
        printf("  (Bethesda-80 NAVM round trip skipped: %ls not found)\n", kBethDir);
        return;
    }
    uint64_t plugins = 0, navms = 0, bad = 0, notDecoded = 0;
    std::string first;
    for (const auto& de : std::filesystem::directory_iterator(kBethDir)) {
        std::wstring ext = de.path().extension().wstring();
        if (ext != L".esm" && ext != L".esl" && ext != L".esp") continue;
        std::string err;
        auto p = Plugin::Open(de.path().wstring(), g_catalog, &err);
        if (!p) continue;
        ++plugins;
        for (const Record* r : p->OfType("NAVM")) {
            std::vector<Plugin::RawSub> subs;
            if (!p->RawSubrecords(*r, &subs)) continue;
            for (const auto& s : subs) {
                if (s.sig != "NVNM") continue;
                ++navms;
                const Pattern* pat = g_catalog.Find("NAVM", "NVNM");
                RecordContext rc("NAVM", r->formVersion, p->localized());
                const DecodeContext& ctx = rc.Next("NVNM", s.bytes.data(), s.bytes.size());
                std::vector<TraceLeaf> leaves;
                Value v;
                try {
                    v = TraceSubrecord(*pat, s.bytes.data(), s.bytes.size(), ctx, &leaves);
                } catch (...) {
                    ++notDecoded;
                    continue;
                }
                std::vector<uint8_t> out(s.bytes.size(), 0), cur = s.bytes;
                std::vector<char> owned(s.bytes.size(), 0);
                bool ok = true;
                for (const TraceLeaf& l : leaves) {
                    if (!l.pattern) continue;
                    std::vector<uint8_t> enc;
                    std::string e2;
                    if (!EncodeLeaf(*l.pattern, l.value, cur.data() + l.offset, l.size, false, &enc, &e2) || enc.size() != l.size ||
                        l.offset + l.size > out.size()) {
                        ok = false;
                        break;
                    }
                    std::memcpy(out.data() + l.offset, enc.data(), l.size);
                    for (size_t k = 0; k < l.size; ++k) owned[l.offset + k] = 1;
                }
                if (ok) ok = out == s.bytes && std::all_of(owned.begin(), owned.end(), [](char c) { return c != 0; });
                if (!ok) {
                    ++bad;
                    if (first.empty()) first = p->name() + " " + p->FormKey(r->formId);
                }
            }
        }
    }
    printf("  Bethesda-80 NAVM round trip: %llu plugins, %llu navmeshes, %llu differ, %llu not decoded %s\n", static_cast<unsigned long long>(plugins),
           static_cast<unsigned long long>(navms), static_cast<unsigned long long>(bad), static_cast<unsigned long long>(notDecoded), first.c_str());
    CHECK(plugins >= 5 && navms >= 19000);
    CHECK(bad == 0 && notDecoded == 0);
}

// --- ops -----------------------------------------------------------------------------------------

void TestNavMoveVertex() {
    Bytes in = FileOf(Grid());
    Fixture f(in);
    // Vertex 4 is used by t0, t1 and t3: it moves for all three (they hold its index).
    OpResult r = f.ed->Apply(Op(R"({"op":"move-vertex","form":"Test.esp:000800","index":4,"x":1100,"y":1050,"z":5})"));
    CHECK(r.ok);
    Bytes out = f.Out();
    CHECK(VertexIs(out, 4, 1100, 1050, 5));
    CHECK(VertexIs(out, 0, 0, 0, 0) && VertexIs(out, 1, 1000, 0, 0) && VertexIs(out, 3, 0, 1000, 0) && VertexIs(out, 5, 2000, 1000, 0));
    CHECK(out.size() == in.size() && CountDiffs(in, out) <= 12);  // nothing but the vertex's own floats
    CHECK(!r.changes.empty() && r.changes[0].what == "move-vertex");
    // The derived data it makes stale, by name.
    Value s = StaleOf(r);
    CHECK(IntList(s.Find("moved_vertices")) == (std::vector<int64_t>{4}));
    CHECK(IntList(s.Find("triangles")) == (std::vector<int64_t>{0, 1, 3}));
    const Value* grid = s.Find("grid");
    CHECK(grid && grid->Find("stale") && grid->Find("stale")->AsBool());
    const Value* doors = s.Find("door_links");  // t3 holds the door link
    CHECK(doors && doors->Items().size() == 1 && Num(doors->Items()[0].Find("triangle")) == 3);
    CHECK(doors && doors->Items().size() == 1 && doors->Items()[0].Find("door") && doors->Items()[0].Find("door")->AsString() == "Test.esp:000A00");
    const Value* links = s.Find("edge_links");  // the edge link sits on t2 edge 0 (v1 v2): not touched by v4
    CHECK(links && links->Items().empty());
    const Value* navi = s.Find("navi");
    CHECK(navi && navi->Find("navmesh") && navi->Find("navmesh")->AsString() == "Test.esp:000800");
    // Vertex 1 is used by t0, t2 and t3; t2's edge 0 (v1 v2) is an edge link: touched.
    r = f.ed->Apply(Op(R"({"op":"move-vertex","form":"Test.esp:000800","index":1,"x":1000,"y":20,"z":0})"));
    CHECK(r.ok);
    s = StaleOf(r);
    CHECK(IntList(s.Find("triangles")) == (std::vector<int64_t>{0, 2, 3}));
    links = s.Find("edge_links");
    CHECK(links && links->Items().size() == 1);
    if (links && links->Items().size() == 1) {
        const Value& l = links->Items()[0];
        CHECK(Num(l.Find("triangle")) == 2 && Num(l.Find("edge")) == 0 && Num(l.Find("link")) == 0 && Num(l.Find("target_triangle")) == 5);
        CHECK(l.Find("navmesh") && l.Find("navmesh")->AsString() == "Test.esp:000900");
    }
    CHECK(VertexIs(f.Out(), 1, 1000, 20, 0));
    // The same position again: nothing to do.
    Bytes before = f.Out();
    r = f.ed->Apply(Op(R"({"op":"move-vertex","form":"Test.esp:000800","index":1,"x":1000,"y":20,"z":0})"));
    CHECK(r.ok && !r.changes.empty() && r.changes[0].what == "unchanged" && Same(before, f.Out()));
    CHECK(StaleOf(r).Find("grid") == nullptr);
    // A vertex no triangle uses moves too (nothing is stale but the information entry).
    Mesh m = Grid();
    m.verts.push_back({3000, 3000, 0});
    Fixture g(FileOf(m));
    r = g.ed->Apply(Op(R"({"op":"move-vertex","form":"Test.esp:000800","index":6,"x":3100,"y":3000,"z":0})"));
    CHECK(r.ok && VertexIs(g.Out(), 6, 3100, 3000, 0));
    CHECK(IntList(StaleOf(r).Find("triangles")).empty());
    // Undo puts the last move back.
    CHECK(f.ed->Undo() && VertexIs(f.Out(), 1, 1000, 20, 0) == false);
}

void TestNavMoveVertexRefusals() {
    Bytes in = FileOf(Grid());
    Fixture f(in);
    auto refused = [&](const char* json, const char* code) {
        OpResult r = f.ed->Apply(Op(json));
        bool ok = !r.ok && r.code == code && Same(f.Out(), in);
        if (!ok) printf("  expected %s, got ok=%d %s: %s\n", code, r.ok ? 1 : 0, r.code.c_str(), r.message.c_str());
        return ok;
    };
    CHECK(refused(R"({"op":"move-vertex","form":"Test.esp:000800","index":6,"x":1,"y":1,"z":1})", "bad_index"));       // past the vertex count
    CHECK(refused(R"({"op":"move-vertex","form":"Test.esp:000800","index":-1,"x":1,"y":1,"z":1})", "bad_index"));
    CHECK(refused(R"({"op":"move-vertex","form":"Test.esp:000999","index":1,"x":1,"y":1,"z":1})", "not_found"));
    CHECK(refused(R"({"op":"move-vertex","form":"Test.esp:000800","index":1,"x":1,"y":1})", "bad_op"));                // no z
    CHECK(refused(R"({"op":"move-vertex","form":"Test.esp:000800","x":1,"y":1,"z":1})", "bad_op"));                    // no index
    CHECK(refused(R"({"op":"move-vertex","form":"Test.esp:000800","index":1,"x":1e39,"y":1,"z":1})", "bad_value"));   // not a float32
    CHECK(refused(R"({"op":"move-vertex","form":"Test.esp:000800","index":1,"x":"nan","y":1,"z":1})", "bad_value"));
    CHECK(refused(R"({"op":"move-vertex","form":"Test.esp:000800","index":1,"x":"inf","y":1,"z":1})", "bad_value"));
    // Degenerate: v4 onto v0 makes t1 (v0 v4 v3) a sliver with a repeated point; v4 onto the line v0-v1 makes t0 flat.
    CHECK(refused(R"({"op":"move-vertex","form":"Test.esp:000800","index":4,"x":0,"y":0,"z":0})", "degenerate_triangle"));
    CHECK(refused(R"({"op":"move-vertex","form":"Test.esp:000800","index":4,"x":500,"y":0,"z":0})", "degenerate_triangle"));
    // Outside the navmesh's cell (0, 0): a question; confirmed or forced it is written with a warning.
    CHECK(refused(R"({"op":"move-vertex","form":"Test.esp:000800","index":5,"x":5000,"y":1000,"z":0})", "cell_crossing"));
    CHECK(refused(R"({"op":"move-vertex","form":"Test.esp:000800","index":5,"x":2000,"y":-1,"z":0})", "cell_crossing"));
    OpResult r = f.ed->Apply(Op(R"({"op":"move-vertex","form":"Test.esp:000800","index":5,"x":5000,"y":1000,"z":0,"confirm":["cell_crossing"]})"));
    CHECK(r.ok && HasWarning(r, "cell") && VertexIs(f.Out(), 5, 5000, 1000, 0));
    // Force writes a degenerate triangle, with a warning.
    Fixture g(in);
    r = g.ed->Apply(Op(R"({"op":"move-vertex","form":"Test.esp:000800","index":4,"x":0,"y":0,"z":0,"force":true})"));
    CHECK(r.ok && HasWarning(r, "degenerate") && VertexIs(g.Out(), 4, 0, 0, 0));
    // The border of the cell is inside it.
    Fixture h(in);
    r = h.ed->Apply(Op(R"({"op":"move-vertex","form":"Test.esp:000800","index":5,"x":4096,"y":1000,"z":0})"));
    CHECK(r.ok && !HasWarning(r, "cell"));
    // A triangle that names a vertex past the count: the vertex it uses can't be judged, the op refuses.
    Mesh bad = Grid();
    bad.tris[1].v[2] = 9;
    Bytes badIn = FileOf(bad);
    Fixture b(badIn);
    r = b.ed->Apply(Op(R"({"op":"move-vertex","form":"Test.esp:000800","index":4,"x":1100,"y":1000,"z":0})"));
    CHECK(!r.ok && r.code == "bad_geometry" && Same(b.Out(), badIn));
    // Not a navmesh, no NVNM.
    Fixture w(SamplePlugin());
    r = w.ed->Apply(Op(R"({"op":"move-vertex","form":"Test.esp:000800","index":0,"x":1,"y":1,"z":1})"));
    CHECK(!r.ok && r.code == "bad_op");
}

void TestNavMoveEdge() {
    Bytes in = FileOf(Grid());
    Fixture f(in);
    // t0 edge 1 runs v1 -> v4. Both vertices are shared (t2, t3 use v1; t1, t3 use v4).
    OpResult r = f.ed->Apply(Op(R"({"op":"move-edge","form":"Test.esp:000800","triangle":0,"edge":1,"a":{"x":1100,"y":0,"z":2},"b":{"x":1100,"y":1000,"z":3}})"));
    CHECK(r.ok);
    Bytes out = f.Out();
    CHECK(VertexIs(out, 1, 1100, 0, 2) && VertexIs(out, 4, 1100, 1000, 3));
    CHECK(VertexIs(out, 0, 0, 0, 0) && VertexIs(out, 2, 2000, 0, 0) && VertexIs(out, 3, 0, 1000, 0) && VertexIs(out, 5, 2000, 1000, 0));
    CHECK(CountDiffs(in, out) <= 24);
    Value s = StaleOf(r);
    CHECK(IntList(s.Find("moved_vertices")) == (std::vector<int64_t>{1, 4}));
    CHECK(IntList(s.Find("triangles")) == (std::vector<int64_t>{0, 1, 2, 3}));
    const Value* links = s.Find("edge_links");
    CHECK(links && links->Items().size() == 1);
    const Value* doors = s.Find("door_links");
    CHECK(doors && doors->Items().size() == 1);
    // Edge 2 of t1 runs v3 -> v0; edge 0 of t2 runs v1 -> v2 (the edge-link edge): a is v1, b is v2.
    Fixture g(in);
    r = g.ed->Apply(Op(R"({"op":"move-edge","form":"Test.esp:000800","triangle":2,"edge":0,"a":{"x":1000,"y":10,"z":0},"b":{"x":2000,"y":10,"z":0}})"));
    CHECK(r.ok && VertexIs(g.Out(), 1, 1000, 10, 0) && VertexIs(g.Out(), 2, 2000, 10, 0));
    Value s2 = StaleOf(r);
    links = s2.Find("edge_links");
    CHECK(links && links->Items().size() == 1);
    // Refusals: the edge and triangle in range, the two ends apart, no degenerate triangle, the cell.
    auto refused = [&](const char* json, const char* code) {
        Fixture h(in);
        OpResult q = h.ed->Apply(Op(json));
        bool ok = !q.ok && q.code == code && Same(h.Out(), in);
        if (!ok) printf("  expected %s, got ok=%d %s: %s\n", code, q.ok ? 1 : 0, q.code.c_str(), q.message.c_str());
        return ok;
    };
    CHECK(refused(R"({"op":"move-edge","form":"Test.esp:000800","triangle":0,"edge":3,"a":{"x":0,"y":0,"z":0},"b":{"x":1,"y":0,"z":0}})", "bad_index"));
    CHECK(refused(R"({"op":"move-edge","form":"Test.esp:000800","triangle":4,"edge":0,"a":{"x":0,"y":0,"z":0},"b":{"x":1,"y":0,"z":0}})", "bad_index"));
    CHECK(refused(R"({"op":"move-edge","form":"Test.esp:000800","triangle":0,"edge":0,"a":{"x":0,"y":0},"b":{"x":1,"y":0,"z":0}})", "bad_op"));
    CHECK(refused(R"({"op":"move-edge","form":"Test.esp:000800","triangle":0,"edge":0,"b":{"x":1,"y":0,"z":0}})", "bad_op"));
    CHECK(refused(R"({"op":"move-edge","form":"Test.esp:000800","triangle":0,"edge":0,"a":{"x":5,"y":5,"z":0},"b":{"x":5,"y":5,"z":0}})", "degenerate_triangle"));  // both ends on one point
    CHECK(refused(R"({"op":"move-edge","form":"Test.esp:000800","triangle":0,"edge":0,"a":{"x":0,"y":0,"z":0},"b":{"x":1e39,"y":0,"z":0}})", "bad_value"));
    CHECK(refused(R"({"op":"move-edge","form":"Test.esp:000800","triangle":0,"edge":0,"a":{"x":-100,"y":0,"z":0},"b":{"x":1000,"y":0,"z":0}})", "cell_crossing"));
    // An edge whose two ends are one vertex index (a triangle that repeats a vertex) can't be set to two places.
    Mesh m = Grid();
    m.tris[1].v[2] = 0;
    Fixture d(FileOf(m));
    OpResult q = d.ed->Apply(Op(R"({"op":"move-edge","form":"Test.esp:000800","triangle":1,"edge":2,"a":{"x":0,"y":0,"z":0},"b":{"x":5,"y":0,"z":0}})"));
    CHECK(!q.ok && (q.code == "bad_geometry" || q.code == "degenerate_triangle"));
}

// The second navmesh: one triangle whose edge 0 (v0 v1) lies closeTo the east border of cell (0, 0), x = 4096.
Mesh Border() {
    Mesh m;
    m.verts = {{4090, 100, 10}, {4085, 900, 12}, {3000, 500, 11}};
    m.tris = {{{0, 1, 2}, {kNone, kNone, kNone}, 0}};
    m.divisor = 1;
    m.gsx = 1090;
    m.gsy = 800;
    m.bmin[0] = 3000, m.bmin[1] = 100, m.bmin[2] = 10;
    m.bmax[0] = 4090, m.bmax[1] = 900, m.bmax[2] = 12;
    m.cells = {{0}};
    return m;
}

void TestNavSnap() {
    Bytes in = FileOf(Border());
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"snap-edge-to-cell-border","form":"Test.esp:000800","triangle":0,"edge":0})"));
    CHECK(r.ok);
    Bytes out = f.Out();
    // Both ends onto x = 4096; y and z stay.
    CHECK(VertexIs(out, 0, 4096, 100, 10) && VertexIs(out, 1, 4096, 900, 12) && VertexIs(out, 2, 3000, 500, 11));
    CHECK(!r.changes.empty() && r.changes[0].what == "snap-edge-to-cell-border");
    CHECK(IntList(StaleOf(r).Find("moved_vertices")) == (std::vector<int64_t>{0, 1}));
    // Already on the line: nothing to do.
    Bytes before = f.Out();
    r = f.ed->Apply(Op(R"({"op":"snap-edge-to-cell-border","form":"Test.esp:000800","triangle":0,"edge":0})"));
    CHECK(r.ok && !r.changes.empty() && r.changes[0].what == "unchanged" && Same(before, f.Out()));
    // The west side: x closeTo 0 snaps to 0; a south edge snaps y.
    Mesh w;
    w.verts = {{6, 100, 0}, {3, 900, 0}, {1000, 500, 0}, {100, 5, 0}, {900, 8, 0}};
    w.tris = {{{1, 0, 2}, {kNone, kNone, kNone}, 0}, {{3, 4, 2}, {kNone, kNone, kNone}, 0}};
    w.divisor = 1;
    w.gsx = 1000, w.gsy = 900;
    w.bmin[0] = 3, w.bmin[1] = 5, w.bmax[0] = 1000, w.bmax[1] = 900;
    w.cells = {{0, 1}};
    Fixture g(FileOf(w));
    r = g.ed->Apply(Op(R"({"op":"snap-edge-to-cell-border","form":"Test.esp:000800","triangle":0,"edge":0})"));
    CHECK(r.ok && VertexIs(g.Out(), 1, 0, 900, 0) && VertexIs(g.Out(), 0, 0, 100, 0));
    r = g.ed->Apply(Op(R"({"op":"snap-edge-to-cell-border","form":"Test.esp:000800","triangle":1,"edge":0})"));
    CHECK(r.ok && VertexIs(g.Out(), 3, 100, 0, 0) && VertexIs(g.Out(), 4, 900, 0, 0));
    // Refusals.
    auto refused = [&](const Bytes& file, const char* json, const char* code) {
        Fixture h(file);
        OpResult q = h.ed->Apply(Op(json));
        bool ok = !q.ok && q.code == code && Same(h.Out(), file);
        if (!ok) printf("  expected %s, got ok=%d %s: %s\n", code, q.ok ? 1 : 0, q.code.c_str(), q.message.c_str());
        return ok;
    };
    // Edge 1 (v1 v2) is no border edge: far from every cell line.
    CHECK(refused(in, R"({"op":"snap-edge-to-cell-border","form":"Test.esp:000800","triangle":0,"edge":1})", "too_far"));
    CHECK(refused(in, R"({"op":"snap-edge-to-cell-border","form":"Test.esp:000800","triangle":0,"edge":3})", "bad_index"));
    CHECK(refused(in, R"({"op":"snap-edge-to-cell-border","form":"Test.esp:000800","triangle":1,"edge":0})", "bad_index"));
    // A linked edge is not open: it is a portal or a neighbour already.
    Mesh linked = Border();
    linked.tris[0].n[0] = 0;
    linked.tris[0].word = 1;
    linked.links = {{0, 0x01000900, 2}};
    CHECK(refused(FileOf(linked), R"({"op":"snap-edge-to-cell-border","form":"Test.esp:000800","triangle":0,"edge":0})", "edge_not_open"));
    Mesh inner = Border();
    inner.tris[0].n[0] = 0;  // the slot names a neighbour triangle in this navmesh
    CHECK(refused(FileOf(inner), R"({"op":"snap-edge-to-cell-border","form":"Test.esp:000800","triangle":0,"edge":0})", "edge_not_open"));
    // An interior navmesh has no cell lines.
    Mesh in2 = Border();
    in2.world = 0;
    CHECK(refused(FileOf(in2), R"({"op":"snap-edge-to-cell-border","form":"Test.esp:000800","triangle":0,"edge":0})", "not_exterior"));
    // Snapping that would flatten a triangle: the other end of the edge is already on the line next to a third point.
    Mesh flat = Border();
    flat.verts = {{4090, 100, 10}, {4090, 900, 12}, {4096, 500, 11}};  // the third point is on the line the edge snaps to
    CHECK(refused(FileOf(flat), R"({"op":"snap-edge-to-cell-border","form":"Test.esp:000800","triangle":0,"edge":0})", "degenerate_triangle"));
    // A neighbour triangle shares the vertices: they move for it too.
    Mesh shared = Border();
    shared.verts.push_back({3500, 900, 12});
    shared.tris.push_back({{1, 3, 2}, {kNone, kNone, kNone}, 0});
    shared.cells = {{0, 1}};
    Fixture s(FileOf(shared));
    r = s.ed->Apply(Op(R"({"op":"snap-edge-to-cell-border","form":"Test.esp:000800","triangle":0,"edge":0})"));
    CHECK(r.ok && IntList(StaleOf(r).Find("triangles")) == (std::vector<int64_t>{0, 1}));
}

void TestNavInteriorMove() {
    Mesh m = Grid();
    m.world = 0;  // an interior navmesh: no cell bounds to keep
    Fixture f(FileOf(m));
    OpResult r = f.ed->Apply(Op(R"({"op":"move-vertex","form":"Test.esp:000800","index":5,"x":90000,"y":-90000,"z":0})"));
    CHECK(r.ok && !HasWarning(r, "cell") && VertexIs(f.Out(), 5, 90000, -90000, 0));
}

// The stale report in the CLI's JSON, and the ops through the command line.
void TestNavCli() {
    auto temp = TestTemp() / L"skqeedit_navgeom";
    std::filesystem::create_directories(temp);
    WriteBytes(temp / L"Test.esp", FileOf(Grid()));
    auto q = [](const std::filesystem::path& p) { return L"\"" + p.wstring() + L"\""; };
    Value v = RunJson(L"move-vertex " + q(temp / L"Test.esp") + L" --form Test.esp:000800 --index 4 --x 1100 --y 1050 --z 5 --out " + q(temp / L"Out.esp"));
    CHECK(v.Find("ok") && v.Find("ok")->AsBool());
    const Value* results = v.Find("results");
    const Value* s = results && results->kind() == Value::Kind::List && !results->Items().empty() ? results->Items()[0].Find("stale") : nullptr;
    CHECK(s && s->Find("grid") && s->Find("navi"));
    Bytes out = ReadBytes(temp / L"Out.esp");
    CHECK(VertexIs(out, 4, 1100, 1050, 5));
    v = RunJson(L"move-edge " + q(temp / L"Test.esp") + L" --form Test.esp:000800 --triangle 0 --edge 1 --a {\\\"x\\\":1100,\\\"y\\\":0,\\\"z\\\":0} --b {\\\"x\\\":1100,\\\"y\\\":1000,\\\"z\\\":0} --out " + q(temp / L"Out2.esp"));
    CHECK(v.Find("ok") && v.Find("ok")->AsBool());
    CHECK(VertexIs(ReadBytes(temp / L"Out2.esp"), 1, 1100, 0, 0));
    WriteBytes(temp / L"Test.esp", FileOf(Border()));
    v = RunJson(L"snap-edge-to-cell-border " + q(temp / L"Test.esp") + L" --form Test.esp:000800 --triangle 0 --edge 0 --out " + q(temp / L"Out3.esp"));
    CHECK(v.Find("ok") && v.Find("ok")->AsBool());
    CHECK(VertexIs(ReadBytes(temp / L"Out3.esp"), 0, 4096, 100, 10));
    // ops lists them.
    CHECK(Has(RunMenu(L"ops", "").out, "move-edge") && Has(RunMenu(L"ops", "").out, "snap-edge-to-cell-border"));
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
}

// --- validation rules ----------------------------------------------------------------------------

size_t NavRule(const Bytes& file, const char* id, std::string* severity = nullptr) {
    CheckReport r = validation_tests::Validate(file, {id});
    size_t n = 0;
    for (const auto& f : r.findings) {
        if (f.code != id) continue;
        ++n;
        if (severity) *severity = f.severity;
    }
    return n;
}

void TestNavRules() {
    std::string sev;
    // The sound test mesh breaks no rule.
    for (const char* id : {"C-NAVM-002", "C-NAVM-003", "C-NAVM-004", "C-NAVM-005", "C-NAVM-006", "C-NAVM-012", "C-NAVM-013", "C-NAVM-014", "C-NAVM-015", "C-NAVM-016"}) {
        CHECK(NavRule(FileOf(Grid()), id) == 0);
    }
    // A triangle vertex index at or past the vertex count (the count itself is past the end).
    Mesh m = Grid();
    m.tris[2].v[1] = 6;
    CHECK(NavRule(FileOf(m), "C-NAVM-002", &sev) == 1 && sev == "error");
    m = Grid();
    m.tris[0].v[0] = 5;  // the last vertex: in range
    CHECK(NavRule(FileOf(m), "C-NAVM-002") == 0);
    // An edge-link index (link bit set) at or past the link count: a crash in the game, so an error.
    m = Grid();
    m.tris[2].n[0] = 1;  // one link only
    CHECK(NavRule(FileOf(m), "C-NAVM-003", &sev) == 1 && sev == "error");
    m = Grid();
    m.tris[0].n[0] = 7;  // a neighbour triangle past the triangle count
    CHECK(NavRule(FileOf(m), "C-NAVM-003", &sev) == 1 && sev == "error");
    // A door link triangle past the triangle count.
    m = Grid();
    m.doors[0].tri = 4;
    CHECK(NavRule(FileOf(m), "C-NAVM-004", &sev) == 1 && sev == "error");
    m.doors[0].tri = 3;
    CHECK(NavRule(FileOf(m), "C-NAVM-004") == 0);
    // Cover triangles and grid entries past the triangle count.
    m = Grid();
    m.cover = {1, 4};
    CHECK(NavRule(FileOf(m), "C-NAVM-005", &sev) == 1 && sev == "error");
    m = Grid();
    m.cells = {{0, 1, 2, 9}};
    CHECK(NavRule(FileOf(m), "C-NAVM-006", &sev) == 1 && sev == "error");
    // NaN and infinite vertices (any one of x, y, z): one finding per vertex. A warning: no crash is known.
    m = Grid();
    m.verts[3][1] = std::nanf("");
    m.verts[5][0] = INFINITY;
    m.verts[5][2] = -INFINITY;
    CHECK(NavRule(FileOf(m), "C-NAVM-012", &sev) == 2 && sev == "warning");
    // Degenerate triangles: a repeated vertex index (a warning), and three points on one line or on one point (info: the
    // Bethesda masters hold hundreds of flat triangles).
    m = Grid();
    m.tris[1].v[2] = 0;  // v0 v4 v0
    CHECK(NavRule(FileOf(m), "C-NAVM-013", &sev) == 1 && sev == "warning");
    m = Grid();
    m.verts[4] = {500, 0, 0};  // t0 (v0 v1 v4) lies on one line; t1 and t3 are thin but not flat
    CHECK(NavRule(FileOf(m), "C-NAVM-016", &sev) == 1 && sev == "info");
    CHECK(NavRule(FileOf(m), "C-NAVM-013") == 0);
    m = Grid();
    m.verts[4] = m.verts[0];  // two vertices on one point: t0 and t1 are flat
    CHECK(NavRule(FileOf(m), "C-NAVM-016") == 2);
    // Grid counts: divisor squared cells (divisor 1: one; 2: four) and a divisor of 0 only for a navmesh without triangles.
    m = Grid();
    m.divisor = 2;  // one cell where four belong
    CHECK(NavRule(FileOf(m), "C-NAVM-014", &sev) == 1 && sev == "error");
    m.cells = {{0, 1}, {2}, {3}, {}};
    CHECK(NavRule(FileOf(m), "C-NAVM-014") == 0);
    m = Grid();
    m.cells = {{0, 1, 2, 3}, {}};  // two cells for divisor 1
    CHECK(NavRule(FileOf(m), "C-NAVM-014") == 1);
    m = Grid();
    m.divisor = 0;
    m.cells.clear();
    CHECK(NavRule(FileOf(m), "C-NAVM-015", &sev) == 1 && sev == "error");  // triangles and no grid
    m.tris.clear();
    m.doors.clear();
    m.links.clear();
    m.bmax[0] = m.bmax[1] = m.bmax[2] = 0;
    m.verts.clear();
    CHECK(NavRule(FileOf(m), "C-NAVM-015") == 0);  // the empty navmesh has no grid
    // The rules are in the shipped rule file, placed on the catalogue.
    for (const char* id : {"C-NAVM-012", "C-NAVM-013", "C-NAVM-014", "C-NAVM-015", "C-NAVM-016"}) CHECK(validation_tests::ShippedRules().Find(id) != nullptr);
}

// Real data: the error rules are quiet on every navmesh of Update.esm.
void TestNavRulesVanillaQuiet() {
    std::filesystem::path skyrim = std::filesystem::path(kBethDir) / L"Update.esm";
    if (!std::filesystem::exists(skyrim)) return;
    std::ifstream in(skyrim, std::ios::binary);
    Bytes file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CheckOptions o;
    o.validation.rules = &validation_tests::ShippedRules();
    o.validation.lowest = 0;  // errors only
    o.validation.only = {"C-NAVM-*"};
    CheckReport r = CheckBytes(file.data(), file.size(), "Update.esm", g_data, o);
    size_t navmErrors = 0;
    for (const auto& f : r.findings)
        if (f.code.rfind("C-NAVM-", 0) == 0) ++navmErrors;
    CHECK(navmErrors == 0);
}

void RunNavGeometryTests() {
    TestNavDecodeShape();
    TestNavDecodeVanilla();
    TestNavBethRoundTrip();
    TestNavMoveVertex();
    TestNavMoveVertexRefusals();
    TestNavMoveEdge();
    TestNavSnap();
    TestNavInteriorMove();
    TestNavCli();
    TestNavRules();
    TestNavRulesVanillaQuiet();
}

}  // namespace navgeom_tests
