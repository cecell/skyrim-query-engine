// skqe corpus add-files (src/corpus_assets_pg.h). The Data path and kind rules run always; the rest against a real
// PostgreSQL named by $SKQE_TEST_PG (as tests/test_corpus_pg.inc: a database of its own, dropped at the end), skipped
// (counted) without SKQE_PG support, without $SKQE_TEST_PG or without a server.
// Cases: a loose dds, nif, hkx (damaged and XML), wav, xwm, fuz, lip, pex, psc, tri, tga; a BSA (SE 105) with its files
// (one damaged); a BA2 (not read: 'unsupported'); a damaged dds; fomod and docs files (no Data path); a plugin and a
// macOS "._" file (skipped); the same bytes in two archives (facts read once, the BSA listed once); a rerun (nothing
// redone); a transient read error (nothing stored, the rerun stores it); a missing file and a missing arch_out id;
// a new reader version (every fact redone); two runs at once; the facts equal build-assets' for the same files.
// Included by tests/test_skqe.cpp after test_corpus_pg.inc.
#include "asset_build.h"
#include "corpus_assets_pg.h"

namespace corpusassetstest {

namespace fs = std::filesystem;
using corpuspgtest::Db;
using Rows = std::vector<std::vector<std::string>>;

inline void PutBytes(const fs::path& p, const std::string& b) {
    tfs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary);
    f.write(b.data(), static_cast<std::streamsize>(b.size()));
}

inline std::string Str(const Bytes& b) { return std::string(b.b.begin(), b.b.end()); }
inline std::string Str(const BeBytes& b) { return std::string(b.b.begin(), b.b.end()); }

// Fixtures in the shape beth-asset-metadata's own tests build them.
inline void Sized(Bytes& b, const char* s) { b.u32(static_cast<uint32_t>(strlen(s))).raw(s, strlen(s)); }
inline void Short(Bytes& b, const char* s) { b.u8(static_cast<uint8_t>(strlen(s))).raw(s, strlen(s)); }

inline std::string TexturedNif() {
    Bytes set;
    set.u32(3);
    Sized(set, "textures\\armor\\a.dds");
    Sized(set, "");
    Sized(set, "Armor\\A_n.dds");
    Bytes fx;
    for (uint32_t v : {0u, 0u, 0xFFFFFFFFu, 0u, 0u}) fx.u32(v);
    for (int i = 0; i < 4; ++i) fx.u32(0);
    Sized(fx, "effects\\glow.dds");
    for (int i = 0; i < 4; ++i) fx.u8(0);
    for (int i = 0; i < 10; ++i) fx.u32(0);
    Sized(fx, "effects\\gradient.dds");
    Bytes b;
    const char* line = "Gamebryo File Format, Version 20.2.0.7\n";
    b.raw(line, strlen(line));
    b.u32(0x14020007).u8(1).u32(12).u32(3).u32(100);
    Short(b, "a");
    Short(b, "p");
    Short(b, "e");
    b.u16(3);
    Sized(b, "NiNode");
    Sized(b, "BSShaderTextureSet");
    Sized(b, "BSEffectShaderProperty");
    b.u16(0).u16(1).u16(2);
    b.u32(4).u32(static_cast<uint32_t>(set.b.size())).u32(static_cast<uint32_t>(fx.b.size()));
    b.u32(0).u32(0).u32(0).u32(0);
    b.add(set).add(fx);
    return Str(b);
}

inline Bytes Riff(const char* form, uint16_t tag, uint16_t ch, uint32_t rate, uint32_t avg, uint16_t bits, uint32_t dataSize,
                  const std::vector<uint32_t>& dpds = {}) {
    Bytes b;
    b.raw("RIFF", 4).u32(0).raw(form, 4).raw("fmt ", 4).u32(18);
    b.u16(tag).u16(ch).u32(rate).u32(avg).u16(static_cast<uint16_t>(ch * bits / 8)).u16(bits).u16(0);
    if (!dpds.empty()) {
        b.raw("dpds", 4).u32(static_cast<uint32_t>(dpds.size() * 4));
        for (uint32_t v : dpds) b.u32(v);
    }
    b.raw("data", 4).u32(dataSize);
    for (int i = 0; i < 16; ++i) b.u8(0);
    const uint32_t riffSize = static_cast<uint32_t>(b.b.size() - 8);
    memcpy(b.b.data() + 4, &riffSize, 4);
    return b;
}

inline Bytes Lip() {
    Bytes b;
    b.u32(1).u32(132 * 23 + 28).u32(13).u16(23).u16(3);
    return b;
}

inline std::string Tga() {
    std::string b(18, '\0');
    b[2] = 2;
    b[12] = 8;
    b[14] = 8;
    b[16] = 32;
    b[17] = 8;
    return b + std::string(8 * 8 * 4, '\x7f');
}

inline std::string HkxCorrupt() {
    std::string pk(0x40, '\0');
    const uint32_t vals[][2] = {{0, 0x57E0E057}, {4, 0x10C0C010}, {12, 8}, {20, 200}};
    for (const auto& v : vals) memcpy(&pk[v[0]], &v[1], 4);
    pk[16] = 8;
    pk[17] = 1;
    return pk;
}

