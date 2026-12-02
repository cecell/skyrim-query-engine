// ESLification: fixes found by real runs. `eslify run` reports the references no record answers and the injecting patches in run.txt and
// out_manifest.json; a FaceGeom mesh that names no tint of its own plugin is accepted by the re-read; every file operation works past
// MAX_PATH. Included after test_eslify6.inc.

namespace eslify9 {

using eslify5::PutBytes;
using eslify5::TextOf;
bool Has(const std::string& text, const char* needle) { return text.find(needle) != std::string::npos; }

// `eslify run` reports the references no record answers and the injecting patches in run.txt and in out_manifest.json.
void TestRunReports() {
    auto temp = TestTemp() / L"skqeedit_eslify8_runreport";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    E4Fixture(temp);
    auto o = temp / L"out";
    int rc = -1;
    std::string out = E4RunBoth(E4Run(temp, o), &rc);
    CHECK(rc == 0);
    const auto proj = E4Project(o, false);
    const std::string text = TextOf(proj / L"run.txt");
    CHECK(Has(text, "INJECTION REPORT") && Has(text, "Anom.esp") && Has(text, "KYWD 005555"));
    CHECK(Has(text, "CRITICAL MISSING REFERENCES") && Has(text, "Miss.esp") && Has(text, "01009999"));
    CHECK(Has(out, "CRITICAL MISSING REFERENCES"));
    Value mf = ReadJsonFile(proj / L"out_manifest.json");
    const Value* cm = mf.Find("critical_missing_references");
    CHECK(cm && cm->Items().size() == 1 && StrAt(cm->Items()[0], "plugin") == "Miss.esp");
    const Value* ir = mf.Find("injection_report");
    CHECK(ir && ir->Items().size() == 1);
    Value plan = ReadJsonFile(proj / L"plan.json");
    const Value* cr = plan.Find("critical_missing_records");
    CHECK(cr && cr->Items().size() == 1);
    CHECK(plan.Find("dependents") != nullptr);
    std::filesystem::remove_all(temp, ec);
}

// A FaceGeom mesh that names no tint of its own plugin (a copied vanilla face) is renamed and written; the re-read only refuses a mesh that
// still names an old tint of this plugin (a bug found by real runs).
void TestFaceGenForeignTint() {
    if (!skqe::nif::Built()) {  // the run patches FaceGen meshes
        printf("  (TestFaceGenForeignTint skipped: NIF support not built)\n");
        return;
    }
    auto temp = TestTemp() / L"skqeedit_eslify8_facetint";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    eslify6::Fixture(temp);
    auto data = temp / L"Data";
    const auto geom = data / L"Meshes" / L"Actors" / L"Character" / L"FaceGenData" / L"FaceGeom" / L"Test.esp" / L"00002000.nif";
    PutBytes(geom, eslify5::FaceMesh("textures\\actors\\character\\facegendata\\facetint\\skyrim.esm\\0001d4b7.dds"));
    auto o = temp / L"out";
    int rc = -1;
    std::string out = E4RunBoth(E4Run(temp, o), &rc);
    if (rc != 0) printf("%s\n", out.c_str());
    CHECK(rc == 0 && Has(out, "re-read:"));
    CHECK(std::filesystem::exists(o / L"Meshes" / L"Actors" / L"Character" / L"FaceGenData" / L"FaceGeom" / L"Test.esp" / L"00000800.nif"));
    std::filesystem::remove_all(temp, ec);
}

// Every file operation works past MAX_PATH: an out folder nested so that a staged FaceGen path is over 300 characters.
void TestLongPaths() {
    if (!skqe::nif::Built()) {  // the run patches FaceGen meshes
        printf("  (TestLongPaths skipped: NIF support not built)\n");
        return;
    }
    auto temp = TestTemp() / L"skqeedit_eslify8_long";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    eslify6::Fixture(temp);
    std::filesystem::path o = temp / L"out";
    for (int i = 0; i < 5; ++i) o /= std::wstring(60, static_cast<wchar_t>(L'a' + i));  // the plugin and the project paths are past 260 too
    int rc = -1;
    std::string out = E4RunBoth(E4Run(temp, o), &rc);
    if (rc != 0) printf("%s\n", out.c_str());
    CHECK(rc == 0 && Has(out, "re-read:"));
    const std::filesystem::path face = o / L"Meshes" / L"Actors" / L"Character" / L"FaceGenData" / L"FaceGeom" / L"Test.esp" / L"00000800.nif";
    CHECK(face.wstring().size() > 270 && std::filesystem::exists(std::filesystem::path(L"\\\\?\\" + face.wstring())));
    CHECK((o / L"Test.esp").wstring().size() > 270 && std::filesystem::exists(std::filesystem::path(L"\\\\?\\" + (o / L"Test.esp").wstring())));
    // the dry run reads the out folder's compacted copy over the long path (not Data's original): it is light already, so nothing to plan
    out = E4RunBoth(E4Run(temp, o, L"--dry-run"), &rc);
    CHECK(rc == 2 && out.find("already has the ESL flag") != std::string::npos && out.find("cannot") == std::string::npos);
    // the out folder's copy past 260 characters is found (not Data's)
    CHECK(skqe::edit::PluginPathIn((temp / L"Data").wstring(), o.wstring(), "Test.esp") == skqe::edit::LongPathOf(o / L"Test.esp").wstring());
    std::filesystem::remove_all(std::filesystem::path(L"\\\\?\\" + temp.wstring()), ec);
}

}  // namespace eslify9

void TestEslifyFixes() {
    eslify9::TestRunReports();
    eslify9::TestFaceGenForeignTint();
    eslify9::TestLongPaths();
}
