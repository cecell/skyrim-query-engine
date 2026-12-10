// ESLification, the files outside the plugins (src/edit/eslify_files.*): where a file comes from (out folder, loose,
// archive), the config formats and their rules, FaceGen and voice renames, the pex wrapper, the SEQ hook.

namespace eslify5 {

// ---- fixtures -------------------------------------------------------------------------------------------------------

// A Skyrim-relative path (backslashes) as a path under a folder: on Linux a backslash is a file name character, so the parts are split.
std::filesystem::path SysRel(std::string rel) {
    for (char& c : rel)
        if (c == '\\') c = static_cast<char>(skqe::platform::kSep);
    return std::filesystem::path(skqe::platform::FromUtf8(rel));
}

// The map every test here uses: Target.esp's records. Unchanged rows are in it too.
MapDocument Map() {
    MapDocument m;
    m.plugin = "Target.esp";
    auto add = [&](uint32_t o, uint32_t n, const char* type) {
        MapRow r;
        r.oldId = o;
        r.newId = n;
        r.type = type;
        m.rows.push_back(r);
    };
    add(0x2BB6DA, 0x800, "WEAP");
    add(0x16BC04, 0x801, "WEAP");
    add(0x03481F, 0x802, "WEAP");
    add(0x00798E, 0x803, "WEAP");
    add(0x1801, 0x804, "NPC_");
    add(0x1802, 0x805, "NPC_");
    add(0x1803, 0x806, "NPC_");
    add(0x900, 0x900, "WEAP");  // kept
    add(0xAB0000, 0x80B, "ARMO");
    add(0x2001, 0x807, "INFO");
    add(0x20AB, 0x808, "INFO");
    add(0x2002, 0x809, "INFO");
    add(0x2003, 0x2003, "INFO");  // not moved
    return m;
}

const ConfigFormats& Formats() {
    static ConfigFormats f;
    static bool ok = false;
    if (!ok) {
        std::string err;
        ok = ParseConfigFormats(DefaultConfigFormatsText(), &f, &err);
        if (!ok) printf("default formats: %s\n", err.c_str());
    }
    return f;
}

// One file through the format its path selects.
ConfigRemap Remap(const std::string& rel, const std::string& text) {
    const ConfigFormat* f = FormatFor(Formats(), rel);
    ConfigRemap none;
    none.bytes = text;
    if (!f) return none;
    return RemapConfig(*f, text, "Target.esp", Map());
}

size_t CountTag(const ConfigRemap& r, const char* tag) {
    size_t n = 0;
    for (const auto& f : r.findings)
        if (f.tag == tag) ++n;
    return n;
}

void PutText(const std::filesystem::path& p, const std::string& text) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream o(p, std::ios::binary | std::ios::trunc);
    o.write(text.data(), static_cast<std::streamsize>(text.size()));
}

void PutBytes(const std::filesystem::path& p, const Bytes& b) {
    std::filesystem::create_directories(p.parent_path());
    WriteBytes(p, b);
}

std::string TextOf(const std::filesystem::path& p) {
    Bytes b = ReadBytes(p);
    return std::string(b.begin(), b.end());
}

