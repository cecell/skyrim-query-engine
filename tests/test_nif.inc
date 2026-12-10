// NIF library (nif-ffi) tests, included from test_edit.cpp.
//
//   - Always, when NIF support is built: every export of the library on a small embedded mesh, including its
//     error paths (nif_smoke_tests).
//   - When SKQE_GAME_DATA names the game's Data folder: the vanilla meshes in its archives, read only. A sample by
//     default (every 40th mesh); the whole set with SKQE_NIF_FULL=1. With SKQE_NIF_RESULTS=<folder> the tables are
//     written there (see RunNifVanillaTests).
// Without NIF support, or without the Data folder, the tests say so and are skipped.
namespace nif_tests {

using namespace skqe::nif;

// A 64-unit cube: root node "Root", one BSTriShape "S", 8 vertices, no textures (SE, BS version 100).
static const uint8_t kCubeNif[] = {
    71, 97, 109, 101, 98, 114, 121, 111, 32, 70, 105, 108, 101, 32, 70, 111,
    114, 109, 97, 116, 44, 32, 86, 101, 114, 115, 105, 111, 110, 32, 50, 48,
    46, 50, 46, 48, 46, 55, 10, 7, 0, 2, 20, 1, 12, 0, 0, 0,
    2, 0, 0, 0, 100, 0, 0, 0, 0, 0, 0, 2, 0, 6, 0, 0,
    0, 78, 105, 78, 111, 100, 101, 10, 0, 0, 0, 66, 83, 84, 114, 105,
    83, 104, 97, 112, 101, 0, 0, 1, 0, 84, 0, 0, 0, 60, 1, 0,
    0, 2, 0, 0, 0, 4, 0, 0, 0, 4, 0, 0, 0, 82, 111, 111,
    116, 1, 0, 0, 0, 83, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 255, 255, 255, 255, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 128, 63, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 128, 63, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 128, 63, 0, 0, 128, 63, 255, 255,
    255, 255, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1, 0,
    0, 0, 0, 0, 0, 0, 255, 255, 255, 255, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 128, 63, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 128, 63, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 128, 63, 0, 0,
    128, 63, 255, 255, 255, 255, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
    255, 255, 4, 0, 0, 0, 0, 16, 0, 0, 12, 0, 8, 0, 200, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 128, 66, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 128, 66, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 128, 66, 0, 0, 128, 66, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 128, 66, 0, 0,
    0, 0, 0, 0, 128, 66, 0, 0, 0, 0, 0, 0, 128, 66, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 128, 66, 0, 0, 128, 66, 0, 0,
    0, 0, 0, 0, 128, 66, 0, 0, 128, 66, 0, 0, 128, 66, 0, 0,
    0, 0, 0, 0, 1, 0, 3, 0, 0, 0, 3, 0, 2, 0, 4, 0,
    6, 0, 7, 0, 4, 0, 7, 0, 5, 0, 0, 0, 4, 0, 5, 0,
    0, 0, 5, 0, 1, 0, 2, 0, 3, 0, 7, 0, 2, 0, 7, 0,
    6, 0, 0, 0, 2, 0, 6, 0, 0, 0, 6, 0, 4, 0, 1, 0,
    5, 0, 7, 0, 1, 0, 7, 0, 3, 0,
};

// A mesh with a texture set, built here from the cube above: the cube's two blocks (a root node and a BSTriShape) plus a
// BSLightingShaderProperty and a BSShaderTextureSet that the shape now names. Slot 0 is textures\test\plate_d.dds, slot 1
// textures\test\plate_n.dds, the other seven slots are empty. Nothing in it comes from a game file. The wrapper's typed
// results are tested on texture sets with it, not only on a mesh without any.
std::vector<uint8_t> MakeTexturedCube() {
    auto u32 = [](std::vector<uint8_t>* b, uint32_t v) {
        for (int i = 0; i < 4; ++i) b->push_back(static_cast<uint8_t>(v >> (8 * i)));
    };
    auto f32 = [&](std::vector<uint8_t>* b, float f) {
        uint32_t v;
        memcpy(&v, &f, 4);
        u32(b, v);
    };
    auto sized = [&](std::vector<uint8_t>* b, const std::string& s) {
        u32(b, static_cast<uint32_t>(s.size()));
        b->insert(b->end(), s.begin(), s.end());
    };
    // The cube's blocks: header 122 bytes, then the node (84 bytes) and the shape (316 bytes).
    std::vector<uint8_t> node(kCubeNif + 122, kCubeNif + 206), shape(kCubeNif + 206, kCubeNif + 522);
    const uint32_t kShaderBlock = 2, kSetBlock = 3;
    for (int i = 0; i < 4; ++i) shape[92 + i] = static_cast<uint8_t>(kShaderBlock >> (8 * i));  // the shape's shader property
    std::vector<uint8_t> shader;                                                              // BSLightingShaderProperty
    u32(&shader, 0);                                                                          // shader type: default
    u32(&shader, 0xFFFFFFFFu);                                                                // name: none
    u32(&shader, 0);                                                                          // extra data
    u32(&shader, 0xFFFFFFFFu);                                                                // controller
    u32(&shader, 0x80000000u);                                                                // shader flags 1
    u32(&shader, 0x00000001u);                                                                // shader flags 2
    f32(&shader, 0), f32(&shader, 0), f32(&shader, 1), f32(&shader, 1);                       // UV offset and scale
    u32(&shader, kSetBlock);                                                                  // texture set
    f32(&shader, 0), f32(&shader, 0), f32(&shader, 0), f32(&shader, 1);                       // emissive colour and multiple
    u32(&shader, 0xFFFFFFFFu);                                                                // root material: none
    u32(&shader, 3);                                                                          // texture clamp mode
    f32(&shader, 1), f32(&shader, 0), f32(&shader, 80);                                       // alpha, refraction, glossiness
    f32(&shader, 1), f32(&shader, 1), f32(&shader, 1), f32(&shader, 1);                       // specular colour and strength
    f32(&shader, 0), f32(&shader, 0);                                                         // lighting effects
    std::vector<uint8_t> set;                                                                 // BSShaderTextureSet
    u32(&set, 9);
    for (int k = 0; k < 9; ++k) sized(&set, k == 0 ? "textures\\test\\plate_d.dds" : k == 1 ? "textures\\test\\plate_n.dds" : "");
    const char* types[] = {"NiNode", "BSTriShape", "BSLightingShaderProperty", "BSShaderTextureSet"};
    std::vector<uint8_t> out;
    const std::string line = "Gamebryo File Format, Version 20.2.0.7\n";
    out.insert(out.end(), line.begin(), line.end());
    u32(&out, 0x14020007);
    out.push_back(1);  // little endian
    u32(&out, 12);     // user version
    u32(&out, 4);      // blocks
    u32(&out, 100);    // BS version: SE
    out.push_back(0), out.push_back(0), out.push_back(0);  // author, process script, export script
    out.push_back(4), out.push_back(0);                    // block types
    for (const char* t : types) sized(&out, t);
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(i)), out.push_back(0);  // each block its own type
    u32(&out, static_cast<uint32_t>(node.size()));
    u32(&out, static_cast<uint32_t>(shape.size()));
    u32(&out, static_cast<uint32_t>(shader.size()));
    u32(&out, static_cast<uint32_t>(set.size()));
    u32(&out, 2);  // strings: the cube's "Root" and "S"
    u32(&out, 4);
    sized(&out, "Root");
    sized(&out, "S");
    u32(&out, 0);  // groups
    for (const auto* blk : {&node, &shape, &shader, &set}) out.insert(out.end(), blk->begin(), blk->end());
    return out;
}

// ---- helpers ------------------------------------------------------------------------------------------------------

std::string NarrowW(const std::wstring& w) {
    return platform::ToUtf8(w);
}