// The rules that need no database.
inline void RunRules() {
    std::string dp, opt;
    CHECK(CorpusDataPath("Data/textures/armor", "a.dds", &dp, &opt) && dp == "textures\\armor\\a.dds" && opt.empty());
    CHECK(CorpusDataPath("00 Core/Data/Meshes", "x.NIF", &dp, &opt) && dp == "Meshes\\x.NIF" && opt == "00 Core");
    CHECK(CorpusDataPath("00 Core/textures", "a.dds", &dp, &opt) && dp == "textures\\a.dds" && opt == "00 Core");
    CHECK(CorpusDataPath("Option A/Sub\\Data", "Mod.bsa", &dp, &opt) && dp == "Mod.bsa" && opt == "Option A/Sub");
    CHECK(CorpusDataPath("", "Mod.esp", &dp, &opt) && dp == "Mod.esp" && opt.empty());
    CHECK(CorpusDataPath("Data/meshes/interface/objects", "a.nif", &dp, &opt) && dp == "meshes\\interface\\objects\\a.nif" && opt.empty());  // vanilla meshes\interface is not an installer folder (review 2)
    CHECK(CorpusDataPath("Optional", "Mod_DISTR.ini", &dp, &opt) && dp == "Mod_DISTR.ini" && opt == "Optional");
    // A game folder right under one of the same name, or under "Data", or a core folder under another game folder:
    // the first one was an installer folder.
    CHECK(CorpusDataPath("Optional/Sound/sound/fx", "x.wav", &dp, &opt) && dp == "sound\\fx\\x.wav" && opt == "Optional/Sound");
    CHECK(CorpusDataPath("Patches/DynDOLOD/meshes/lod", "x.nif", &dp, &opt) && dp == "meshes\\lod\\x.nif" && opt == "Patches/DynDOLOD");
    CHECK(CorpusDataPath("Textures/Data/textures", "a.dds", &dp, &opt) && dp == "textures\\a.dds" && opt == "Textures");
    CHECK(CorpusDataPath("My Mod/Data/Textures/x", "a.dds", &dp, &opt) && dp == "Textures\\x\\a.dds" && opt == "My Mod");
    CHECK(CorpusDataPath("Data/Scripts/Source", "a.psc", &dp, &opt) && dp == "Scripts\\Source\\a.psc" && opt.empty());
    CHECK(CorpusDataPath("Source/Scripts", "a.psc", &dp, &opt) && dp == "Source\\Scripts\\a.psc" && opt.empty());
    CHECK(CorpusDataPath("textures/interface", "a.dds", &dp, &opt) && dp == "textures\\interface\\a.dds" && opt.empty());
    CHECK(CorpusDataPath("/00 Core\\meshes/", "a.nif", &dp, &opt) && dp == "meshes\\a.nif" && opt == "00 Core");
    // Outside any data root: ENB / ReShade files, tools, docs.
    CHECK(!CorpusDataPath("enbseries", "enbeffect.fx.ini", &dp, &opt) && dp.empty() && opt.empty());
    CHECK(!CorpusDataPath("", "enblocal.ini", &dp, &opt) && !CorpusDataPath("", "d3d11.dll", &dp, &opt));
    CHECK(!CorpusDataPath("Option A", "x.ini", &dp, &opt));
    CHECK(!CorpusDataPath("Tools/Data/cfg", "tool.json", &dp, &opt));
    CHECK(!CorpusDataPath("Data", "readme.txt", &dp, &opt));
    CHECK(CorpusDataPath("Data", "Mod_KID.ini", &dp, &opt) && dp == "Mod_KID.ini" && opt.empty());
    CHECK(!CorpusDataPath("", "readme.txt", &dp, &opt) && dp.empty() && opt.empty());
    CHECK(!CorpusDataPath("Docs", "manual.pdf", &dp, &opt));
    CHECK(!CorpusDataPath("fomod", "ModuleConfig.xml", &dp, &opt));
    CHECK(!CorpusDataPath("Data/fomod/images", "a.png", &dp, &opt));
    CHECK(!CorpusDataPath("__MACOSX/Data/textures", "._a.dds", &dp, &opt));
    auto kind = [](const std::string& bytes, const char* name) {
        return CorpusContentKind(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), name);
    };
    CHECK(kind(Dds(4, 4), "a.dds") == "dds" && kind(Dds(4, 4), "a.tga") == "dds" && kind("junk", "a.dds") == "dds");
    CHECK(kind(TexturedNif(), "x.btr") == "nif" && kind(HkxCorrupt(), "x.bin") == "hkx" && kind("<?xml", "x.hkx") == "hkx");
    CHECK(kind(std::string("BSA\0", 4), "x") == "bsa" && kind("BTDX", "x") == "ba2" && kind("TES4", "x.bak") == "plugin");
    CHECK(kind(Str(Riff("WAVE", 1, 1, 44100, 88200, 16, 100)), "x") == "wav");
    CHECK(kind(Str(Riff("XWMA", 0x161, 2, 44100, 8000, 16, 100, {1})), "x") == "xwm");
    CHECK(kind("FUZE\x01", "x") == "fuz" && kind(Str(Pex("A", "B", false)), "x") == "pex" && kind(Str(FaceGenTri()), "x") == "tri");
    CHECK(kind("", "a.LIP") == "empty" && kind("", "a.bsa") == "empty" && CorpusKindOfName("a.LIP") == "lip");
    CHECK(kind("x", "a.lip") == "lip" && kind("x", "a.psc") == "psc" && kind("x", "a.DLSTRINGS") == "strings" && kind("x", "a.txt") == "other");
    // The version is our own number; the library commits are information (extractor.note), never part of it.
    CHECK(kAssetDecoderVersion == 2 && CorpusAssetExtractorVersion() == "assets 2" && CorpusAssetExtractorVersion(7) == "assets 7");
    const std::string rn = CorpusAssetReadersNote();
    CHECK(rn.rfind("readers ", 0) == 0 && rn.size() == 8 + 12 + 2 + 12 && rn.find("unknown") == std::string::npos);
    CHECK(CorpusAssetVersionNumber("assets 1; readers 1a9a77786d94, 88e40b402205") == 1 && CorpusAssetVersionNumber("assets 12") == 12 &&
          CorpusAssetVersionNumber("decoder 3; catalog x") == 0 && CorpusAssetVersionNumber("assets x") == 0);
    // What "assets 2" changed: the nif, hkx and pex rows; every other extractor's rows are those of version 1.
    for (const auto& e : CorpusAssetExtractors()) {
        const std::string n = e.name;
        CHECK(e.since == (n == "asset-nif" || n == "asset-hkx" || n == "asset-pex" ? 2 : 1) && e.since <= kAssetDecoderVersion);
    }
}

struct Out {
    std::vector<std::string> lines, errors;
};

// Records an asset extractor version as the database's current one (pg-schema with the test hook): add-files writes only that.
inline void UseVersion(const Db& db, int version) {
    CorpusPgSchemaOptions so;
    so.assetVersionForTest = version;
    so.setDataVersions = true;  // (these tests also go back: 2 -> 1)
    const CorpusPgSchemaResult r = CorpusPgSchema(db.conninfo, std::wstring(), so);
    CHECK(r.exitCode == 0);
    if (r.exitCode) fprintf(stderr, "pg-schema: %s\n", r.error.c_str());
}

// (version: the asset extractor version the run writes, as recorded by UseVersion; these tests start at 1, as the live
// database did, and go to 2 like it.)
inline CorpusAddFilesResult AddFiles(const Db& db, const std::string& root, const std::vector<std::string>& input, Out* out,
                                     std::function<bool(int64_t)> readOk = nullptr, int version = 1, int threads = 3) {
    CorpusAddFilesOptions o;
    o.conninfo = db.conninfo;
    o.shareRoot = root;
    o.threads = threads;
    o.skqeBuild = "test";
    o.assetVersionForTest = version;
    o.batchFiles = 4;  // several write batches even for a few files
    size_t at = 0;
    o.nextLine = [&](std::string* line) {
        if (at >= input.size()) return false;
        *line = input[at++];
        return true;
    };
    std::mutex m;
    o.out = [&](const std::string& s) {
        std::lock_guard<std::mutex> lk(m);
        out->lines.push_back(s);
    };
    o.err = [&](const std::string& s) {
        std::lock_guard<std::mutex> lk(m);
        out->errors.push_back(s);
    };
    o.readOkForTest = std::move(readOk);
    return CorpusAddFiles(o);
}

inline std::string Counts(const Db& db) {
    std::string out;
    for (const char* t : {"content", "file_content", "path", "bsa", "bsa_file", "asset_dds", "asset_nif", "asset_nif_texture", "asset_hkx",
                          "asset_hkx_name", "asset_audio", "asset_lip", "asset_tri", "asset_tri_morph", "asset_tga", "asset_pex",
                          "nif_ref", "hkx_ref", "pex_form_ref", "pex_lookup", "extraction", "extractor"})
        out += std::string(t) + "=" + db.One(std::string("SELECT count(*) FROM skyrim.") + t) + " ";
    return out;
}