std::string LowerS(std::string s) {
    for (auto& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}

Bytes B(const std::string& s) { return Bytes(s.begin(), s.end()); }

// A BSA (version 105, no compression, names included) holding the files. Only for these tests; the hashes are not the
// game's, which the reader does not need.
Bytes MakeBsa(const std::vector<std::pair<std::string, Bytes>>& files) {
    std::map<std::string, std::vector<std::pair<std::string, const Bytes*>>> folders;
    for (const auto& f : files) {
        size_t cut = f.first.find_last_of('\\');
        folders[cut == std::string::npos ? "" : f.first.substr(0, cut)].push_back({f.first.substr(cut == std::string::npos ? 0 : cut + 1), &f.second});
    }
    uint32_t totalFolderNames = 0, totalFileNames = 0;
    for (const auto& fo : folders) {
        totalFolderNames += static_cast<uint32_t>(fo.first.size() + 1);
        for (const auto& fi : fo.second) totalFileNames += static_cast<uint32_t>(fi.first.size() + 1);
    }
    Bytes out;
    auto u32 = [&](uint32_t v) {
        for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
    };
    auto u64 = [&](uint64_t v) {
        for (int i = 0; i < 8; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
    };
    out.insert(out.end(), {'B', 'S', 'A', 0});
    u32(105), u32(36), u32(3), u32(static_cast<uint32_t>(folders.size())), u32(static_cast<uint32_t>(files.size()));
    u32(totalFolderNames), u32(totalFileNames);
    out.push_back(0), out.push_back(0), out.push_back(0), out.push_back(0);  // file flags, padding
    const uint32_t blocksStart = 36 + 24 * static_cast<uint32_t>(folders.size());
    uint32_t cursor = blocksStart;
    uint64_t hash = 1;
    for (const auto& fo : folders) {
        u64(hash++);
        u32(static_cast<uint32_t>(fo.second.size()));
        u32(0);
        u64(static_cast<uint64_t>(cursor) + totalFileNames);
        cursor += static_cast<uint32_t>(1 + fo.first.size() + 1 + 16 * fo.second.size());
    }
    uint32_t dataAt = cursor + totalFileNames;
    for (const auto& fo : folders) {
        out.push_back(static_cast<uint8_t>(fo.first.size() + 1));
        out.insert(out.end(), fo.first.begin(), fo.first.end());
        out.push_back(0);
        for (const auto& fi : fo.second) {
            u64(hash++);
            u32(static_cast<uint32_t>(fi.second->size()));
            u32(dataAt);
            dataAt += static_cast<uint32_t>(fi.second->size());
        }
    }
    for (const auto& fo : folders)
        for (const auto& fi : fo.second) {
            out.insert(out.end(), fi.first.begin(), fi.first.end());
            out.push_back(0);
        }
    for (const auto& fo : folders)
        for (const auto& fi : fo.second) out.insert(out.end(), fi.second->begin(), fi.second->end());
    return out;
}

// The FaceGeom mesh of a test: the textured cube with slot 0 renamed to `tint`.
Bytes FaceMesh(const std::string& tint) {
    std::vector<uint8_t> mesh = nif_tests::MakeTexturedCube();
    std::vector<uint8_t> out;
    nif::Error e = nif::NifReplaceStrings(mesh.data(), mesh.size(), {{"textures\\test\\plate_d.dds", tint}}, &out, nullptr);
    return e.ok() ? out : Bytes();
}

std::vector<std::string> LowerStrings(const Bytes& mesh) {
    std::vector<std::string> s;
    std::string err;
    if (!NifAllStrings(mesh, &s, &err)) return {};
    for (auto& x : s) x = LowerS(x);
    return s;
}

bool Has(const std::vector<std::string>& v, const std::string& s) { return std::find(v.begin(), v.end(), s) != v.end(); }

// The pex program the script tests use: SKQE_TEST_PEX, else the project's own build on Windows, else the one beside the test exe.
std::filesystem::path PexForTests() {
    if (const wchar_t* e = GetEnvW(L"SKQE_TEST_PEX")) return e;
#ifdef _WIN32
    return L"C:\\projects\\skqe-papyrus-decompiler\\build\\pex.exe";
#else
    return ToolPath(L"pex");
#endif
}
const std::filesystem::path kPex = PexForTests();

// A compiled script with three FormID calls: GetFormFromFile(0x2BB6DA, "Target.esp"), (0x12345, "Other.esp") and one
// with a variable id and "Target.esp". Made from a three-function source with our own compiler.
Bytes ZzScript() {
    static const uint8_t kBytes[] = {
    0xfa, 0x57, 0xc0, 0xde, 0x03, 0x02, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00,
    0x6b, 0x05, 0x3e, 0x66, 0x00, 0x10, 0x5a, 0x7a, 0x54, 0x61, 0x72, 0x67,
    0x65, 0x74, 0x54, 0x65, 0x73, 0x74, 0x2e, 0x70, 0x73, 0x63, 0x00, 0x04,
    0x73, 0x6b, 0x71, 0x65, 0x00, 0x07, 0x70, 0x61, 0x70, 0x79, 0x72, 0x75,
    0x73, 0x00, 0x1e, 0x00, 0x00, 0x00, 0x06, 0x48, 0x69, 0x64, 0x64, 0x65,
    0x6e, 0x00, 0x0b, 0x43, 0x6f, 0x6e, 0x64, 0x69, 0x74, 0x69, 0x6f, 0x6e,
    0x61, 0x6c, 0x00, 0x0c, 0x5a, 0x7a, 0x54, 0x61, 0x72, 0x67, 0x65, 0x74,
    0x54, 0x65, 0x73, 0x74, 0x00, 0x05, 0x51, 0x75, 0x65, 0x73, 0x74, 0x00,
    0x08, 0x47, 0x65, 0x74, 0x53, 0x74, 0x61, 0x74, 0x65, 0x00, 0x06, 0x53,
    0x74, 0x72, 0x69, 0x6e, 0x67, 0x00, 0x27, 0x46, 0x75, 0x6e, 0x63, 0x74,
    0x69, 0x6f, 0x6e, 0x20, 0x74, 0x68, 0x61, 0x74, 0x20, 0x72, 0x65, 0x74,
    0x75, 0x72, 0x6e, 0x73, 0x20, 0x74, 0x68, 0x65, 0x20, 0x63, 0x75, 0x72,
    0x72, 0x65, 0x6e, 0x74, 0x20, 0x73, 0x74, 0x61, 0x74, 0x65, 0x00, 0x07,
    0x3a, 0x3a, 0x53, 0x74, 0x61, 0x74, 0x65, 0x00, 0x09, 0x47, 0x6f, 0x74,
    0x6f, 0x53, 0x74, 0x61, 0x74, 0x65, 0x00, 0x04, 0x4e, 0x6f, 0x6e, 0x65,
    0x00, 0x39, 0x46, 0x75, 0x6e, 0x63, 0x74, 0x69, 0x6f, 0x6e, 0x20, 0x74,
    0x68, 0x61, 0x74, 0x20, 0x73, 0x77, 0x69, 0x74, 0x63, 0x68, 0x65, 0x73,
    0x20, 0x74, 0x68, 0x69, 0x73, 0x20, 0x6f, 0x62, 0x6a, 0x65, 0x63, 0x74,
    0x20, 0x74, 0x6f, 0x20, 0x74, 0x68, 0x65, 0x20, 0x73, 0x70, 0x65, 0x63,
    0x69, 0x66, 0x69, 0x65, 0x64, 0x20, 0x73, 0x74, 0x61, 0x74, 0x65, 0x00,
    0x08, 0x6e, 0x65, 0x77, 0x53, 0x74, 0x61, 0x74, 0x65, 0x00, 0x09, 0x3a,
    0x3a, 0x4e, 0x6f, 0x6e, 0x65, 0x56, 0x61, 0x72, 0x00, 0x04, 0x73, 0x65,
    0x6c, 0x66, 0x00, 0x0a, 0x6f, 0x6e, 0x45, 0x6e, 0x64, 0x53, 0x74, 0x61,
    0x74, 0x65, 0x00, 0x0c, 0x6f, 0x6e, 0x42, 0x65, 0x67, 0x69, 0x6e, 0x53,
    0x74, 0x61, 0x74, 0x65, 0x00, 0x05, 0x47, 0x65, 0x74, 0x49, 0x74, 0x00,
    0x04, 0x46, 0x6f, 0x72, 0x6d, 0x00, 0x0a, 0x54, 0x61, 0x72, 0x67, 0x65,
    0x74, 0x2e, 0x65, 0x73, 0x70, 0x00, 0x07, 0x3a, 0x3a, 0x74, 0x65, 0x6d,
    0x70, 0x30, 0x00, 0x04, 0x67, 0x61, 0x6d, 0x65, 0x00, 0x0f, 0x47, 0x65,
    0x74, 0x46, 0x6f, 0x72, 0x6d, 0x46, 0x72, 0x6f, 0x6d, 0x46, 0x69, 0x6c,
    0x65, 0x00, 0x08, 0x47, 0x65, 0x74, 0x4f, 0x74, 0x68, 0x65, 0x72, 0x00,
    0x09, 0x4f, 0x74, 0x68, 0x65, 0x72, 0x2e, 0x65, 0x73, 0x70, 0x00, 0x07,
    0x3a, 0x3a, 0x74, 0x65, 0x6d, 0x70, 0x31, 0x00, 0x06, 0x47, 0x65, 0x74,
    0x44, 0x79, 0x6e, 0x00, 0x01, 0x69, 0x00, 0x03, 0x69, 0x6e, 0x74, 0x00,
    0x07, 0x3a, 0x3a, 0x74, 0x65, 0x6d, 0x70, 0x32, 0x01, 0x00, 0x00, 0x00,
    0x00, 0x6b, 0x05, 0x3e, 0x3c, 0x00, 0x05, 0x00, 0x03, 0x00, 0x00, 0x00,
    0x05, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x09, 0x00, 0x00,
    0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x11, 0x00, 0x00, 0x02, 0x00, 0x04,
    0x00, 0x04, 0x00, 0x03, 0x00, 0x00, 0x00, 0x17, 0x00, 0x00, 0x02, 0x00,
    0x08, 0x00, 0x08, 0x00, 0x03, 0x00, 0x00, 0x00, 0x1a, 0x00, 0x00, 0x02,
    0x00, 0x0c, 0x00, 0x0c, 0x00, 0x02, 0x00, 0x01, 0x00, 0x00, 0x02, 0x01,
    0x00, 0x01, 0x00, 0x03, 0x00, 0x00, 0x00, 0xfd, 0x00, 0x04, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x05, 0x00, 0x05, 0x00, 0x06, 0x00, 0x07, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x1a, 0x01, 0x00,
    0x08, 0x00, 0x09, 0x00, 0x0a, 0x00, 0x0b, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x01, 0x00, 0x0c, 0x00, 0x06, 0x00, 0x01, 0x00, 0x0d, 0x00, 0x0a,
    0x00, 0x03, 0x17, 0x01, 0x00, 0x0f, 0x01, 0x00, 0x0e, 0x01, 0x00, 0x0d,
    0x03, 0x00, 0x00, 0x00, 0x00, 0x0d, 0x01, 0x00, 0x08, 0x01, 0x00, 0x0c,
    0x17, 0x01, 0x00, 0x10, 0x01, 0x00, 0x0e, 0x01, 0x00, 0x0d, 0x03, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x11, 0x00, 0x12, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x14, 0x00, 0x12, 0x00, 0x02,
    0x19, 0x01, 0x00, 0x15, 0x01, 0x00, 0x16, 0x01, 0x00, 0x14, 0x03, 0x00,
    0x00, 0x00, 0x02, 0x03, 0x00, 0x2b, 0xb6, 0xda, 0x02, 0x00, 0x13, 0x1a,
    0x01, 0x00, 0x14, 0x00, 0x17, 0x00, 0x12, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x19, 0x00, 0x12, 0x00, 0x02,
    0x19, 0x01, 0x00, 0x15, 0x01, 0x00, 0x16, 0x01, 0x00, 0x19, 0x03, 0x00,
    0x00, 0x00, 0x02, 0x03, 0x00, 0x01, 0x23, 0x45, 0x02, 0x00, 0x18, 0x1a,
    0x01, 0x00, 0x19, 0x00, 0x1a, 0x00, 0x12, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x01, 0x00, 0x1b, 0x00, 0x1c, 0x00, 0x01, 0x00, 0x1d,
    0x00, 0x12, 0x00, 0x02, 0x19, 0x01, 0x00, 0x15, 0x01, 0x00, 0x16, 0x01,
    0x00, 0x1d, 0x03, 0x00, 0x00, 0x00, 0x02, 0x01, 0x00, 0x1b, 0x02, 0x00,
    0x13, 0x1a, 0x01, 0x00, 0x1d
    };
    return Bytes(kBytes, kBytes + sizeof kBytes);
}

// ---- DataFiles ------------------------------------------------------------------------------------------------------

void TestDataFiles() {
    auto temp = TestTemp() / L"skqeedit_files_sources";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    auto data = temp / L"Data", out = temp / L"out";
    PutText(data / L"a" / L"f.txt", "loose f");
    PutText(data / L"a" / L"l.txt", "loose l");
    PutText(out / L"a" / L"f.txt", "out f");
    PutBytes(data / L"PlugA.bsa", MakeBsa({{"a\\f.txt", B("A f")}, {"a\\g.txt", B("A g")}, {"a\\h.txt", B("A h")}, {"b\\only.txt", B("A only")}}));
    PutBytes(data / L"PlugB.bsa", MakeBsa({{"a\\g.txt", B("B g")}}));
    PutBytes(data / L"PlugC.bsa", MakeBsa({{"a\\c.txt", B("C c")}}));
    PutBytes(data / L"Nothing.bsa", MakeBsa({{"a\\h.txt", B("N h")}, {"a\\z.txt", B("N z")}}));
    PutText(temp / L"plugins.txt", "# comment\n*PlugA.esp\n*PlugB.esp\nPlugC.esp\n");
    for (const wchar_t* n : {L"PlugA.esp", L"PlugB.esp", L"PlugC.esp"}) PutBytes(data / n, Bytes(24, 0));

    DataFilesOptions o;
    o.dataDir = data.wstring();
    o.outDir = out.wstring();
    o.loadOrder = (temp / L"plugins.txt").wstring();
    o.archivePrefixes = {"a\\"};
    DataFiles files;
    std::string err;
    CHECK(files.Open(o, &err));
    DataSource s;
    auto read = [&](DataFiles& df, const std::string& rel) {
        std::string e;
        DataSource src;
        std::vector<uint8_t> b;
        if (!df.Read(rel, &b, &src, &e)) return std::string("<") + e + ">";
        s = src;
        return std::string(b.begin(), b.end());
    };
    CHECK(read(files, "a\\f.txt") == "out f" && s.Label() == "out");
    CHECK(read(files, "A/F.TXT") == "out f");  // case and slashes
    CHECK(read(files, "a\\l.txt") == "loose l" && s.Label() == "loose");
    CHECK(read(files, "a\\g.txt") == "B g" && s.Label() == "archive:PlugB.bsa");  // the later archive wins
    CHECK(read(files, "a\\h.txt") == "A h" && s.Label() == "archive:PlugA.bsa");  // Nothing.bsa never loads
    CHECK(!files.Find("a\\z.txt", &s));
    CHECK(!files.Find("a\\c.txt", &s));     // PlugC is not active
    CHECK(!files.Find("b\\only.txt", &s));  // outside the indexed prefixes
    CHECK(files.ArchivesLoaded() == 2);
    // out beats loose beats archive, one by one
    std::error_code ec2;
    std::filesystem::remove(out / L"a" / L"f.txt", ec2);
    CHECK(read(files, "a\\f.txt") == "loose f" && s.Label() == "loose");
    std::filesystem::remove(data / L"a" / L"f.txt", ec2);
    DataFiles files2;
    CHECK(files2.Open(o, &err));
    CHECK(read(files2, "a\\f.txt") == "A f" && s.Label() == "archive:PlugA.bsa");
    // the listing: every path once, with its winner
    auto list = files2.List("a\\");
    std::map<std::string, std::string> got;
    for (const auto& l : list) got[l.path] = l.source.Label();
    CHECK(list.size() == 4);  // f g h l
    CHECK(got["a\\f.txt"] == "archive:PlugA.bsa" && got["a\\g.txt"] == "archive:PlugB.bsa" && got["a\\h.txt"] == "archive:PlugA.bsa" &&
          got["a\\l.txt"] == "loose");
    CHECK(files2.List("a\\", false).size() == 4 && files2.List("zz\\").empty());
    // all plugins: the inactive plugin's archive loads
    o.allPlugins = true;
    DataFiles files3;
    CHECK(files3.Open(o, &err));
    CHECK(files3.ArchivesLoaded() == 3);
    CHECK(read(files3, "a\\c.txt") == "C c" && s.Label() == "archive:PlugC.bsa");
    CHECK(read(files3, "a\\h.txt") == "A h" && s.Label() == "archive:PlugA.bsa");
    // no load order: only the game's own archives load, none named after a plugin
    o.allPlugins = false;
    o.loadOrder.clear();
    DataFiles files4;
    CHECK(files4.Open(o, &err));
    CHECK(files4.ArchivesLoaded() == 0 && !files4.Find("a\\g.txt", &s));
    // a Data folder that is not
    DataFilesOptions bad;
    bad.dataDir = (temp / L"nowhere").wstring();
    DataFiles files5;
    CHECK(!files5.Open(bad, &err) && !err.empty());
    CHECK(NormalizeDataPath("Meshes/X\\Y.NIF") == "meshes\\x\\y.nif");
    CHECK(NormalizeDataPath("\\A/B") == "a\\b");
}

// ---- configs ----------------------------------------------------------------------------------------------------------

void TestConfigFormats() {
    const ConfigFormats& f = Formats();
    CHECK(f.formats.size() == 7);
    const char* names[] = {"SKSE\\Plugins\\Precision\\a.toml", "SKSE\\Plugins\\DynamicStringDistributor\\x\\y\\a.json",
                           "SKSE\\Plugins\\CharGen\\p\\a.jslot", "SKSE\\Plugins\\SkyPatcher\\n\\a.ini", "a_SWAP.ini", "MCM\\Config\\M\\config.json",
                           "SKSE\\Plugins\\OStim\\v\\a.json"};
    for (const char* n : names) CHECK(FormatFor(f, n) != nullptr);
    for (const char* k : {"_SWAP", "_DISTR", "_KID", "_DESC", "_FLM", "_MUS", "_CID", "_CRD"}) CHECK(FormatFor(f, std::string("Mod") + k + ".ini") != nullptr);
    CHECK(FormatFor(f, "mod_kid.INI") != nullptr);                            // case-insensitive
    CHECK(FormatFor(f, "Sub\\Mod_KID.ini") == nullptr);                        // the Data root only
    CHECK(FormatFor(f, "SKSE\\Plugins\\Precision\\sub\\a.toml") == nullptr);   // '*' stops at a backslash
    CHECK(FormatFor(f, "SKSE\\Plugins\\Precision\\a.json") == nullptr);
    CHECK(FormatFor(f, "readme.txt") == nullptr);
    CHECK(FormatFor(f, "skse/plugins/precision/a.toml") != nullptr);           // slashes of either kind
    // a user's formats file
    ConfigFormats mine;
    std::string err;
    CHECK(ParseConfigFormats("[Mine]\nname = M\nfiles = my\\**.cfg\nentry = id={hex}@{plugin}\ncomment = #\n", &mine, &err) && mine.formats.size() == 1);
    ConfigRemap r = RemapConfig(mine.formats[0], "id=2BB6DA@Target.esp\n# id=16BC04@Target.esp\nid=2BB6DA@Other.esp\n", "Target.esp", Map());
    CHECK(r.bytes == "id=800@Target.esp\n# id=801@Target.esp\nid=2BB6DA@Other.esp\n" && r.mapped == 2);
    // a raw regex entry with named groups
    ConfigFormats rx;
    CHECK(ParseConfigFormats("[Rx]\nfiles = r.txt\nregex = (?P<plugin>[A-Za-z]+\\.esp):(?P<hfid>[0-9A-Fa-f]+)\n", &rx, &err) && rx.formats.size() == 1);
    ConfigRemap rr = RemapConfig(rx.formats[0], "Target.esp:2BB6DA Other.esp:2BB6DA", "Target.esp", Map());
    CHECK(rr.bytes == "Target.esp:800 Other.esp:2BB6DA" && rr.mapped == 1);
    // bad files: no entry, no section, an unknown key
    CHECK(!ParseConfigFormats("[X]\nfiles = a\n", &mine, &err) && !err.empty());
    CHECK(!ParseConfigFormats("name = no section\n", &mine, &err));
    CHECK(!ParseConfigFormats("[X]\nfiles = a\nentry = {fid}@{plugin}\nbogus = 1\n", &mine, &err));
}

void TestConfigPrecision() {
    const std::string rel = "SKSE\\Plugins\\Precision\\p.toml";
    const std::string in =
        "[WeaponOverride]\r\n"
        "Weapons = [ { FormID = 0x2BB6DA, Plugin = \"Target.esp\" }, { Plugin = \"target.ESP\", FormID = 0x2bb6da },\r\n"
        "  { FormID = 2864858, Plugin = \"Target.esp\" }, { FormID = 0x2BB6DA, Plugin = \"Other.esp\" } ]\r\n"
        "Spread = { FormID = 0x00798E,\r\n  Plugin = \"Target.esp\" }\r\n"
        "# { FormID = 0x16BC04, Plugin = \"Target.esp\" } a comment is renumbered too\r\n"
        "Keep = { FormID = 0x900, Plugin = \"Target.esp\" }\r\n"
        "Warn1 = { FormID = 0x5000, Plugin = \"Target.esp\" }\r\n"
        "Warn2 = { FormID = 0x01000800, Plugin = \"Target.esp\" }\r\n"
        "Low = { FormID = 0xFF0, Plugin = \"Target.esp\" }\r\n";
    const std::string want =
        "[WeaponOverride]\r\n"
        "Weapons = [ { FormID = 0x800, Plugin = \"Target.esp\" }, { Plugin = \"target.ESP\", FormID = 0x800 },\r\n"
        "  { FormID = 2048, Plugin = \"Target.esp\" }, { FormID = 0x2BB6DA, Plugin = \"Other.esp\" } ]\r\n"
        "Spread = { FormID = 0x000803,\r\n  Plugin = \"Target.esp\" }\r\n"
        "# { FormID = 0x801, Plugin = \"Target.esp\" } a comment is renumbered too\r\n"
        "Keep = { FormID = 0x900, Plugin = \"Target.esp\" }\r\n"
        "Warn1 = { FormID = 0x5000, Plugin = \"Target.esp\" }\r\n"
        "Warn2 = { FormID = 0x01000800, Plugin = \"Target.esp\" }\r\n"
        "Low = { FormID = 0xFF0, Plugin = \"Target.esp\" }\r\n";
    ConfigRemap r = Remap(rel, in);
    CHECK(r.bytes == want);
    CHECK(r.changed && r.mapped == 5 && r.warned == 2 && r.gaps == 0 && r.pairs == 9);
    CHECK(CountTag(r, "MAP") == 5 && CountTag(r, "WARN") == 2);
    bool l8 = false;  // the warning names the line
    for (const auto& f : r.findings)
        if (f.tag == "WARN" && f.line == 8) l8 = true;
    CHECK(l8);
    // another plugin's pair: a file without the name comes back as it is
    ConfigRemap none = Remap(rel, "Weapons = [ { FormID = 0x2BB6DA, Plugin = \"Other.esp\" } ]\n");
    CHECK(!none.changed && none.pairs == 0 && none.findings.empty() && none.bytes == "Weapons = [ { FormID = 0x2BB6DA, Plugin = \"Other.esp\" } ]\n");
    // a longer name that ends like the plugin is not the plugin
    ConfigRemap other = Remap(rel, "x = { FormID = 0x2BB6DA, Plugin = \"NotTarget.esp\" }\n");
    CHECK(!other.changed && other.pairs == 0);
}

void TestConfigStyles() {
    const std::string rel = "Mod_KID.ini";
    // 0x / 0X, digit case, zero padding
    ConfigRemap r = Remap(rel, "0xab0000~Target.esp\n0XAB0000~Target.esp\n0xAB0000~Target.esp\n");
    CHECK(r.bytes == "0x80b~Target.esp\n0X80B~Target.esp\n0x80B~Target.esp\n");
    ConfigRemap pad = Remap(rel, "0x0016BC04~Target.esp\n16BC04~Target.esp\n0016bc04~Target.esp\n");
    CHECK(pad.bytes == "0x00000801~Target.esp\n801~Target.esp\n00000801~Target.esp\n");
    // a value above FFFFFF warns even when its low bits are in the map
    ConfigRemap hi = Remap(rel, "0x012BB6DA~Target.esp\n");
    CHECK(!hi.changed && hi.warned == 1);
    // the token is a whole number: letters around it are not a FormID
    ConfigRemap word = Remap(rel, "x2BB6DA~Target.esp\n");
    CHECK(!word.changed);
    // BOM and line ends elsewhere stay byte for byte
    const std::string in = "\xEF\xBB\xBF; header\r\n0x2BB6DA~Target.esp\r\n\r\nlast line without a line end 0x2BB6DA ~ Target.esp";
    ConfigRemap bom = Remap(rel, in);
    CHECK(bom.bytes == "\xEF\xBB\xBF; header\r\n0x800~Target.esp\r\n\r\nlast line without a line end 0x800 ~ Target.esp");
}

void TestConfigFormatsEach() {
    // DSD
    {
        const std::string in = "\xEF\xBB\xBF{\r\n \"entries\": [ {\"form_id\": \"16BC04|Target.esp\", \"string\": \"x\"},\r\n {\"form_id\":\"0x2BB6DA | Target.esp\"},\r\n"
                               " {\"form_id\": \"7000|Other.esp\"}, {\"form_id\": \"0x2BB6DA|Target.esp\"} ]}\r\n";
        ConfigRemap r = Remap("SKSE\\Plugins\\DynamicStringDistributor\\a.json", in);
        CHECK(r.bytes == "\xEF\xBB\xBF{\r\n \"entries\": [ {\"form_id\": \"801|Target.esp\", \"string\": \"x\"},\r\n {\"form_id\":\"0x800 | Target.esp\"},\r\n"
                         " {\"form_id\": \"7000|Other.esp\"}, {\"form_id\": \"0x800|Target.esp\"} ]}\r\n");
        CHECK(r.mapped == 3 && r.gaps == 0);
    }
    // JSLOT
    {
        ConfigRemap r = Remap("SKSE\\Plugins\\CharGen\\presets\\a.jslot", "{ \"formIdentifier\" : \"Target.esp|16BC04\", \"x\": \"Holiday Gift Hairdos.esp|16BC04\" }");
        CHECK(r.bytes == "{ \"formIdentifier\" : \"Target.esp|801\", \"x\": \"Holiday Gift Hairdos.esp|16BC04\" }");
    }
    // SkyPatcher: several pairs on a line, a comment line is renumbered and not reported
    {
        const std::string in = "; Target.esp|2BB6DA a comment\nfilterByWeapons=Skyrim.esm|12EB7,Target.esp|2BB6DA,Other.esp|801:setX=1\n"
                               "filterByNpcs=Target.esp|0x16BC04 , Target.esp|03481F\nfilterByKeywords=+Target.esp\n";
        ConfigRemap r = Remap("SKSE\\Plugins\\SkyPatcher\\weapons\\a.ini", in);
        CHECK(r.bytes == "; Target.esp|800 a comment\nfilterByWeapons=Skyrim.esm|12EB7,Target.esp|800,Other.esp|801:setX=1\n"
                         "filterByNpcs=Target.esp|0x801 , Target.esp|000802\nfilterByKeywords=+Target.esp\n");
        CHECK(r.mapped == 4 && r.gaps == 1 && CountTag(r, "GAP") == 1);
    }
    // Tilde: the spellings, another plugin, a plugin named with no id (GAP), a comment naming it (no GAP)
    {
        const std::string in = "Item = 0x1801~Target.esp|NONE\nSpell = 1801~Target.esp\nSpell = 0x1801 ~ Target.esp\nSpell = 0x1801 ~Target.esp\n"
                               "Spell = 0x13 ~ Skyrim.esm\nKeyword = +Target.esp\n; +Target.esp is a comment\nItem = 0x1801\n";
        ConfigRemap r = Remap("Mod_DISTR.ini", in);
        CHECK(r.bytes == "Item = 0x804~Target.esp|NONE\nSpell = 804~Target.esp\nSpell = 0x804 ~ Target.esp\nSpell = 0x804 ~Target.esp\n"
                         "Spell = 0x13 ~ Skyrim.esm\nKeyword = +Target.esp\n; +Target.esp is a comment\nItem = 0x1801\n");
        CHECK(r.mapped == 4 && r.gaps == 1);
        bool line6 = false;
        for (const auto& f : r.findings)
            if (f.tag == "GAP" && f.line == 6) line6 = true;
        CHECK(line6);
        // _CRD: a bare 0x<id> has no plugin and is never touched
        ConfigRemap crd = Remap("Mod_CRD.ini", "Armor = 0x1801\nArmor = 0x1801~Target.esp\n");
        CHECK(crd.bytes == "Armor = 0x1801\nArmor = 0x804~Target.esp\n" && crd.mapped == 1 && crd.gaps == 0);
    }
    // MCM Helper
    {
        ConfigRemap r = Remap("MCM\\Config\\Mod\\config.json", "{\"sourceForm\": \"Target.esp|03481F\", \"form\": \"Target.esp|800\"}");
        CHECK(r.bytes == "{\"sourceForm\": \"Target.esp|000802\", \"form\": \"Target.esp|800\"}" && r.mapped == 1 && r.kept == 1);
    }
    // OStim: both key orders, over several lines, keys in any case
    {
        const std::string in = "[{ \"mod\": \"Target.esp\", \"formid\": \"0x00798E\", \"comment\": \"x\" },\n{ \"formid\": \"0X2BB6DA\",\n \"mod\": \"target.esp\" },\n"
                               "{ \"MOD\" : \"Target.esp\",\n   \"FormID\" : \"16bc04\" }]\n";
        ConfigRemap r = Remap("SKSE\\Plugins\\OStim\\voices\\a.json", in);
        CHECK(r.bytes == "[{ \"mod\": \"Target.esp\", \"formid\": \"0x000803\", \"comment\": \"x\" },\n{ \"formid\": \"0X800\",\n \"mod\": \"target.esp\" },\n"
                         "{ \"MOD\" : \"Target.esp\",\n   \"FormID\" : \"801\" }]\n");
        CHECK(r.mapped == 3);
    }
    // UTF-16 is not read
    {
        ConfigRemap r = Remap("Mod_KID.ini", std::string("\xFF\xFE") + std::string("0\0x\0" "8\0~\0T\0a\0r\0g\0e\0t\0.\0e\0s\0p\0", 24));
        CHECK(!r.changed && r.warned == 1);
    }
}

// The whole pass: the files a run finds, from the out folder, Data and an archive.
void TestConfigPass() {
    auto temp = TestTemp() / L"skqeedit_files_configs";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    auto data = temp / L"Data", out = temp / L"out", stage = temp / L"stage", project = temp / L"project";
    PutText(data / L"SKSE" / L"Plugins" / L"Precision" / L"p.toml", "w = { FormID = 0x2BB6DA, Plugin = \"Target.esp\" }\r\n");
    PutText(data / L"Mod_KID.ini", "0x1801~Target.esp\n");
    PutText(data / L"Sub" / L"Deep_KID.ini", "0x1801~Target.esp\n");  // not the Data root: never read
    PutText(data / L"Same_KID.ini", "0x13~Skyrim.esm\n");           // no mention: not listed
    PutText(data / L"Both_KID.ini", "0x1801~Target.esp\n");
    PutText(out / L"Both_KID.ini", "0x804~Target.esp\n");            // an earlier run's copy wins: nothing left to do
    PutText(data / L"Over_DISTR.ini", "0x1801~Target.esp\n");
    PutText(out / L"Over_DISTR.ini", "0x1801~Target.esp\n; from out\n");  // the out copy is the one renumbered
    PutBytes(data / L"Target.bsa", MakeBsa({{"skse\\plugins\\skypatcher\\arch.ini", B("filterByWeapons=Target.esp|2BB6DA\n")}}));
    PutText(temp / L"plugins.txt", "*Target.esp\n");
    PutBytes(data / L"Target.esp", Bytes(24, 0));
    MapDocument map = Map();
    OutsideContext c;
    c.dataDir = data.wstring(), c.outDir = out.wstring(), c.stagingDir = stage.wstring(), c.projectDir = project.wstring();
    c.loadOrder = (temp / L"plugins.txt").wstring();
    c.targetPlugin = "Target.esp";
    c.map = &map;
    c.noScripts = true;
    OutsideResult r;
    CHECK(RunOutsideFiles(c, &r));
    for (const auto& e : r.errors) printf("  error: %s\n", e.c_str());
    CHECK(r.errors.empty());
    std::map<std::string, const OutsideFile*> by;
    for (const auto& f : r.files)
        if (f.kind == OutsideKind::Config) by[LowerS(f.path)] = &f;
    CHECK(by.size() == 4);  // the ledger is a kind of its own
    CHECK(by.count("skse\\plugins\\precision\\p.toml") && by["skse\\plugins\\precision\\p.toml"]->source == "loose");
    CHECK(by.count("mod_kid.ini") && by["mod_kid.ini"]->source == "loose");
    CHECK(by.count("over_distr.ini") && by["over_distr.ini"]->source == "out");
    CHECK(by.count("skse\\plugins\\skypatcher\\arch.ini") && by["skse\\plugins\\skypatcher\\arch.ini"]->source == "archive:Target.bsa");
    CHECK(!by.count("sub\\deep_kid.ini") && !by.count("both_kid.ini") && !by.count("same_kid.ini"));
    CHECK(r.Count(OutsideKind::Config) == 4 && r.Count(OutsideKind::Ledger) == 1);
    CHECK(TextOf(stage / L"SKSE" / L"Plugins" / L"Precision" / L"p.toml") == "w = { FormID = 0x800, Plugin = \"Target.esp\" }\r\n");
    CHECK(TextOf(stage / L"Over_DISTR.ini") == "0x804~Target.esp\n; from out\n");
    CHECK(TextOf(stage / L"skse" / L"plugins" / L"skypatcher" / L"arch.ini") == "filterByWeapons=Target.esp|800\n");
    CHECK(!std::filesystem::exists(stage / L"Sub") && !std::filesystem::exists(stage / L"Both_KID.ini"));
    CHECK(by.count("mod_kid.ini") && by["mod_kid.ini"]->sha256.size() == 64 && by["mod_kid.ini"]->size == 17);
    CHECK(!r.configLines.empty() && std::filesystem::exists(project / L"configs.txt"));
    CHECK(TextOf(data / L"Mod_KID.ini") == "0x1801~Target.esp\n");  // Data is as it was
    // a dry run lists the same and writes nothing
    std::filesystem::remove_all(stage, ec);
    c.dryRun = true;
    OutsideResult d;
    CHECK(RunOutsideFiles(c, &d));
    CHECK(d.Count(OutsideKind::Config) == 4 && !std::filesystem::exists(stage));
    // a formats file next to the exe replaces the built-in text
    auto exe = temp / L"exe";
    PutText(exe / L"eslify_config_formats.txt", "[Only]\nname = only\nfiles = Mod_KID.ini\nentry = {hex}~{plugin}\n");
    c.dryRun = false;
    c.exeDir = exe.wstring();
    OutsideResult e;
    CHECK(RunOutsideFiles(c, &e));
    CHECK(e.Count(OutsideKind::Config) == 1);
    PutText(exe / L"eslify_config_formats.txt", "[Broken]\nfiles = x\n");
    OutsideResult f;
    CHECK(!RunOutsideFiles(c, &f) && !f.errors.empty());
}

// ---- FaceGen and voice ------------------------------------------------------------------------------------------------

void TestVoiceNames() {
    std::map<uint32_t, uint32_t> moved = {{0x2001, 0x807}, {0x20AB, 0x808}};
    CHECK(RenamedVoiceFile("Target_Topic_00002001_1.fuz", moved) == "Target_Topic_00000807_1.fuz");
    CHECK(RenamedVoiceFile("x_000020AB_2.LIP", moved) == "x_00000808_2.LIP");
    CHECK(RenamedVoiceFile("x_000020ab_12.xwm", moved) == "x_00000808_12.xwm");
    CHECK(RenamedVoiceFile("a_b_c_00002001_3.wav", moved) == "a_b_c_00000807_3.wav");
    CHECK(RenamedVoiceFile("x_00002001.fuz", moved).empty());    // no number
    CHECK(RenamedVoiceFile("x_00002001_1.txt", moved).empty());  // not a voice file
    CHECK(RenamedVoiceFile("x_00002002_1.fuz", moved).empty());  // not moved
    CHECK(RenamedVoiceFile("x_01002001_1.fuz", moved).empty());  // not an id of the plugin (top byte)
    CHECK(RenamedVoiceFile("_00002001_1.fuz", moved).empty());   // nothing before the id
}

void TestFaceGeom() {
    if (!nif::Built()) {
        SKIP_TEST("nif support not built: FaceGeom tests skipped");
        return;
    }
    const std::string tint = "textures\\actors\\character\\FaceGenData\\FaceTint\\Target.esp\\00001801.dds";
    Bytes mesh = FaceMesh(tint);
    CHECK(!mesh.empty());
    Bytes out;
    size_t n = 0;
    std::string err;
    CHECK(RewriteFaceGeom(mesh, "Target.esp", 0x1801, 0x804, &out, &n, &err));
    CHECK(n == 1 && !out.empty() && out != mesh);
    auto s = LowerStrings(out);
    CHECK(Has(s, "textures\\actors\\character\\facegendata\\facetint\\target.esp\\00000804.dds"));
    CHECK(!Has(s, LowerS(tint)));
    // the case of the string is kept, only the id changes
    std::vector<std::string> raw;
    CHECK(NifAllStrings(out, &raw, &err) && Has(raw, "textures\\actors\\character\\FaceGenData\\FaceTint\\Target.esp\\00000804.dds"));
    // lower-case hex stays lower case; without "textures\" and with forward slashes
    Bytes m2 = FaceMesh("actors/character/facegendata/facetint/target.esp/000020ab.dds");
    Bytes o2;
    CHECK(RewriteFaceGeom(m2, "Target.esp", 0x20AB, 0x808, &o2, &n, &err) && n == 1);
    CHECK(Has(LowerStrings(o2), "actors/character/facegendata/facetint/target.esp/00000808.dds"));
    // another NPC's tint, another plugin's: not touched
    Bytes o3;
    CHECK(RewriteFaceGeom(mesh, "Target.esp", 0x1802, 0x805, &o3, &n, &err) && n == 0 && o3 == mesh);
    CHECK(RewriteFaceGeom(mesh, "Other.esp", 0x1801, 0x805, &o3, &n, &err) && n == 0 && o3 == mesh);
    // not a mesh
    Bytes junk = {1, 2, 3, 4};
    CHECK(!RewriteFaceGeom(junk, "Target.esp", 0x1801, 0x804, &o3, &n, &err) && !err.empty());
    // a real one, when the game's Data has it: the renamed mesh names the new tint and no old one
    const std::filesystem::path real = L"D:\\SteamLibrary\\steamapps\\common\\play-Skyrim Special Edition\\Data\\meshes\\actors\\character\\facegendata\\facegeom\\Toccata.esp\\00000D62.NIF";
    std::error_code ec;
    if (std::filesystem::exists(real, ec)) {
        Bytes rb = ReadBytes(real), ro;
        std::vector<std::string> before;
        CHECK(NifAllStrings(rb, &before, &err));
        CHECK(RewriteFaceGeom(rb, "Toccata.esp", 0xD62, 0x806, &ro, &n, &err) && n == 1);
        auto after = LowerStrings(ro);
        CHECK(Has(after, "textures\\actors\\character\\facegendata\\facetint\\toccata.esp\\00000806.dds"));
        CHECK(!Has(after, "textures\\actors\\character\\facegendata\\facetint\\toccata.esp\\00000d62.dds"));
        CHECK(after.size() == before.size());
    } else {
        SKIP_TEST("no real FaceGeom mesh in the game's Data: skipped");
    }
}

void TestFaceGenAndVoicePass() {
    if (!skqe::nif::Built()) {  // the run patches FaceGen meshes
        SKIP_TEST("TestFaceGenAndVoicePass skipped: NIF support not built");
        return;
    }
    auto temp = TestTemp() / L"skqeedit_files_facegen";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    auto data = temp / L"Data", out = temp / L"out", stage = temp / L"stage";
    const std::string geomDir = "meshes\\actors\\character\\facegendata\\facegeom\\", tintDir = "textures\\actors\\character\\facegendata\\facetint\\";
    auto geom = [&](const std::filesystem::path& root, const char* plugin, const char* name) { return root / SysRel(geomDir + plugin + "\\" + name); };
    auto tint = [&](const std::filesystem::path& root, const char* plugin, const char* name) { return root / SysRel(tintDir + plugin + "\\" + name); };
    const bool haveNif = nif::Built();
    Bytes mesh1 = haveNif ? FaceMesh("textures\\actors\\character\\FaceGenData\\FaceTint\\Target.esp\\00001801.dds") : Bytes();
    Bytes mesh2 = haveNif ? FaceMesh("actors\\character\\facegendata\\facetint\\target.esp\\00001802.dds") : Bytes();
    Bytes dds1 = B("DDS tint 1801"), dds2 = B("DDS tint 1802");
    // 1801: loose; 1802: its mesh in an archive, its tint in the out folder; 1803: no files; 900 is not moved
    PutBytes(geom(data, "Target.esp", "00001801.NIF"), haveNif ? mesh1 : B("not a nif"));
    PutBytes(tint(data, "Target.esp", "00001801.dds"), dds1);
    PutBytes(tint(out, "Target.esp", "00001802.dds"), dds2);
    PutBytes(geom(data, "Target.esp", "00000900.nif"), B("unmoved"));
    PutBytes(geom(data, "Other.esp", "00001801.nif"), B("another plugin"));
    PutBytes(data / L"Target.bsa",
             MakeBsa({{geomDir + "target.esp\\00001802.nif", haveNif ? mesh2 : B("not a nif")},
                      {"sound\\voice\\target.esp\\femalenord\\y_00002001_1.xwm", B("xwm 2001 archive")}}));
    // voice: loose files
    PutBytes(data / L"sound" / L"voice" / L"Target.esp" / L"femalenord" / L"Target_Topic_00002001_1.fuz", B("fuz 2001"));
    PutBytes(data / L"sound" / L"voice" / L"Target.esp" / L"femalenord" / L"Target_Topic_00002001_1.lip", B("lip 2001"));
    PutBytes(data / L"sound" / L"voice" / L"Target.esp" / L"maleeven" / L"x_000020ab_2.lip", B("lip 20ab"));
    PutBytes(data / L"sound" / L"voice" / L"Target.esp" / L"maleeven" / L"x_00002003_1.fuz", B("fuz 2003 not moved"));
    PutBytes(data / L"sound" / L"voice" / L"Target.esp" / L"maleeven" / L"x_00002001.fuz", B("no number"));
    PutBytes(data / L"sound" / L"voice" / L"Other.esp" / L"maleeven" / L"x_00002001_1.fuz", B("other plugin"));
    PutText(temp / L"plugins.txt", "*Target.esp\n");
    PutBytes(data / L"Target.esp", Bytes(24, 0));
    MapDocument map = Map();
    OutsideContext c;
    c.dataDir = data.wstring(), c.outDir = out.wstring(), c.stagingDir = stage.wstring();
    c.loadOrder = (temp / L"plugins.txt").wstring();
    c.targetPlugin = "Target.esp";
    c.map = &map;
    c.noScripts = true;
    OutsideResult r;
    CHECK(RunOutsideFiles(c, &r));
    for (const auto& e : r.errors) printf("  error: %s\n", e.c_str());
    CHECK(r.errors.empty());
    std::map<std::string, const OutsideFile*> by;
    for (const auto& f : r.files) by[LowerS(f.path)] = &f;
    const std::string g = LowerS(geomDir), t = LowerS(tintDir);
    CHECK(by.count(g + "target.esp\\00000804.nif") && by[g + "target.esp\\00000804.nif"]->kind == OutsideKind::FaceGen);
    CHECK(by.count(g + "target.esp\\00000805.nif") && by[g + "target.esp\\00000805.nif"]->source == "archive:Target.bsa");
    CHECK(by.count(t + "target.esp\\00000804.dds") && by[t + "target.esp\\00000804.dds"]->source == "loose");
    CHECK(by.count(t + "target.esp\\00000805.dds") && by[t + "target.esp\\00000805.dds"]->source == "out");
    CHECK(by.count(t + "target.esp\\00000804.dds") && LowerS(by[t + "target.esp\\00000804.dds"]->oldPath) == t + "target.esp\\00001801.dds");
    CHECK(r.Count(OutsideKind::FaceGen) == 4);
    CHECK(!by.count(g + "target.esp\\00000806.nif") && !by.count(g + "other.esp\\00000804.nif") && !by.count(g + "target.esp\\00000900.nif"));
    const std::string v = "sound\\voice\\target.esp\\";
    CHECK(by.count(v + "femalenord\\target_topic_00000807_1.fuz") && by.count(v + "femalenord\\target_topic_00000807_1.lip"));
    CHECK(by.count(v + "maleeven\\x_00000808_2.lip"));
    CHECK(by.count(v + "femalenord\\y_00000807_1.xwm") && by[v + "femalenord\\y_00000807_1.xwm"]->source == "archive:Target.bsa");
    CHECK(r.Count(OutsideKind::Voice) == 4);
    CHECK(by.size() == 8);
    // bytes: tints and voice unchanged, the mesh renamed and its tint path rewritten
    CHECK(ReadBytes(stage / SysRel(tintDir + "Target.esp\\00000804.dds")) == dds1);
    CHECK(ReadBytes(stage / SysRel(tintDir + "Target.esp\\00000805.dds")) == dds2);
    CHECK(TextOf(stage / L"sound" / L"voice" / L"Target.esp" / L"femalenord" / L"Target_Topic_00000807_1.fuz") == "fuz 2001");
    CHECK(TextOf(stage / L"sound" / L"voice" / L"Target.esp" / L"maleeven" / L"x_00000808_2.lip") == "lip 20ab");
    CHECK(TextOf(stage / L"sound" / L"voice" / L"target.esp" / L"femalenord" / L"y_00000807_1.xwm") == "xwm 2001 archive");
    if (haveNif) {
        Bytes m = ReadBytes(geom(stage, "Target.esp", "00000804.NIF"));
        CHECK(!m.empty());
        auto s = LowerStrings(m);
        CHECK(Has(s, "textures\\actors\\character\\facegendata\\facetint\\target.esp\\00000804.dds") &&
              !Has(s, "textures\\actors\\character\\facegendata\\facetint\\target.esp\\00001801.dds"));
        Bytes m5 = ReadBytes(stage / SysRel(geomDir + "target.esp\\00000805.nif"));
        auto s5 = LowerStrings(m5);
        CHECK(Has(s5, "actors\\character\\facegendata\\facetint\\target.esp\\00000805.dds") &&
              !Has(s5, "actors\\character\\facegendata\\facetint\\target.esp\\00001802.dds"));
        CHECK(by[g + "target.esp\\00000804.nif"]->size == m.size() && by[g + "target.esp\\00000804.nif"]->sha256.size() == 64);
    }
    // the old names are not staged and Data is as it was
    CHECK(!std::filesystem::exists(stage / SysRel(tintDir + "Target.esp\\00001801.dds")));
    CHECK(std::filesystem::exists(tint(data, "Target.esp", "00001801.dds")));
    // a dry run lists the same names and writes nothing
    std::filesystem::remove_all(stage, ec);
    c.dryRun = true;
    OutsideResult d;
    CHECK(RunOutsideFiles(c, &d));
    CHECK(d.Count(OutsideKind::FaceGen) == 4 && d.Count(OutsideKind::Voice) == 4 && !std::filesystem::exists(stage));
    // a broken mesh is an error, not a staged file
    std::filesystem::remove_all(stage, ec);
    if (haveNif) {
        PutBytes(geom(data, "Target.esp", "00001801.NIF"), B("not a nif at all"));
        c.dryRun = false;
        OutsideResult bad;
        CHECK(RunOutsideFiles(c, &bad));
        CHECK(!bad.errors.empty() && !bad.Ok());
        CHECK(!std::filesystem::exists(geom(stage, "Target.esp", "00000804.NIF")));
        CHECK(std::filesystem::exists(tint(stage, "Target.esp", "00000804.dds")));  // the tint is only renamed
    }
}

// ---- scripts ----------------------------------------------------------------------------------------------------------

void TestPexLog() {
    const std::string log =
        "pex patch output log v2\nstarted|2026-11-24T07:30:01Z\nmode|write\n\n[output]\n"
        "patched|a.pex|3|0|00001801->00000804,00001802->00000805|1|2|loose|D:/Data\\Scripts\\a.pex|out\\scripts\\a.pex|new\n"
        "patched|b.pex|1|0|x|0|0|archive|X.bsa:scripts\\b.pex|out\\scripts\\b.pex|replaced\n\n[skipped]\n"
        "skipped|c.pex|no-edit|loose|0 not in map, 28 dynamic\nskipped|d.pex|unreadable|Y.bsa:scripts\\d.pex|file ends inside argument count\n\n[totals]\nscripts|10\nskipped|2\n";
    PexLog l;
    CHECK(ParsePexLog(log, &l));
    CHECK(l.patched.size() == 2 && l.patched[0].script == "a.pex" && l.patched[0].edits == 3 && l.patched[0].notInMap == 1 && l.patched[0].dynamic == 2);
    CHECK(l.patched[0].origin == "loose" && l.patched[1].origin == "archive" && l.patched[1].source == "X.bsa:scripts\\b.pex");
    CHECK(l.skipped.size() == 2 && l.skipped[0].reason == "no-edit" && l.skipped[0].text == "0 not in map, 28 dynamic" && l.skipped[1].reason == "unreadable");
    CHECK(l.totals["scripts"] == "10");
    CHECK(!ParsePexLog("not a pex log\n", &l));
}

void TestPexPass() {
    std::error_code ec;
    if (!std::filesystem::exists(kPex, ec)) {
        SKIP_TEST("pex.exe not built: the script wrapper tests are skipped");
        return;
    }
    CHECK(FindPexExe(kPex.wstring(), L"") == kPex.wstring());
    CHECK(FindPexExe(L"C:\\no\\such\\pex.exe", L"").empty());  // an explicit path that is not there is not replaced by another
    auto temp = TestTemp() / L"skqeedit_files_pex";
    std::filesystem::remove_all(temp, ec);
    auto data = temp / L"Data", out = temp / L"out", stage = temp / L"stage", project = temp / L"project";
    Bytes script = ZzScript();
    PutBytes(data / L"Scripts" / L"ZzTargetTest.pex", script);
    Bytes bad(script.begin(), script.begin() + 40);
    PutBytes(data / L"Scripts" / L"Zz_Bad.pex", bad);
    PutText(temp / L"plugins.txt", "*Target.esp\n");
    PutBytes(data / L"Target.esp", Bytes{0});  // pex wants the plugins of the load order to exist
    MapDocument map = Map();
    std::string err;
    CHECK(WriteEslMap((temp / L"Target.esp_FormIDMap.txt").wstring(), map, 0x01, &err));
    OutsideContext c;
    c.dataDir = data.wstring(), c.outDir = out.wstring(), c.stagingDir = stage.wstring(), c.projectDir = project.wstring();
    c.loadOrder = (temp / L"plugins.txt").wstring();
    c.targetPlugin = "Target.esp";
    c.map = &map;
    c.catalogMapPath = (temp / L"Target.esp_FormIDMap.txt").wstring();
    c.pexExe = eslify5::kPex.wstring();
    OutsideResult r;
    CHECK(RunOutsideFiles(c, &r));
    for (const auto& e : r.errors) printf("  error: %s\n", e.c_str());
    CHECK(r.errors.empty());  // the unreadable script (pex exits 1) is a warning
    CHECK(r.scripts.ran && r.scripts.pexExitCode != 0);
    CHECK(r.scripts.unreadable.size() == 1 && r.scripts.unreadable[0].find("Zz_Bad.pex") != std::string::npos);
    CHECK(r.scripts.patched.size() == 1 && r.scripts.patched[0].find("ZzTargetTest") != std::string::npos);
    CHECK(r.scripts.computed.size() == 1 && r.scripts.computed[0].find("ZzTargetTest") != std::string::npos);
    CHECK(!r.warnings.empty());
    CHECK(r.Count(OutsideKind::Script) == 1 && r.files.size() == 1);
    if (r.files.size() == 1) {
        CHECK(LowerS(r.files[0].path) == "scripts\\zztargettest.pex" && r.files[0].source == "loose" && r.files[0].sha256.size() == 64);
        Bytes got = ReadBytes(stage / L"Scripts" / L"ZzTargetTest.pex");
        CHECK(got.size() == script.size() && got != script);
        size_t diff = 0;
        for (size_t i = 0; i < got.size() && i < script.size(); ++i) diff += got[i] != script[i];
        CHECK(diff >= 1 && diff <= 4);  // only the literal's bytes
        CHECK(std::filesystem::exists(project / L"pex_out.log"));
    }
    CHECK(ReadBytes(data / L"Scripts" / L"ZzTargetTest.pex") == script);  // Data untouched
    // the overlay: a copy in the out folder is the one patched, whatever Data holds
    std::filesystem::remove_all(stage, ec);
    PutBytes(out / L"Scripts" / L"ZzTargetTest.pex", script);
    PutBytes(data / L"Scripts" / L"ZzTargetTest.pex", Bytes(script.begin(), script.begin() + 40));  // Data's is unreadable now
    OutsideResult o;
    CHECK(RunOutsideFiles(c, &o));
    CHECK(o.Count(OutsideKind::Script) == 1);
    if (!o.files.empty()) CHECK(o.files[0].source == "out");
    // a dry run lists what would be written and writes nothing
    std::filesystem::remove_all(stage, ec);
    c.dryRun = true;
    OutsideResult d;
    CHECK(RunOutsideFiles(c, &d));
    CHECK(d.Count(OutsideKind::Script) == 1 && d.files.size() == 1 && d.files[0].sha256.empty() && !std::filesystem::exists(stage));
    CHECK(ReadBytes(out / L"Scripts" / L"ZzTargetTest.pex") == script);  // the out folder is read, never written
    // pex needed and not found: the pass does not start
    c.dryRun = false;
    c.pexExe = L"C:\\no\\such\\pex.exe";
    OutsideResult n;
    CHECK(!RunOutsideFiles(c, &n) && !n.errors.empty() && n.files.empty());
    c.noScripts = true;
    OutsideResult s;
    CHECK(RunOutsideFiles(c, &s) && s.Count(OutsideKind::Script) == 0);
}

void TestSeqHook() {
    // the seq file's path, and a pass given no plugin to read: it does not look at the target's seq file (eslify patch, scan)
    CHECK(SeqRelPath("Target.esp") == "seq\\Target.seq");
    auto temp = TestTemp() / L"skqeedit_files_seq";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    auto data = temp / L"Data";
    std::filesystem::create_directories(data);
    PutBytes(data / L"seq" / L"Target.seq", Bytes{1, 2, 3, 4});
    MapDocument map = Map();
    OutsideContext c;
    c.dataDir = data.wstring(), c.stagingDir = (temp / L"stage").wstring();
    c.targetPlugin = "Target.esp";
    c.map = &map;
    c.noScripts = true;
    OutsideResult r;
    CHECK(RunOutsideFiles(c, &r));
    CHECK(r.Count(OutsideKind::Seq) == 0 && r.pending.empty());
    for (const auto& n : r.notes) CHECK(n.find("SEQ") == std::string::npos);
    // a plugin that cannot be read is an error
    c.seqPluginPath = (temp / L"missing.esp").wstring();
    OutsideResult bad0;
    CHECK(RunOutsideFiles(c, &bad0) && !bad0.errors.empty() && bad0.errors[0].find("SEQ:") == 0);
    c.seqPluginPath.clear();
    // a context without a map does not start
    c.map = nullptr;
    OutsideResult bad;
    CHECK(!RunOutsideFiles(c, &bad) && !bad.errors.empty());
}


// ---- review round -----------------------------------------------------------------------------------------------------

std::wstring Wide8(const std::string& s) {
    return platform::FromUtf8(s);
}

// A TES4 record header alone: enough for the flag the archive order reads.
Bytes Tes4Header(uint32_t flags) {
    Bytes b = {'T', 'E', 'S', '4', 0, 0, 0, 0};
    for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>(flags >> (8 * i)));
    b.resize(24, 0);
    return b;
}

std::string Utf16Text(const std::string& ascii) {
    std::string s = "\xFF\xFE";
    for (char c : ascii) {
        s += c;
        s += '\0';
    }
    return s;
}

std::filesystem::path LongOf(const std::filesystem::path& p) { return skqe::platform::LongFsPath(p); }

OutsideContext CtxFor(const std::filesystem::path& temp, const MapDocument* map) {
    OutsideContext c;
    c.dataDir = (temp / L"Data").wstring();
    c.outDir = (temp / L"out").wstring();
    c.stagingDir = (temp / L"stage").wstring();
    c.projectDir = (temp / L"project").wstring();
    c.loadOrder = (temp / L"plugins.txt").wstring();
    c.targetPlugin = "Target.esp";
    c.map = map;
    c.noScripts = true;
    return c;
}

bool AnyContains(const std::vector<std::string>& v, const std::string& a, const std::string& b = std::string()) {
    for (const auto& s : v)
        if (s.find(a) != std::string::npos && (b.empty() || s.find(b) != std::string::npos)) return true;
    return false;
}

// H1, H2, L10: which files the config pass reads.
void TestConfigListing() {
    auto temp = TestTemp() / L"skqeedit_files_review_cfg";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    auto data = temp / L"Data";
    MapDocument map = Map();
    PutText(temp / L"plugins.txt", "*Target.esp\n");
    PutBytes(data / L"Target.esp", Bytes(24, 0));
    // H1: a UTF-16 file the patterns match is reported, whether or not its bytes spell the plugin's name
    PutText(data / L"U_KID.ini", Utf16Text("0x1801~Target.esp\n"));
    PutText(data / L"V_KID.ini", Utf16Text("nothing here\n"));
    PutText(data / L"Mod_KID.ini", "0x1801~Target.esp\n");
    OutsideContext c = CtxFor(temp, &map);
    OutsideResult r;
    CHECK(RunOutsideFiles(c, &r));
    CHECK(AnyContains(r.warnings, "U_KID.ini", "UTF-16") && AnyContains(r.warnings, "V_KID.ini", "UTF-16"));
    CHECK(AnyContains(r.configLines, "WARN|U_KID.ini"));
    CHECK(!std::filesystem::exists(temp / L"stage" / L"U_KID.ini") && std::filesystem::exists(temp / L"stage" / L"Mod_KID.ini"));
    // H2: one format's folder listing holds a file another format reads
    auto exe = temp / L"exe";
    PutText(exe / L"eslify_config_formats.txt",
            "[X]\nfiles = Dir\\*.cfg\nentry = {hex}~{plugin}\n[Y]\nfiles = Dir\\*.ini\nentry = {hex}~{plugin}\n");
    PutText(data / L"Dir" / L"a.ini", "0x1801~Target.esp\n");
    PutText(data / L"Dir" / L"b.cfg", "0x1801~Target.esp\n");
    c.exeDir = exe.wstring();
    std::filesystem::remove_all(temp / L"stage", ec);
    OutsideResult o;
    CHECK(RunOutsideFiles(c, &o));
    CHECK(TextOf(temp / L"stage" / L"Dir" / L"a.ini") == "0x804~Target.esp\n");
    CHECK(TextOf(temp / L"stage" / L"Dir" / L"b.cfg") == "0x804~Target.esp\n");
    // L10: a '**' pattern from the root reads loose files and archive entries alike; the catalog folder is never read
    PutText(exe / L"eslify_config_formats.txt", "[K]\nfiles = **_KID.ini\nentry = {hex}~{plugin}\n");
    PutText(data / L"Sub" / L"a_KID.ini", "0x1801~Target.esp\n");
    PutText(data / L"ESLification" / L"c_KID.ini", "0x1801~Target.esp\n");
    PutBytes(data / L"Target.bsa", MakeBsa({{"deep\\b_KID.ini", B("0x1802~Target.esp\n")}, {"eslification\\d_KID.ini", B("0x1802~Target.esp\n")}}));
    std::filesystem::remove_all(temp / L"stage", ec);
    OutsideResult k;
    CHECK(RunOutsideFiles(c, &k));
    std::set<std::string> got;
    for (const auto& f : k.files) got.insert(LowerS(f.path));
    CHECK(got.count("sub\\a_kid.ini") && got.count("deep\\b_kid.ini") && got.count("mod_kid.ini"));
    CHECK(!got.count("eslification\\c_kid.ini") && !got.count("eslification\\d_kid.ini"));
    CHECK(TextOf(temp / L"stage" / L"deep" / L"b_KID.ini") == "0x805~Target.esp\n");
}

// L4: a plugin name starts at a token boundary and does not swallow the word before it
void TestPluginBoundary() {
    ConfigRemap r = Remap("SKSE\\Plugins\\SkyPatcher\\a.ini", "x=Skyrim.esm|NONE Target.esp|2BB6DA\n");
    CHECK(r.bytes == "x=Skyrim.esm|NONE Target.esp|800\n");
    ConfigRemap q = Remap("SKSE\\Plugins\\SkyPatcher\\a.ini", "x=ATarget.esp|2BB6DA y=Target.esp|2BB6DA\n");
    CHECK(q.bytes == "x=ATarget.esp|2BB6DA y=Target.esp|800\n");
    ConfigRemap h = Remap("SKSE\\Plugins\\CharGen\\a.jslot", "\"Holiday Gift Hairdos.esp|16BC04\" \"Target.esp|16BC04\"");
    CHECK(h.bytes == "\"Holiday Gift Hairdos.esp|16BC04\" \"Target.esp|801\"");
}

// M1, M6, L8: which archive wins
void TestArchiveOrder() {
    auto temp = TestTemp() / L"skqeedit_files_review_order";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    auto data = temp / L"Data";
    PutBytes(data / L"PlugA.bsa", MakeBsa({{"a\\f.txt", B("A f")}, {"a\\g.txt", B("A g")}}));
    PutBytes(data / L"PlugB.bsa", MakeBsa({{"a\\f.txt", B("B f")}}));
    PutBytes(data / L"PlugC.bsa", MakeBsa({{"a\\g.txt", B("C g")}}));
    PutBytes(data / L"PlugD.bsa", MakeBsa({{"a\\g.txt", B("D g")}}));
    PutBytes(data / L"PlugA.esp", Tes4Header(0));
    PutBytes(data / L"PlugB.esm", Tes4Header(0));   // a master by its name, listed after the .esp
    PutBytes(data / L"PlugC.esp", Tes4Header(1));   // a master by its flag
    PutBytes(data / L"PlugD.esp", Tes4Header(0));
    PutText(temp / L"plugins.txt", "*PlugA.esp\n*PlugB.esm\n*PlugD.esp\n*PlugC.esp\n");
    DataFilesOptions o;
    o.dataDir = data.wstring();
    o.loadOrder = (temp / L"plugins.txt").wstring();
    o.archivePrefixes = {"a\\"};
    o.iniDir = (temp / L"noini").wstring();
    DataFiles f;
    std::string err;
    CHECK(f.Open(o, &err));
    DataSource s;
    std::vector<uint8_t> b;
    // B.esm and C.esp (ESM flag) load before A.esp and D.esp, so A beats B and D beats C
    CHECK(f.Read("a\\f.txt", &b, &s, &err) && s.Label() == "archive:PlugA.bsa");
    CHECK(f.Read("a\\g.txt", &b, &s, &err) && s.Label() == "archive:PlugD.bsa");
    // the ini lists load first, in their order, below every plugin's archive
    PutBytes(data / L"ZIni1.bsa", MakeBsa({{"a\\g.txt", B("I1 g")}, {"a\\h.txt", B("I1 h")}}));
    PutBytes(data / L"ZIni2.bsa", MakeBsa({{"a\\h.txt", B("I2 h")}}));
    PutText(temp / L"ini" / L"Skyrim.ini", "[General]\nx=1\n[Archive]\nsResourceArchiveList=ZIni1.bsa, ZIni2.bsa\n");
    o.iniDir = (temp / L"ini").wstring();
    DataFiles g;
    CHECK(g.Open(o, &err));
    CHECK(g.Read("a\\g.txt", &b, &s, &err) && s.Label() == "archive:PlugD.bsa");
    CHECK(g.Read("a\\h.txt", &b, &s, &err) && s.Label() == "archive:ZIni2.bsa");
    // M6: a plugins.txt with a BOM, CRLF and spaces; --all-plugins stars the inactive lines
    PutBytes(data / L"PlugE.bsa", MakeBsa({{"a\\e.txt", B("E")}}));
    PutBytes(data / L"PlugE.esp", Tes4Header(0));
    PutText(temp / L"plugins2.txt", "\xEF\xBB\xBF*PlugA.esp\r\n  PlugE.esp  \r\n");
    o.loadOrder = (temp / L"plugins2.txt").wstring();
    o.allPlugins = true;
    DataFiles h;
    CHECK(h.Open(o, &err));
    CHECK(h.Read("a\\e.txt", &b, &s, &err) && s.Label() == "archive:PlugE.bsa");
    CHECK(h.Read("a\\f.txt", &b, &s, &err) && s.Label() == "archive:PlugA.bsa");
    o.allPlugins = false;
    DataFiles h2;
    CHECK(h2.Open(o, &err) && !h2.Find("a\\e.txt", &s) && h2.Find("a\\f.txt", &s));  // the BOM does not hide the first line
    // an unreadable plugins.txt is an error, not an empty load order
    o.loadOrder = (temp / L"nope.txt").wstring();
    DataFiles h3;
    CHECK(!h3.Open(o, &err) && err.find("plugins.txt") != std::string::npos);
    o.allPlugins = true;
    DataFiles h4;
    CHECK(!h4.Open(o, &err));
    // L8: names in an archive are in the system code page; callers ask in UTF-8
    if (skqe::platform::FromAnsi("\xE9") == std::wstring(1, static_cast<wchar_t>(0xE9))) {
        PutBytes(data / L"PlugF.bsa", MakeBsa({{"a\\caf\xE9.txt", B("cafe")}}));
        PutBytes(data / L"PlugF.esp", Tes4Header(0));
        PutText(temp / L"plugins3.txt", "*PlugF.esp\n");
        o.loadOrder = (temp / L"plugins3.txt").wstring();
        o.allPlugins = false;
        DataFiles u;
        CHECK(u.Open(o, &err));
        CHECK(u.Read("a\\caf\xC3\xA9.txt", &b, &s, &err) && std::string(b.begin(), b.end()) == "cafe");
        auto list = u.List("a\\");
        bool listed = false;
        for (const auto& l : list)
            if (l.path == "a\\caf\xC3\xA9.txt") listed = true;
        CHECK(listed);
    } else {
        SKIP_TEST("system code page is not 1252: the non-ASCII archive name test is skipped");
    }
}

// M4: names in an archive that could leave the folder they are written to
void TestUnsafeNames() {
    CHECK(IsSafeDataPath("a\\b.txt") && IsSafeDataPath("A/B/c.d"));
    CHECK(!IsSafeDataPath("") && !IsSafeDataPath("a\\..\\b") && !IsSafeDataPath("..\\a") && !IsSafeDataPath("a\\.\\b") && !IsSafeDataPath(".\\a"));
    CHECK(!IsSafeDataPath("c:\\a") && !IsSafeDataPath("a\\b:c") && !IsSafeDataPath("\\a\\b") && !IsSafeDataPath("/a/b") && !IsSafeDataPath("a\\b\\"));
    auto temp = TestTemp() / L"skqeedit_files_review_names";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    auto data = temp / L"Data";
    PutBytes(data / L"Target.bsa", MakeBsa({{"a\\ok.txt", B("ok")}, {"a\\..\\evil.txt", B("1")}, {"a\\.\\dot.txt", B("2")}, {"a\\c:\\x.txt", B("3")}, {"\\a\\lead.txt", B("4")}}));
    PutText(temp / L"plugins.txt", "*Target.esp\n");
    PutBytes(data / L"Target.esp", Bytes(24, 0));
    DataFilesOptions o;
    o.dataDir = data.wstring();
    o.loadOrder = (temp / L"plugins.txt").wstring();
    o.archivePrefixes = {"a\\"};
    o.iniDir = (temp / L"noini").wstring();
    DataFiles f;
    std::string err;
    CHECK(f.Open(o, &err));
    DataSource s;
    CHECK(f.Find("a\\ok.txt", &s));
    CHECK(!f.Find("a\\..\\evil.txt", &s) && !f.Find("a\\.\\dot.txt", &s) && !f.Find("a\\c:\\x.txt", &s));
    CHECK(f.List("a\\").size() == 1);
    CHECK(!f.Warnings().empty() && AnyContains(f.Warnings(), "Target.bsa"));
}

// M5: only the scripts pex reports as patched are staged, and each of those must have a file
void TestPexAccounting() {
    PexLog log;
    PexLog::Patched a, b;
    a.script = "a.pex";
    b.script = "B.pex";
    log.patched = {a, b};
    std::vector<std::string> keep, errors;
    CheckPexOutputs(log, {"a.pex", "stray.txt", "c.pex"}, &keep, &errors);
    CHECK(keep.size() == 1 && keep[0] == "a.pex");
    CHECK(errors.size() == 1 && errors[0].find("B.pex") != std::string::npos);
    keep.clear();
    errors.clear();
    CheckPexOutputs(log, {"b.pex", "a.pex"}, &keep, &errors);
    CHECK(keep.size() == 2 && errors.empty());
}

// M2 (configs), L3, L5: a second run over its own output, rows that cannot be renamed, what a dry run writes
void TestRunRules() {
    auto temp = TestTemp() / L"skqeedit_files_review_run";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    auto data = temp / L"Data", out = temp / L"out";
    PutText(temp / L"plugins.txt", "*Target.esp\n");
    PutBytes(data / L"Target.esp", Bytes(24, 0));
    // a chain: 0x1801 -> 0x804 and the record that was at 0x804 -> 0x805
    MapDocument chain = Map();
    MapRow extra;
    extra.oldId = 0x804;
    extra.newId = 0x805;
    extra.type = "WEAP";
    chain.rows.push_back(extra);
    PutText(data / L"Mod_KID.ini", "0x1801~Target.esp\n");
    OutsideContext c = CtxFor(temp, &chain);
    OutsideResult r1;
    CHECK(RunOutsideFiles(c, &r1));
    CHECK(TextOf(temp / L"stage" / L"Mod_KID.ini") == "0x804~Target.esp\n");
    bool ledger = false;
    for (const auto& f : r1.files)
        if (f.kind == OutsideKind::Ledger && LowerS(f.path) == "eslification\\target.esp_config_ledger.txt") ledger = true;
    CHECK(ledger);
    // install the output into the out folder (what the commit does) and run again with the same map
    std::filesystem::copy(temp / L"stage", out, std::filesystem::copy_options::recursive);
    std::filesystem::remove_all(temp / L"stage", ec);
    OutsideResult r2;
    CHECK(RunOutsideFiles(c, &r2));
    CHECK(!std::filesystem::exists(temp / L"stage" / L"Mod_KID.ini"));  // 0x804 is the output, not a record to renumber again
    CHECK(AnyContains(r2.notes, "Mod_KID.ini", "already"));
    // another map is another matter
    MapDocument other = Map();
    other.rows.push_back(extra);
    other.rows.push_back(MapRow());
    other.rows.back().oldId = 0x3000;
    other.rows.back().newId = 0x806;
    other.rows.back().type = "WEAP";
    OutsideContext c2 = CtxFor(temp, &other);
    std::filesystem::remove_all(temp / L"stage", ec);
    OutsideResult r3;
    CHECK(RunOutsideFiles(c2, &r3));
    CHECK(TextOf(temp / L"stage" / L"Mod_KID.ini") == "0x804~Target.esp\n");  // the original, renumbered under this map (not the out copy again)
    // L3: records that were not placed cannot have their files renamed
    MapDocument unplaced = Map();
    MapRow u;
    u.oldId = 0x1900;
    u.type = "NPC_";
    u.placed = false;
    unplaced.rows.push_back(u);
    u.oldId = 0x2900;
    u.type = "INFO";
    unplaced.rows.push_back(u);
    OutsideContext c3 = CtxFor(temp, &unplaced);
    std::filesystem::remove_all(temp / L"stage", ec);
    OutsideResult r4;
    CHECK(RunOutsideFiles(c3, &r4));
    CHECK(AnyContains(r4.warnings, "NPC_", "not placed") && AnyContains(r4.warnings, "INFO", "not placed"));
    // L5: a dry run writes no log, and the project folder is not Data
    auto temp2 = TestTemp() / L"skqeedit_files_review_dry";
    std::filesystem::remove_all(temp2, ec);
    PutText(temp2 / L"Data" / L"Mod_KID.ini", "0x1801~Target.esp\n");
    PutText(temp2 / L"plugins.txt", "*Target.esp\n");
    MapDocument m = Map();
    OutsideContext d = CtxFor(temp2, &m);
    d.dryRun = true;
    OutsideResult dr;
    CHECK(RunOutsideFiles(d, &dr));
    CHECK(!std::filesystem::exists(temp2 / L"project") && !std::filesystem::exists(temp2 / L"stage"));
    d.dryRun = false;
    d.projectDir = (temp2 / L"Data" / L"project").wstring();
    OutsideResult bad;
    CHECK(!RunOutsideFiles(d, &bad) && AnyContains(bad.errors, "project"));
}

// L2: a FaceGeom mesh may name the tint of any moved NPC
void TestFaceGeomAll() {
    if (!nif::Built()) return;
    std::map<uint32_t, uint32_t> moved = {{0x1801, 0x804}, {0x1802, 0x805}};
    Bytes mesh = FaceMesh("textures\\actors\\character\\FaceGenData\\FaceTint\\Target.esp\\00001802.dds");
    Bytes out;
    size_t n = 0;
    std::string err;
    CHECK(RewriteFaceGeomAll(mesh, "Target.esp", moved, &out, &n, &err) && n == 1);
    auto s = LowerStrings(out);
    CHECK(Has(s, "textures\\actors\\character\\facegendata\\facetint\\target.esp\\00000805.dds"));
    CHECK(!Has(s, "textures\\actors\\character\\facegendata\\facetint\\target.esp\\00001802.dds"));
    // a chain: the new name of one is the old name of another
    std::map<uint32_t, uint32_t> chain = {{0x1802, 0x1803}, {0x1803, 0x1804}};
    Bytes m2 = FaceMesh("textures\\actors\\character\\FaceGenData\\FaceTint\\Target.esp\\00001802.dds");
    Bytes o2;
    CHECK(RewriteFaceGeomAll(m2, "Target.esp", chain, &o2, &n, &err) && n == 1);
    CHECK(Has(LowerStrings(o2), "textures\\actors\\character\\facegendata\\facetint\\target.esp\\00001803.dds"));
    // the one-NPC form still works
    Bytes o3;
    CHECK(RewriteFaceGeom(mesh, "Target.esp", 0x1802, 0x805, &o3, &n, &err) && n == 1);
}

// L8: a path past the old 260 character limit, M3, L9, M2 (scripts)
void TestLongAndProcess() {
    auto temp = TestTemp() / L"skqeedit_files_review_long";
    std::error_code ec;
    std::filesystem::remove_all(LongOf(temp), ec);
    std::wstring deep(200, L'v');
    auto dir = temp / L"out" / L"sound" / L"voice" / L"Target.esp" / deep;
    std::filesystem::create_directories(LongOf(dir), ec);
    {
        std::ofstream o(LongOf(dir / L"x_00002001_1.fuz"), std::ios::binary);
        o << "long fuz";
    }
    CHECK(!ec);
    std::filesystem::create_directories(temp / L"Data", ec);
    PutText(temp / L"plugins.txt", "*Target.esp\n");
    PutBytes(temp / L"Data" / L"Target.esp", Bytes(24, 0));
    MapDocument m = Map();
    OutsideContext c = CtxFor(temp, &m);
    OutsideResult r;
    CHECK(RunOutsideFiles(c, &r));
    for (const auto& e : r.errors) printf("  error: %s\n", e.c_str());
    if (r.Count(OutsideKind::Voice) != 1) {
        for (const auto& w : r.warnings) printf("  warning: %s\n", w.c_str());
        for (const auto& w : r.notes) printf("  note: %s\n", w.c_str());
        printf("  voice files: %zu of %zu files\n", r.Count(OutsideKind::Voice), r.files.size());
    }
    CHECK(r.errors.empty() && r.Count(OutsideKind::Voice) == 1);
    {
        std::ifstream i(LongOf(temp / L"stage" / L"sound" / L"voice" / L"Target.esp" / deep / L"x_00000807_1.fuz"), std::ios::binary);
        std::string got((std::istreambuf_iterator<char>(i)), std::istreambuf_iterator<char>());
        CHECK(got == "long fuz");
    }
    std::filesystem::remove_all(LongOf(temp), ec);
    // L9: a program that runs too long is stopped
    const std::wstring ping = L"C:\\Windows\\System32\\PING.EXE";
    if (std::filesystem::exists(ping, ec)) {
        auto t = TestTemp() / L"skqeedit_files_review_proc";
        std::filesystem::create_directories(t, ec);
        int code = 0;
        bool timedOut = false;
        std::string err;
        auto t0 = std::chrono::steady_clock::now();
        CHECK(RunProgram(ping, {L"127.0.0.1", L"-n", L"30"}, (t / L"out.txt").wstring(), 500, &code, &timedOut, &err));
        CHECK(timedOut && std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < 10.0);
        timedOut = true;
        CHECK(RunProgram(ping, {L"127.0.0.1", L"-n", L"1"}, (t / L"out2.txt").wstring(), 60000, &code, &timedOut, &err) && !timedOut && code == 0);
    }
    // M3: a script that cannot be copied into the scratch folder stops the step
    std::error_code e2;
    if (!std::filesystem::exists(kPex, e2)) return;
    auto t = TestTemp() / L"skqeedit_files_review_copy";
    std::filesystem::remove_all(t, e2);
    PutText(t / L"out" / L"Scripts" / L"Locked.pex", "locked");
    PutText(t / L"map.txt", "!PLUGIN=Target.esp\n");
    std::filesystem::create_directories(t / L"Data", e2);
#ifdef _WIN32
    HANDLE h = CreateFileW((t / L"out" / L"Scripts" / L"Locked.pex").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    PexOptions po;
    po.pexExe = kPex.wstring();
    po.dataDir = (t / L"Data").wstring();
    po.mapPath = (t / L"map.txt").wstring();
    po.overlayDir = (t / L"out").wstring();
    PexResult pr;
    CHECK(!RunPexPatch(po, &pr) && !pr.errors.empty() && !pr.ran);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
#else
    SKIP_TEST("a script held open without delete sharing is a Windows case");
#endif
}

// M2 (scripts): a second run over its own output must not renumber a literal again
void TestPexTwice() {
    std::error_code ec;
    std::wstring pexExe = FindPexExe(kPex.wstring(), L"");
    if (pexExe.empty()) pexExe = FindPexExe(L"", L"");  // on PATH
    if (pexExe.empty()) {
        SKIP_TEST("pex.exe not found: the pex state test is skipped");
        return;
    }
    auto temp = TestTemp() / L"skqeedit_files_review_pex";
    std::filesystem::remove_all(temp, ec);
    auto data = temp / L"Data", out = temp / L"out";
    PutBytes(data / L"Scripts" / L"ZzTargetTest.pex", ZzScript());
    PutBytes(data / L"Target.esp", Bytes{0});
    PutText(temp / L"plugins.txt", "*Target.esp\n");
    MapDocument chain = Map();  // 0x2BB6DA -> 0x800, and the record that was at 0x800 -> 0x801
    MapRow extra;
    extra.oldId = 0x800;
    extra.newId = 0x801;
    extra.type = "WEAP";
    chain.rows.push_back(extra);
    std::string err;
    CHECK(WriteEslMap((temp / L"Target.esp_FormIDMap.txt").wstring(), chain, 0x01, &err));
    OutsideContext c = CtxFor(temp, &chain);
    c.noScripts = false;
    c.pexExe = pexExe;
    c.catalogMapPath = (temp / L"Target.esp_FormIDMap.txt").wstring();
    OutsideResult r1;
    CHECK(RunOutsideFiles(c, &r1));
    for (const auto& e : r1.errors) printf("  error: %s\n", e.c_str());
    CHECK(r1.errors.empty() && r1.Count(OutsideKind::Script) == 1);
    CHECK(!r1.pexState.empty() && std::filesystem::exists(r1.pexState));
    // the commit: the staged script into the out folder, the state file beside it
    std::filesystem::create_directories(out / L"Scripts", ec);
    std::filesystem::copy_file(temp / L"stage" / L"Scripts" / L"ZzTargetTest.pex", out / L"Scripts" / L"ZzTargetTest.pex", std::filesystem::copy_options::overwrite_existing, ec);
    std::filesystem::copy_file(r1.pexState, out.wstring() + L".pexpatch.state", std::filesystem::copy_options::overwrite_existing, ec);
    std::filesystem::remove_all(temp / L"stage", ec);
    OutsideResult r2;
    CHECK(RunOutsideFiles(c, &r2));
    for (const auto& e : r2.errors) printf("  error: %s\n", e.c_str());
    CHECK(r2.errors.empty() && r2.Count(OutsideKind::Script) == 0);
    CHECK(r1.scripts.ran && r2.scripts.ran);  // pex really ran both times; the second found the state file and left the script alone
}

// ---- second review round --------------------------------------------------------------------------------------------------

ConfigRemap RemapAs(const std::string& rel, const std::string& text, const char* plugin) {
    const ConfigFormat* f = FormatFor(Formats(), rel);
    ConfigRemap none;
    none.bytes = text;
    if (!f) return none;
    return RemapConfig(*f, text, plugin, Map());
}

// N1: a name that merely ends with the target is another plugin; only a listed prefix token is trimmed, with a WARN
void TestPrefixTrim() {
    const std::string sky = "SKSE\\Plugins\\SkyPatcher\\a.ini";
    ConfigRemap a = RemapAs("Mod_KID.ini", "0x1801~Heavy Armory Weapons.esp\r\n", "Weapons.esp");
    CHECK(!a.changed && a.bytes == "0x1801~Heavy Armory Weapons.esp\r\n");
    ConfigRemap b = RemapAs(sky, "x=Skyrim.esm|NONE My Target.esp|2BB6DA\n", "My.esp");
    CHECK(!b.changed && b.bytes == "x=Skyrim.esm|NONE My Target.esp|2BB6DA\n");
    ConfigRemap b2 = RemapAs(sky, "x=Skyrim.esm|NONE My Target.esp|2BB6DA\n", "Target.esp");
    CHECK(!b2.changed);
    ConfigRemap c = RemapAs(sky, "x=Skyrim.esm|NONE Target.esp|2BB6DA\n", "Target.esp");
    CHECK(c.bytes == "x=Skyrim.esm|NONE Target.esp|800\n");
    CHECK(CountTag(c, "WARN") == 1);  // the trim is reported
    ConfigRemap d = RemapAs(sky, "x=Skyrim.esm|none  Target.esp|2BB6DA\n", "Target.esp");
    CHECK(d.changed && CountTag(d, "WARN") == 1);
    // no trim, no warning
    ConfigRemap e = RemapAs(sky, "x=Skyrim.esm|Target.esp|2BB6DA\n", "Target.esp");
    CHECK(e.changed && CountTag(e, "WARN") == 0);
    // a format's own list: `prefix = ...`
    ConfigFormats f;
    std::string err;
    CHECK(ParseConfigFormats("[Mine]\nfiles = Mine\\*.cfg\nentry = {plugin}={hex}\nprefix = DEFAULT; Any\n", &f, &err));
    ConfigRemap g = RemapConfig(f.formats[0], "Any Target.esp=2BB6DA\nMy Target.esp=2BB6DA\nNONE Target.esp=2BB6DA\n", "Target.esp", Map());
    CHECK(g.bytes == "Any Target.esp=800\nMy Target.esp=2BB6DA\nNONE Target.esp=800\n" && CountTag(g, "WARN") == 2);
}

// N2, N3: the ledger finds an out copy by file and output SHA, whatever the map
void TestLedgerRules() {
    auto temp = TestTemp() / L"skqeedit_files_review_ledger";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    auto data = temp / L"Data", out = temp / L"out";
    PutText(temp / L"plugins.txt", "*Target.esp\n");
    PutBytes(data / L"Target.esp", Bytes(24, 0));
    MapDocument chain = Map();
    MapRow extra;
    extra.oldId = 0x804;
    extra.newId = 0x805;
    extra.type = "WEAP";
    chain.rows.push_back(extra);
    PutText(data / L"Mod_KID.ini", "0x1801~Target.esp\n");
    OutsideContext c = CtxFor(temp, &chain);
    OutsideResult r1;
    CHECK(RunOutsideFiles(c, &r1) && r1.errors.empty());
    auto install = [&] {
        std::filesystem::copy(temp / L"stage", out, std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing);
        std::filesystem::remove_all(temp / L"stage", ec);
    };
    install();
    // the same ids under another MASTERBYTE: still a recorded output
    c.ownIndex = 5;
    OutsideResult r2;
    CHECK(RunOutsideFiles(c, &r2) && !std::filesystem::exists(temp / L"stage" / L"Mod_KID.ini") && AnyContains(r2.notes, "Mod_KID.ini", "already"));
    c.ownIndex = 0;
    // N3: the original changed (a mod update) under the stale out copy: warned, the new source renumbered
    PutText(data / L"Mod_KID.ini", "0x1801~Target.esp\n;edited\n");
    OutsideResult r3;
    CHECK(RunOutsideFiles(c, &r3) && r3.errors.empty());
    CHECK(TextOf(temp / L"stage" / L"Mod_KID.ini") == "0x804~Target.esp\n;edited\n");
    CHECK(AnyContains(r3.warnings, "Mod_KID.ini", "changed"));
    std::filesystem::remove_all(temp / L"stage", ec);
    // another map, the original as it was: the original is renumbered under that map
    PutText(data / L"Mod_KID.ini", "0x1801~Target.esp\n");
    MapDocument other = Map();
    other.rows.push_back(extra);
    other.rows.push_back(MapRow());
    other.rows.back().oldId = 0x3000;
    other.rows.back().newId = 0x806;
    other.rows.back().type = "WEAP";
    OutsideContext c2 = CtxFor(temp, &other);
    OutsideResult r4;
    CHECK(RunOutsideFiles(c2, &r4) && r4.errors.empty());
    CHECK(TextOf(temp / L"stage" / L"Mod_KID.ini") == "0x804~Target.esp\n");
    std::filesystem::remove_all(temp / L"stage", ec);
    // another map, the original changed or gone: an error, never a second renumbering of the out copy
    PutText(data / L"Mod_KID.ini", "0x1801~Target.esp\n;edited\n");
    OutsideResult r5;
    CHECK(RunOutsideFiles(c2, &r5) && AnyContains(r5.errors, "Mod_KID.ini") && !std::filesystem::exists(temp / L"stage" / L"Mod_KID.ini"));
    std::filesystem::remove(data / L"Mod_KID.ini", ec);
    OutsideResult r6;
    CHECK(RunOutsideFiles(c2, &r6) && AnyContains(r6.errors, "Mod_KID.ini") && !std::filesystem::exists(temp / L"stage" / L"Mod_KID.ini"));
    // N8: the ledger is a file of its own kind, not a config
    size_t configs = 0, ledgers = 0;
    for (const auto& f : r1.files) {
        configs += f.kind == OutsideKind::Config;
        ledgers += f.kind == OutsideKind::Ledger;
    }
    CHECK(configs == 1 && ledgers == 1 && r1.Count(OutsideKind::Config) == 1 && r1.Count(OutsideKind::Ledger) == 1);
}

// N7: a root-recursive pattern indexes only the archive entries it matches, and says it searches everything
void TestArchiveGlobs() {
    auto temp = TestTemp() / L"skqeedit_files_review_globs";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    auto data = temp / L"Data";
    PutBytes(data / L"Plug.bsa", MakeBsa({{"zz\\a.zzcfg", B("a")}, {"zz\\b.dat", B("b")}, {"c.zzcfg", B("c")}}));
    PutBytes(data / L"Plug.esp", Bytes(24, 0));
    PutText(temp / L"plugins.txt", "*Plug.esp\n");
    DataFilesOptions o;
    o.dataDir = data.wstring();
    o.loadOrder = (temp / L"plugins.txt").wstring();
    o.iniDir = (temp / L"noini").wstring();
    o.archiveGlobs = {"**.zzcfg"};
    DataFiles f;
    std::string err;
    DataSource s;
    CHECK(f.Open(o, &err) && f.EntriesIndexed() == 2 && f.Find("zz\\a.zzcfg", &s) && f.Find("c.zzcfg", &s) && !f.Find("zz\\b.dat", &s));
    // the pass says so
    PutText(temp / L"exe" / L"eslify_config_formats.txt", "[Zz]\nfiles = **.zzcfg\nentry = {plugin}={hex}\n");
    MapDocument map = Map();
    OutsideContext c = CtxFor(temp, &map);
    c.exeDir = (temp / L"exe").wstring();
    c.dryRun = true;
    OutsideResult r;
    CHECK(RunOutsideFiles(c, &r) && AnyContains(r.warnings, "whole Data tree", "**.zzcfg"));
}

// N4, N5, N6: Skyrim.ccc, the ini lists, which plugins make an archive load
void TestArchiveRules() {
    auto temp = TestTemp() / L"skqeedit_files_review_rules2";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    std::string err;
    DataSource s;
    // N4: Skyrim.ccc beside Data, found with a trailing separator on Data; a missing one is a note
    {
        auto data = temp / L"cc" / L"Data";
        PutBytes(data / L"CcOne.bsa", MakeBsa({{"a\\cc.txt", B("cc")}}));
        PutBytes(data / L"CcOne.esm", Tes4Header(1));
        PutText(temp / L"cc" / L"Skyrim.ccc", "CcOne.esm\n");
        DataFilesOptions o;
        o.dataDir = data.wstring() + std::wstring(1, skqe::platform::kSep);
        o.archivePrefixes = {"a\\"};
        o.iniDir = (temp / L"noini").wstring();
        DataFiles f;
        CHECK(f.Open(o, &err) && f.Find("a\\cc.txt", &s) && !AnyContains(f.Notes(), "Skyrim.ccc"));
        std::filesystem::remove(temp / L"cc" / L"Skyrim.ccc", ec);
        DataFiles g;
        CHECK(g.Open(o, &err) && !g.Find("a\\cc.txt", &s) && AnyContains(g.Notes(), "Skyrim.ccc"));
    }
    // N5: the keys count only in [Archive]; one list set leaves the other at its default (which ends with Skyrim - Patch.bsa)
    {
        auto data = temp / L"ini" / L"Data";
        PutBytes(data / L"Evil.bsa", MakeBsa({{"a\\evil.txt", B("e")}}));
        PutBytes(data / L"Skyrim - Misc.bsa", MakeBsa({{"a\\misc.txt", B("m")}}));
        PutBytes(data / L"Skyrim - Patch.bsa", MakeBsa({{"a\\patch.txt", B("p")}}));
        PutText(temp / L"ini" / L"cfg" / L"Skyrim.ini", "[General]\nsResourceArchiveList=Evil.bsa\n[Archive]\nsResourceArchiveList=Skyrim - Misc.bsa\n");
        DataFilesOptions o;
        o.dataDir = data.wstring();
        o.archivePrefixes = {"a\\"};
        o.iniDir = (temp / L"ini" / L"cfg").wstring();
        DataFiles f;
        CHECK(f.Open(o, &err) && f.Find("a\\misc.txt", &s) && !f.Find("a\\evil.txt", &s) && f.Find("a\\patch.txt", &s));
        // no ini: the default lists, Patch included
        o.iniDir = (temp / L"ini" / L"none").wstring();
        DataFiles g;
        CHECK(g.Open(o, &err) && g.Find("a\\patch.txt", &s) && g.Find("a\\misc.txt", &s) && !g.Find("a\\evil.txt", &s));
    }
    // N6: no archive for a plugin that is not in Data (the out folder counts); the out copy's ESM flag decides the order
    {
        auto data = temp / L"miss" / L"Data", out = temp / L"miss" / L"out";
        PutBytes(data / L"Gone.bsa", MakeBsa({{"a\\gone.txt", B("g")}}));
        PutBytes(data / L"Here.bsa", MakeBsa({{"a\\here.txt", B("h")}}));
        PutBytes(data / L"Here.esp", Tes4Header(0));
        PutBytes(data / L"PlugX.bsa", MakeBsa({{"a\\f.txt", B("X")}}));
        PutBytes(data / L"PlugY.bsa", MakeBsa({{"a\\f.txt", B("Y")}}));
        PutBytes(data / L"PlugX.esp", Tes4Header(0));
        PutBytes(data / L"PlugY.esp", Tes4Header(0));
        PutText(temp / L"miss" / L"plugins.txt", "*Gone.esp\n*Here.esp\n*PlugY.esp\n*PlugX.esp\n");
        DataFilesOptions o;
        o.dataDir = data.wstring();
        o.outDir = out.wstring();
        o.loadOrder = (temp / L"miss" / L"plugins.txt").wstring();
        o.archivePrefixes = {"a\\"};
        o.iniDir = (temp / L"noini").wstring();
        DataFiles f;
        std::vector<uint8_t> b;
        CHECK(f.Open(o, &err) && !f.Find("a\\gone.txt", &s) && f.Find("a\\here.txt", &s));
        CHECK(f.Read("a\\f.txt", &b, &s, &err) && s.Label() == "archive:PlugX.bsa");  // X after Y
        PutBytes(out / L"Gone.esp", Tes4Header(0));
        PutBytes(out / L"PlugX.esp", Tes4Header(1));  // the out copy is a master: it loads before Y
        DataFiles g;
        CHECK(g.Open(o, &err) && g.Find("a\\gone.txt", &s));
        CHECK(g.Read("a\\f.txt", &b, &s, &err) && s.Label() == "archive:PlugY.bsa");
    }
}

// M5: a patched script whose bytes did not change is fine; a changed file the log does not list is a warning
void TestPexAccounting2() {
    PexLog log;
    PexLog::Patched a, b;
    a.script = "a.pex";
    b.script = "b.pex";
    log.patched = {a, b};
    std::vector<std::string> keep, errors, warnings;
    CheckPexOutputs(log, {"a.pex", "stray.pex"}, &keep, &errors, {"b.pex"}, &warnings);
    CHECK(keep.size() == 1 && keep[0] == "a.pex" && errors.empty());
    CHECK(warnings.size() == 1 && warnings[0].find("stray.pex") != std::string::npos);
    // a patched script that neither changed nor is unchanged is still an error
    keep.clear();
    warnings.clear();
    CheckPexOutputs(log, {"a.pex"}, &keep, &errors, {}, &warnings);
    CHECK(errors.size() == 1 && errors[0].find("b.pex") != std::string::npos);
}

// L: a plugin name may follow ( [ { > and a byte order mark at the start of the file
void TestPluginStart() {
    const std::string sky = "SKSE\\Plugins\\SkyPatcher\\a.ini";
    CHECK(RemapAs(sky, "x=(Target.esp|2BB6DA)\n", "Target.esp").bytes == "x=(Target.esp|800)\n");
    CHECK(RemapAs(sky, "x=[Target.esp|2BB6DA]\n", "Target.esp").bytes == "x=[Target.esp|800]\n");
    CHECK(RemapAs(sky, "x={Target.esp|2BB6DA}\n", "Target.esp").bytes == "x={Target.esp|800}\n");
    CHECK(RemapAs(sky, "x=>Target.esp|2BB6DA\n", "Target.esp").bytes == "x=>Target.esp|800\n");
    CHECK(RemapAs(sky, "\xEF\xBB\xBFTarget.esp|2BB6DA\n", "Target.esp").bytes == "\xEF\xBB\xBFTarget.esp|800\n");
    CHECK(!RemapAs(sky, "x=ATarget.esp|2BB6DA\n", "Target.esp").changed);
}

}  // namespace eslify5

void TestEslifyFilesReal();
void TestEslifyFiles() {
    eslify5::TestDataFiles();
    eslify5::TestConfigFormats();
    eslify5::TestConfigPrecision();
    eslify5::TestConfigStyles();
    eslify5::TestConfigFormatsEach();
    eslify5::TestConfigPass();
    eslify5::TestVoiceNames();
    eslify5::TestFaceGeom();
    eslify5::TestFaceGenAndVoicePass();
    eslify5::TestPexLog();
    eslify5::TestPexPass();
    eslify5::TestSeqHook();
    eslify5::TestConfigListing();
    eslify5::TestPluginBoundary();
    eslify5::TestArchiveOrder();
    eslify5::TestUnsafeNames();
    eslify5::TestPexAccounting();
    eslify5::TestRunRules();
    eslify5::TestFaceGeomAll();
    eslify5::TestLongAndProcess();
    eslify5::TestPexTwice();
    eslify5::TestPrefixTrim();
    eslify5::TestLedgerRules();
    eslify5::TestArchiveGlobs();
    eslify5::TestArchiveRules();
    eslify5::TestPexAccounting2();
    eslify5::TestPluginStart();
    TestEslifyFilesReal();
}

// A real plugin of the game's Data, read only: SKQE_ESLIFY5_REAL names a scratch folder holding the plan of the plugin
// SKQE_ESLIFY5_PLUGIN (plan_<name without extension>\<plugin>.json and the catalog text map); the pass runs dry and
// for real into <scratch>\stage_<name>, and every staged file is read back. Prints what it found.
void TestEslifyFilesReal() {
    if (!GetEnvW(L"SKQE_ESLIFY5_REAL") || !GetEnvW(L"SKQE_ESLIFY5_PLUGIN")) return;
    const std::filesystem::path scratch = GetEnvW(L"SKQE_ESLIFY5_REAL");
    const std::wstring plugW = GetEnvW(L"SKQE_ESLIFY5_PLUGIN");
    const std::string plugin = skqe::platform::ToUtf8(plugW);
    const std::wstring stem = plugW.substr(0, plugW.find_last_of(L'.'));
    const std::filesystem::path plan = scratch / (L"plan_" + stem);
    MapDocument map;
    std::string err;
    CHECK(ReadMapDocument((plan / (plugW + L".json")).wstring(), &map, &err));
    OutsideContext c;
    c.dataDir = L"D:/SteamLibrary/steamapps/common/play-Skyrim Special Edition/Data";
    c.loadOrder = (std::filesystem::path(g_realLocalAppData) / L"play-Skyrim Special Edition" / L"plugins.txt").wstring();
    c.outDir = (scratch / (L"out_" + stem)).wstring();
    c.stagingDir = (scratch / (L"stage_" + stem)).wstring();
    c.projectDir = (scratch / (L"project_" + stem)).wstring();
    c.targetPlugin = plugin;
    c.map = &map;
    c.catalogMapPath = (plan / (plugW + L"_FormIDMap.txt")).wstring();
    c.pexExe = eslify5::kPex.wstring();
    c.exeDir = L"";
    std::error_code ec;
    std::filesystem::remove_all(c.stagingDir, ec);
    for (int pass = 0; pass < 2; ++pass) {
        c.dryRun = pass == 0;
        auto t0 = std::chrono::steady_clock::now();
        OutsideResult r;
        CHECK(RunOutsideFiles(c, &r));
        double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        printf("  [%s] %s: %.1fs, %zu files (script %zu, config %zu, facegen %zu, voice %zu, seq %zu), %zu warnings, %zu errors, %zu pending\n",
               plugin.c_str(), c.dryRun ? "dry run" : "real run", secs, r.files.size(), r.Count(OutsideKind::Script), r.Count(OutsideKind::Config),
               r.Count(OutsideKind::FaceGen), r.Count(OutsideKind::Voice), r.Count(OutsideKind::Seq), r.warnings.size(), r.errors.size(), r.pending.size());
        for (const auto& e : r.errors) printf("    error: %s\n", e.c_str());
        for (size_t i = 0; i < r.warnings.size() && i < 12; ++i) printf("    warning: %s\n", r.warnings[i].c_str());
        for (const auto& n : r.notes) printf("    note: %s\n", n.c_str());
        size_t shown = 0;
        for (const auto& f : r.files)
            if (shown++ < 12) printf("    %s %s <- %s [%s]\n", OutsideKindName(f.kind), f.path.c_str(), f.oldPath.empty() ? "(changed)" : f.oldPath.c_str(), f.source.c_str());
        if (c.dryRun) continue;
        // read back every staged file
        size_t bad = 0, nifs = 0;
        for (const auto& f : r.files) {
                    Bytes b = ReadBytes(std::filesystem::path(c.stagingDir) / eslify5::Wide8(f.path));
            if (b.empty() && f.size) ++bad;
            if (f.kind == OutsideKind::FaceGen && f.path.size() > 4 && eslify5::LowerS(f.path.substr(f.path.size() - 4)) == ".nif") {
                ++nifs;
                std::vector<std::string> s;
                std::string why;
                if (!NifAllStrings(b, &s, &why)) ++bad;
            }
        }
        printf("    read back: %zu staged files, %zu FaceGeom meshes parsed, %zu problems\n", r.files.size(), nifs, bad);
        CHECK(bad == 0 && r.errors.empty());
    }
}
