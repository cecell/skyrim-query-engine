// ESLification phase 5: `skqe-w eslify scan` (read only: what still uses the old IDs of the compacted plugins in the catalog) and
// `skqe-w eslify patch` (a patch installed later, renumbered against every compacted master it names, in one run). Included
// after test_eslify6.inc.

namespace eslify8 {

using eslify5::B;
using eslify5::LowerS;
using eslify5::PutBytes;
using eslify5::PutText;
using eslify5::TextOf;

const char* const kTintA = "textures\\actors\\character\\facegendata\\facetint\\TgtA.esp\\00002000.dds";

// TgtA.esp as Data holds it, compacted (ESL flag): an NPC_ 0x800, a DIAL 0x802 with one INFO 0x801, a keyword 0x803, and a record
// kept at 0x900. Its catalog map moves 0x2000->0x800, 0x2001->0x801, 0x2002->0x802, 0x2003->0x803.
Bytes TgtA() {
    const uint32_t self = 0x01000000;
    Bytes kw = Join({Sub("EDID", Str("K")), Sub("CNAM", Bytes{0, 0, 0, 0})});
    Bytes npc = Rec("NPC_", 0, self | 0x800, Join({Sub("EDID", Str("Npc"))}));
    Bytes dial = Rec("DIAL", 0, self | 0x802, Join({Sub("EDID", Str("Topic"))}));
    Bytes info = Rec("INFO", 0, self | 0x801, Join({Sub("EDID", Str("Line"))}));
    Bytes kw1 = Rec("KYWD", 0, self | 0x803, kw), kw2 = Rec("KYWD", 0, self | 0x900, kw);
    Bytes hedr = Sub("HEDR", Hedr(1.71f, 5, 0x1000));
    Bytes tes4 = Join({hedr, Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    Bytes topic = Join({dial, Group(self | 0x802, 7, info)});
    return Join({Rec("TES4", 0x201, 0, tes4), Group(Label("NPC_"), 0, npc), Group(Label("DIAL"), 0, topic), Group(Label("KYWD"), 0, Join({kw1, kw2}))});
}

const char* const kMapA =
    "# ESLification FormID Map v1\r\n!PLUGIN=TgtA.esp\r\n!MASTERBYTE=01\r\n!UPDATEDMASTERINDEX=-1\r\n!UPDATEBYTE=0\r\n!CELLMASTER=\r\n"
    "01002000|01000800\r\n01002001|01000801\r\n01002002|01000802\r\n01002003|01000803\r\n";
const char* const kMapB =
    "# ESLification FormID Map v1\r\n!PLUGIN=TgtB.esp\r\n!MASTERBYTE=01\r\n!UPDATEDMASTERINDEX=-1\r\n!UPDATEBYTE=0\r\n!CELLMASTER=\r\n"
    "01003000|01000800\r\n01003001|01000801\r\n";
const char* const kMapOrig =
    "# ESLification FormID Map v1\r\n!PLUGIN=Orig.esp\r\n!MASTERBYTE=01\r\n!UPDATEDMASTERINDEX=-1\r\n!UPDATEBYTE=0\r\n!CELLMASTER=\r\n"
    "01002000|01000800\r\n01002001|01000801\r\n";
const char* const kMapOdd =
    "# ESLification FormID Map v1\r\n!PLUGIN=Odd.esp\r\n!MASTERBYTE=01\r\n!UPDATEDMASTERINDEX=-1\r\n!UPDATEBYTE=0\r\n!CELLMASTER=\r\n"
    "01002000|01000800\r\n";
const char* const kMapGone =
    "# ESLification FormID Map v1\r\n!PLUGIN=Gone.esp\r\n!MASTERBYTE=01\r\n!UPDATEBYTE=0\r\n01002000|01000800\r\n";
// A map for Odd.esp that fits it (own 0x900), for the out folder.
const char* const kMapOddFits =
    "# ESLification FormID Map v1\r\n!PLUGIN=Odd.esp\r\n!MASTERBYTE=01\r\n!UPDATEDMASTERINDEX=-1\r\n!UPDATEBYTE=0\r\n!CELLMASTER=\r\n"
    "01001999|01000900\r\n";

Bytes Dep(std::initializer_list<const char*> masters, const std::vector<HdrRec>& recs) { return EslifyHdrPlugin(1.71f, std::vector<const char*>(masters), recs); }

// Data: the targets, the dependents of the scan fixture and the outside files of TgtA.
void Fixture(const std::filesystem::path& temp) {
    auto data = temp / L"Data";
    std::filesystem::create_directories(data / L"ESLification");
    WriteBytes(data / L"TgtA.esp", TgtA());
    WriteBytes(data / L"TgtB.esp", EslifyPlugin(1.71f, true, {0x800, 0x801, 0x900}, {}, 0x201));
    WriteBytes(data / L"Orig.esp", EslifyPlugin(1.71f, true, {0x2000, 0x2001}));  // the original: not compacted
    WriteBytes(data / L"Odd.esp", EslifyPlugin(1.71f, true, {0x900}, {}, 0x201));  // compacted, but its map names records it does not hold
    PutText(data / L"ESLification" / L"TgtA.esp_FormIDMap.txt", kMapA);
    PutText(data / L"ESLification" / L"TgtB.esp_FormIDMap.txt", kMapB);
    PutText(data / L"ESLification" / L"Orig.esp_FormIDMap.txt", kMapOrig);
    PutText(data / L"ESLification" / L"Odd.esp_FormIDMap.txt", kMapOdd);
    PutText(data / L"ESLification" / L"Gone.esp_FormIDMap.txt", kMapGone);
    // dependents of TgtA (masters Skyrim.esm = 0, TgtA.esp = 1, itself = 2)
    WriteBytes(data / L"Stale.esp", Dep({"Skyrim.esm", "TgtA.esp"}, {{0x02000800, "W1", {0x01002000, 0x01002003}}, {0x01002003, "Ovr", {}}}));
    WriteBytes(data / L"Updated.esp", Dep({"Skyrim.esm", "TgtA.esp"}, {{0x02000800, "U1", {0x01000800, 0x01000803}}, {0x01000803, "UOvr", {}}}));
    WriteBytes(data / L"Inject.esp", Dep({"Skyrim.esm", "TgtA.esp"}, {{0x02000800, "I1", {0x01002000}}, {0x01005555, "Injected", {}}}));
    WriteBytes(data / L"Crit.esp", Dep({"Skyrim.esm", "TgtA.esp"}, {{0x02000800, "C1", {0x01009999, 0x01002000}}}));
    WriteBytes(data / L"Fresh.esp", Dep({"Skyrim.esm", "TgtA.esp"}, {{0x02000800, "F1", {0x01000800}}}));
    WriteBytes(data / L"Inact.esp", Dep({"Skyrim.esm", "TgtA.esp"}, {{0x02000800, "N1", {0x01002001}}}));
    // dependents of both (masters Skyrim.esm = 0, TgtA.esp = 1, TgtB.esp = 2, itself = 3)
    WriteBytes(data / L"Both.esp", Dep({"Skyrim.esm", "TgtA.esp", "TgtB.esp"},
                                       {{0x03000800, "B1", {0x01002000, 0x02003000}}, {0x02003001, "BOvr", {}}, {0x01002003, "AOvr", {}}}));
    WriteBytes(data / L"InjB.esp", Dep({"Skyrim.esm", "TgtA.esp", "TgtB.esp"}, {{0x03000800, "J1", {0x01002000}}, {0x02006666, "InjB", {}}}));
    // the outside files of TgtA: a FaceGen mesh and tint, voice files (one with a new-named twin), a config
    PutBytes(data / L"Meshes" / L"Actors" / L"Character" / L"FaceGenData" / L"FaceGeom" / L"TgtA.esp" / L"00002000.nif", eslify5::FaceMesh(kTintA));
    PutBytes(data / L"Textures" / L"Actors" / L"Character" / L"FaceGenData" / L"FaceTint" / L"TgtA.esp" / L"00002000.dds", B("tint"));
    PutBytes(data / L"Sound" / L"Voice" / L"TgtA.esp" / L"MaleNord" / L"Test_Topic_00002001_1.fuz", B("fuz1"));
    PutBytes(data / L"Sound" / L"Voice" / L"TgtA.esp" / L"MaleNord" / L"Test_Topic_00002001_2.fuz", B("fuz2"));
    PutBytes(data / L"Sound" / L"Voice" / L"TgtA.esp" / L"MaleNord" / L"Test_Topic_00000801_2.fuz", B("fuz2 new"));
    PutText(data / L"Mod_DISTR.ini", "0x2000~TgtA.esp\r\n0x2001~Other.esp\r\n");
    PutText(temp / L"lo.txt", "*TgtA.esp\n*TgtB.esp\n*Orig.esp\n*Odd.esp\n*Stale.esp\n*Updated.esp\n*Inject.esp\n*Crit.esp\n*Fresh.esp\n*Both.esp\n*InjB.esp\n");
}

std::wstring ScanArgs(const std::filesystem::path& temp, const wchar_t* more = L"") {
    return L"eslify scan --data " + Q(temp / L"Data") + L" --load-order " + Q(temp / L"lo.txt") + L" --no-scripts " + more;
}

std::wstring PatchArgs(const std::filesystem::path& temp, const std::filesystem::path& out, const wchar_t* plugin, const wchar_t* more = L"") {
    return L"eslify patch --data " + Q(temp / L"Data") + L" --plugin " + plugin + L" --load-order " + Q(temp / L"lo.txt") + L" --out " + Q(out) + L" --no-scripts " + more;
}

bool Has(const std::string& text, const char* needle) { return text.find(needle) != std::string::npos; }

// The section of a scan for one plugin: from its header line to the next blank line.
std::string Section(const std::string& text, const char* header) {
    size_t a = text.find(header);
    if (a == std::string::npos) return {};
    size_t b = text.find("\n\n", a);
    return text.substr(a, b == std::string::npos ? std::string::npos : b - a);
}

bool Contains32(const Bytes& b, uint32_t v) {
    for (size_t i = 0; i + 4 <= b.size(); ++i) {
        uint32_t x;
        memcpy(&x, &b[i], 4);
        if (x == v) return true;
    }
    return false;
}

size_t RecordCount(const std::filesystem::path& p) {
    std::string err;
    auto pl = Plugin::Open(p.wstring(), g_catalog, &err);
    return pl ? pl->records().size() : 0;
}

void TestScan() {
    auto temp = TestTemp() / L"skqeedit_eslify8_scan";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    Fixture(temp);
    auto data = temp / L"Data";
    const auto dataBefore = E4Tree(data);
    int rc = -1;
    std::string out = E4RunBoth(ScanArgs(temp, (L"--report " + Q(temp / L"report.txt")).c_str()), &rc);
    if (rc != 0) printf("%s\n", out.c_str());
    CHECK(rc == 0);
    // the maps: TgtA and TgtB are in effect; Orig (the original), Odd (does not fit) are not; Gone is not in Data
    const std::string a = Section(out, "TgtA.esp (4 FormIDs renumbered):");
    CHECK(!a.empty());
    CHECK(Has(a, "plugins to renumber: 4") && Has(a, "    Stale.esp: 1 override(s), 2 reference(s)") && Has(a, "    Crit.esp: 0 override(s), 1 reference(s)"));
    CHECK(!Has(a, "Updated.esp") && !Has(a, "Fresh.esp") && !Has(a, "Inact.esp"));  // updated, nothing to do, inactive
    CHECK(Has(a, "ANOMALOUS") && Has(a, "    Inject.esp: 1 injected record(s)") && Has(a, "WEAP 005555"));
    CHECK(Has(a, "CRITICAL") && Has(a, "    Crit.esp: 1 reference(s)") && Has(a, "01009999"));
    {
        // an anomalous patch is not offered for renumbering: the lines of the "plugins to renumber" list do not hold it
        const size_t pr = a.find("plugins to renumber:");
        CHECK(pr != std::string::npos);
        std::string list;
        if (pr != std::string::npos) {
            size_t pos = a.find('\n', pr);
            while (pos != std::string::npos && pos + 5 <= a.size() && a.compare(pos + 1, 4, "    ") == 0) {
                const size_t e = a.find('\n', pos + 1);
                list += a.substr(pos + 1, e == std::string::npos ? std::string::npos : e - pos);
                pos = e;
            }
        }
        CHECK(list.find("Stale.esp") != std::string::npos && list.find("Inject.esp") == std::string::npos);
    }
    // old-named FaceGen and voice files with no new-named twin; the twin's file is not reported
    CHECK(Has(a, "FaceGen") && Has(a, "00002000.nif") && Has(a, "00000800.nif") && Has(a, "00002000.dds"));
    CHECK(Has(a, "voice") && Has(a, "Test_Topic_00002001_1.fuz") && Has(a, "Test_Topic_00000801_1.fuz"));
    CHECK(!Has(a, "Test_Topic_00002001_2.fuz"));
    CHECK(Has(a, "config files to change: 1") && Has(a, "Mod_DISTR.ini: 1 pair(s)"));
    const std::string b = Section(out, "TgtB.esp (2 FormIDs renumbered):");
    CHECK(!b.empty() && Has(b, "    Both.esp: 1 override(s), 1 reference(s)") && Has(b, "    InjB.esp") && Has(b, "ANOMALOUS"));
    CHECK(Has(out, "Not in effect, so not scanned:"));
    CHECK(Has(out, "Orig.esp: the plugin is the original, uncompacted one"));
    CHECK(Has(out, "Odd.esp: the map does not fit"));
    CHECK(Has(out, "Gone.esp") && Has(out, "not in Data"));
    CHECK(!Has(out, "Orig.esp (") && !Has(out, "Odd.esp ("));  // not scanned: no section
    CHECK(Has(out, "Summary: 2 eslification(s) in effect, 2 with something to change, 2 not in effect"));
    // read only
    CHECK(E4Tree(data) == dataBefore);
    // the report: tagged lines
    {
        const std::string r = TextOf(temp / L"report.txt");
        CHECK(Has(r, "MAP|TgtA.esp|4") && Has(r, "PLUGIN|TgtA.esp|Stale.esp|") && Has(r, "ANOMALOUS|TgtA.esp|Inject.esp|") && Has(r, "CRITICAL|TgtA.esp|Crit.esp|"));
        CHECK(Has(r, "CONFIG|TgtA.esp|") && Has(r, "FACEGEN|TgtA.esp|") && Has(r, "VOICE|TgtA.esp|") && Has(r, "NOTEFFECT|Orig.esp|") && Has(r, "SUMMARY|2|2|2"));
    }

    // --all-plugins: the inactive ones count, marked
    out = E4RunBoth(ScanArgs(temp, L"--all-plugins"), &rc);
    CHECK(rc == 0);
    {
        const std::string a2 = Section(out, "TgtA.esp (4 FormIDs renumbered):");
        CHECK(Has(a2, "plugins to renumber: 5") && Has(a2, "Inact.esp (inactive): 0 override(s), 1 reference(s)"));
    }

    // --plugin: only that map
    out = E4RunBoth(ScanArgs(temp, L"--plugin TgtB.esp"), &rc);
    CHECK(rc == 0 && Has(out, "TgtB.esp (2 FormIDs renumbered):") && !Has(out, "TgtA.esp (") && !Has(out, "Orig.esp") && Has(out, "Summary: 1 eslification(s) in effect, 1 with something to change, 0 not in effect"));
    // a plugin with no map
    out = E4RunBoth(ScanArgs(temp, L"--plugin Free.esp"), &rc);
    CHECK(rc == 2 && Has(out, "Free.esp"));

    // --out: an overlay. Its map for Odd.esp fits it; a patched copy of Both.esp there is read instead of Data's.
    auto o = temp / L"out";
    std::filesystem::create_directories(o / L"ESLification");
    PutText(o / L"ESLification" / L"Odd.esp_FormIDMap.txt", kMapOddFits);
    out = E4RunBoth(ScanArgs(temp, (L"--out " + Q(o)).c_str()), &rc);
    CHECK(rc == 0 && !Has(out, "Odd.esp: the map does not fit") && Has(out, "Summary: 3 eslification(s) in effect, 2 with something to change, 1 not in effect"));
    WriteBytes(o / L"Both.esp", Dep({"Skyrim.esm", "TgtA.esp", "TgtB.esp"}, {{0x03000800, "B1", {0x01000800, 0x02000800}}, {0x02000801, "BOvr", {}}, {0x01000803, "AOvr", {}}}));
    out = E4RunBoth(ScanArgs(temp, (L"--out " + Q(o)).c_str()), &rc);
    CHECK(rc == 0 && !Has(out, "Both.esp"));  // the out folder's copy is the one read
    CHECK(E4Tree(data) == dataBefore);
    std::filesystem::remove_all(temp, ec);
}

void TestScanErrors() {
    auto temp = TestTemp() / L"skqeedit_eslify8_scan_err";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    Fixture(temp);
    int rc = -1;
    std::string out = E4RunBoth(L"eslify scan", &rc);
    CHECK(rc == 2 && Has(out, "usage"));
    out = E4RunBoth(L"eslify scan --data " + Q(temp / L"nodata") + L" --no-scripts", &rc);
    CHECK(rc == 2 && Has(out, "not a folder"));
    out = E4RunBoth(ScanArgs(temp, L"--bogus"), &rc);
    CHECK(rc == 2 && Has(out, "unknown option"));
    // a catalog with no map at all: nothing to scan, exit 0
    std::filesystem::create_directories(temp / L"Empty");
    out = E4RunBoth(L"eslify scan --data " + Q(temp / L"Empty") + L" --no-scripts", &rc);
    CHECK(rc == 0 && Has(out, "Summary: 0 eslification(s) in effect"));
    std::filesystem::remove_all(temp, ec);
}

std::string Manifest(const std::filesystem::path& proj, Value* mf) {
    *mf = ReadJsonFile(proj / L"out_manifest.json");
    return StrAt(*mf, "state");
}

void TestPatch() {
    auto temp = TestTemp() / L"skqeedit_eslify8_patch";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    Fixture(temp);
    auto data = temp / L"Data";
    const auto dataBefore = E4Tree(data);
    auto o = temp / L"out";
    int rc = -1;
    std::string out;

    // --out is required; an out folder inside Data is refused
    out = E4RunBoth(L"eslify patch --data " + Q(data) + L" --plugin Both.esp --load-order " + Q(temp / L"lo.txt") + L" --no-scripts", &rc);
    CHECK(rc == 2 && Has(out, "--out is required"));
    out = E4RunBoth(PatchArgs(temp, data / L"sub", L"Both.esp"), &rc);
    CHECK(rc == 2 && Has(out, "inside Data"));
    out = E4RunBoth(PatchArgs(temp, o, L"Nope.esp"), &rc);
    CHECK(rc == 2 && Has(out, "Nope.esp"));

    // an injecting patch: refused, reported, untouched; nothing is written (not even for the master that needs an update)
    out = E4RunBoth(PatchArgs(temp, o, L"InjB.esp"), &rc);
    CHECK(rc == 2 && Has(out, "ANOMALOUS") && Has(out, "TgtB.esp") && Has(out, "WEAP 006666") && Has(out, "left as it is"));
    CHECK(!std::filesystem::exists(o / L"InjB.esp"));
    // a patch with no old ID: nothing to do
    out = E4RunBoth(PatchArgs(temp, o, L"Fresh.esp"), &rc);
    CHECK(rc == 0 && Has(out, "nothing to do") && !std::filesystem::exists(o / L"Fresh.esp"));
    out = E4RunBoth(PatchArgs(temp, o, L"Updated.esp"), &rc);
    CHECK(rc == 0 && Has(out, "nothing to do"));
    // a plugin that names no compacted master
    out = E4RunBoth(PatchArgs(temp, o, L"TgtB.esp"), &rc);
    CHECK(rc == 0 && Has(out, "nothing to do"));

    // the dry run: the project folder only
    out = E4RunBoth(PatchArgs(temp, o, L"Both.esp", L"--dry-run"), &rc);
    if (rc != 0) printf("%s\n", out.c_str());
    CHECK(rc == 0 && Has(out, "TgtA.esp") && Has(out, "TgtB.esp") && Has(out, "dry-run"));
    CHECK(!std::filesystem::exists(o / L"Both.esp"));
    {
        const auto dry = E4Project(o, true, L"Both.esp");
        CHECK(!dry.empty() && std::filesystem::exists(dry / L"would_write.txt") && !std::filesystem::exists(dry / L"staging"));
        for (const auto& [rel, sha] : E4Tree(o)) CHECK(rel.rfind("eslification\\projects\\", 0) == 0);
        CHECK(Has(TextOf(dry / L"would_write.txt"), "Both.esp"));
    }

    // verify fails (a test-only fault restores the unpatched bytes into the staged patch): nothing is written
    {
        PutEnvW(L"SKQE_W_TEST_HOOKS", L"1");
        PutEnvW(L"SKQE_W_ESLIFY_PATCH_CORRUPT", L"1");
        out = E4RunBoth(PatchArgs(temp, o, L"Both.esp"), &rc);
        PutEnvW(L"SKQE_W_ESLIFY_PATCH_CORRUPT", L"");
    PutEnvW(L"SKQE_W_TEST_HOOKS", L"");
        CHECK(rc == 2 && Has(out, "FAIL") && Has(out, "FAILED: nothing was written"));
        CHECK(!std::filesystem::exists(o / L"Both.esp"));
        for (const auto& [rel, sha] : E4Tree(o)) CHECK(rel.rfind("eslification\\projects\\", 0) == 0 || rel == "eslification\\run.lock");
        const auto proj = E4Project(o, false, L"Both.esp");
        CHECK(!proj.empty() && !std::filesystem::exists(proj / L"staging") && std::filesystem::exists(proj / L"run.txt"));
    }

    // the real run: both masters in one run
    out = E4RunBoth(PatchArgs(temp, o, L"Both.esp"), &rc);
    if (rc != 0) printf("%s\n", out.c_str());
    CHECK(rc == 0 && Has(out, "RESULT: PASSED") && Has(out, "TgtA.esp") && Has(out, "TgtB.esp") && Has(out, "done"));
    CHECK(std::filesystem::exists(o / L"Both.esp"));
    {
        Bytes got = ReadBytes(o / L"Both.esp");
        for (uint32_t v : {0x01000800u, 0x02000800u, 0x02000801u, 0x01000803u, 0x03000800u}) CHECK(Contains32(got, v));
        for (uint32_t v : {0x01002000u, 0x02003000u, 0x02003001u, 0x01002003u}) CHECK(!Contains32(got, v));
        CHECK(RecordCount(o / L"Both.esp") == RecordCount(data / L"Both.esp"));
    }
    {
        const auto proj = E4Project(o, false, L"Both.esp");
        CHECK(!proj.empty());
        Value mf;
        CHECK(Manifest(proj, &mf) == "done");
        const Value* files = mf.Find("files");
        CHECK(files && files->Items().size() == 1 && StrAt(files->Items()[0], "path") == "Both.esp" && StrAt(files->Items()[0], "kind") == "plugin" &&
              StrAt(files->Items()[0], "source") == "loose");
        std::string sha;
        CHECK(files && FileSha256((o / L"Both.esp").wstring(), &sha) && sha == StrAt(files->Items()[0], "sha256"));
        CHECK(std::filesystem::exists(proj / L"run.txt") && !std::filesystem::exists(proj / L"staging"));
        CHECK(StrAt(mf, "plugin") == "Both.esp");
    }
    // the scan with the out folder: Both.esp is fixed; Data is untouched, and so is the original Both.esp
    out = E4RunBoth(ScanArgs(temp, (L"--out " + Q(o)).c_str()), &rc);
    CHECK(rc == 0 && !Has(Section(out, "TgtB.esp (2"), "Both.esp") && !Has(Section(out, "TgtA.esp (4"), "Both.esp"));
    CHECK(E4Tree(data) == dataBefore);
    // again: nothing to do (the copy in the out folder is the one read)
    out = E4RunBoth(PatchArgs(temp, o, L"Both.esp"), &rc);
    CHECK(rc == 0 && Has(out, "nothing to do"));

    // a plugin with one master to update: one map
    out = E4RunBoth(PatchArgs(temp, o, L"Stale.esp"), &rc);
    if (rc != 0) printf("%s\n", out.c_str());
    CHECK(rc == 0 && std::filesystem::exists(o / L"Stale.esp"));
    {
        Bytes got = ReadBytes(o / L"Stale.esp");
        CHECK(Contains32(got, 0x01000800u) && Contains32(got, 0x01000803u) && !Contains32(got, 0x01002000u) && !Contains32(got, 0x01002003u));
    }
    // a patch with a reference no record answers is renumbered and the missing reference is reported (CRITICAL)
    out = E4RunBoth(PatchArgs(temp, o, L"Crit.esp"), &rc);
    CHECK(rc == 0 && Has(out, "CRITICAL") && Has(out, "01009999"));
    {
        Bytes got = ReadBytes(o / L"Crit.esp");
        CHECK(Contains32(got, 0x01009999u) && Contains32(got, 0x01000800u) && !Contains32(got, 0x01002000u));
        Value mf;
        CHECK(Manifest(E4Project(o, false, L"Crit.esp"), &mf) == "done");
        const Value* cm = mf.Find("critical_missing_references");
        CHECK(cm && cm->Items().size() == 1);
    }
    // the injecting patch is still untouched, Data too
    CHECK(!std::filesystem::exists(o / L"InjB.esp") && !std::filesystem::exists(o / L"Inject.esp"));
    CHECK(E4Tree(data) == dataBefore);
    std::filesystem::remove_all(temp, ec);
}

// The patch's own files (--mod): voice and a config for TgtA's forms, and a config that names both masters (refused).
void TestPatchOutsideFiles() {
    auto temp = TestTemp() / L"skqeedit_eslify8_patch_mod";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    Fixture(temp);
    auto data = temp / L"Data";
    auto mod = temp / L"PatchMod";
    PutBytes(mod / L"Sound" / L"Voice" / L"TgtA.esp" / L"MaleNord" / L"Both_Line_00002001_1.fuz", B("patch voice"));
    PutBytes(mod / L"Sound" / L"Voice" / L"TgtB.esp" / L"MaleNord" / L"Both_Line_00003000_1.fuz", B("not an INFO of TgtB"));
    PutText(mod / L"Both_DISTR.ini", "0x2000~TgtA.esp\r\n0x2001~Other.esp\r\n");
    auto o = temp / L"out";
    int rc = -1;
    std::string out = E4RunBoth(PatchArgs(temp, o, L"Both.esp", (L"--mod " + Q(mod)).c_str()), &rc);
    if (rc != 0) printf("%s\n", out.c_str());
    CHECK(rc == 0 && Has(out, "re-read:"));
    CHECK(std::filesystem::exists(o / L"Both.esp"));
    if (!std::filesystem::exists(o / L"Sound" / L"Voice" / L"TgtA.esp" / L"MaleNord" / L"Both_Line_00000801_1.fuz"))
        for (const auto& e : std::filesystem::recursive_directory_iterator(o, ec)) printf("  in out: %s\n", platform::ToUtf8(e.path().wstring()).c_str());
    CHECK(std::filesystem::exists(o / L"Sound" / L"Voice" / L"TgtA.esp" / L"MaleNord" / L"Both_Line_00000801_1.fuz"));
    CHECK(ReadBytes(o / L"Sound" / L"Voice" / L"TgtA.esp" / L"MaleNord" / L"Both_Line_00000801_1.fuz") == B("patch voice"));
    CHECK(!std::filesystem::exists(o / L"Sound" / L"Voice" / L"TgtB.esp"));
    CHECK(TextOf(o / L"Both_DISTR.ini").find("0x800~TgtA.esp") != std::string::npos && TextOf(o / L"Both_DISTR.ini").find("0x2001~Other.esp") != std::string::npos);
    // nothing of Data's (the files of TgtA's own mod) is renumbered by a patch
    CHECK(!std::filesystem::exists(o / L"Mod_DISTR.ini") && !std::filesystem::exists(o / L"Meshes"));
    CHECK(TextOf(mod / L"Both_DISTR.ini").find("0x2000~TgtA.esp") != std::string::npos);  // the mod folder is read only
    {
        Value mf;
        CHECK(Manifest(E4Project(o, false, L"Both.esp"), &mf) == "done");
        const Value* files = mf.Find("files");
        CHECK(files && files->Items().size() >= 3);
    }
    // a config naming both masters cannot be renumbered for both in one pass: refused, nothing written
    auto o2 = temp / L"out2";
    PutText(mod / L"Both_DISTR.ini", "0x2000~TgtA.esp\r\n0x3000~TgtB.esp\r\n");
    out = E4RunBoth(PatchArgs(temp, o2, L"Both.esp", (L"--mod " + Q(mod)).c_str()), &rc);
    CHECK(rc == 2 && Has(out, "Both_DISTR.ini") && Has(out, "FAILED: nothing was written"));
    CHECK(!std::filesystem::exists(o2 / L"Both.esp"));
    std::filesystem::remove_all(temp, ec);
}

// A run (the target compacted into the out folder) and a patch installed afterwards: the map and the compacted plugin come from the
// out folder (the JSON map document), not from Data.
void TestPatchAfterRun() {
    auto temp = TestTemp() / L"skqeedit_eslify8_patch_run";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    E4Fixture(temp);
    auto data = temp / L"Data";
    auto o = temp / L"out";
    int rc = -1;
    std::string out = E4RunBoth(E4Run(temp, o), &rc);
    CHECK(rc == 0);
    // a patch made for the original Test.esp, installed after the run (masters Skyrim.esm = 0, Test.esp = 1)
    WriteBytes(data / L"Late.esp", EslifyDependent(1.71f, EslifyWeapGroup({Rec("WEAP", 0, 0x02000800, Weap("L", {0x01002000, 0x01002004})),
                                                                          Rec("WEAP", 0, 0x01002001, Weap("LOvr", {}))})));
    WriteText(temp / L"lo.txt", "*Test.esp\n*Act.esp\n*Anom.esp\n*Miss.esp\n*Free.esp\n*Late.esp\n");
    // Not deployed yet: Data still holds the original Test.esp, which is the one the game loads: patch refuses, scan says why
    out = E4RunBoth(L"eslify patch --data " + Q(data) + L" --plugin Late.esp --load-order " + Q(temp / L"lo.txt") + L" --out " + Q(o) + L" --no-scripts", &rc);
    CHECK(rc == 2 && Has(out, "refused") && Has(out, "overridden in Data") && !std::filesystem::exists(o / L"Late.esp"));
    // deploy it (what a mod manager does with the out folder's files)
    std::filesystem::copy_file(o / L"Test.esp", data / L"Test.esp", std::filesystem::copy_options::overwrite_existing, ec);
    const auto dataBefore = E4Tree(data);
    out = E4RunBoth(L"eslify scan --data " + Q(data) + L" --load-order " + Q(temp / L"lo.txt") + L" --out " + Q(o) + L" --no-scripts", &rc);
    CHECK(rc == 0 && Has(out, "Late.esp: 1 override(s), 2 reference(s)"));
    out = E4RunBoth(L"eslify patch --data " + Q(data) + L" --plugin Late.esp --load-order " + Q(temp / L"lo.txt") + L" --out " + Q(o) + L" --no-scripts", &rc);
    if (rc != 0) printf("%s\n", out.c_str());
    CHECK(rc == 0 && std::filesystem::exists(o / L"Late.esp"));
    {
        MapDocument md;
        std::string err;
        CHECK(ReadMapDocument((o / L"ESLification" / L"Test.esp.json").wstring(), &md, &err));
        uint32_t n2000 = 0, n2001 = 0, n2004 = 0;
        for (const auto& r : md.rows) {
            if (r.oldId == 0x2000) n2000 = r.newId;
            if (r.oldId == 0x2001) n2001 = r.newId;
            if (r.oldId == 0x2004) n2004 = r.newId;
        }
        Bytes got = ReadBytes(o / L"Late.esp");
        CHECK(n2000 && n2001 && n2004 && Contains32(got, 0x01000000u | n2000) && Contains32(got, 0x01000000u | n2001) && Contains32(got, 0x01000000u | n2004));
        CHECK(!Contains32(got, 0x01002000u) && !Contains32(got, 0x01002001u) && !Contains32(got, 0x01002004u));
    }
    CHECK(E4Tree(data) == dataBefore);
    std::filesystem::remove_all(temp, ec);
}


// Scripts: pex patch --dry-run with the catalog map (needs pex.exe; skipped when it is not built).
void TestScanScripts() {
    std::error_code ec;
    if (!std::filesystem::exists(eslify5::kPex, ec)) {
        printf("  (pex.exe not built: the scan script test is skipped)\n");
        return;
    }
    auto temp = TestTemp() / L"skqeedit_eslify8_scan_pex";
    std::filesystem::remove_all(temp, ec);
    auto data = temp / L"Data";
    PutBytes(data / L"Target.esp", EslifyPlugin(1.71f, true, {0x800, 0x801}, {}, 0x201));
    PutBytes(data / L"Scripts" / L"ZzTargetTest.pex", eslify5::ZzScript());
    PutText(data / L"ESLification" / L"Target.esp_FormIDMap.txt",
            "# ESLification FormID Map v1\r\n!PLUGIN=Target.esp\r\n!MASTERBYTE=01\r\n!UPDATEDMASTERINDEX=-1\r\n!UPDATEBYTE=0\r\n!CELLMASTER=\r\n"
            "012BB6DA|01000800\r\n0116BC04|01000801\r\n");
    PutText(temp / L"lo.txt", "*Target.esp\n");
    const auto before = E4Tree(data);
    int rc = -1;
    std::string out = E4RunBoth(L"eslify scan --data " + Q(data) + L" --load-order " + Q(temp / L"lo.txt") + L" --pex " + Q(eslify5::kPex), &rc);
    if (rc != 0) printf("%s\n", out.c_str());
    CHECK(rc == 0 && Has(out, "Target.esp (2 FormIDs renumbered):") && Has(out, "script to patch: ZzTargetTest.pex") && Has(out, "computed at run time"));
    CHECK(Has(out, "Summary: 1 eslification(s) in effect, 1 with something to change, 0 not in effect"));
    CHECK(E4Tree(data) == before);
    std::filesystem::remove_all(temp, ec);
}

// M2: scan classifies like patch (the same apply-map dry run): a plugin patch refuses is not "to renumber".
void TestScanClassify() {
    auto temp = TestTemp() / L"skqeedit_eslify8_scan_m2";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    Fixture(temp);
    auto data = temp / L"Data";
    // TgtC: own 0x800, 0x802, 0x900; its map has a gap at 0x801 (inside the range of new IDs)
    WriteBytes(data / L"TgtC.esp", EslifyPlugin(1.71f, true, {0x800, 0x802, 0x900}, {}, 0x201));
    PutText(data / L"ESLification" / L"TgtC.esp_FormIDMap.txt",
            "# ESLification FormID Map v1\r\n!PLUGIN=TgtC.esp\r\n!MASTERBYTE=01\r\n!UPDATEDMASTERINDEX=-1\r\n!UPDATEBYTE=0\r\n!CELLMASTER=\r\n"
            "01002000|01000800\r\n01002001|01000802\r\n");
    // old and new IDs of TgtA mixed: partly renumbered
    WriteBytes(data / L"Partly.esp", Dep({"Skyrim.esm", "TgtA.esp"}, {{0x02000800, "P1", {0x01002000, 0x01000801}}}));
    // an override of a compacted record (a new ID) beside an old ID: made for another copy
    WriteBytes(data / L"Slot.esp", Dep({"Skyrim.esm", "TgtA.esp"}, {{0x02000800, "S1", {0x01002000}}, {0x01000802, "SlotOvr", {}}}));
    WriteBytes(data / L"Gap.esp", Dep({"Skyrim.esm", "TgtC.esp"}, {{0x02000800, "G1", {0x01002000, 0x01000801}}}));
    WriteBytes(data / L"Clean.esp", Dep({"Skyrim.esm", "TgtC.esp"}, {{0x02000800, "K1", {0x01002001}}}));
    {
        Bytes good = Dep({"Skyrim.esm", "TgtA.esp"}, {{0x02000800, "T1", {0x01002000}}, {0x01002001, "T2", {}}});
        WriteBytes(data / L"Trunc.esp", Bytes(good.begin(), good.end() - 7));
    }
    PutText(temp / L"lo.txt", "*TgtA.esp\n*TgtC.esp\n*Stale.esp\n*Partly.esp\n*Slot.esp\n*Gap.esp\n*Clean.esp\n*Trunc.esp\n");
    const auto dataBefore = E4Tree(data);
    int rc = -1;
    std::string out = E4RunBoth(ScanArgs(temp, (L"--report " + Q(temp / L"report.txt")).c_str()), &rc);
    if (rc != 0) printf("%s\n", out.c_str());
    CHECK(rc == 0);
    auto toRenumber = [&](const std::string& sec) {
        const size_t pr = sec.find("plugins to renumber:");
        std::string list;
        if (pr == std::string::npos) return list;
        size_t pos = sec.find('\n', pr);
        while (pos != std::string::npos && pos + 5 <= sec.size() && sec.compare(pos + 1, 4, "    ") == 0) {
            const size_t e = sec.find('\n', pos + 1);
            list += sec.substr(pos + 1, e == std::string::npos ? std::string::npos : e - pos);
            pos = e;
        }
        return list;
    };
    const std::string a = Section(out, "TgtA.esp (4 FormIDs renumbered):");
    CHECK(!a.empty());
    const std::string listA = toRenumber(a);
    CHECK(listA.find("Stale.esp") != std::string::npos);
    CHECK(listA.find("Partly.esp") == std::string::npos && listA.find("Slot.esp") == std::string::npos);
    CHECK(Has(a, "PARTLY RENUMBERED") && Has(a, "Partly.esp") && Has(a, "new_id_references"));
    CHECK(Has(a, "Slot.esp"));  // reported somewhere, not as clean
    const std::string c = Section(out, "TgtC.esp (2 FormIDs renumbered):");
    CHECK(!c.empty());
    const std::string listC = toRenumber(c);
    CHECK(listC.find("Clean.esp") != std::string::npos && listC.find("Gap.esp") == std::string::npos);
    CHECK(Has(c, "DANGLING") && Has(c, "Gap.esp") && Has(c, "dangling_references"));
    // the report
    const std::string r = TextOf(temp / L"report.txt");
    CHECK(Has(r, "PARTLY|TgtA.esp|Partly.esp|") && !Has(r, "PLUGIN|TgtA.esp|Partly.esp|") && !Has(r, "PLUGIN|TgtA.esp|Slot.esp|"));
    CHECK(Has(r, "DANGLING|TgtC.esp|Gap.esp|") && !Has(r, "PLUGIN|TgtC.esp|Gap.esp|") && Has(r, "PLUGIN|TgtC.esp|Clean.esp|"));
    // the --report UNREAD lines: a plugin that names the master but does not read
    CHECK(Has(r, "UNREAD|TgtA.esp|Trunc.esp|"));
    CHECK(Has(a, "not read: Trunc.esp"));
    CHECK(E4Tree(data) == dataBefore);
    std::filesystem::remove_all(temp, ec);
}

// A path into Data while the out folder holds another copy of that patch: refused (the out copy is the newer).
void TestPatchStalePath() {
    auto temp = TestTemp() / L"skqeedit_eslify8_patch_stale";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    Fixture(temp);
    auto data = temp / L"Data";
    auto o = temp / L"out";
    std::filesystem::create_directories(o / L"ESLification");
    WriteBytes(o / L"Both.esp", Dep({"Skyrim.esm", "TgtA.esp", "TgtB.esp"}, {{0x03000800, "B1", {0x01000800, 0x02000800}}}));
    const auto outBefore = E4Tree(o);
    int rc = -1;
    const std::wstring given = Q(data / L"Both.esp");
    std::string out = E4RunBoth(PatchArgs(temp, o, given.c_str()), &rc);
    CHECK(rc == 2 && Has(out, "already holds another copy of Both.esp"));
    CHECK(E4Tree(o) == outBefore);
    std::filesystem::remove_all(temp, ec);
}

}  // namespace eslify8

void TestEslifyScanPatch() {
    eslify8::TestScan();
    eslify8::TestScanClassify();
    eslify8::TestPatchStalePath();
    eslify8::TestScanErrors();
    eslify8::TestScanScripts();
    eslify8::TestPatch();
    eslify8::TestPatchOutsideFiles();
    eslify8::TestPatchAfterRun();
}