inline std::string AssetSnapshot(const Db& db) {
    return Counts(db) + "run=" + db.One("SELECT count(*) FROM skyrim.run") + " maxrun=" +
           db.One("SELECT coalesce(max(run_id), 0) FROM skyrim.run") +
           " hashed=" + db.One("SELECT coalesce(max(hashed_at)::text, '-') FROM skyrim.file_content") +
           " at=" + db.One("SELECT coalesce(max(at)::text, '-') FROM skyrim.extraction");
}

// Every row of one SQLite query, columns joined by '|'.
inline std::vector<std::string> SqliteRows(sqlite3* db, const std::string& sql) {
    std::vector<std::string> out;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) {
        fprintf(stderr, "sqlite: %s\n  %s\n", sqlite3_errmsg(db), sql.c_str());
        ++g_failed;
        return out;
    }
    while (sqlite3_step(st) == SQLITE_ROW) {
        std::string row;
        for (int c = 0; c < sqlite3_column_count(st); ++c) {
            const unsigned char* t = sqlite3_column_text(st, c);
            row += (c ? "|" : "") + (t ? std::string(reinterpret_cast<const char*>(t)) : std::string("N"));
        }
        out.push_back(row);
    }
    sqlite3_finalize(st);
    std::sort(out.begin(), out.end());
    return out;
}

// One fact table of build-assets and the skyrim table it maps to: the columns (SQLite expression, PostgreSQL
// expression), compared row by row per content (hash), for the hashes both hold.
struct FactTable {
    const char* sqlite;
    const char* pg;
    std::vector<std::pair<std::string, std::string>> cols;
};

inline const std::vector<FactTable>& FactTables() {
    auto b = [](const char* c) { return std::make_pair(std::string(c), std::string("x.") + c + "::int::text"); };
    auto r = [](const char* c) {
        return std::make_pair("printf('%.3f', " + std::string(c) + ")", "round(x." + std::string(c) + "::numeric, 3)::text");
    };
    auto p = [](const char* c) { return std::make_pair(std::string(c), std::string("x.") + c + "::text"); };
    static const std::vector<FactTable> t = {
        {"dds", "asset_dds", {p("width"), p("height"), p("format"), p("dxgi"), p("mips"), b("is_cubemap"), b("is_srgb"), b("has_alpha"), b("is_dx10"), p("array_size")}},
        {"tga", "asset_tga", {p("width"), p("height"), p("bits"), p("image_type"), b("has_alpha"), b("rle")}},
        {"nif", "asset_nif", {p("version"), p("user_version"), p("bs_version"), p("block_count"), p("shape_count"), p("vertex_count"), p("triangle_count"), p("game"), p("skin_strips"), p("unread_shapes")}},
        {"nif_textures", "asset_nif_texture", {p("idx"), p("block"), p("slot"), {"texture", "(SELECT pa.path FROM skyrim.path pa WHERE pa.path_id = x.texture_path_id)"}}},
        {"audio", "asset_audio", {p("container"), p("codec"), p("sample_rate"), p("channels"), p("bits_per_sample"), p("avg_bit_rate"), r("duration"), p("lip_size"), p("lip_units")}},
        {"lip", "asset_lip", {p("version"), p("units")}},
        {"pex", "asset_pex", {p("script_name"), p("parent_script")}},
        {"hkx", "asset_hkx", {p("havok_version"), p("pointer_size"), p("game"), b("is_valid"), p("content"), r("duration"), p("frame_count"), p("annotation_count"), p("variable_count"), p("transform_tracks"), p("float_tracks"), p("event_count"), p("clip_count"), p("animation_count")}},
        {"hkx_names", "asset_hkx_name", {p("idx"), p("kind"), p("name"), r("time"), p("type"), p("track")}},
        {"tri", "asset_tri", {p("version"), p("vertex_count"), p("triangle_count"), p("uv_count"), p("morph_count"), p("modifier_count")}},
        {"tri_morphs", "asset_tri_morph", {p("idx"), p("kind"), p("name")}},
    };
    return t;
}

// Compares every fact table; returns the number of rows compared, counts each difference as a failure.
inline int64_t CompareWithBuildAssets(const Db& db, sqlite3* sq) {
    int64_t compared = 0;
    for (const FactTable& t : FactTables()) {
        std::string sc = "lower(hex(f.hash))", pc = "encode(c.sha256, 'hex')";
        for (const auto& c : t.cols) {
            sc += ", coalesce(" + (c.first.find('(') == std::string::npos ? "t." + c.first : c.first) + ", 'N')";
            pc += ", coalesce(" + c.second + ", 'N')";
        }
        std::string sqliteSql = "SELECT DISTINCT " + sc + " FROM " + t.sqlite + " t JOIN files f USING (file_id) WHERE f.hash IS NOT NULL";
        // printf('%.3f', NULL) is '' in SQLite: NULL reals as 'N' too.
        for (const auto& c : t.cols)
            if (c.first.rfind("printf", 0) == 0) {
                const std::string col = c.first.substr(c.first.find(", ") + 2, c.first.size() - c.first.find(", ") - 3);
                const std::string from = "coalesce(" + c.first + ", 'N')";
                const size_t at = sqliteSql.find(from);
                if (at != std::string::npos)
                    sqliteSql.replace(at, from.size(), "CASE WHEN t." + col + " IS NULL THEN 'N' ELSE " + c.first + " END");
            }
        const std::vector<std::string> want = SqliteRows(sq, sqliteSql);
        std::set<std::string> hashes;
        for (const auto& w : want) hashes.insert(w.substr(0, 64));
        const Rows got = db.Q("SELECT " + pc + " FROM skyrim." + t.pg + " x JOIN skyrim.content c USING (content_id)");
        std::vector<std::string> have;
        for (const auto& row : got) {
            if (!hashes.count(row[0])) continue;
            std::string s;
            for (size_t i = 0; i < row.size(); ++i) s += (i ? "|" : "") + row[i];
            have.push_back(s);
        }
        std::sort(have.begin(), have.end());
        if (want != have) {
            ++g_failed;
            fprintf(stderr, "  facts of %s differ from build-assets' (%zu rows there, %zu here)\n", t.sqlite, want.size(), have.size());
            for (const auto& w : want) fprintf(stderr, "    build-assets: %s\n", w.c_str());
            for (const auto& h : have) fprintf(stderr, "    add-files:    %s\n", h.c_str());
        } else {
            ++g_passed;
        }
        compared += static_cast<int64_t>(want.size());
    }
    return compared;
}

