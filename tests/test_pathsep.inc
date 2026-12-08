// Path separators in what skqe-w writes. A path the user gives uses the system's separator; a Skyrim-relative path (the in-game name
// of a file, as a plugin, a ledger or an archive spells it) is written with backslashes on every system. This runs one `eslify run`
// that moves files outside the plugins (a seq file, config files from a folder and from an archive, voice files) and checks every
// place such a path is written: the manifest, the plan, the dry-run listing, the config ledger, the data listing, the run notes, and
// the names the files get on disk (no file name holds a backslash: on Linux that would be a path joined as one name). The expected
// text is the same on Windows and on Linux. Included after test_eslify10.inc.

namespace pathsep {

using eslify5::B;
using eslify5::PutBytes;
using eslify5::PutText;
using eslify5::TextOf;

// Test.esp (master Skyrim.esm, own index 1): a start-game QUST 0x2000, a DIAL 0x2002 with one INFO 0x2001, two keywords.
Bytes Target() {
    const uint32_t self = 0x01000000;
    Bytes kw = Join({Sub("EDID", Str("K")), Sub("CNAM", Bytes{0, 0, 0, 0})});
    Bytes dnam(12, 0);
    dnam[0] = 1;
    Bytes qust = Rec("QUST", 0, self | 0x2000, Join({Sub("EDID", Str("Q")), Sub("DNAM", dnam)}));
    Bytes dial = Rec("DIAL", 0, self | 0x2002, Join({Sub("EDID", Str("Topic"))}));
    Bytes info = Rec("INFO", 0, self | 0x2001, Join({Sub("EDID", Str("Line"))}));
    Bytes kw1 = Rec("KYWD", 0, self | 0x2003, kw), kw2 = Rec("KYWD", 0, self | 0x2004, kw);
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 5, 0x9000)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    return Join({Rec("TES4", 0, 0, tes4), Group(Label("QUST"), 0, qust), Group(Label("DIAL"), 0, Join({dial, Group(self | 0x2002, 7, info)})),
                 Group(Label("KYWD"), 0, Join({kw1, kw2}))});
}

std::string Lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}

// A Skyrim-relative path as it must be written: no '/' anywhere.
bool IsGamePath(const std::string& p) {
    return !p.empty() && p.find('/') == std::string::npos;
}

// Names (lower case) of the files and folders under `dir` that hold a backslash: none may.
std::vector<std::string> BackslashNames(const std::filesystem::path& dir) {
    std::vector<std::string> bad;
    std::error_code ec;
    for (auto it = std::filesystem::recursive_directory_iterator(dir, ec); it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
        const std::string n = platform::ToUtf8(it->path().filename().wstring());
        if (n.find('\\') != std::string::npos) bad.push_back(n);
    }
    return bad;
}

std::vector<std::string> Lines(const std::string& text) {
    std::vector<std::string> out;
    size_t at = 0;
    while (at < text.size()) {
        size_t e = text.find('\n', at);
        if (e == std::string::npos) e = text.size();
        std::string l = text.substr(at, e - at);
        if (!l.empty() && l.back() == '\r') l.pop_back();
        if (!l.empty()) out.push_back(l);
        at = e + 1;
    }
    return out;
}