std::string LowerA(std::string s) {
    for (auto& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string CsvQ(const std::string& s) {
    if (s.find_first_of(",\"\r\n") == std::string::npos) return s;
    std::string o = "\"";
    for (char c : s) {
        if (c == '"') o += '"';
        o += c;
    }
    return o + "\"";
}

// Runs fn(i) for i in [0, n) on several threads. fn must be safe to call concurrently.
template <class Fn>
void ParallelFor(size_t n, Fn fn) {
    unsigned t = std::min(8u, std::max(1u, std::thread::hardware_concurrency()));
    std::atomic<size_t> next{0};
    std::vector<std::thread> threads;
    for (unsigned k = 0; k < t; ++k) {
        threads.emplace_back([&] {
            for (size_t i; (i = next.fetch_add(1)) < n;) fn(i);
        });
    }
    for (auto& th : threads) th.join();
}

bool FloatNear(float a, float b, float tol = 0.01f) { return std::fabs(a - b) <= tol; }

// ---- smoke: every export, error paths too ---------------------------------------------------------------------------

#ifdef SKQE_NIF_FFI
bool Has(const char* s, const char* needle) { return s && strstr(s, needle) != nullptr; }
#endif


// The typed results (NifBounds, NifTextures, NifReplaceStrings) on a mesh that has texture sets: a mistyped key name in
// the wrapper would give empty fields, so every field is compared with what the mesh holds.
void TestNifTypedWrappers() {
    if (!Built()) return;
    const std::vector<uint8_t> mesh = MakeTexturedCube();
    std::vector<ShapeTextures> tx;
    Error e = NifTextures(mesh, &tx);
    CHECK(e.ok() && tx.size() == 1);
    if (!e.ok() || tx.size() != 1) return;  // the rest indexes into it
    {
        const ShapeTextures& s = tx[0];
        CHECK(s.shapeName == "S" && s.shapeType == "BSTriShape" && s.shapeBlock == 1);
        CHECK(s.shaderType == "BSLightingShaderProperty");
        CHECK(s.materialPath.empty() && s.effectSource.empty());
        CHECK(s.slots.size() == 9);
        for (size_t k = 0; k < s.slots.size() && k < 9; ++k) {
            CHECK(s.slots[k].first == static_cast<int>(k));
            if (k == 0) CHECK(s.slots[k].second == "textures\\test\\plate_d.dds");
            else if (k == 1) CHECK(s.slots[k].second == "textures\\test\\plate_n.dds");
            else CHECK(s.slots[k].second.empty());
        }
    }
    Bounds b;
    e = NifBounds(mesh, &b);
    CHECK(e.ok() && b.aabb.valid && b.visibleOnly.valid && b.rootApplied.valid && b.skipped.empty());
    CHECK(b.shapes.size() == 1);
    if (b.shapes.size() == 1) {
        const ShapeBox& s = b.shapes[0];
        CHECK(s.block == 1 && s.name == "S" && s.type == "BSTriShape" && s.placement == "node_chain");
        CHECK(!s.hidden && !s.skinned && s.vertices == 8 && s.box.valid);
    }
    for (int k = 0; k < 3; ++k) CHECK(FloatNear(b.aabb.max[k] - b.aabb.min[k], 64.0f));  // the cube: 64 units a side
    // Replace: the texture set names plate_d.dds once; the report counts it, the result reads back, the inverse restores it.
    std::vector<uint8_t> out, back;
    ReplaceReport rep;
    e = NifReplaceStrings(mesh.data(), mesh.size(), {{"TEXTURES\\TEST\\plate_D.DDS", "textures\\test\\crate_d.dds"}}, &out, &rep);
    CHECK(e.ok() && rep.replaced == 1 && rep.refused == 0 && rep.skippedBlocks == 0);
    if (!e.ok()) return;
    CHECK(rep.json.find("\"replaced_count\":1") != std::string::npos);
    CHECK(out.size() == mesh.size());  // plate -> crate: the same length
    e = NifTextures(out, &tx);
    CHECK(e.ok() && tx.size() == 1);
    if (!e.ok() || tx.size() != 1) return;
    CHECK(tx[0].slots[0].second == "textures\\test\\crate_d.dds" && tx[0].slots[1].second == "textures\\test\\plate_n.dds");
    e = NifReplaceStrings(out.data(), out.size(), {{"textures\\test\\crate_d.dds", "textures\\test\\plate_d.dds"}}, &back, &rep);
    CHECK(e.ok() && back == mesh && rep.replaced == 1);
    // A longer name changes the size by the difference.
    e = NifReplaceStrings(mesh.data(), mesh.size(), {{"textures\\test\\plate_n.dds", "textures\\test\\plate_n2.dds"}}, &out, &rep);
    CHECK(e.ok() && rep.replaced == 1 && out.size() == mesh.size() + 1);
    // A header string (the shape's name) is one replacement.
    e = NifReplaceStrings(mesh.data(), mesh.size(), {{"s", "Renamed"}}, &out, &rep);
    CHECK(e.ok() && rep.replaced == 1 && out.size() == mesh.size() + 6);
    e = NifBounds(out, &b);
    CHECK(e.ok() && b.shapes.size() == 1 && b.shapes[0].name == "Renamed");
    // A call that fails leaves no stale report or output behind.
    rep.replaced = 77;
    rep.json = "stale";
    out.assign(3, 1);
    e = NifReplaceStringsJson(mesh.data(), mesh.size(), "[1]", &out, &rep);
    CHECK(e.code == kInvalidMap && out.empty() && rep.replaced == 0 && rep.json.empty());
    std::string js = "stale";
    CHECK(!Inspect(mesh.data(), 5, kWhatHeader, &js).ok() && js.empty());
}

void TestNifSmoke() {
    if (!Built()) {
        SKIP_TEST("NIF smoke tests skipped: NIF support not built");
        return;
    }
    const std::vector<uint8_t> cube(kCubeNif, kCubeNif + sizeof kCubeNif);
    CHECK(LibraryVersion() == "nif-ffi 1.5.0");
#ifdef SKQE_NIF_FFI
    CHECK(LibraryVersion() == NIF_API_VERSION);  // the header the code was built against and the library agree
#endif
    CHECK(strlen(PinnedCommit()) == 40);
    CHECK(VersionLine().find("nif-ffi 1.5.0") != std::string::npos);

    // nif_inspect: every section, as JSON
    std::string json;
    Error e = Inspect(cube, kWhatAll, &json);
    CHECK(e.ok());
    for (const char* key : {"\"header\"", "\"bounds\"", "\"textures\"", "\"strings\"", "\"skin\"", "\"extra_data\"", "\"collision\""})
        CHECK(json.find(key) != std::string::npos);
    Value root;
    e = InspectValue(cube.data(), cube.size(), kWhatHeader, &root);
    CHECK(e.ok());
    const Value* header = root.Find("header");
    CHECK(header && header->Find("engine") && header->Find("engine")->AsString() == "SE");
    CHECK(header && header->Find("bs_version") && header->Find("bs_version")->AsInt() == 100);
    CHECK(header && header->Find("root_block_type") && header->Find("root_block_type")->AsString() == "NiNode");

    // bounds: a 64-unit cube centred on the origin
    Bounds b;
    e = NifBounds(cube, &b);
    CHECK(e.ok() && b.aabb.valid && b.visibleOnly.valid && b.rootApplied.valid);
    for (int i = 0; i < 3; ++i) CHECK(FloatNear(b.aabb.max[i] - b.aabb.min[i], 64.0f));
    CHECK(b.shapes.size() == 1 && b.shapes[0].name == "S" && b.shapes[0].vertices == 8);
    CHECK(b.skipped.empty());
    CHECK(b.activeBranchOnly.valid && b.switchNodes == 0 && b.shapes[0].activeBranch);  // no switch node: the active branch is everything
    for (int i = 0; i < 3; ++i) CHECK(b.activeBranchOnly.min[i] == b.aabb.min[i] && b.activeBranchOnly.max[i] == b.aabb.max[i]);

    // textures: one shape, no texture set
    std::vector<ShapeTextures> tx;
    e = NifTextures(cube, &tx);
    CHECK(e.ok() && tx.size() == 1 && tx[0].shapeName == "S");
    size_t named = 0;
    for (const auto& s : tx[0].slots) named += s.second.empty() ? 0 : 1;
    CHECK(named == 0 && tx[0].effectSource.empty() && tx[0].materialPath.empty());

    // inspect error paths
    CHECK(Inspect(cube, 0, &json).code == kInvalidArg);
    CHECK(Inspect(cube, 0x80000000u, &json).code == kUnsupportedFlags);
    CHECK(Inspect(nullptr, 0, kWhatHeader, &json).code == kInvalidArg);
    const uint8_t junk[16] = {1, 2, 3};
    CHECK(Inspect(junk, sizeof junk, kWhatHeader, &json).code == kParse);
    e = Inspect(cube.data(), 300, kWhatAll, &json);  // truncated
    CHECK(e.code == kParse && !e.message.empty());
    CHECK(e.Describe().rfind("parse: ", 0) == 0);
    {  // a version the library does not read: 20.0.0.5, and an older and a newer BS version
        std::vector<uint8_t> v = cube;
        v[39] = 5, v[40] = 0, v[41] = 0, v[42] = 0x14;
        e = Inspect(v, kWhatAll, &json);
        CHECK(e.code == kUnsupportedFormat && !e.message.empty());
        CHECK(NifBounds(v, &b).code == kUnsupportedFormat);
        v = cube;
        v[52] = 130;
        e = Inspect(v, kWhatHeader, &json);
        CHECK(e.code == kUnsupportedFormat && e.message.find("130") != std::string::npos);
    }
    {  // a flipped byte somewhere never crashes: any answer is an answer
        int answers = 0;
        for (size_t i = 0; i < cube.size(); ++i) {
            std::vector<uint8_t> v = cube;
            v[i] ^= 0xFF;
            Inspect(v, kWhatAll, &json);
            ++answers;
        }
        CHECK(answers == static_cast<int>(cube.size()));
        for (size_t cut = 1; cut < cube.size(); cut += 7) {  // every truncation is a parse error, not a crash
            e = Inspect(cube.data(), cut, kWhatAll, &json);
            CHECK(e.code == kParse || e.code == kUnsupportedFormat);
        }
    }

    // replace strings: the shape's name, then back
    std::vector<uint8_t> out, back;
    ReplaceReport rep;
    e = NifReplaceStrings(cube.data(), cube.size(), {{"S", "ShapeRenamed"}}, &out, &rep);
    CHECK(e.ok() && out.size() == cube.size() + 11 && rep.replaced >= 1);
    e = NifBounds(out, &b);
    CHECK(e.ok() && b.shapes.size() == 1 && b.shapes[0].name == "ShapeRenamed");
    e = NifReplaceStrings(out.data(), out.size(), {{"shaperenamed", "S"}}, &back, &rep);  // ASCII case-insensitive
    CHECK(e.ok() && back == cube);
    e = NifReplaceStrings(cube.data(), cube.size(), {}, &out, &rep);  // nothing to do: identical bytes
    CHECK(e.ok() && out == cube && rep.replaced == 0);
    e = NifReplaceStrings(cube.data(), cube.size(), {{"no such string", "x"}}, &out, &rep);
    CHECK(e.ok() && out == cube && rep.replaced == 0);
    // replace error paths
    for (const char* bad : {"[\"S\"]", "{\"S\": 1}", "not json", "{\"\": \"x\"}", "{\"S\": \"a\", \"s\": \"b\"}"}) {
        e = NifReplaceStringsJson(cube.data(), cube.size(), bad, &out, nullptr);
        CHECK(e.code == kInvalidMap && out.empty());
    }
    e = NifReplaceStrings(cube.data(), cube.size(), {{"S", "\xE4\xB8\xAD"}}, &out, nullptr);  // a character Windows-1252 lacks
    CHECK(e.code == kNotRepresentable && out.empty());
    e = NifReplaceStrings(junk, sizeof junk, {{"S", "T"}}, &out, nullptr);
    CHECK(e.code == kParse && out.empty());
    e = NifReplaceStrings(cube.data(), 300, {{"S", "T"}}, &out, nullptr);
    CHECK(e.code == kParse && out.empty());
    {
        std::vector<uint8_t> v = cube;
        v[39] = 5, v[40] = 0, v[41] = 0, v[42] = 0x14;
        e = NifReplaceStrings(v.data(), v.size(), {{"S", "T"}}, &out, nullptr);
        CHECK(e.code == kUnsupportedFormat && out.empty());
    }

#ifdef SKQE_NIF_FFI
    // The two exports the wrapper does not carry yet (intersection and GPU buffers), called as they are.
    {
        NifPlacement pa = {{0, 0, 0}, {0, 0, 0}, 0}, pb = {{32, 0, 0}, {0, 0, 0}, 0};
        char *res = nullptr, *err = nullptr;
        int rc = nif_intersect(cube.data(), cube.size(), &pa, cube.data(), cube.size(), &pb, "{\"voxel\": 4}", &res, &err);
        CHECK(rc == NIF_OK && Has(res, "\"intersects\":true") && Has(res, "\"pct_a_inside_b\":50"));
        nif_free(res);
        nif_free(err);
        res = err = nullptr;
        rc = nif_intersect(cube.data(), cube.size(), nullptr, cube.data(), cube.size(), nullptr, "{\"bogus\": 1}", &res, &err);
        CHECK(rc == NIF_ERR_INVALID_OPTIONS && res == nullptr && err != nullptr);
        nif_free(res);
        nif_free(err);
        uint8_t* blob = nullptr;
        size_t blen = 0;
        char *layout = nullptr, *verr = nullptr;
        rc = nif_vbo(cube.data(), cube.size(), NIF_VBO_NORMAL | NIF_VBO_INDEX_U16, &blob, &blen, &layout, &verr);
        CHECK(rc == NIF_OK && blob && blen == 192 + 72 && Has(layout, "\"index_format\":\"u16\""));
        nif_free(blob);
        nif_free(layout);
        nif_free(verr);
        blob = nullptr;
        layout = verr = nullptr;
        rc = nif_vbo(cube.data(), cube.size(), 0x80000000u, &blob, &blen, &layout, &verr);
        CHECK(rc == NIF_ERR_UNSUPPORTED_FLAGS && blob == nullptr && verr != nullptr);
        nif_free(verr);
        nif_free(nullptr);
    }
#endif

    // Several threads at once: the same answers.
    {
        std::atomic<int> bad{0};
        ParallelFor(64, [&](size_t) {
            Bounds tb;
            std::vector<uint8_t> o;
            if (!NifBounds(cube, &tb).ok() || !FloatNear(tb.aabb.max[0] - tb.aabb.min[0], 64.0f)) ++bad;
            if (!NifReplaceStrings(cube.data(), cube.size(), {{"S", "Other"}}, &o, nullptr).ok() || o.size() != cube.size() + 4) ++bad;
        });
        CHECK(bad == 0);
    }
}

// ---- the vanilla meshes -------------------------------------------------------------------------------------------

struct MeshRef {
    const MeshArchive* archive;
    uint32_t index;
    std::string path;  // as stored, folder\name
};

std::wstring EnvW(const wchar_t* name) {
    const wchar_t* v = GetEnvW(name);
    return v ? std::wstring(v) : std::wstring();
}

bool EndsWithNif(const std::string& p) {
    return p.size() > 4 && LowerA(p.substr(p.size() - 4)) == ".nif";
}

// What `RunNifVanillaTests` found, for the tests and the tables.
struct VanillaRun {
    std::vector<std::unique_ptr<MeshArchive>> archives;
    std::vector<MeshRef> meshes;
    size_t stride = 1;
    std::filesystem::path outDir;  // empty: write no tables
};

void WriteTable(const VanillaRun& run, const char* name, const std::string& text) {
    if (run.outDir.empty()) return;
    std::ofstream f(run.outDir / name, std::ios::binary);
    f << text;
}

// The limits the library names in its own output (one note per kind, with the shape type or reason).
std::vector<std::string> LibraryNotes(const Value& v) {
    std::set<std::string> out;
    // A geometry block that neither the bounds (as a shape or as skipped) nor the textures mention is a shape the
    // library lost without saying so.
    if (const Value* h = v.Find("header")) {
        static const std::set<std::string> kShapeTypes = {"BSTriShape",      "BSDynamicTriShape", "BSLODTriShape", "BSMeshLODTriShape",
                                                          "BSSubIndexTriShape", "BSSegmentedTriShape", "NiTriShape", "NiTriStrips"};
        std::set<int64_t> inBounds, inTextures;
        if (const Value* b = v.Find("bounds")) {
            if (const Value* sh = b->Find("shapes"))
                for (const Value& s : sh->Items()) inBounds.insert(s.Find("block") ? s.Find("block")->AsInt() : -1);
            if (const Value* sk = b->Find("skipped"))
                for (const Value& s : sk->Items())
                    if (s.Find("block") && !s.Find("block")->IsNull()) inBounds.insert(s.Find("block")->AsInt());
        }
        if (const Value* t = v.Find("textures"))
            for (const Value& s : t->Items()) inTextures.insert(s.Find("shape_block") ? s.Find("shape_block")->AsInt() : -1);
        if (const Value* types = h->Find("block_types")) {
            for (size_t i = 0; i < types->Items().size(); ++i) {
                const std::string& ty = types->Items()[i].AsString();
                if (!kShapeTypes.count(ty)) continue;
                if (!inBounds.count(static_cast<int64_t>(i))) out.insert("shape not in bounds or skipped: " + ty);
                if (!inTextures.count(static_cast<int64_t>(i))) out.insert("shape not in textures: " + ty);
            }
        }
    }
    if (const Value* b = v.Find("bounds")) {
        if (const Value* sk = b->Find("skipped"))
            for (const Value& s : sk->Items()) out.insert("bounds skipped: " + (s.Find("reason") ? s.Find("reason")->AsString() : std::string("?")));
        if (const Value* sh = b->Find("shapes"))
            for (const Value& s : sh->Items()) {
                const Value* pl = s.Find("placement");
                if (pl && pl->IsString() && pl->AsString() != "node_chain" && pl->AsString() != "skin_weighted" && pl->AsString() != "skin_bones_agree")
                    out.insert("shape placement: " + pl->AsString());
            }
    }
    if (const Value* ed = v.Find("extra_data")) {
        if (const Value* bl = ed->Find("blocks"))
            for (const Value& x : bl->Items()) {
                const Value* er = x.Find("error");
                if (er && er->IsString()) out.insert("extra data error: " + (x.Find("type") ? x.Find("type")->AsString() : std::string("?")));
                const Value* pl = x.Find("payload");
                const Value* kind = pl ? pl->Find("kind") : nullptr;
                if (kind && kind->AsString() == "unknown") out.insert("extra data not decoded: " + (x.Find("type") ? x.Find("type")->AsString() : std::string("?")));
            }
    }
    if (const Value* c = v.Find("collision")) {
        if (const Value* u = c->Find("unknown_blocks"))
            for (const Value& x : u->Items()) out.insert("collision block not decoded: " + (x.Find("type") ? x.Find("type")->AsString() : std::string("?")));
        if (const Value* ob = c->Find("objects"))
            for (const Value& o : ob->Items())
                if (const Value* un = o.Find("unsupported"))
                    for (const Value& x : un->Items()) {
                        std::string t;  // without the block numbers ("#12"), so that one kind is one note
                        const std::string& u = x.AsString();
                        for (size_t k = 0; k < u.size(); ++k) {
                            if (u[k] == '#') {
                                while (k + 1 < u.size() && isdigit(static_cast<unsigned char>(u[k + 1]))) ++k;
                                continue;
                            }
                            t += u[k];
                        }
                        out.insert("collision unsupported: " + t);
                    }
    }
    return std::vector<std::string>(out.begin(), out.end());
}

// (a) every vanilla mesh inspects, or says why not.
void TestNifInspectAll(const VanillaRun& run) {
    struct Row {
        std::string path;
        int code;
        std::string message;
    };
    std::mutex mu;
    std::vector<Row> bad;
    std::atomic<size_t> ok{0}, unreadable{0}, se{0}, le{0}, other{0};
    std::map<std::string, size_t> byCode;
    // What the library says about its own limits, per mesh: shapes it skipped or placed by a fallback, extra data it
    // could not decode, collision it could not decode.
    std::vector<std::pair<std::string, std::string>> notes;  // path, note
    std::vector<std::string> lePaths;
    ParallelFor(run.meshes.size(), [&](size_t i) {
        const MeshRef& m = run.meshes[i];
        std::vector<uint8_t> bytes;
        std::string err;
        if (!m.archive->Read(m.index, &bytes, &err)) {
            ++unreadable;
            return;
        }
        Value v;
        Error e = InspectValue(bytes.data(), bytes.size(), kWhatAll, &v);
        if (e.ok()) {
            ++ok;
            const Value* h = v.Find("header");
            const Value* eng = h ? h->Find("engine") : nullptr;
            if (eng && eng->AsString() == "SE") ++se;
            else if (eng && eng->AsString() == "LE") {
                ++le;
                std::lock_guard<std::mutex> lock(mu);
                lePaths.push_back(m.path);
            } else ++other;
            std::vector<std::string> found = LibraryNotes(v);
            if (!found.empty()) {
                std::lock_guard<std::mutex> lock(mu);
                for (auto& n : found) notes.emplace_back(m.path, n);
            }
        } else {
            std::lock_guard<std::mutex> lock(mu);
            ++byCode[e.CodeName()];
            bad.push_back({m.path, e.code, e.message});
        }
    });
    std::sort(bad.begin(), bad.end(), [](const Row& a, const Row& b) { return a.path < b.path; });
    std::string csv = "path,code,message\n";
    size_t unsupported = 0, errors = 0;
    for (const Row& r : bad) {
        csv += CsvQ(r.path) + "," + CsvQ(Error{r.code, ""}.CodeName()) + "," + CsvQ(r.message) + "\n";
        (r.code == kUnsupportedFormat ? unsupported : errors)++;
    }
    WriteTable(run, "a_inspect_failures.csv", csv);
    printf("  (a) %zu meshes: %zu inspect ok (%zu SE, %zu LE, %zu other), %zu unsupported (clear reason), %zu errors, %zu unreadable\n",
           run.meshes.size(), ok.load(), se.load(), le.load(), other.load(), unsupported, errors, unreadable.load());
    for (const Row& r : bad)
        if (r.code != kUnsupportedFormat) printf("      %s: %s\n", r.path.c_str(), Error{r.code, r.message}.Describe().c_str());
    std::sort(notes.begin(), notes.end());
    std::map<std::string, size_t> noteCounts;
    std::string notesCsv = "path,note\n";
    for (const auto& n : notes) {
        ++noteCounts[n.second];
        notesCsv += CsvQ(n.first) + "," + CsvQ(n.second) + "\n";
    }
    WriteTable(run, "a_library_notes.csv", notesCsv);
    printf("      what the library reports about itself (meshes per note):");
    for (const auto& kv : noteCounts) printf(" %s=%zu;", kv.first.c_str(), kv.second);
    printf("\n");
    std::sort(lePaths.begin(), lePaths.end());
    for (const auto& p : lePaths) printf("      LE mesh: %s\n", p.c_str());
    CHECK(unreadable == 0);
    CHECK(ok + bad.size() == run.meshes.size() - unreadable);
    CHECK(errors == 0);  // an error that is not "unsupported version" is a bug to report, not to tolerate
    CHECK(other == 0);
}

// (b) the textures the library names against skqe's own reader (beth-asset-metadata): ordered and as a set.
void TestNifTexturesAgainstReader(const VanillaRun& run) {
    struct Diff {
        std::string path, kind, ours, theirs;
    };
    std::mutex mu;
    std::vector<Diff> diffs;
    std::atomic<size_t> compared{0}, same{0}, sameSet{0}, differ{0}, readerFailed{0}, ffiFailed{0}, bothEmpty{0}, typedMismatch{0};
    ParallelFor(run.meshes.size(), [&](size_t i) {
        const MeshRef& m = run.meshes[i];
        std::vector<uint8_t> bytes;
        std::string err;
        if (!m.archive->Read(m.index, &bytes, &err)) return;
        // The reader: every texture-set slot and effect-shader texture that is not empty, in block order.
        std::vector<asset::NifTexture> ref;
        asset::Status rs = asset::read_nif_textures(bytes.data(), bytes.size(), ref);
        // The library: the textures section (texture-set slots, effect source) per shape, and the greyscale texture of
        // effect shaders from the strings section (the textures section does not carry it).
        Value v;
        Error e = InspectValue(bytes.data(), bytes.size(), kWhatTextures, &v);
        if (rs != asset::Status::Ok) ++readerFailed;
        if (!e.ok()) ++ffiFailed;
        if (rs != asset::Status::Ok || !e.ok()) return;
        ++compared;
        {  // The typed wrappers against the raw JSON of the same mesh: every field.
            std::vector<ShapeTextures> typed;
            Bounds tb;
            Value bv;
            bool good = NifTextures(bytes, &typed).ok() && NifBounds(bytes, &tb).ok() &&
                        InspectValue(bytes.data(), bytes.size(), kWhatBounds, &bv).ok();
            const Value* rawTx = v.Find("textures");
            good = good && rawTx && rawTx->Items().size() == typed.size();
            for (size_t k = 0; good && k < typed.size(); ++k) {
                const Value& r = rawTx->Items()[k];
                good = typed[k].shapeBlock == r.Find("shape_block")->AsInt() && typed[k].shapeName == r.Find("shape_name")->AsString() &&
                       typed[k].shapeType == r.Find("shape_type")->AsString();
                const Value* sb = r.Find("shader_block_type");
                good = good && typed[k].shaderType == (sb && sb->IsString() ? sb->AsString() : std::string());
                const Value* mp = r.Find("material_path");
                good = good && typed[k].materialPath == (mp && mp->IsString() ? mp->AsString() : std::string());
                const Value* es = r.Find("effect_source_texture");
                good = good && typed[k].effectSource == (es && es->IsString() ? es->AsString() : std::string());
                const Value* gs2 = r.Find("effect_greyscale_texture");
                good = good && typed[k].effectGreyscale == (gs2 && gs2->IsString() ? gs2->AsString() : std::string());
                const Value* sl = r.Find("slots");
                good = good && sl && sl->Items().size() == typed[k].slots.size();
                for (size_t q = 0; good && q < typed[k].slots.size(); ++q)
                    good = typed[k].slots[q].first == sl->Items()[q].Find("slot")->AsInt() && typed[k].slots[q].second == sl->Items()[q].Find("path")->AsString();
            }
            const Value* rb = bv.Find("bounds");
            const Value* rs2 = rb ? rb->Find("shapes") : nullptr;
            good = good && rs2 && rs2->Items().size() == tb.shapes.size();
            for (size_t k = 0; good && k < tb.shapes.size(); ++k) {
                const Value& r = rs2->Items()[k];
                good = tb.shapes[k].block == r.Find("block")->AsInt() && tb.shapes[k].name == r.Find("name")->AsString() &&
                       tb.shapes[k].hidden == r.Find("hidden")->AsBool() && tb.shapes[k].skinned == r.Find("skinned")->AsBool() &&
                       tb.shapes[k].activeBranch == r.Find("active_branch")->AsBool() &&
                       tb.shapes[k].placement == r.Find("placement")->AsString() && tb.shapes[k].vertices == r.Find("vertex_count")->AsInt();
            }
            const Value* rsk = rb ? rb->Find("skipped") : nullptr;
            good = good && rsk && rsk->Items().size() == tb.skipped.size() && (tb.aabb.valid == (rb->Find("aabb") && !rb->Find("aabb")->IsNull()));
            if (!good) ++typedMismatch;
        }
        std::vector<std::string> a, b;  // normalized paths: ours (library), theirs (reader)
        std::vector<std::string> aTagged, bTagged;
        auto norm = [](const std::string& s) { return skqe::assets::NormalizeTexturePath(skqe::TextToUtf8(reinterpret_cast<const uint8_t*>(s.data()), s.size())); };
        // The library lists a shape's textures: a texture set or shader shared by two shapes shows twice. The reader lists
        // blocks, so each block is taken once here.
        std::set<int64_t> seenSets, seenShaders;
        for (const Value& sh : v.Find("textures")->Items()) {
            const Value* setBlock = sh.Find("texture_set_block");
            const Value* shaderBlock = sh.Find("shader_block");
            const bool newSet = !setBlock || setBlock->IsNull() || seenSets.insert(setBlock->AsInt()).second;
            const bool newShader = !shaderBlock || shaderBlock->IsNull() || seenShaders.insert(shaderBlock->AsInt()).second;
            if (const Value* slots = newSet ? sh.Find("slots") : nullptr) {
                for (const Value& sl : slots->Items()) {
                    std::string p = norm(sl.Find("path")->AsString());
                    if (!p.empty()) a.push_back(p), aTagged.push_back("set" + std::to_string(sl.Find("slot")->AsInt()) + ":" + p);
                }
            }
            const Value* es = sh.Find("effect_source_texture");
            if (newShader && es && es->IsString()) {
                std::string p = norm(es->AsString());
                if (!p.empty()) a.push_back(p), aTagged.push_back("effect0:" + p);
            }
            const Value* gs = sh.Find("effect_greyscale_texture");  // since 1.4.0 in the textures section
            if (newShader && gs && gs->IsString()) {
                std::string p = norm(gs->AsString());
                if (!p.empty()) a.push_back(p), aTagged.push_back("effect1:" + p);
            }
        }
        for (const auto& t : ref) {
            std::string p = norm(t.path);
            if (p.empty()) continue;
            b.push_back(p);
            bTagged.push_back((t.block == "BSShaderTextureSet" ? "set" : "effect") + std::to_string(t.slot) + ":" + p);
        }
        if (aTagged.empty() && bTagged.empty()) ++bothEmpty;
        if (aTagged == bTagged) {
            ++same;
            ++sameSet;
            return;
        }
        std::vector<std::string> sa = aTagged, sb = bTagged;
        std::sort(sa.begin(), sa.end());
        std::sort(sb.begin(), sb.end());
        std::lock_guard<std::mutex> lock(mu);
        if (sa == sb) {
            ++sameSet;  // the same set, in another order
            diffs.push_back({m.path, "order", "", ""});
            return;
        }
        ++differ;
        std::vector<std::string> onlyA, onlyB;
        std::set_difference(sa.begin(), sa.end(), sb.begin(), sb.end(), std::back_inserter(onlyA));
        std::set_difference(sb.begin(), sb.end(), sa.begin(), sa.end(), std::back_inserter(onlyB));
        std::string ja, jb;
        for (auto& s : onlyA) ja += (ja.empty() ? "" : " | ") + s;
        for (auto& s : onlyB) jb += (jb.empty() ? "" : " | ") + s;
        diffs.push_back({m.path, "content", ja, jb});
    });
    std::sort(diffs.begin(), diffs.end(), [](const Diff& x, const Diff& y) { return x.path < y.path; });
    std::string csv = "path,kind,only_in_library,only_in_reader\n";
    for (const Diff& d : diffs) csv += CsvQ(d.path) + "," + d.kind + "," + CsvQ(d.ours) + "," + CsvQ(d.theirs) + "\n";
    WriteTable(run, "b_texture_differences.csv", csv);
    size_t orderOnly = diffs.size() - differ.load();
    printf("  (b) %zu meshes compared (reader failed %zu, library failed %zu): %zu identical in order (%zu with no textures at all), "
           "%zu same set in another order, %zu different\n",
           compared.load(), readerFailed.load(), ffiFailed.load(), same.load(), bothEmpty.load(), orderOnly, differ.load());
    size_t shown = 0;
    for (const Diff& d : diffs) {
        if (d.kind == "content" && shown++ < 20)
            printf("      %s\n          library only: %s\n          reader only:  %s\n", d.path.c_str(), d.ours.c_str(), d.theirs.c_str());
    }
    CHECK(compared > 0);
    CHECK(differ <= 5);  // not a pinned number: a few meshes are known to differ (the table lists them), a flood would be a regression
    CHECK(typedMismatch == 0);  // NifTextures and NifBounds carry every field of the raw JSON
}

// Every distinct string of a mesh (header table and block strings) in the order the library lists them.
bool MeshStrings(const std::vector<uint8_t>& bytes, std::vector<std::string>* all, std::vector<std::string>* tint) {
    Value v;
    if (!InspectValue(bytes.data(), bytes.size(), kWhatStrings, &v).ok()) return false;
    const Value* s = v.Find("strings");
    if (!s) return false;
    auto add = [&](const Value* val) {
        if (!val || !val->IsString() || val->AsString().empty()) return;
        all->push_back(val->AsString());
        if (LowerA(val->AsString()).find("facetint") != std::string::npos) tint->push_back(val->AsString());
    };
    if (const Value* h = s->Find("header"))
        for (const Value& e : h->Items()) add(e.Find("value"));
    if (const Value* bl = s->Find("blocks"))
        for (const Value& e : bl->Items()) add(e.Find("value"));
    return true;
}

// (c) replace, then the inverse, gives the same bytes: on every FaceGen mesh, with a map of the tint paths (what
// ESLification does) and with a map of every string.
void TestNifReplaceRoundTrip(const VanillaRun& run) {
    struct Result {
        std::atomic<size_t> meshes{0}, withTint{0}, identical{0}, caseCollapse{0}, refused{0}, changedNothing{0}, skippedBlocks{0};
    } tint, every;
    std::mutex mu;
    std::vector<std::string> failures;
    std::atomic<size_t> faceMeshes{0};
    ParallelFor(run.meshes.size(), [&](size_t i) {
        const MeshRef& m = run.meshes[i];
        if (LowerA(m.path).find("facegendata\\facegeom\\") == std::string::npos) return;
        ++faceMeshes;
        std::vector<uint8_t> bytes;
        std::string err;
        if (!m.archive->Read(m.index, &bytes, &err)) return;
        std::vector<std::string> all, tints;
        if (!MeshStrings(bytes, &all, &tints)) {
            std::lock_guard<std::mutex> lock(mu);
            failures.push_back(m.path + ": strings unreadable");
            return;
        }
        for (int variant = 0; variant < 2; ++variant) {
            Result& r = variant == 0 ? tint : every;
            const std::vector<std::string>& src = variant == 0 ? tints : all;
            ++r.meshes;
            if (!src.empty() && variant == 0) ++r.withTint;
            if (src.empty()) continue;
            // old -> new: the folder is the plugin's name, the file the FormID; a longer plugin name and another
            // FormID, so the lengths change.
            std::vector<std::pair<std::string, std::string>> fwd, inv;
            std::set<std::string> seenLower, newLower;
            bool collapse = false;
            for (const std::string& s : src) {
                std::string low = LowerA(s);
                if (!seenLower.insert(low).second) {
                    // The same text again, or another spelling of it: the replacement matches both, and the inverse
                    // cannot tell them apart (documented).
                    bool exact = std::find_if(fwd.begin(), fwd.end(), [&](const auto& kv) { return kv.first == s; }) != fwd.end();
                    if (!exact) collapse = true;
                    continue;
                }
                std::string n;
                if (variant == 0) {
                    n = s;
                    size_t slash = n.rfind('\\');
                    size_t slash2 = slash == std::string::npos ? std::string::npos : n.rfind('\\', slash - 1);
                    if (slash2 != std::string::npos) n = n.substr(0, slash2 + 1) + "SomeLongerPluginName.esp" + n.substr(slash);
                    if (slash != std::string::npos && n.size() >= 12) n = n.substr(0, n.size() - 12) + "FE000ABC.dds";
                } else {
                    n = s + "_x";
                }
                if (!newLower.insert(LowerA(n)).second) continue;
                fwd.emplace_back(s, n);
                inv.emplace_back(n, s);
            }
            std::vector<uint8_t> mid, back;
            ReplaceReport rep, rep2;
            Error e = NifReplaceStrings(bytes.data(), bytes.size(), fwd, &mid, &rep);
            if (!e.ok()) {
                ++r.refused;
                std::lock_guard<std::mutex> lock(mu);
                failures.push_back(m.path + (variant ? " [every string]" : " [tint]") + " forward: " + e.Describe());
                continue;
            }
            r.skippedBlocks += static_cast<size_t>(rep.skippedBlocks);
            if (rep.replaced < 1 || rep.json.find("\"replaced_count\":" + std::to_string(rep.replaced)) == std::string::npos) {
                std::lock_guard<std::mutex> lock(mu);
                failures.push_back(m.path + (variant ? " [every string]" : " [tint]") + ": replace report counts " + std::to_string(rep.replaced));
            }
            if (mid == bytes) ++r.changedNothing;
            e = NifReplaceStrings(mid.data(), mid.size(), inv, &back, &rep2);
            if (!e.ok()) {
                ++r.refused;
                std::lock_guard<std::mutex> lock(mu);
                failures.push_back(m.path + (variant ? " [every string]" : " [tint]") + " inverse: " + e.Describe());
                continue;
            }
            if (back == bytes) ++r.identical;
            else if (collapse) ++r.caseCollapse;
            else {
                std::lock_guard<std::mutex> lock(mu);
                failures.push_back(m.path + (variant ? " [every string]" : " [tint]") + ": round trip differs");
            }
        }
    });
    std::sort(failures.begin(), failures.end());
    std::string csv = "failure\n";
    for (const auto& f : failures) csv += CsvQ(f) + "\n";
    WriteTable(run, "c_replace_roundtrip_failures.csv", csv);
    printf("  (c) %zu FaceGen meshes: tint map: %zu have tint strings, %zu round trips identical, %zu case-collapse (known limit), %zu refused, "
           "%zu changed nothing, %zu skipped blocks;\n"
           "      every-string map: %zu identical, %zu case-collapse, %zu refused, %zu skipped blocks; %zu failures\n",
           faceMeshes.load(), tint.withTint.load(), tint.identical.load(), tint.caseCollapse.load(), tint.refused.load(),
           tint.changedNothing.load(), tint.skippedBlocks.load(), every.identical.load(), every.caseCollapse.load(),
           every.refused.load(), every.skippedBlocks.load(), failures.size());
    for (size_t i = 0; i < failures.size() && i < 20; ++i) printf("      %s\n", failures[i].c_str());
    CHECK(faceMeshes > 0);
    CHECK(failures.empty());
}


// (d) The raw bounds against the OBND of the records that use each mesh. Observation only: the table holds, for each
// base record with a model and an OBND, the stored box and every box the library reports (raw floats); the rounding
// rule is fitted from the table (tools/nif_obnd_study.py), not asserted here.
struct ModelRecord {
    std::string type, form, edid, model;
    int obnd[6] = {0, 0, 0, 0, 0, 0};
};

// The types whose records carry an OBND and a model, and the model subrecord that goes with it.
const std::vector<std::pair<const char*, const char*>> kObndTypes = {
    {"STAT", "MODL"}, {"MSTT", "MODL"}, {"FURN", "MODL"}, {"DOOR", "MODL"}, {"CONT", "MODL"}, {"ACTI", "MODL"},
    {"TREE", "MODL"}, {"FLOR", "MODL"}, {"LIGH", "MODL"}, {"MISC", "MODL"}, {"ALCH", "MODL"}, {"BOOK", "MODL"},
    {"INGR", "MODL"}, {"KEYM", "MODL"}, {"AMMO", "MODL"}, {"SCRL", "MODL"}, {"SLGM", "MODL"}, {"WEAP", "MODL"},
    {"TACT", "MODL"}, {"ARMO", "MOD2"}, {"ADDN", "MODL"}, {"EXPL", "MODL"}, {"HAZD", "MODL"}, {"IDLM", "MODL"},
    {"PROJ", "MODL"}, {"GRAS", "MODL"}, {"APPA", "MODL"}};

// The winning version (the last of the five masters) of every such record.
std::vector<ModelRecord> VanillaModelRecords(const std::wstring& data, std::string* error) {
    std::vector<ModelRecord> rows;
    std::map<std::string, size_t> byForm;
    for (const wchar_t* master : {L"Skyrim.esm", L"Update.esm", L"Dawnguard.esm", L"HearthFires.esm", L"Dragonborn.esm"}) {
        auto p = Plugin::Open(data + L"\\" + master, g_catalog, error);
        if (!p) return {};
        for (const auto& tm : kObndTypes) {
            const std::string model = tm.second;
            Plugin::SigFilter want = [&](const std::string& sig) { return sig == "EDID" || sig == "OBND" || sig == model; };
            for (const Record* r : p->OfType(tm.first)) {
                if (r->flags & 0x20) continue;  // deleted
                ModelRecord row;
                row.type = tm.first;
                row.form = p->FormKey(r->formId);
                bool haveObnd = false;
                for (const Field& f : p->Fields(*r, nullptr, &want)) {
                    if (f.sig == "EDID" && f.value.IsString()) row.edid = f.value.AsString();
                    else if (f.sig == model && f.value.IsString() && row.model.empty()) row.model = f.value.AsString();
                    else if (f.sig == "OBND" && f.value.kind() == Value::Kind::List && f.value.Items().size() == 6) {
                        haveObnd = true;
                        for (int i = 0; i < 6; ++i) row.obnd[i] = static_cast<int>(f.value.Items()[i].AsInt());
                    }
                }
                if (!haveObnd || row.model.empty()) continue;
                auto it = byForm.find(row.form);
                if (it == byForm.end()) byForm[row.form] = rows.size(), rows.push_back(row);
                else rows[it->second] = row;
            }
        }
    }
    return rows;
}

struct ModelBoxes {
    std::string status = "ok";
    Box aabb, visible, rootApplied;                     // bounds section
    Box collision, collisionRoot, collisionSolid;       // collision section
    Box bsbound;                                        // the mesh's own BSBound extra data (centre and half extents as a box)
    Box activeBranch;                                   // bounds of the shown child of every switch node (1.5.0)
    int switchNodes = 0;
    int shapes = 0, hidden = 0, skinned = 0, skipped = 0, unplaced = 0;  // unplaced: shapes whose placement is not the plain node chain
};

void TestNifBoundsAgainstObnd(const VanillaRun& run, const std::wstring& data) {
    std::string err;
    std::vector<ModelRecord> all = VanillaModelRecords(data, &err);
    CHECK(!all.empty());
    if (all.empty()) {
        printf("  (d) cannot read the records: %s\n", err.c_str());
        return;
    }
    std::vector<ModelRecord> rows;
    for (size_t i = 0; i < all.size(); i += run.stride) rows.push_back(all[i]);
    // The meshes, once each.
    std::map<std::string, size_t> modelIndex;
    std::vector<std::string> models;
    auto meshPath = [](const std::string& model) {
        std::string p = LowerA(model);
        for (auto& c : p)
            if (c == '/') c = '\\';
        while (!p.empty() && p[0] == '\\') p.erase(0, 1);
        if (p.rfind("data\\", 0) == 0) p.erase(0, 5);
        if (p.rfind("meshes\\", 0) != 0) p = "meshes\\" + p;
        return p;
    };
    for (const auto& r : rows) {
        std::string p = meshPath(r.model);
        if (modelIndex.emplace(p, models.size()).second) models.push_back(p);
    }
    std::vector<ModelBoxes> boxes(models.size());
    ParallelFor(models.size(), [&](size_t i) {
        ModelBoxes& mb = boxes[i];
        std::vector<uint8_t> bytes;
        bool found = false;
        for (const auto& a : run.archives)
            if (a->Find(models[i], &bytes) == FindStatus::Found) {
                found = true;
                break;
            }
        if (!found) {
            mb.status = "mesh_not_found";
            return;
        }
        Value v;
        Error e = InspectValue(bytes.data(), bytes.size(), kWhatBounds | kWhatCollision | kWhatExtraData, &v);
        if (!e.ok()) {
            mb.status = std::string("inspect_") + e.CodeName();
            return;
        }
        const Value* b = v.Find("bounds");
        BoxFromJson(b ? b->Find("aabb") : nullptr, &mb.aabb);
        BoxFromJson(b ? b->Find("aabb_visible_only") : nullptr, &mb.visible);
        BoxFromJson(b ? b->Find("aabb_root_transform_applied") : nullptr, &mb.rootApplied);
        BoxFromJson(b ? b->Find("aabb_active_branch_only") : nullptr, &mb.activeBranch);
        if (b && b->Find("switch_nodes")) mb.switchNodes = static_cast<int>(b->Find("switch_nodes")->Items().size());
        if (b) {
            if (const Value* sh = b->Find("shapes")) {
                for (const Value& s : sh->Items()) {
                    ++mb.shapes;
                    if (s.Find("hidden") && s.Find("hidden")->AsBool()) ++mb.hidden;
                    if (s.Find("skinned") && s.Find("skinned")->AsBool()) ++mb.skinned;
                    const Value* pl = s.Find("placement");
                    if (pl && pl->IsString() && pl->AsString() != "node_chain" && !(s.Find("skinned") && s.Find("skinned")->AsBool())) ++mb.unplaced;
                }
            }
            if (const Value* sk = b->Find("skipped")) mb.skipped = static_cast<int>(sk->Items().size());
        }
        if (const Value* ed = v.Find("extra_data")) {
            if (const Value* blocks = ed->Find("blocks")) {
                for (const Value& blk : blocks->Items()) {
                    const Value* pl = blk.Find("payload");
                    const Value* kind = pl ? pl->Find("kind") : nullptr;
                    if (!kind || kind->AsString() != "bound") continue;
                    const Value *ce = pl->Find("center"), *he = pl->Find("half_extents");
                    if (!ce || !he || ce->Items().size() != 3 || he->Items().size() != 3) continue;
                    mb.bsbound.valid = true;
                    for (int q = 0; q < 3; ++q) {
                        const Value& cv = ce->Items()[q];
                        const Value& hv = he->Items()[q];
                        float cc = cv.kind() == Value::Kind::Float ? static_cast<float>(cv.AsFloat()) : static_cast<float>(cv.AsInt());
                        float hh = hv.kind() == Value::Kind::Float ? static_cast<float>(hv.AsFloat()) : static_cast<float>(hv.AsInt());
                        mb.bsbound.min[q] = cc - hh;
                        mb.bsbound.max[q] = cc + hh;
                    }
                    break;
                }
            }
        }
        const Value* c = v.Find("collision");
        BoxFromJson(c ? c->Find("aabb") : nullptr, &mb.collision);
        BoxFromJson(c ? c->Find("aabb_root_transform_applied") : nullptr, &mb.collisionRoot);
        BoxFromJson(c ? c->Find("aabb_solid_only") : nullptr, &mb.collisionSolid);
    });
    std::string csv =
        "type,form,edid,model,x1,y1,z1,x2,y2,z2,status,shapes,hidden,skinned,skipped,unplaced,"
        "aabb,visible,root,collision,collision_root,collision_solid,bsbound,active_branch,switch_nodes\n";
    auto boxText = [](const Box& b) {
        if (!b.valid) return std::string();
        char buf[256];
        snprintf(buf, sizeof buf, "%.9g;%.9g;%.9g;%.9g;%.9g;%.9g", b.min[0], b.min[1], b.min[2], b.max[0], b.max[1], b.max[2]);
        return std::string(buf);
    };
    size_t found = 0, missing = 0, failed = 0, noBox = 0;
    std::map<std::string, size_t> perType;
    for (const auto& r : rows) {
        const ModelBoxes& mb = boxes[modelIndex[meshPath(r.model)]];
        if (mb.status == "ok") {
            ++found;
            if (!mb.aabb.valid) ++noBox;
        } else if (mb.status == "mesh_not_found") ++missing;
        else ++failed;
        ++perType[r.type];
        csv += r.type + "," + r.form + "," + CsvQ(r.edid) + "," + CsvQ(r.model);
        for (int i = 0; i < 6; ++i) csv += "," + std::to_string(r.obnd[i]);
        csv += "," + mb.status + "," + std::to_string(mb.shapes) + "," + std::to_string(mb.hidden) + "," + std::to_string(mb.skinned) + "," +
               std::to_string(mb.skipped) + "," + std::to_string(mb.unplaced) + "," + boxText(mb.aabb) + "," + boxText(mb.visible) + "," + boxText(mb.rootApplied) + "," +
               boxText(mb.collision) + "," + boxText(mb.collisionRoot) + "," + boxText(mb.collisionSolid) + "," + boxText(mb.bsbound) + "," + boxText(mb.activeBranch) + "," + std::to_string(mb.switchNodes) + "\n";
    }
    WriteTable(run, "d_obnd_dump.csv", csv);
    std::string types;
    for (const auto& kv : perType) types += " " + kv.first + "=" + std::to_string(kv.second);
    printf("  (d) %zu records with a model and an OBND (%zu distinct meshes): %zu mesh found with bounds, %zu without bounds, %zu mesh not in the "
           "vanilla archives, %zu inspect failed;%s\n",
           rows.size(), models.size(), found - noBox, noBox, missing, failed, types.c_str());
    CHECK(found > 0);
}

// ---- the runner -------------------------------------------------------------------------------------------------

void RunNifVanillaTests() {
    if (!Built()) {
        SKIP_TEST("vanilla NIF tests skipped: NIF support not built");
        return;
    }
    const std::wstring data = EnvW(L"SKQE_GAME_DATA");
    std::error_code ec;
    if (data.empty() || !std::filesystem::is_directory(data, ec)) {
        SKIP_TEST("vanilla NIF tests skipped: SKQE_GAME_DATA does not name the game's Data folder");
        return;
    }
    VanillaRun run;
    const bool full = !EnvW(L"SKQE_NIF_FULL").empty();
    run.stride = full ? 1 : 40;
    const std::wstring results = EnvW(L"SKQE_NIF_RESULTS");
    if (!results.empty()) {
        run.outDir = results;
        std::filesystem::create_directories(run.outDir, ec);
    }
    for (const wchar_t* name : {L"Skyrim - Meshes0.bsa", L"Skyrim - Meshes1.bsa"}) {
        auto a = std::make_unique<MeshArchive>();
        std::string err;
        if (a->Open(data + L"\\" + name, &err)) run.archives.push_back(std::move(a));
        else printf("  (%ls: %s)\n", name, PW(err));
    }
    if (run.archives.empty()) {
        SKIP_TEST("vanilla NIF tests skipped: no Skyrim - Meshes archive in the Data folder");
        return;
    }
    size_t seen = 0;
    for (const auto& a : run.archives) {
        for (uint32_t i = 0; i < a->Count(); ++i) {
            std::string p;
            if (!a->Path(i, &p) || !EndsWithNif(p)) continue;
            if (seen++ % run.stride == 0) run.meshes.push_back({a.get(), i, p});
        }
    }
    printf("  vanilla meshes: %zu of %zu (%s)\n", run.meshes.size(), seen, full ? "all" : "a sample; SKQE_NIF_FULL=1 for all");
    TestNifInspectAll(run);
    TestNifTexturesAgainstReader(run);
    TestNifReplaceRoundTrip(run);
    TestNifBoundsAgainstObnd(run, data);
}

// ---- the exe: exit codes, what is printed, which file is read ------------------------------------------------------

// Runs skqe-w.exe: stdout returned, stderr in *err, the exit code in *rc (-1 when it could not be run).
std::string RunSkqeeditRc(const std::wstring& args, int* rc, std::string* err) {
    const std::wstring exe = skqe::platform::ExePath();
    std::filesystem::path p = std::filesystem::path(exe).parent_path() / kSkqeWExe;
    *rc = -1;
    if (err) err->clear();
    if (!std::filesystem::exists(p)) return {};
    std::string out;
    *rc = RunCaptured(L"\"" + p.wstring() + L"\" " + args, &out, err);
    return out;
}

// NIF support was asked for (SKQE_NIF=ON at configure time, or SKQE_REQUIRE_NIF in the environment): not having it is a
// failure, not a skip.
bool NifRequired() {
#ifdef SKQE_NIF_REQUIRED
    return true;
#else
    return !EnvW(L"SKQE_REQUIRE_NIF").empty();
#endif
}

// The exe's own folder holds skqe-w.exe (the same project builds both): a missing one is a failure.
std::filesystem::path SkqeeditExe() {
    const std::wstring exe = skqe::platform::ExePath();
    return std::filesystem::path(exe).parent_path() / kSkqeWExe;
}

// The DLLs a PE file imports (names as stored, lower case). *ok is false when the file is not readable PE32+.
std::vector<std::string> PeImports(const std::filesystem::path& file, bool* ok) {
    *ok = false;
    std::vector<std::string> names;
    std::ifstream f(file, std::ios::binary);
    std::vector<uint8_t> d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    auto u16 = [&](size_t o) -> uint32_t { return o + 2 <= d.size() ? d[o] | (d[o + 1] << 8) : 0; };
    auto u32 = [&](size_t o) -> uint32_t { return o + 4 <= d.size() ? u16(o) | (u16(o + 2) << 16) : 0; };
    if (d.size() < 0x100 || d[0] != 'M' || d[1] != 'Z') return names;
    size_t pe = u32(0x3c);
    if (pe + 24 > d.size() || d[pe] != 'P' || d[pe + 1] != 'E') return names;
    size_t sections = u16(pe + 6), optSize = u16(pe + 20), opt = pe + 24;
    if (u16(opt) != 0x20b) return names;
    uint32_t importRva = u32(opt + 120);
    size_t secTable = opt + optSize;
    auto rvaToOff = [&](uint32_t rva) -> size_t {
        for (size_t i = 0; i < sections; ++i) {
            size_t s = secTable + i * 40;
            uint32_t va = u32(s + 12), vsize = u32(s + 8), raw = u32(s + 20);
            if (rva >= va && rva < va + std::max(vsize, u32(s + 16))) return raw + (rva - va);
        }
        return 0;
    };
    if (!importRva) {
        *ok = true;
        return names;
    }
    size_t at = rvaToOff(importRva);
    if (!at) return names;
    for (size_t i = 0; at + (i + 1) * 20 <= d.size(); ++i) {
        size_t desc = at + i * 20;
        uint32_t nameRva = u32(desc + 12);
        if (!nameRva) break;
        size_t o = rvaToOff(nameRva);
        if (!o) return names;
        std::string n;
        while (o < d.size() && d[o]) n += static_cast<char>(tolower(d[o++]));
        names.push_back(n);
    }
    *ok = true;
    return names;
}

// The project links the static CRT: no CRT DLL may be imported by the exes, with or without the Rust library (a library
// built for the dynamic CRT would pull one in).
void TestNoCrtDll() {
#ifndef _WIN32
    SKIP_TEST("the static-CRT import check reads a Windows PE import table; on Linux the glibc-only check is done by the release workflow");
    return;
#endif
    const std::wstring self = skqe::platform::ExePath();
    // skqe-w.exe, this test exe and skqe.exe (all three link the static CRT and the allocator)
    for (const std::filesystem::path& exe : {SkqeeditExe(), std::filesystem::path(self), SkqeeditExe().parent_path() / kSkqeExe}) {
        bool ok = false;
        CHECK(std::filesystem::exists(exe));
        std::vector<std::string> dlls = PeImports(exe, &ok);
        CHECK(ok && !dlls.empty());
        bool kernel = false;
        for (const auto& n : dlls) {
            if (n.find("kernel32") == 0) kernel = true;
            const bool crt = n.rfind("vcruntime", 0) == 0 || n.rfind("ucrtbase", 0) == 0 || n.rfind("api-ms-win-crt-", 0) == 0 ||
                             n.rfind("msvcp", 0) == 0 || n.rfind("msvcr", 0) == 0 || n.rfind("concrt", 0) == 0;
            if (crt) printf("  %ls imports a CRT DLL: %s\n", PW(exe.filename()), PW(n));
            CHECK(!crt);
        }
        CHECK(kernel);  // the reader found the real table
    }
}

// A one-file BSA (version 105, not compressed) holding `data` as `folder\name`, written for the tests.
bool WriteTestBsa(const std::filesystem::path& file, const std::string& folder, const std::string& name, const std::vector<uint8_t>& data) {
    Bytes out;
    const uint32_t folderNameLen = static_cast<uint32_t>(folder.size() + 1), fileNameLen = static_cast<uint32_t>(name.size() + 1);
    Text(&out, "BSA\0", 4);
    U32(&out, 105);
    U32(&out, 36);
    U32(&out, 0x3);  // folder names, file names
    U32(&out, 1);    // folders
    U32(&out, 1);    // files
    U32(&out, folderNameLen);
    U32(&out, fileNameLen);
    U16(&out, 0x1);  // meshes
    U16(&out, 0);
    const uint64_t fh = bsa::hash_file(name, 105), dh = bsa::hash_folder(folder, 105);
    const uint32_t blockAt = 36 + 24;                    // the folder's name and file records
    const uint32_t blockLen = 1 + folderNameLen + 16;    // bzstring + one file record
    const uint32_t namesAt = blockAt + blockLen;
    const uint32_t dataAt = namesAt + fileNameLen;
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<uint8_t>(dh >> (8 * i)));
    U32(&out, 1);
    U32(&out, 0);
    uint64_t off = static_cast<uint64_t>(blockAt) + fileNameLen;  // the stored offset counts the file-name block
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<uint8_t>(off >> (8 * i)));
    out.push_back(static_cast<uint8_t>(folderNameLen));
    Text(&out, folder.c_str(), folder.size() + 1);
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<uint8_t>(fh >> (8 * i)));
    U32(&out, static_cast<uint32_t>(data.size()));
    U32(&out, dataAt);
    Text(&out, name.c_str(), name.size() + 1);
    out.insert(out.end(), data.begin(), data.end());
    std::ofstream f(file, std::ios::binary);
    f.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size()));
    return static_cast<bool>(f);
}