inline void Run() {
    RunRules();
    if (!CorpusPgBuilt()) {
        SKIP_TEST("corpus add-files: this build has no PostgreSQL support (SKQE_PG)");
        return;
    }
    std::string server;
    if (!skqe::platform::GetEnvUtf8("SKQE_TEST_PG", &server) || server.empty()) {
        SKIP_TEST("corpus add-files: SKQE_TEST_PG is not set to a test PostgreSQL server");
        return;
    }
    std::string err;
    Rows rows;
    if (!CorpusPgQuery(server, "SELECT 1", &rows, &err)) {
        SKIP_TEST("corpus add-files: no test PostgreSQL at SKQE_TEST_PG (%s)", err.c_str());
        return;
    }
    const std::string stamp = std::to_string(skqe::platform::ProcessId()) + "_" + std::to_string(static_cast<long long>(time(nullptr)));
    const std::string dbName = "skqe_test_af_" + stamp, dbName2 = "skqe_test_af2_" + stamp;
    if (!CorpusPgQuery(server, "CREATE DATABASE " + dbName, nullptr, &err) ||
        !CorpusPgQuery(server, "CREATE DATABASE " + dbName2, nullptr, &err)) {
        SKIP_TEST("corpus add-files: the SKQE_TEST_PG role cannot create a database (%s)", err.c_str());
        return;
    }
    Db db{server + " dbname=" + dbName}, db2{server + " dbname=" + dbName2};
    for (const Db* d : {&db, &db2}) {
        CHECK(CorpusPgQuery(d->conninfo, corpuspgtest::kPublicTables, nullptr, &err));
        UseVersion(*d, 1);
    }
    // Another version than the database's: refused, nothing written.
    {
        Out o;
        const CorpusAddFilesResult r = AddFiles(db, "/nowhere", {"1\tx.dds"}, &o, nullptr, 2);
        CHECK(r.exitCode == 1 && r.error.find("current asset extractor is assets 1, this skqe writes assets 2") != std::string::npos);
        CHECK(db.N("SELECT count(*) FROM skyrim.run") == 0);
    }

    const fs::path dir = tfs::temp_directory_path() / ("skqe_tests_corpusassets_" + std::to_string(skqe::platform::ProcessId()));
    std::error_code ec;
    tfs::remove_all(dir, ec);
    const fs::path share = dir / "share";
    const std::string ddsA = Dds(4, 4), ddsB = Dds(8, 8);
    const std::string xwm = Str(Riff("XWMA", 0x161, 2, 44100, 8000, 16, 16000, {40000, 176400 * 2}));
    std::string fuz = "FUZE";
    {
        Bytes h;
        h.u32(1).u32(16);
        fuz += Str(h) + Str(Lip()) + xwm;
    }
    const std::string bsaBytes = Bsa("textures\\sub", {{"b.dds", ddsB}, {"c.dds", ddsA}, {"bad.dds", "DDS junk"}});
    std::string ddsHuge = Dds(4, 4);  // a mip count of 0xFFFFFFFF: fits no integer column
    for (int i = 0; i < 4; ++i) ddsHuge[28 + i] = static_cast<char>(0xFF);
    ddsHuge[10] = 0x02;  // flags: DDSD_MIPMAPCOUNT, so the count is read
    struct F {
        const char* mod;
        const char* rel;
        const char* name;
        std::string bytes;
    };
    const std::vector<F> files = {
        {"ModA", "Data/textures", "a.dds", ddsA},                                       // 1
        {"ModA", "Data/textures", "bad.dds", std::string("DDS ") + std::string(20, '\0')},  // 2 damaged
        {"ModA", "Data/meshes", "m.nif", TexturedNif()},                                // 3
        {"ModA", "Data/meshes", "anim.hkx", HkxCorrupt()},                              // 4 damaged
        {"ModA", "Data/meshes", "x.hkx", "<?xml version=\"1.0\"?><hkpackfile>" + std::string(64, ' ')},  // 5 unsupported
        {"ModA", "Data/sound/fx", "s.wav", Str(Riff("WAVE", 1, 1, 44100, 88200, 16, 88200 * 3))},     // 6
        {"ModA", "Data/sound/voice/test.esp/malenord", "v_00012345_1.xwm", xwm},        // 7
        {"ModA", "Data/sound/voice/test.esp/malenord", "v_00012345_2.fuz", fuz},        // 8
        {"ModA", "Data/sound/voice/test.esp/malenord", "v_00012345_1.lip", Str(Lip())},  // 9
        {"ModA", "Data/scripts", "Test.pex", Str(Pex("MyQuestScript", "Quest", true))},  // 10
        {"ModA", "Data/meshes", "head.tri", Str(FaceGenTri())},                         // 11
        {"ModA", "Data/textures", "t.tga", Tga()},                                      // 12
        {"ModA", "Data", "ModA.bsa", bsaBytes},                                         // 13
        {"ModA", "Data", "ModA.esp", "TES4"},                                           // 14 skipped (plugin)
        {"ModA", "fomod", "info.xml", "<fomod/>"},                                      // 15 no Data path
        {"ModA", "", "readme.txt", "read me"},                                          // 16 no Data path
        {"ModA", "Data/textures", "._a.dds", "mac"},                                    // 17 skipped (macOS)
        {"ModA", "Data", "Thing.ba2", "BTDX" + std::string(20, '\1')},                  // 18 unsupported
        {"ModA", "Data/scripts/source", "Test.psc", "Scriptname Test"},                 // 19
        {"ModB", "00 Core/textures", "a.dds", ddsA},                                    // 20 same bytes as 1
        {"ModB", "00 Core", "ModA.bsa", bsaBytes},                                      // 21 same BSA
        {"ModB", "00 Core/meshes", "empty.nif", ""},                                    // 22 empty
        {"ModB", "00 Core", "Empty.bsa", ""},                                           // 23 the same empty content
        {"ModB", "00 Core/textures", "huge.dds", ddsHuge},                              // 24 a number too large
    };
    // nas-corpus's rows: one output folder, two archives, a file each.
    const std::string setup =
        "INSERT INTO paths (id, path, kind) VALUES (1, 'mods', 'out');"
        "INSERT INTO archives (id, fk_path, name, type, file_name, mtime, size, fk_out_path, lang) VALUES "
        "(1, 1, 'ModA', '7z', 'ModA.7z', now(), 1, 1, 'english'), (2, 1, 'ModB', '7z', 'ModB.7z', now(), 1, 1, 'english');";
    for (const Db* d : {&db, &db2}) CHECK(CorpusPgQuery(d->conninfo, setup, nullptr, &err));
    std::vector<std::string> input;
    std::string inserts;
    for (size_t i = 0; i < files.size(); ++i) {
        const F& f = files[i];
        const std::string rel = f.rel;
        PutBytes(share / "mods" / f.mod / (rel.empty() ? std::string(".") : rel) / f.name, f.bytes);
        const uint32_t crc = CorpusCrc32(0, reinterpret_cast<const uint8_t*>(f.bytes.data()), f.bytes.size());
        inserts += "INSERT INTO arch_out (id, fk_arch, rel_path, filename, mtime, size, crc) VALUES (" + std::to_string(i + 1) + ", " +
                   (std::string(f.mod) == "ModA" ? "1" : "2") + ", '" + rel + "', '" + f.name + "', '2025-01-02 03:04:05+00', " +
                   std::to_string(f.bytes.size()) + ", " + std::to_string(static_cast<int32_t>(crc)) + ");";
        input.push_back(std::to_string(i + 1) + "\tmods/" + f.mod + "/" + (rel.empty() ? "" : rel + "/") + f.name);
    }
    // A row whose file is not on the share.
    inserts += "INSERT INTO arch_out (id, fk_arch, rel_path, filename, size) VALUES (100, 1, 'Data/textures', 'missing.dds', 10);";
    for (const Db* d : {&db, &db2}) CHECK(CorpusPgQuery(d->conninfo, inserts, nullptr, &err));
    const std::string root = share.string();
    const int64_t total = static_cast<int64_t>(files.size()), processed = total - 2;  // less the plugin and the "._" file

    // 1. Everything, with a read of s.wav (6) failing: it gives an error line and nothing of it is stored.
    Out o1;
    const CorpusAddFilesResult r1 = AddFiles(db, root, input, &o1, [](int64_t id) { return id != 6; });
    CHECK(r1.exitCode == 1 && r1.error.empty() && r1.errors == 1 && r1.lines == total && r1.done == total);
    CHECK(o1.errors.size() == 1 && o1.errors[0].rfind("6\t", 0) == 0);
    CHECK(r1.skipped == 2 && r1.alreadyThere == 0);
    CHECK(!o1.lines.empty() && o1.lines.back().find("\"done\":true") != std::string::npos);
    CHECK(db.N("SELECT count(*) FROM skyrim.file_content") == processed - 1);
    CHECK(db.N("SELECT count(*) FROM skyrim.file_content WHERE arch_out_id IN (6, 14, 17)") == 0);
    CHECK(r1.bsasListed == 2 && r1.bsaFiles == 3);  // the BSA once (two archives hold it), the BA2

    // 2. The same list again: only s.wav is read.
    Out o2;
    const CorpusAddFilesResult r2 = AddFiles(db, root, input, &o2);
    CHECK(r2.exitCode == 0 && r2.errors == 0 && o2.errors.empty());
    CHECK(r2.alreadyThere == processed - 1 && r2.skipped == 2);
    CHECK(o2.lines.back().find("\"hashed\":1,") != std::string::npos);
    CHECK(db.N("SELECT count(*) FROM skyrim.file_content") == processed);

    // What is stored.
    auto contentOf = [&](int64_t archOut) {
        return db.One("SELECT content_id FROM skyrim.file_content WHERE arch_out_id = " + std::to_string(archOut));
    };
    auto kindOf = [&](int64_t archOut) {
        return db.One("SELECT c.kind FROM skyrim.file_content f JOIN skyrim.content c USING (content_id) WHERE f.arch_out_id = " +
                      std::to_string(archOut));
    };
    auto status = [&](int64_t archOut) {
        return db.One("SELECT string_agg(x.status, ',') FROM skyrim.extraction x JOIN skyrim.file_content f USING (content_id) "
                      "WHERE f.arch_out_id = " + std::to_string(archOut));
    };
    auto pathOf = [&](int64_t archOut) {
        return db.One("SELECT coalesce(p.path, 'NULL') || ' / ' || coalesce(f.option, 'NULL') FROM skyrim.file_content f LEFT JOIN "
                      "skyrim.path p ON p.path_id = f.data_path_id WHERE f.arch_out_id = " + std::to_string(archOut));
    };
    const char* kinds[] = {"", "dds", "dds", "nif", "hkx", "hkx", "wav", "xwm", "fuz", "lip", "pex", "tri", "tga", "bsa", "<none>",
                           "other", "other", "<none>", "ba2", "psc", "dds", "bsa", "empty", "empty", "dds"};
    for (int64_t i = 1; i <= total; ++i) CHECK(kindOf(i) == kinds[i]);
    CHECK(pathOf(1) == "textures\\a.dds / NULL" && pathOf(20) == "textures\\a.dds / 00 Core");
    CHECK(pathOf(13) == "ModA.bsa / NULL" && pathOf(21) == "ModA.bsa / 00 Core");
    CHECK(pathOf(15) == "NULL / NULL" && pathOf(16) == "NULL / NULL" && pathOf(19) == "scripts\\source\\Test.psc / NULL");
    CHECK(pathOf(7) == "sound\\voice\\test.esp\\malenord\\v_00012345_1.xwm / NULL");
    CHECK(db.One("SELECT mtime = '2025-01-02 03:04:05+00' AND crc IS NOT NULL FROM skyrim.file_content WHERE arch_out_id = 1") == "t");
    // The same bytes in two archives: one content, its facts once.
    CHECK(contentOf(1) == contentOf(20) && status(1) == "ok" && db.N("SELECT count(*) FROM skyrim.asset_dds WHERE content_id = " + contentOf(1)) == 1);
    CHECK(db.One("SELECT width || 'x' || height || ' ' || format || ' ' || mips || ' ' || is_dx10 FROM skyrim.asset_dds WHERE content_id = " +
                 contentOf(1)) == "4x4 BC1 (DXT1) 1 false");
    CHECK(status(2) == "unreadable" && db.N("SELECT count(*) FROM skyrim.asset_dds WHERE content_id = " + contentOf(2)) == 0);
    CHECK(db.One("SELECT message FROM skyrim.extraction WHERE content_id = " + contentOf(2)).find("dds:") == 0);
    CHECK(status(3) == "ok" && db.One("SELECT version || ' ' || bs_version || ' ' || block_count FROM skyrim.asset_nif WHERE content_id = " +
                                      contentOf(3)) == "20.2.0.7 100 3");
    CHECK(db.One("SELECT string_agg(p.path, ',' ORDER BY t.idx) FROM skyrim.asset_nif_texture t JOIN skyrim.path p ON p.path_id = "
                 "t.texture_path_id WHERE t.content_id = " + contentOf(3)) ==
          "textures\\armor\\a.dds,textures\\armor\\a_n.dds,textures\\effects\\glow.dds,textures\\effects\\gradient.dds");
    CHECK(status(4) == "unreadable" && db.One("SELECT is_valid FROM skyrim.asset_hkx WHERE content_id = " + contentOf(4)) == "f");
    CHECK(status(5) == "unsupported");
    // Empty files: one content of kind 'empty', whatever their names; no facts, no BSA row.
    CHECK(contentOf(22) == contentOf(23) && status(22) == "\\N" &&
          db.N("SELECT count(*) FROM skyrim.bsa WHERE content_id = " + contentOf(22)) == 0);
    // A value no column holds: NULL, extraction 'partial', the run goes on.
    CHECK(status(24) == "partial" && db.One("SELECT coalesce(mips::text, 'null') || ' ' || width FROM skyrim.asset_dds WHERE content_id = " +
                                            contentOf(24)) == "null 4");
    CHECK(status(6) == "ok" && db.One("SELECT container || ' ' || codec || ' ' || sample_rate || ' ' || round(duration::numeric, 2) FROM "
                                      "skyrim.asset_audio WHERE content_id = " + contentOf(6)) == "wav PCM 44100 3.00");
    CHECK(status(7) == "ok" && db.One("SELECT container || ' ' || round(duration::numeric, 2) FROM skyrim.asset_audio WHERE content_id = " +
                                      contentOf(7)) == "xwm 2.00");
    CHECK(status(8) == "ok" && db.One("SELECT container || ' ' || lip_size || ' ' || lip_units FROM skyrim.asset_audio WHERE content_id = " +
                                      contentOf(8)) == "fuz 16 23");
    CHECK(status(9) == "ok" && db.One("SELECT version || ' ' || units FROM skyrim.asset_lip WHERE content_id = " + contentOf(9)) == "1 23");
    // (the fixture is a header without a body: its calls cannot be read, as build-assets says in files.error since schema 7)
    CHECK(status(10) == "partial" && db.One("SELECT message FROM skyrim.extraction WHERE content_id = " + contentOf(10)).rfind("pex calls: ", 0) == 0);
    CHECK(db.N("SELECT count(*) FROM skyrim.pex_form_ref") + db.N("SELECT count(*) FROM skyrim.pex_lookup") == 0);
    CHECK(
          db.One("SELECT script_name || ' ' || parent_script || ' ' || game || ' ' || source_file || ' ' || user_name || ' ' || "
                 "machine_name || ' ' || to_char(compiled_at AT TIME ZONE 'UTC', 'YYYY-MM-DD') FROM skyrim.asset_pex WHERE content_id = " +
                 contentOf(10)) == "MyQuestScript Quest skyrim Test.psc user machine 2020-07-04");
    CHECK(status(11) == "ok" && db.One("SELECT version || ' ' || vertex_count || ' ' || morph_count || ' ' || modifier_count FROM "
                                       "skyrim.asset_tri WHERE content_id = " + contentOf(11)) == "FRTRI003 3 2 1");
    CHECK(db.One("SELECT string_agg(kind || ':' || name, ',' ORDER BY idx) FROM skyrim.asset_tri_morph WHERE content_id = " + contentOf(11)) ==
          "morph:Aah,morph:BigAah,modifier:Blink");
    CHECK(status(12) == "ok" && db.One("SELECT width || ' ' || bits || ' ' || has_alpha FROM skyrim.asset_tga WHERE content_id = " +
                                       contentOf(12)) == "8 32 true");
    CHECK(status(15) == "\\N" && status(19) == "\\N");  // no reader for these kinds: no extraction row
    CHECK(db.One("SELECT encode(magic, 'escape') FROM skyrim.content WHERE content_id = " + contentOf(16)) == "read me");
    // The BSA: once, its files with their own contents and facts; the c.dds inside is the loose a.dds's content.
    CHECK(contentOf(13) == contentOf(21) && status(13) == "ok");
    CHECK(db.One("SELECT version || ' ' || file_count || ' ' || unpacked_bytes || ' ' || status FROM skyrim.bsa WHERE content_id = " +
                 contentOf(13)) == "105 3 " + std::to_string(ddsA.size() + ddsB.size() + 8) + " ok");
    CHECK(db.One("SELECT string_agg(p.path || '=' || coalesce(c.kind, '-'), ',' ORDER BY p.path) FROM skyrim.bsa_file b JOIN skyrim.path p "
                 "USING (path_id) LEFT JOIN skyrim.content c USING (content_id) WHERE b.bsa_id = " + contentOf(13)) ==
          "textures\\sub\\b.dds=dds,textures\\sub\\bad.dds=dds,textures\\sub\\c.dds=dds");
    CHECK(db.One("SELECT content_id FROM skyrim.bsa_file b JOIN skyrim.path p USING (path_id) WHERE p.path = 'textures\\sub\\c.dds'") ==
          contentOf(1));
    CHECK(db.One("SELECT x.status FROM skyrim.bsa_file b JOIN skyrim.path p USING (path_id) JOIN skyrim.extraction x USING (content_id) "
                 "WHERE p.path = 'textures\\sub\\b.dds'") == "ok");
    CHECK(db.One("SELECT x.status FROM skyrim.bsa_file b JOIN skyrim.path p USING (path_id) JOIN skyrim.extraction x USING (content_id) "
                 "WHERE p.path = 'textures\\sub\\bad.dds'") == "unreadable");
    CHECK(status(18) == "unsupported" && db.One("SELECT status FROM skyrim.bsa WHERE content_id = " + contentOf(18)) == "unsupported");
    CHECK(db.N("SELECT count(*) FROM skyrim.extraction x JOIN skyrim.extractor e USING (extractor_id) WHERE e.version <> '" +
               CorpusAssetExtractorVersion(1) + "'") == 0);
    // Written current (extraction.is_current), the readers' commits stored for information.
    CHECK(db.N("SELECT count(*) FROM skyrim.extraction WHERE NOT is_current") == 0 && db.N("SELECT count(*) FROM skyrim.extraction") > 15);
    CHECK(db.One("SELECT string_agg(DISTINCT note, ',') FROM skyrim.extractor WHERE name LIKE 'asset-%'") == CorpusAssetReadersNote());
    CHECK(o2.lines.back().find("\"readers\":\"" + CorpusAssetReadersNote() + "\"") != std::string::npos);
    CHECK(db.N("SELECT count(*) FROM skyrim.run") == 2 && db.N("SELECT count(*) FROM skyrim.run WHERE status = 'ok' AND finished_at IS NOT NULL") == 2);

    // The facts equal build-assets' for the same files (its Data folder: ModA's).
    {
        AssetOptions ao;
        ao.data = (share / "mods" / "ModA" / "Data").wstring();
        ao.hash = true;
        const std::wstring outDb = (dir / "assets.db").wstring();
        sqlite3* sq = BuildFixture(ao, outDb);
        if (sq) {
            const int64_t n = CompareWithBuildAssets(db, sq);
            CHECK(n >= 15);
            sqlite3_close(sq);
        }
    }

    // 3. Again: nothing redone, nothing written (no run row).
    const std::string before = AssetSnapshot(db);
    Out o3;
    const CorpusAddFilesResult r3 = AddFiles(db, root, input, &o3);
    CHECK(r3.exitCode == 0 && r3.alreadyThere == processed && r3.bytesRead == 0 && r3.newContents == 0 && r3.factsWritten == 0);
    CHECK(AssetSnapshot(db) == before);

    // 4. A missing file and a missing arch_out id: error lines, exit 1, nothing written.
    Out o4;
    const CorpusAddFilesResult r4 = AddFiles(db, root, {"100\tmods/ModA/Data/textures/missing.dds", "999\tmods/ModA/x.dds", "bad line"}, &o4);
    CHECK(r4.exitCode == 1 && r4.errors == 3 && o4.errors.size() == 3);
    std::sort(o4.errors.begin(), o4.errors.end());
    CHECK(o4.errors[0].rfind("100\tcannot open", 0) == 0 && o4.errors[1].rfind("999\tno public.arch_out row", 0) == 0 &&
          o4.errors[2].rfind("?\t", 0) == 0);
    CHECK(AssetSnapshot(db) == before);

    // 5. A file whose bytes changed under the same arch_out id (crc and size differ): hashed and linked again.
    {
        const std::string now = Dds(8, 8);
        PutBytes(share / "mods" / "ModA" / "Data" / "textures" / "a.dds", now);
        const uint32_t crc = CorpusCrc32(0, reinterpret_cast<const uint8_t*>(now.data()), now.size());
        for (const Db* d : {&db, &db2})
            CHECK(CorpusPgQuery(d->conninfo, "UPDATE arch_out SET size = " + std::to_string(now.size()) + ", crc = " +
                                                 std::to_string(static_cast<int32_t>(crc)) + " WHERE id = 1",
                                nullptr, &err));
        Out o5;
        const CorpusAddFilesResult r5 = AddFiles(db, root, input, &o5);
        CHECK(r5.exitCode == 0 && r5.alreadyThere == processed - 1 && r5.newContents == 0);  // the bytes of b.dds in the BSA
        CHECK(contentOf(1) != contentOf(20) &&
              contentOf(1) == db.One("SELECT content_id FROM skyrim.bsa_file b JOIN skyrim.path p USING (path_id) WHERE p.path = "
                                     "'textures\\sub\\b.dds'"));
    }

    // 6. A new reader version, 1 -> 2 as on the live database: pg-schema keeps the rows of the extractors whose output did not
    // change (dds, audio, lip, tri, tga, the BSA listing: re-pointed to version 2, current); the nif, hkx and pex files are read
    // again and their rows replaced, nothing else.
    auto part = [](const std::string& c, const char* t) {
        const std::string s = " " + c, key = std::string(" ") + t + "=";
        const size_t at = s.find(key);
        return at == std::string::npos ? std::string("?") : s.substr(at + key.size(), s.find(' ', at + 1) - at - key.size());
    };
    const std::string counts = Counts(db);
    const int64_t assetEx = db.N("SELECT count(*) FROM skyrim.extraction x JOIN skyrim.extractor e USING (extractor_id) WHERE e.name LIKE 'asset-%'");
    UseVersion(db, 2);
    CHECK(db.N("SELECT count(*) FROM skyrim.extraction x JOIN skyrim.extractor e USING (extractor_id) WHERE NOT x.is_current") == 4);
    CHECK(db.One("SELECT string_agg(DISTINCT e.name, ',' ORDER BY e.name) FROM skyrim.extraction x JOIN skyrim.extractor e USING "
                 "(extractor_id) WHERE NOT x.is_current") == "asset-hkx,asset-nif,asset-pex");
    Out o6;
    const CorpusAddFilesResult r6 = AddFiles(db, root, input, &o6, nullptr, 2);
    // m.nif, anim.hkx, x.hkx and Test.pex read again; the rest (the BSAs too: only dds inside) already there
    CHECK(r6.exitCode == 0 && r6.alreadyThere == processed - 4 && r6.newContents == 0 && r6.factsWritten == 4);
    CHECK(r6.bsasListed == 0 && o6.lines.back().find("\"hashed\":4,") != std::string::npos);
    CHECK(db.N("SELECT count(*) FROM skyrim.extraction WHERE NOT is_current") == 0);
    CHECK(db.N("SELECT count(*) FROM skyrim.extraction x JOIN skyrim.extractor e USING (extractor_id) WHERE e.name LIKE 'asset-%'") == assetEx);
    CHECK(db.N("SELECT count(*) FROM skyrim.extraction x JOIN skyrim.extractor e USING (extractor_id) WHERE e.name LIKE 'asset-%' AND "
               "e.version = '" + CorpusAssetExtractorVersion(2) + "'") == assetEx);
    for (const char* t : {"asset_dds", "asset_nif", "asset_nif_texture", "asset_hkx", "asset_audio", "asset_lip", "asset_tri", "asset_tri_morph",
                          "asset_tga", "asset_pex", "bsa", "bsa_file"})
        CHECK(db.One(std::string("SELECT count(*) FROM skyrim.") + t) == part(counts, t));
    Out o7;
    CHECK(AddFiles(db, root, input, &o7, nullptr, 2).alreadyThere == processed);
    // Once more with --kinds nif,hkx,pex: nothing is stale, nothing read.
    {
        CorpusAddFilesOptions ko;
        Out ok;
        size_t at = 0;
        ko.conninfo = db.conninfo;
        ko.shareRoot = root;
        ko.kinds = {"nif", "hkx", "pex"};
        ko.nextLine = [&](std::string* line) {
            if (at >= input.size()) return false;
            *line = input[at++];
            return true;
        };
        const CorpusAddFilesResult kr = CorpusAddFiles(ko);
        CHECK(kr.exitCode == 0 && kr.bytesRead == 0 && kr.factsWritten == 0);
    }

    // 7. Two runs at once into a fresh database: no failure, the same rows as one run.
    {
        Out a, b;
        CorpusAddFilesResult ra, rb;
        UseVersion(db2, 2);
        std::thread ta([&] { ra = AddFiles(db2, root, input, &a, nullptr, 2, 2); });
        std::thread tb([&] { rb = AddFiles(db2, root, input, &b, nullptr, 2, 2); });
        ta.join();
        tb.join();
        CHECK(ra.exitCode == 0 && rb.exitCode == 0 && a.errors.empty() && b.errors.empty());
        std::string c1 = Counts(db), c2 = Counts(db2);
        // db has the version 1 extractors and extraction rows too: compare the tables of rows.
        for (const char* t : {"file_content", "bsa", "bsa_file", "asset_dds", "asset_nif", "asset_nif_texture", "asset_hkx", "asset_audio",
                              "asset_lip", "asset_tri", "asset_tri_morph", "asset_tga", "asset_pex"})
            CHECK(part(c1, t) == part(c2, t));
        Out c;
        CHECK(AddFiles(db2, root, input, &c, nullptr, 2).alreadyThere == processed);

        // 8. Three runs at once across a version change that keeps nothing (2 -> 1: an older version never takes a newer one's
        // rows): no failure, every fact of version 1, the same rows.
        const std::string before3 = Counts(db2);
        UseVersion(db2, 1);
        CHECK(db2.N("SELECT count(*) FROM skyrim.extraction WHERE is_current") == 0);
        Out d[3];
        CorpusAddFilesResult rd[3];
        std::vector<std::thread> ts;
        for (int k = 0; k < 3; ++k) ts.emplace_back([&, k] { rd[k] = AddFiles(db2, root, input, &d[k], nullptr, 1, 2); });
        for (auto& t : ts) t.join();
        for (int k = 0; k < 3; ++k) CHECK(rd[k].exitCode == 0 && d[k].errors.empty() && rd[k].error.empty());
        for (int k = 0; k < 3; ++k)
            for (const auto& e : d[k].errors) fprintf(stderr, "  run %d: %s\n", k, e.c_str());
        CHECK(db2.N("SELECT count(*) FROM skyrim.extraction x JOIN skyrim.extractor e USING (extractor_id) WHERE e.name LIKE 'asset-%' "
                    "AND e.version <> '" + CorpusAssetExtractorVersion(1) + "'") == 0);
        CHECK(db2.N("SELECT count(*) FROM skyrim.extraction x JOIN skyrim.extractor e USING (extractor_id) WHERE e.name = 'bsa-list' "
                    "AND e.version <> '" + CorpusAssetExtractorVersion(1) + "'") == 0);
        CHECK(db2.N("SELECT count(*) FROM skyrim.extraction WHERE NOT is_current") == 0);
        // And up again (1 -> 3): the rows of the extractors whose output is that of version 1 (since 1) are kept; nif, hkx and
        // pex (since 2) are read again.
        UseVersion(db2, 3);
        CHECK(db2.One("SELECT string_agg(DISTINCT e.name, ',' ORDER BY e.name) FROM skyrim.extraction x JOIN skyrim.extractor e USING "
                      "(extractor_id) WHERE NOT x.is_current") == "asset-hkx,asset-nif,asset-pex");
        Out up;
        CHECK(AddFiles(db2, root, input, &up, nullptr, 3, 2).factsWritten == 4);
        CHECK(db2.N("SELECT count(*) FROM skyrim.extraction x JOIN skyrim.extractor e USING (extractor_id) WHERE e.version <> '" +
                    CorpusAssetExtractorVersion(3) + "'") == 0);
        const std::string after3 = Counts(db2);
        for (const char* t : {"file_content", "bsa", "bsa_file", "asset_dds", "asset_nif", "asset_nif_texture", "asset_hkx", "asset_hkx_name",
                              "asset_audio", "asset_lip", "asset_tri", "asset_tri_morph", "asset_tga", "asset_pex"})
            CHECK(part(after3, t) == part(before3, t));
    }

    // 9. Back to version 1 after 2 (A, B, A): the BSAs are listed again, not trusted from A's old rows.
    {
        UseVersion(db, 1);
        Out o;
        const CorpusAddFilesResult r = AddFiles(db, root, input, &o);
        CHECK(r.exitCode == 0 && r.bsasListed == 2);
        CHECK(db.N("SELECT count(*) FROM skyrim.extraction x JOIN skyrim.extractor e USING (extractor_id) WHERE e.version <> '" +
                   CorpusAssetExtractorVersion(1) + "'") == 0);
    }

    // 10. Only the Data path rules give another path (here: the arch_out row moved under an option folder): the row is
    // updated, the file is not read.
    {
        CHECK(CorpusPgQuery(db.conninfo, "UPDATE arch_out SET rel_path = 'Opt/Data/textures' WHERE id = 12", nullptr, &err));
        Out o;
        const CorpusAddFilesResult r = AddFiles(db, root, input, &o);
        CHECK(r.exitCode == 0 && r.relinked == 1 && r.bytesRead == 0 && r.alreadyThere == processed - 1);
        CHECK(pathOf(12) == "textures\\t.tga / Opt");
    }

    // 12. A row the database refuses (here a CHECK made for the test; on the NAS an unforeseen value): its batch is
    // written file by file, the refused file is an error line, the others are stored.
    {
        CHECK(CorpusPgQuery(db.conninfo,
                            "ALTER TABLE skyrim.asset_dds ADD CONSTRAINT test_no_width_12 CHECK (width <> 12);"
                            "INSERT INTO archives (id, fk_path, name, type, file_name, mtime, size, fk_out_path) VALUES (4, 1, 'ModD', '7z', "
                            "'ModD.7z', now(), 1, 1)",
                            nullptr, &err));
        const std::string w12 = Dds(12, 4), w16 = Dds(16, 16);
        std::vector<std::string> list;
        int64_t id = 300;
        for (const std::string* b : {&w12, &w16}) {
            const std::string name = id == 300 ? "w12.dds" : "w16.dds";
            PutBytes(share / "mods" / "ModD" / "textures" / name, *b);
            const uint32_t crc = CorpusCrc32(0, reinterpret_cast<const uint8_t*>(b->data()), b->size());
            CHECK(CorpusPgQuery(db.conninfo,
                                "INSERT INTO arch_out (id, fk_arch, rel_path, filename, mtime, size, crc) VALUES (" + std::to_string(id) +
                                    ", 4, 'textures', '" + name + "', '2025-01-02 03:04:05+00', " + std::to_string(b->size()) + ", " +
                                    std::to_string(static_cast<int32_t>(crc)) + ")",
                                nullptr, &err));
            list.push_back(std::to_string(id) + "\tmods/ModD/textures/" + name);
            ++id;
        }
        Out o;
        const CorpusAddFilesResult r = AddFiles(db, root, list, &o);
        CHECK(r.exitCode == 1 && r.error.empty() && o.errors.size() == 1 && o.errors[0].rfind("300\tnot stored", 0) == 0);
        CHECK(db.N("SELECT count(*) FROM skyrim.file_content WHERE arch_out_id = 300") == 0 &&
              db.N("SELECT count(*) FROM skyrim.file_content f JOIN skyrim.asset_dds d USING (content_id) WHERE f.arch_out_id = 301") == 1);
        CHECK(CorpusPgQuery(db.conninfo, "ALTER TABLE skyrim.asset_dds DROP CONSTRAINT test_no_width_12", nullptr, &err));
        Out o2;
        CHECK(AddFiles(db, root, list, &o2).exitCode == 0 && db.N("SELECT count(*) FROM skyrim.file_content WHERE arch_out_id = 300") == 1);
    }

#ifndef _WIN32
    // 11. A BSA whose file shrinks while it is mapped (a page that cannot be read: SIGBUS on Linux): an error line, no
    // listing stored, the run goes on; the rerun lists it.
    {
        Bytes bigFile;
        for (int i = 0; i < 64 * 1024; ++i) bigFile.u8(static_cast<uint8_t>(i * 7));
        const std::string busBsa = Bsa("meshes\\bus", {{"big.bin", Str(bigFile)}, {"small.txt", "x"}});
        const fs::path busPath = share / "mods" / "ModC" / "Data" / "Bus.bsa";
        PutBytes(busPath, busBsa);
        const uint32_t crc = CorpusCrc32(0, reinterpret_cast<const uint8_t*>(busBsa.data()), busBsa.size());
        CHECK(CorpusPgQuery(db.conninfo,
                            "INSERT INTO archives (id, fk_path, name, type, file_name, mtime, size, fk_out_path) VALUES (3, 1, 'ModC', '7z', "
                            "'ModC.7z', now(), 1, 1); INSERT INTO arch_out (id, fk_arch, rel_path, filename, mtime, size, crc) VALUES (200, 3, "
                            "'Data', 'Bus.bsa', '2025-01-02 03:04:05+00', " + std::to_string(busBsa.size()) + ", " +
                                std::to_string(static_cast<int32_t>(crc)) + ")",
                            nullptr, &err));
        const std::vector<std::string> busList = {"200\tmods/ModC/Data/Bus.bsa", input[0]};
        CorpusAddFilesOptions o;
        o.conninfo = db.conninfo;
        o.shareRoot = root;
        o.threads = 2;
        o.assetVersionForTest = 1;
        size_t at = 0;
        o.nextLine = [&](std::string* line) {
            if (at >= busList.size()) return false;
            *line = busList[at++];
            return true;
        };
        std::vector<std::string> errs;
        std::mutex m;
        o.err = [&](const std::string& e) {
            std::lock_guard<std::mutex> lk(m);
            errs.push_back(e);
        };
        o.afterBsaOpenForTest = [](const std::string& path) { std::filesystem::resize_file(fs::path(path), 4096); };
        const CorpusAddFilesResult r = CorpusAddFiles(o);
        CHECK(r.exitCode == 1 && r.error.empty() && errs.size() == 1 && errs[0].rfind("200\t", 0) == 0);
        CHECK(db.N("SELECT count(*) FROM skyrim.bsa b JOIN skyrim.file_content f ON f.content_id = b.content_id WHERE f.arch_out_id = 200") == 0);
        PutBytes(busPath, busBsa);
        Out o2;
        const CorpusAddFilesResult r2 = AddFiles(db, root, busList, &o2);
        CHECK(r2.exitCode == 0 && r2.bsasListed == 1 && r2.bsaFiles == 2);
    }
#endif

    tfs::remove_all(dir, ec);
    std::string ignored;
    CorpusPgQuery(server, "DROP DATABASE IF EXISTS " + dbName + " WITH (FORCE)", nullptr, &ignored);
    CorpusPgQuery(server, "DROP DATABASE IF EXISTS " + dbName2 + " WITH (FORCE)", nullptr, &ignored);
}

}  // namespace corpusassetstest