void TestRunWritesGamePathsWithBackslashes() {
    auto temp = TestTemp() / L"skqeedit_pathsep_run";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    E4Fixture(temp);
    auto data = temp / L"Data";
    WriteBytes(data / L"Test.esp", Target());
    PutBytes(data / L"Sound" / L"Voice" / L"Test.esp" / L"MaleNord" / L"Test_Topic_00002001_1.fuz", B("fuz"));
    PutBytes(data / L"Sound" / L"Voice" / L"Test.esp" / L"MaleNord" / L"Test_Topic_00002001_1.lip", B("lip"));
    PutText(data / L"Mod_DISTR.ini", "0x2000~Test.esp\r\n0x2001~Other.esp\r\n");
    PutText(data / L"SKSE" / L"Plugins" / L"SkyPatcher" / L"a.ini", "Test.esp|2003\r\nfrom=data\r\n");
    PutBytes(data / L"Free.bsa", eslify5::MakeBsa({{"skse\\plugins\\skypatcher\\b.ini", B("Test.esp|2004\r\n")}}));
    auto o = temp / L"out";
    int rc = 0;

    // The dry run: the listing of what would be written.
    std::string text = E4RunBoth(E4Run(temp, o, L"--dry-run"), &rc);
    if (rc != 0) printf("%s\n", text.c_str());
    CHECK(rc == 0);
    const auto dry = E4Project(o, true);
    CHECK(!dry.empty());
    {
        const std::string w = TextOf(dry / L"would_write.txt");
        const std::string lw = Lower(w);
        for (const char* want : {"seq  seq\\test.seq  <- generated", "mod_distr.ini  <- loose", "skse\\plugins\\skypatcher\\a.ini  <- loose",
                                 "skse\\plugins\\skypatcher\\b.ini  <- archive:free.bsa", "sound\\voice\\test.esp\\malenord\\test_topic_"})
            CHECK(lw.find(want) != std::string::npos);
        for (const std::string& l : Lines(w))
            if (l[0] != '#') CHECK(l.find('/') == std::string::npos);
        Value plan = ReadJsonFile(dry / L"plan.json");
        const Value* of = plan.Find("outside_files");
        const Value* files = of ? of->Find("files") : nullptr;
        CHECK(files && !files->Items().empty());
        if (files)
            for (const Value& f : files->Items()) {
                CHECK(IsGamePath(StrAt(f, "path")));
                if (f.Find("old_path")) CHECK(IsGamePath(StrAt(f, "old_path")));
            }
    }

    // The real run: the manifest, the ledger, the listings.
    text = E4RunBoth(E4Run(temp, o), &rc);
    if (rc != 0) printf("%s\n", text.c_str());
    CHECK(rc == 0 && text.find("RESULT: PASSED") != std::string::npos);
    const auto proj = E4Project(o, false);
    CHECK(!proj.empty());
    Value mf = ReadJsonFile(proj / L"out_manifest.json");
    std::set<std::string> paths, exact;  // (lower case; as written)
    bool voiceRenamed = false;
    if (const Value* files = mf.Find("files"))
        for (const Value& f : files->Items()) {
            const std::string p = StrAt(f, "path");
            CHECK(IsGamePath(p));
            paths.insert(Lower(p));
            exact.insert(p);
            if (f.Find("old_path")) {
                CHECK(IsGamePath(StrAt(f, "old_path")));
                voiceRenamed = voiceRenamed || Lower(StrAt(f, "old_path")) == "sound\\voice\\test.esp\\malenord\\test_topic_00002001_1.fuz";
            }
        }
    CHECK(voiceRenamed);
    for (const char* want : {"test.esp", "seq\\test.seq", "mod_distr.ini", "skse\\plugins\\skypatcher\\a.ini", "skse\\plugins\\skypatcher\\b.ini", "eslification\\test.esp.json",
                             "eslification\\test.esp_formidmap.txt", "eslification\\test.esp_config_ledger.txt"})
        CHECK(paths.count(want));
    // The files keep the case of the folders they came from (a file system that tells "Sound" from "sound" would otherwise get two trees).
    for (const char* want : {"SKSE\\Plugins\\SkyPatcher\\a.ini", "Mod_DISTR.ini", "seq\\Test.seq"}) CHECK(exact.count(want));
    {
        bool cased = false;
        for (const auto& p : exact) cased = cased || p.rfind("Sound\\Voice\\Test.esp\\MaleNord\\Test_Topic_", 0) == 0;
        CHECK(cased);
    }
    {
        size_t voice = 0;
        for (const auto& p : paths) voice += p.rfind("sound\\voice\\test.esp\\malenord\\test_topic_", 0) == 0;
        CHECK(voice == 2);  // the .fuz and the .lip
    }
    if (const Value* rr = mf.Find("reread"))
        for (const Value& r : rr->Items()) CHECK(IsGamePath(StrAt(r, "path")));
    // The files are where the system's separators put them, and no name on disk holds a backslash.
    CHECK(std::filesystem::exists(o / L"seq" / L"Test.seq"));
    CHECK(std::filesystem::exists(o / L"SKSE" / L"Plugins" / L"SkyPatcher" / L"a.ini") || std::filesystem::exists(o / L"skse" / L"plugins" / L"skypatcher" / L"a.ini"));
    CHECK(BackslashNames(o).empty());
    CHECK(BackslashNames(proj).empty());
    // The config ledger names the files it renumbered with backslashes; the data listing names Data's plugins.
    {
        const std::string ledger = TextOf(o / L"ESLification" / L"Test.esp_config_ledger.txt");
        CHECK(!ledger.empty());
        bool named = false;
        for (const std::string& l : Lines(ledger)) {
            if (l[0] == '#') continue;
            named = named || Lower(l).find("skse\\plugins\\skypatcher\\a.ini") != std::string::npos;
            CHECK(l.find('/') == std::string::npos);
        }
        CHECK(named);
        const std::string listing = TextOf(proj / L"data_listing.txt");
        CHECK(listing.find('/') == std::string::npos);
    }
    std::filesystem::remove_all(temp, ec);
}

// A plugin's own text: an op that writes an in-game path into a record keeps it as given (backslashes) and does not change it.
void TestRecordPathStaysBackslashed() {
    const std::string path = "Meshes\\Armor\\Iron\\helmet.nif";
    Fixture f(OneRecord("ACTI", Join({Sub("EDID", Str("Act")), Sub("MODL", Str("a.nif"))})));
    const std::string id = "Test.esp:000800";
    OpResult r = f.ed->Apply(Op(("{\"op\":\"set\",\"form\":\"" + id + "\",\"field\":\"MODL\",\"value\":\"Meshes\\\\Armor\\\\Iron\\\\helmet.nif\"}").c_str()));
    CHECK(r.ok);
    const Bytes out = f.Out();
    const std::string text(out.begin(), out.end());
    CHECK(text.find(path) != std::string::npos);
    CHECK(text.find("Meshes/Armor") == std::string::npos);
}

}  // namespace pathsep

void TestPathSeparators() {
    pathsep::TestRunWritesGamePathsWithBackslashes();
    pathsep::TestRecordPathStaysBackslashed();
}