bool Contains(const std::string& s, const char* what) { return s.find(what) != std::string::npos; }
bool Contains(const std::string& s, const std::string& what) { return s.find(what) != std::string::npos; }
// A path as this system writes it (the messages show file paths with the system's separator; archive-inner paths keep backslashes).
std::string Sep(std::string s) {
    for (char& c : s)
        if (c == '\\') c = static_cast<char>(skqe::platform::kSep);
    return s;
}

// Changes the current folder for its lifetime.
struct CwdGuard {
    std::filesystem::path old;
    explicit CwdGuard(const std::filesystem::path& to) {
        std::error_code ec;
        old = std::filesystem::current_path(ec);
        std::filesystem::current_path(to, ec);
    }
    ~CwdGuard() {
        std::error_code ec;
        std::filesystem::current_path(old, ec);
    }
    CwdGuard(const CwdGuard&) = delete;
    CwdGuard& operator=(const CwdGuard&) = delete;
};

// skqe-w nif inspect and the version line, through the exe: exit codes, stdout, stderr.
void TestNifCli() {
    namespace fs = std::filesystem;
    CHECK(fs::exists(SkqeeditExe()));  // built by the same project: not there is a failure, not a skip
    fs::path dir = TestTemp() / L"nifcli";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / L"data" / L"meshes" / L"z", ec);
    fs::create_directories(dir / L"cwd" / L"meshes" / L"z", ec);
    const std::vector<uint8_t> cubeBytes(kCubeNif, kCubeNif + sizeof kCubeNif);
    auto put = [&](const fs::path& p, const std::vector<uint8_t>& b) {
        std::ofstream f(p, std::ios::binary);
        f.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
    };
    fs::path cube = dir / L"cube.nif", junk = dir / L"junk.nif";
    put(cube, cubeBytes);
    put(junk, std::vector<uint8_t>{'n', 'o', 't', ' ', 'a', ' ', 'm', 'e', 's', 'h'});
    int rc = 0;
    std::string err;
    std::string out = RunSkqeeditRc(L"--version", &rc, &err);
    CHECK(rc == 0 && out.find("skqe-w ") == 0);
    if (!Built()) {
        CHECK(Contains(out, "NIF support not built"));
        out = RunSkqeeditRc(L"nif inspect " + Q(cube), &rc, &err);
        CHECK(rc == 1 && out.empty() && Contains(err, "NIF support not built"));
        out = RunSkqeeditRc(L"nif version", &rc, &err);
        CHECK(rc == 1 && Contains(out, "NIF support not built"));
        fs::remove_all(dir, ec);
        return;
    }
    CHECK(Contains(out, "nif-ffi 1.5.0"));
    out = RunSkqeeditRc(L"nif version", &rc, &err);
    CHECK(rc == 0 && out.find("nif-ffi 1.5.0") == 0);
    // Success: JSON with the sections asked, the source on stderr.
    out = RunSkqeeditRc(L"nif inspect " + Q(cube) + L" --what bounds,header", &rc, &err);
    CHECK(rc == 0);
    {
        Value v;
        std::string perr;
        CHECK(ParseJson(out, &v, &perr));
        CHECK(v.Find("bounds") && v.Find("bounds")->Find("aabb") && v.Find("header") && !v.Find("textures"));
        CHECK(Contains(err, "source: ") && Contains(err, "cube.nif"));
    }
    out = RunSkqeeditRc(L"nif inspect " + Q(cube) + L" --what \"header, bounds\"", &rc, &err);  // spaces around names are fine
    CHECK(rc == 0 && Contains(out, "\"bounds\""));
    {
        Value v = RunJson(L"nif inspect " + Q(cube));  // the default sections
        CHECK(v.Find("header") && v.Find("bounds") && v.Find("textures") && !v.Find("strings"));
        v = RunJson(L"nif inspect " + Q(cube) + L" --what all");
        CHECK(v.Find("collision") && v.Find("extra_data") && v.Find("skin") && v.Find("strings"));
    }
    // Refused: exit 1, nothing on stdout, a reason on stderr.
    out = RunSkqeeditRc(L"nif inspect " + Q(junk), &rc, &err);
    CHECK(rc == 1 && out.empty() && Contains(err, "parse"));
    out = RunSkqeeditRc(L"nif inspect " + Q(dir / L"missing.nif"), &rc, &err);
    CHECK(rc == 1 && out.empty() && Contains(err, "missing.nif"));
    // Usage: exit 2.
    out = RunSkqeeditRc(L"nif inspect " + Q(cube) + L" --what bogus", &rc, &err);
    CHECK(rc == 2 && out.empty() && Contains(err, "unknown section"));
    out = RunSkqeeditRc(L"nif inspect " + Q(cube) + L" --what", &rc, &err);
    CHECK(rc == 2 && out.empty() && Contains(err, "needs a value"));
    out = RunSkqeeditRc(L"nif inspect", &rc, &err);
    CHECK(rc == 2 && out.empty());
    out = RunSkqeeditRc(L"nif inspect " + Q(cube) + L" --nope", &rc, &err);
    CHECK(rc == 2);
    out = RunSkqeeditRc(L"nif", &rc, &err);
    CHECK(rc == 2);

    // A loose file whose path is over 260 characters opens, by drive path and (Windows) by \\server\share path.
    {
        fs::path deep = dir / L"long";
        for (int i = 0; i < 6; ++i) deep /= std::wstring(50, L'a' + i);
        std::error_code lec;
        fs::create_directories(skqe::platform::LongFsPath(deep), lec);
        const fs::path longNif = deep / L"cube.nif";
        CHECK(longNif.wstring().size() > 300);
        {
            std::ofstream f(skqe::platform::LongFsPath(longNif), std::ios::binary);
            f.write(reinterpret_cast<const char*>(cubeBytes.data()), static_cast<std::streamsize>(cubeBytes.size()));
        }
        out = RunSkqeeditRc(L"nif inspect " + Q(longNif) + L" --what header", &rc, &err);
        CHECK(rc == 0 && Contains(out, "\"header\""));
        const std::wstring w = longNif.wstring();
        if (w.size() > 2 && w[1] == L':') {
            const fs::path unc(L"\\localhost\\" + std::wstring(1, w[0]) + L"$" + w.substr(2));
            if (fs::is_regular_file(skqe::platform::LongFsPath(unc), lec)) {
                out = RunSkqeeditRc(L"nif inspect " + Q(unc) + L" --what header", &rc, &err);
                CHECK(rc == 0 && Contains(out, "\"header\""));
            } else {
                SKIP_TEST("the long UNC path test needs the administrative share of the temp drive");
            }
        }
        fs::remove_all(skqe::platform::LongFsPath(dir / L"long"), lec);
    }

    // Which file: a relative name under the Data folder, and the same name under the current folder, is refused.
    put(dir / L"data" / L"meshes" / L"z" / L"cube.nif", cubeBytes);
    out = RunSkqeeditRc(L"nif inspect " + Q(std::filesystem::path(L"meshes") / L"z" / L"cube.nif") + L" --what header --data " + Q(dir / L"data"), &rc, &err);
    CHECK(rc == 0 && Contains(err, Sep("data\\meshes\\z\\cube.nif")));  // only under Data: that one, and it says so
    put(dir / L"cwd" / L"meshes" / L"z" / L"cube.nif", cubeBytes);
    {
        CwdGuard here(dir / L"cwd");  // the current folder is put back when the block ends, whatever happens in it
        out = RunSkqeeditRc(L"nif inspect " + Q(std::filesystem::path(L"meshes") / L"z" / L"cube.nif") + L" --what header --data " + Q(dir / L"data"), &rc, &err);
        CHECK(rc == 1 && out.empty() && Contains(err, "current folder") && Contains(err, Sep("cwd\\meshes")) && Contains(err, Sep("data\\meshes")));
    }
    out = RunSkqeeditRc(L"nif inspect " + Q(dir / L"data" / L"meshes" / L"z" / L"cube.nif") + L" --what header --data " + Q(dir / L"data"), &rc, &err);
    CHECK(rc == 0 && Contains(err, "source: ") && Contains(err, Sep("data\\meshes\\z\\cube.nif")));

    // Archives: one holder is used and named; several are refused unless the user names one or asks for the game's winner.
    fs::path data2 = dir / L"data2";
    fs::create_directories(data2, ec);
    CHECK(WriteTestBsa(data2 / L"a.bsa", "meshes\\z", "cube.nif", cubeBytes));
    out = RunSkqeeditRc(L"nif inspect meshes/z/cube.nif --what header --data " + Q(data2), &rc, &err);
    CHECK(rc == 0 && Contains(err, "a.bsa:meshes\\z\\cube.nif"));
    out = RunSkqeeditRc(L"nif inspect Meshes/Z/Cube.nif --what header --data " + Q(data2), &rc, &err);  // spelling does not matter
    CHECK(rc == 0 && Contains(err, "a.bsa:meshes\\z\\cube.nif"));
    out = RunSkqeeditRc(L"nif inspect ./data/meshes/z/cube.nif --what header --data " + Q(data2), &rc, &err);  // nor a leading data\ or .\ (the prefix is not part of the name)
    CHECK(rc == 0);
    CHECK(WriteTestBsa(data2 / L"b.bsa", "meshes\\z", "cube.nif", cubeBytes));
    out = RunSkqeeditRc(L"nif inspect meshes/z/cube.nif --what header --data " + Q(data2), &rc, &err);
    CHECK(rc == 1 && out.empty() && Contains(err, "2 archives") && Contains(err, "a.bsa:") && Contains(err, "b.bsa:"));
    out = RunSkqeeditRc(L"nif inspect b.bsa:meshes/z/cube.nif --what header --data " + Q(data2), &rc, &err);  // named: fine
    CHECK(rc == 0 && Contains(err, "b.bsa:meshes\\z\\cube.nif"));
    // An archive named with a relative name that exists under the current folder and under Data is ambiguous too.
    {
        put(dir / L"cwd" / L"a.bsa", std::vector<uint8_t>{'x'});
        CwdGuard here(dir / L"cwd");
        out = RunSkqeeditRc(L"nif inspect a.bsa:meshes/z/cube.nif --what header --data " + Q(data2), &rc, &err);
        CHECK(rc == 1 && out.empty() && Contains(err, "current folder") && Contains(err, Sep("cwd\\a.bsa")) && Contains(err, Sep("data2\\a.bsa")));
    }
    // --game-winner needs the load order: without it nothing is loaded by name, and the message says so.
    out = RunSkqeeditRc(L"nif inspect meshes/z/cube.nif --what header --game-winner --data " + Q(data2), &rc, &err);
    CHECK(rc == 1 && out.empty() && Contains(err, "without --load-order") && Contains(err, "2 archives"));
    {
        std::ofstream lo(dir / L"plugins_none.txt");
        lo << "*c.esp\r\n";  // a plugin that loads neither
    }
    out = RunSkqeeditRc(L"nif inspect meshes/z/cube.nif --what header --game-winner --load-order " + Q(dir / L"plugins_none.txt") + L" --data " + Q(data2), &rc, &err);
    CHECK(rc == 1 && out.empty() && Contains(err, "no plugin of the load order"));
    {
        std::ofstream lo(dir / L"plugins.txt");
        lo << "*a.esp\r\n*b.esp\r\n";
    }
    out = RunSkqeeditRc(L"nif inspect meshes/z/cube.nif --what header --game-winner --load-order " + Q(dir / L"plugins.txt") + L" --data " + Q(data2), &rc, &err);
    CHECK(rc == 0 && Contains(err, "b.bsa:"));
    {
        std::ofstream lo(dir / L"plugins2.txt");
        lo << "*b.esp\r\n*a.esp\r\n";
    }
    out = RunSkqeeditRc(L"nif inspect meshes/z/cube.nif --what header --game-winner --load-order " + Q(dir / L"plugins2.txt") + L" --data " + Q(data2), &rc, &err);
    CHECK(rc == 0 && Contains(err, "a.bsa:"));
    // The order function itself: ini archives first, then plugin archives in load order, the rest last.
    {
        std::vector<std::wstring> unloaded;
        std::vector<std::wstring> order = GameArchiveOrder(data2.wstring(), (dir / L"plugins2.txt").wstring(), &unloaded);
        CHECK(order.size() == 2 && order[0] == L"b.bsa" && order[1] == L"a.bsa" && unloaded.empty());
        order = GameArchiveOrder(data2.wstring(), L"", &unloaded);
        CHECK(order.size() == 2 && unloaded.size() == 2);  // nothing loads them by name
        // Only X.bsa and X - Textures.bsa belong to plugin X.
        fs::path data4 = dir / L"data4";
        fs::create_directories(data4, ec);
        for (const wchar_t* n : {L"a.bsa", L"A - Textures.bsa", L"a - Extra.bsa", L"a - Meshes.bsa", L"b.bsa"}) put(data4 / n, std::vector<uint8_t>{'x'});
        {
            std::ofstream lo(dir / L"plugins4.txt");
            lo << "*a.esp\r\n";
        }
        order = GameArchiveOrder(data4.wstring(), (dir / L"plugins4.txt").wstring(), &unloaded);
        CHECK(order.size() == 5 && order[0] == L"a.bsa" && order[1] == L"A - Textures.bsa");
        CHECK(unloaded.size() == 3);  // "a - Extra", "a - Meshes" and b.bsa: no plugin loads them by name
    }
    // A damaged entry is a read error, not "not found".
    {
        fs::path data3 = dir / L"data3";
        fs::create_directories(data3, ec);
        CHECK(WriteTestBsa(data3 / L"c.bsa", "meshes\\z", "cube.nif", cubeBytes));
        std::vector<uint8_t> raw;
        {
            std::ifstream in(data3 / L"c.bsa", std::ios::binary);
            raw.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        raw.resize(raw.size() - 100);  // the data runs past the end of the file
        put(data3 / L"c.bsa", raw);
        out = RunSkqeeditRc(L"nif inspect c.bsa:meshes/z/cube.nif --data " + Q(data3), &rc, &err);
        CHECK(rc == 1 && out.empty() && !Contains(err, "is not in"));
    }
    // A loose file over the cap is refused before it is read.
    {
        fs::path big = dir / L"big.nif";
        {
            std::ofstream f(big, std::ios::binary);
            f.seekp(static_cast<std::streamoff>(kMaxMeshBytes));
            f.put('x');
        }
        out = RunSkqeeditRc(L"nif inspect " + Q(big), &rc, &err);
        CHECK(rc == 1 && out.empty() && Contains(err, "a mesh may be"));
        fs::remove(big, ec);
    }
    fs::remove_all(dir, ec);
}

void RunNifTests() {
    TestNoCrtDll();
    if (!Built() && NifRequired()) {
        printf("  NIF support was required (SKQE_NIF=ON or SKQE_REQUIRE_NIF) but this build has none\n");
        CHECK(false);
    }
    TestNifSmoke();
    TestNifTypedWrappers();
    TestNifCli();
    RunNifVanillaTests();
}

}  // namespace nif_tests
