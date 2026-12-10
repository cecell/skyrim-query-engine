// ESLification: `skqe-w eslify run` with the files outside the plugins: FaceGen and voice renames, config files (a Tilde file,
// a SkyPatcher file, one supplied by an archive, one an earlier run left in the out folder), the dry-run inventory, a run whose
// outside pass fails, --no-scripts, the pex state file, the manifest and the re-read check. Included after test_eslify5.inc.

namespace eslify6 {

using eslify5::B;
using eslify5::LowerS;
using eslify5::PutBytes;
using eslify5::PutText;
using eslify5::TextOf;

// Test.esp (master Skyrim.esm, own index 1): an NPC_ (0x2000), a DIAL (0x2002) with one INFO (0x2001), two keywords.
Bytes TargetPlugin() {
    const uint32_t self = 0x01000000;
    Bytes kw = Join({Sub("EDID", Str("K")), Sub("CNAM", Bytes{0, 0, 0, 0})});
    Bytes npc = Rec("NPC_", 0, self | 0x2000, Join({Sub("EDID", Str("Npc"))}));
    Bytes dial = Rec("DIAL", 0, self | 0x2002, Join({Sub("EDID", Str("Topic"))}));
    Bytes info = Rec("INFO", 0, self | 0x2001, Join({Sub("EDID", Str("Line"))}));
    Bytes kw1 = Rec("KYWD", 0, self | 0x2003, kw), kw2 = Rec("KYWD", 0, self | 0x2004, kw);
    Bytes hedr = Sub("HEDR", Hedr(1.71f, 5, 0x9000));
    Bytes tes4 = Join({hedr, Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    Bytes topic = Join({dial, Group(self | 0x2002, 7, info)});
    return Join({Rec("TES4", 0, 0, tes4), Group(Label("NPC_"), 0, npc), Group(Label("DIAL"), 0, topic), Group(Label("KYWD"), 0, Join({kw1, kw2}))});
}

const char* const kTintOld = "textures\\actors\\character\\facegendata\\facetint\\test.esp\\00002000.dds";

// The phase 3 fixture with Test.esp replaced, and the files outside the plugins in Data.
void Fixture(const std::filesystem::path& temp) {
    E4Fixture(temp);
    auto data = temp / L"Data";
    WriteBytes(data / L"Test.esp", TargetPlugin());
    PutBytes(data / L"Meshes" / L"Actors" / L"Character" / L"FaceGenData" / L"FaceGeom" / L"Test.esp" / L"00002000.nif", eslify5::FaceMesh(kTintOld));
    PutBytes(data / L"Textures" / L"Actors" / L"Character" / L"FaceGenData" / L"FaceTint" / L"Test.esp" / L"00002000.dds", B("tint-bytes"));
    PutBytes(data / L"Sound" / L"Voice" / L"Test.esp" / L"MaleNord" / L"Test_Topic_00002001_1.fuz", B("fuz"));
    PutBytes(data / L"Sound" / L"Voice" / L"Test.esp" / L"MaleNord" / L"Test_Topic_00002001_1.lip", B("lip"));
    PutText(data / L"Mod_DISTR.ini", "0x2000~Test.esp\r\n0x2001~Other.esp\r\n");
    PutText(data / L"SKSE" / L"Plugins" / L"SkyPatcher" / L"a.ini", "Test.esp|2003\r\nfrom=data\r\n");
    // Free.esp's archive holds one more SkyPatcher file
    PutBytes(data / L"Free.bsa", eslify5::MakeBsa({{"skse\\plugins\\skypatcher\\b.ini", B("Test.esp|2004\r\n")}}));
}

std::string Manifest(const std::filesystem::path& proj, Value* mf) {
    *mf = ReadJsonFile(proj / L"out_manifest.json");
    return StrAt(*mf, "state");
}

const Value* FileEntry(const Value& mf, const std::string& path) {
    if (const Value* files = mf.Find("files"))
        for (const Value& f : files->Items())
            if (LowerS(StrAt(f, "path")) == LowerS(path)) return &f;
    return nullptr;
}

// The map's new object ID of the first row of a type.
uint32_t NewIdOf(const MapDocument& md, const char* type) {
    for (const auto& r : md.rows)
        if (r.type == type) return r.newId;
    return 0;
}

std::string Id6(uint32_t id) {
    char b[16];
    snprintf(b, sizeof b, "00%06x", id & 0xFFFFFF);
    return b;
}

// Every file of a folder tree except the projects (they are the run's own notes).
std::map<std::string, std::string> TreeWithoutProjects(const std::filesystem::path& out) {
    auto t = E4Tree(out);
    for (auto it = t.begin(); it != t.end();) {
        if (it->first.rfind("eslification\\projects\\", 0) == 0 || it->first == "eslification\\run.lock") it = t.erase(it);
        else ++it;
    }
    return t;
}

void TestRunOutsideFiles() {
    if (!skqe::nif::Built()) {  // the run patches FaceGen meshes
        SKIP_TEST("TestRunOutsideFiles skipped: NIF support not built");
        return;
    }
    auto temp = TestTemp() / L"skqeedit_eslify6_run";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    Fixture(temp);
    auto data = temp / L"Data";
    const auto dataBefore = E4Tree(data);
    auto o = temp / L"out";
    // The out folder of an earlier run: a SkyPatcher file it left, which wins over Data's.
    std::filesystem::create_directories(o / L"ESLification");
    PutText(o / L"SKSE" / L"Plugins" / L"SkyPatcher" / L"a.ini", "Test.esp|2003\r\nfrom=out\r\n");
    const std::string oldA = TextOf(o / L"SKSE" / L"Plugins" / L"SkyPatcher" / L"a.ini");
    int rc = 0;

    // ---- the dry run: the inventory, nothing written outside the project folder
    const auto outBefore = TreeWithoutProjects(o);
    std::string text = E4RunBoth(E4Run(temp, o, L"--dry-run"), &rc);
    if (rc != 0) printf("%s\n", text.c_str());
    CHECK(rc == 0);
    CHECK(TreeWithoutProjects(o) == outBefore);
    {
        const auto dry = E4Project(o, true);
        CHECK(!dry.empty());
        const std::string w = TextOf(dry / L"would_write.txt");
        CHECK(w.find("facegen  Meshes\\Actors\\Character\\FaceGenData\\FaceGeom\\Test.esp\\") != std::string::npos || LowerS(w).find("facegen  meshes\\actors\\character\\facegendata\\facegeom\\test.esp\\") != std::string::npos);
        CHECK(w.find("renamed from") != std::string::npos && LowerS(w).find("test_topic_") != std::string::npos);
        CHECK(LowerS(w).find("mod_distr.ini") != std::string::npos && LowerS(w).find("a.ini  <- out") != std::string::npos && LowerS(w).find("b.ini  <- archive:free.bsa") != std::string::npos);
        Value plan = ReadJsonFile(dry / L"plan.json");
        const Value* of = plan.Find("outside_files");
        CHECK(of && StrAt(*of, "status") == "inventoried");
        const Value* counts = of ? of->Find("counts") : nullptr;
        CHECK(counts && counts->Find("facegen") && counts->Find("facegen")->AsInt() == 2 && counts->Find("voice") && counts->Find("voice")->AsInt() == 2);
        CHECK(counts && counts->Find("config") && counts->Find("config")->AsInt() == 3 && counts->Find("ledger") && counts->Find("ledger")->AsInt() == 1);  // Mod_DISTR, a.ini, b.ini; the ledger
        const Value* files = of ? of->Find("files") : nullptr;
        bool renamed = false;
        if (files)
            for (const Value& f : files->Items())
                if (f.Find("old_path") && LowerS(StrAt(f, "old_path")).find("00002000.nif") != std::string::npos) renamed = true;
        CHECK(renamed && of && of->Find("scripts") && of->Find("warnings") && of->Find("pending"));
    }

    // ---- the real run
    text = E4RunBoth(E4Run(temp, o), &rc);
    if (rc != 0) printf("%s\n", text.c_str());
    CHECK(rc == 0 && text.find("RESULT: PASSED") != std::string::npos && text.find("re-read:") != std::string::npos);
    const auto proj = E4Project(o, false);
    CHECK(!proj.empty());
    MapDocument md;
    std::string err;
    CHECK(ReadMapDocument((o / L"ESLification" / L"Test.esp.json").wstring(), &md, &err));
    const uint32_t npcNew = NewIdOf(md, "NPC_"), infoNew = NewIdOf(md, "INFO");
    CHECK(npcNew >= 0x800 && infoNew >= 0x800);
    const std::string newNpc = Id6(npcNew), newInfo = Id6(infoNew);
    const auto face = o / L"Meshes" / L"Actors" / L"Character" / L"FaceGenData" / L"FaceGeom" / L"Test.esp";
    const auto tint = o / L"Textures" / L"Actors" / L"Character" / L"FaceGenData" / L"FaceTint" / L"Test.esp";
    const auto voice = o / L"Sound" / L"Voice" / L"Test.esp" / L"MaleNord";
    CHECK(std::filesystem::exists(face / E4Widen(newNpc + ".nif")) && !std::filesystem::exists(face / L"00002000.nif"));
    CHECK(std::filesystem::exists(tint / E4Widen(newNpc + ".dds")) && !std::filesystem::exists(tint / L"00002000.dds"));
    {
        auto strs = eslify5::LowerStrings(ReadBytes(face / E4Widen(newNpc + ".nif")));
        CHECK(eslify5::Has(strs, "textures\\actors\\character\\facegendata\\facetint\\test.esp\\" + newNpc + ".dds") && !eslify5::Has(strs, kTintOld));
    }
    CHECK(std::filesystem::exists(voice / E4Widen("Test_Topic_" + newInfo + "_1.fuz")) && std::filesystem::exists(voice / E4Widen("Test_Topic_" + newInfo + "_1.lip")));
    CHECK(!std::filesystem::exists(voice / L"Test_Topic_00002001_1.fuz"));
    {
        const std::string t = LowerS(TextOf(o / L"Mod_DISTR.ini"));
        char nb[32];
        snprintf(nb, sizeof nb, "0x%x~test.esp", npcNew & 0xFFFFFF);
        CHECK(t.find(nb) != std::string::npos && t.find("0x2001~other.esp") != std::string::npos && t.find("0x2000~test.esp") == std::string::npos);
    }
    const auto aIni = o / L"SKSE" / L"Plugins" / L"SkyPatcher" / L"a.ini";
    CHECK(TextOf(aIni).find("from=out") != std::string::npos && TextOf(aIni).find("from=data") == std::string::npos && TextOf(aIni).find("|2003") == std::string::npos);
    CHECK(TextOf(proj / L"backup" / L"SKSE" / L"Plugins" / L"SkyPatcher" / L"a.ini") == oldA);
    CHECK(TextOf(o / L"SKSE" / L"Plugins" / L"SkyPatcher" / L"b.ini").find("|2004") == std::string::npos);
    CHECK(std::filesystem::exists(o / L"ESLification" / L"Test.esp_config_ledger.txt"));
    CHECK(!std::filesystem::exists(proj / L"staging") && !std::filesystem::exists(proj / L"staging.pexpatch.state"));
    CHECK(E4Tree(data) == dataBefore);
    // The manifest.
    Value mf;
    CHECK(Manifest(proj, &mf) == "done");
    {
        const Value* e = FileEntry(mf, "Mod_DISTR.ini");
        CHECK(e && StrAt(*e, "kind") == "config" && StrAt(*e, "source") == "loose");
        e = FileEntry(mf, "SKSE\\Plugins\\SkyPatcher\\a.ini");
        CHECK(e && StrAt(*e, "kind") == "config" && StrAt(*e, "source") == "out" && e->Find("replaced_sha256"));
        e = FileEntry(mf, "SKSE\\Plugins\\SkyPatcher\\b.ini");
        CHECK(e && StrAt(*e, "source") == "archive:Free.bsa");
        e = FileEntry(mf, "Meshes\\Actors\\Character\\FaceGenData\\FaceGeom\\Test.esp\\" + newNpc + ".nif");
        CHECK(e && StrAt(*e, "kind") == "facegen" && StrAt(*e, "source") == "loose" && StrAt(*e, "old_path").find("00002000.nif") != std::string::npos);
        e = FileEntry(mf, "Sound\\Voice\\Test.esp\\MaleNord\\Test_Topic_" + newInfo + "_1.fuz");
        CHECK(e && StrAt(*e, "kind") == "voice");
        const Value* os = mf.Find("outside");
        CHECK(os && os->Find("counts") && os->Find("scripts") && os->Find("notes") && os->Find("warnings") && os->Find("pending"));
        const Value* rr = mf.Find("reread");
        size_t okCount = 0;
        if (rr)
            for (const Value& r : rr->Items()) okCount += StrAt(r, "result") == "ok";
        CHECK(rr && okCount == rr->Items().size() && okCount >= 14);
    }

    // ---- again, from the same out folder: the config ledger keeps the files from being renumbered twice (the plugin is light
    // now, so the run itself stops at the plan; the ledger is read by a run of a plan made before: not repeated here)
    std::filesystem::remove_all(temp, ec);
}

// A run whose outside pass fails leaves the out folder as it was; --no-scripts lets the same run through.
void TestRunOutsideFails() {
    if (!skqe::nif::Built()) {  // the run patches FaceGen meshes
        SKIP_TEST("TestRunOutsideFails skipped: NIF support not built");
        return;
    }
    auto temp = TestTemp() / L"skqeedit_eslify6_fail";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    Fixture(temp);
    auto o = temp / L"out";
    std::filesystem::create_directories(o / L"ESLification");
    PutText(o / L"keep.txt", "mine");
    const auto before = TreeWithoutProjects(o);
    int rc = 0;
    const std::wstring base = L"eslify run --data " + Q(temp / L"Data") + L" --plugin Test.esp --load-order " + Q(temp / L"lo.txt") + L" --out " + Q(o) + L" --pex C:\\no\\such\\pex.exe";
    const std::string pexNotFound = "pex" + skqe::platform::ToUtf8(skqe::platform::kExeSuffix) + " not found";
    std::string text = E4RunBoth(base, &rc);
    CHECK(rc == 2 && text.find(pexNotFound) != std::string::npos && text.find("FAILED: nothing was written") != std::string::npos);
    CHECK(TreeWithoutProjects(o) == before);
    {
        const auto proj = E4Project(o, false);
        CHECK(!proj.empty() && std::filesystem::exists(proj / L"run.txt") && !std::filesystem::exists(proj / L"out_manifest.json") && !std::filesystem::exists(proj / L"staging"));
        CHECK(TextOf(proj / L"run.txt").find(pexNotFound) != std::string::npos);
    }
    // a dry run says the same and exits 2
    text = E4RunBoth(base + L" --dry-run", &rc);
    CHECK(rc == 2 && text.find("would stop") != std::string::npos);
    CHECK(TreeWithoutProjects(o) == before);
    // --no-scripts: no pex needed
    text = E4RunBoth(base + L" --no-scripts", &rc);
    CHECK(rc == 0);
    CHECK(std::filesystem::exists(o / L"Test.esp"));
    std::filesystem::remove_all(temp, ec);
}

// pex's state file goes beside the out folder with the scripts (needs pex.exe; skipped when it is not built).
void TestRunPexState() {
    std::error_code ec;
    if (!std::filesystem::exists(eslify5::kPex, ec)) {
        SKIP_TEST("pex.exe not built: the pex state run test is skipped");
        return;
    }
    auto temp = TestTemp() / L"skqeedit_eslify6_pex";
    std::filesystem::remove_all(temp, ec);
    auto data = temp / L"Data", o = temp / L"out";
    PutBytes(data / L"Target.esp", EslifyPlugin(1.71f, true, {0x2BB6DA, 0x16BC04}));
    PutBytes(data / L"Scripts" / L"ZzTargetTest.pex", eslify5::ZzScript());
    PutText(temp / L"lo.txt", "*Target.esp\n");
    int rc = 0;
    std::string text = E4RunBoth(L"eslify run --data " + Q(data) + L" --plugin Target.esp --load-order " + Q(temp / L"lo.txt") + L" --out " + Q(o) + L" --pex " + Q(eslify5::kPex), &rc);
    if (rc != 0) printf("%s\n", text.c_str());
    CHECK(rc == 0);
    const std::filesystem::path state = o.wstring() + L".pexpatch.state";
    CHECK(std::filesystem::exists(state) && std::filesystem::exists(o / L"Scripts" / L"ZzTargetTest.pex"));
    const auto proj = E4Project(o, false, L"Target.esp");
    CHECK(!proj.empty() && !std::filesystem::exists(proj / L"staging.pexpatch.state"));
    Value mf;
    CHECK(Manifest(proj, &mf) == "done");
    const Value* ps = mf.Find("pex_state");
    std::string sha;
    CHECK(ps && FileSha256(state.wstring(), &sha) && sha == StrAt(*ps, "sha256"));
    const Value* e = FileEntry(mf, "Scripts\\ZzTargetTest.pex");
    CHECK(e && StrAt(*e, "kind") == "script" && StrAt(*e, "source") == "loose");
    const Value* os = mf.Find("outside");
    CHECK(os && os->Find("scripts") && os->Find("scripts")->Find("ran") && os->Find("scripts")->Find("ran")->AsBool());
    std::filesystem::remove_all(temp, ec);
}

}  // namespace eslify6

void TestEslifyRunOutside() {
    eslify6::TestRunOutsideFiles();
    eslify6::TestRunOutsideFails();
    eslify6::TestRunPexState();
}
