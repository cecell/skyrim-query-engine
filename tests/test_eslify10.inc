// ESLification: the SEQ file in `eslify run`. The target's start-game quests are listed from the RENUMBERED plugin and written into
// the out folder as seq\<plugin without extension>.seq; an old seq file is compared through the map; a target with no start-game quest
// writes none. Included after test_eslify9.inc.

namespace eslify10 {

using eslify5::PutBytes;
using eslify5::PutText;
using eslify5::TextOf;

Bytes QuestRec(uint32_t id, uint8_t dnamFlags) {
    Bytes dnam(12, 0);
    dnam[0] = dnamFlags;
    return Rec("QUST", 0, id, Join({Sub("EDID", Str("Q")), Sub("DNAM", dnam)}));
}

// Test.esp (master Skyrim.esm, own index 1): QUST 0x2000 (start game enabled), QUST 0x2001 (not), two keywords. Everything moves to 0x800...
Bytes TargetWithQuests(bool startGame) {
    const uint32_t self = 0x01000000;
    Bytes kw = Join({Sub("EDID", Str("K")), Sub("CNAM", Bytes{0, 0, 0, 0})});
    Bytes kw1 = Rec("KYWD", 0, self | 0x2002, kw), kw2 = Rec("KYWD", 0, self | 0x2003, kw);
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 4, 0x9000)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    Bytes quests = Join({QuestRec(self | 0x2000, startGame ? 1 : 0), QuestRec(self | 0x2001, 0)});
    return Join({Rec("TES4", 0, 0, tes4), Group(Label("QUST"), 0, quests), Group(Label("KYWD"), 0, Join({kw1, kw2}))});
}

Bytes Le(std::initializer_list<uint32_t> v) {
    Bytes b;
    for (uint32_t x : v)
        for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>(x >> (8 * i)));
    return b;
}

void Fixture(const std::filesystem::path& temp, bool startGame = true) {
    E4Fixture(temp);
    WriteBytes(temp / L"Data" / L"Test.esp", TargetWithQuests(startGame));
}

// The seq entries of a plugin as the library reads them.
std::vector<uint32_t> EntriesOf(const std::filesystem::path& plugin) {
    std::string err;
    std::vector<uint32_t> out;
    auto doc = Document::Open(plugin.wstring(), &err);
    if (!doc || !SeqEntriesOf(*doc, &out, &err)) out = {0xDEADBEEF};
    return out;
}

bool AnyHas(const std::vector<std::string>& v, const char* needle) {
    for (const auto& x : v)
        if (x.find(needle) != std::string::npos) return true;
    return false;
}

std::vector<std::string> ListOf(const Value& mf, const char* key) {
    std::vector<std::string> out;
    if (const Value* l = mf.Find(key))
        for (const Value& v : l->Items()) out.push_back(v.AsString());
    return out;
}

void TestSeqDifferences() {
    MapDocument map;
    MapRow a;
    a.oldId = 0x2000, a.newId = 0x800, a.type = "QUST";
    MapRow b;
    b.oldId = 0x2001, b.newId = 0x801, b.type = "QUST";
    MapRow c;
    c.oldId = 0x2002, c.placed = false, c.type = "KYWD";
    map.rows = {a, b, c};
    // the old entry maps to the new one: no difference, in any order
    CHECK(SeqDifferences(Le({0x01002000, 0x01002001}), {0x01000801, 0x01000800}, map, 1).empty());
    // an old entry that is no longer start-game, one that names another index, a size that is not a multiple of 4, a new one the old lacked
    auto d = SeqDifferences(Le({0x01002000, 0x01002001, 0x02002000}), {0x01000800, 0x01000802}, map, 1);
    CHECK(d.size() == 3);
    CHECK(AnyHas(d, "01002001") && AnyHas(d, "02002000") && AnyHas(d, "01000802"));
    Bytes odd = Le({0x01002000});
    odd.push_back(7);
    d = SeqDifferences(odd, {0x01000800}, map, 1);
    CHECK(d.size() == 1 && d[0].find("multiple of 4") != std::string::npos);
    // a row with no new ID keeps its object ID
    CHECK(SeqDifferences(Le({0x01002002}), {0x01002002}, map, 1).empty());
    CHECK(SeqRelPath("Test.esp") == "seq\\Test.seq" && SeqRelPath("My Mod.esl") == "seq\\My Mod.seq");
}

void TestRunWritesSeq() {
    auto temp = TestTemp() / L"skqeedit_eslify10_run";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    Fixture(temp);
    auto data = temp / L"Data";
    auto o = temp / L"out";
    // a dependent's own seq file that names the target's index (1): a note, not renumbered
    PutBytes(data / L"seq" / L"Act.seq", Le({0x02000800, 0x01002000}));
    int rc = 0;
    // the dry run lists the file and writes nothing
    std::string text = E4RunBoth(E4Run(temp, o, L"--dry-run"), &rc);
    CHECK(rc == 0);
    CHECK(!std::filesystem::exists(o / L"seq"));
    {
        const std::string w = eslify5::LowerS(TextOf(E4Project(o, true) / L"would_write.txt"));
        CHECK(w.find("seq  seq\\test.seq  <- generated") != std::string::npos);
    }
    // the real run
    text = E4RunBoth(E4Run(temp, o), &rc);
    if (rc != 0) printf("%s\n", text.c_str());
    CHECK(rc == 0 && text.find("re-read:") != std::string::npos);
    const auto seq = o / L"seq" / L"Test.seq";
    CHECK(std::filesystem::exists(seq));
    const auto entries = EntriesOf(o / L"Test.esp");
    CHECK(entries.size() == 1 && (entries[0] >> 24) == 1 && (entries[0] & 0xFFFFFF) >= 0x800 && entries[0] != 0x01002000);
    CHECK(ReadBytes(seq) == SeqBytes(entries));
    Value mf;
    CHECK(eslify6::Manifest(E4Project(o, false), &mf) == "done");
    const Value* e = eslify6::FileEntry(mf, "seq\\Test.seq");
    CHECK(e && StrAt(*e, "kind") == "seq" && StrAt(*e, "source") == "generated" && !StrAt(*e, "sha256").empty());
    CHECK(ListOf(mf, "pending").empty());
    {
        const Value* rr = mf.Find("reread");
        bool seen = false;
        if (rr)
            for (const Value& r : rr->Items())
                if (StrAt(r, "kind") == "seq") seen = StrAt(r, "result") == "ok";
        CHECK(seen);
    }
    CHECK(AnyHas(ListOf(mf, "notes"), "seq\\Act.seq") && AnyHas(ListOf(mf, "notes"), "not regenerated here"));
    CHECK(!AnyHas(ListOf(mf, "warnings"), "SEQ:"));  // no old file for the target
    std::filesystem::remove_all(temp, ec);
}

void TestRunSeqOldFile() {
    auto temp = TestTemp() / L"skqeedit_eslify10_old";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    Fixture(temp);
    auto data = temp / L"Data";
    auto o = temp / L"out";
    // an old seq file that agrees (its one entry maps to the new list), then one that does not
    PutBytes(data / L"seq" / L"Test.seq", Le({0x01002000}));
    int rc = 0;
    std::string text = E4RunBoth(E4Run(temp, o), &rc);
    CHECK(rc == 0);
    Value mf;
    CHECK(eslify6::Manifest(E4Project(o, false), &mf) == "done");
    CHECK(!AnyHas(ListOf(mf, "warnings"), "SEQ:"));
    const auto entries = EntriesOf(o / L"Test.esp");
    CHECK(ReadBytes(o / L"seq" / L"Test.seq") == SeqBytes(entries));
    // the old file is the source's, kept in the backup when the out folder already held a different one
    std::filesystem::remove_all(temp, ec);
    Fixture(temp);
    PutBytes(data / L"seq" / L"Test.seq", Le({0x01002000, 0x01002001, 0x01009999}));
    text = E4RunBoth(E4Run(temp, o), &rc);
    CHECK(rc == 0);
    CHECK(eslify6::Manifest(E4Project(o, false), &mf) == "done");
    const auto warn = ListOf(mf, "warnings");
    CHECK(AnyHas(warn, "SEQ:") && AnyHas(warn, "01002001") && AnyHas(warn, "01009999"));
    CHECK(text.find("WARN: SEQ:") != std::string::npos);
    // the file in the out folder is still the one the library makes
    CHECK(ReadBytes(o / L"seq" / L"Test.seq") == SeqBytes(EntriesOf(o / L"Test.esp")));
    std::filesystem::remove_all(temp, ec);
}

// The SEQ re-read opens the written plugin by its long path: an out folder nested past 260 characters, with a start-game quest.
void TestRunSeqLongPath() {
    auto temp = TestTemp() / L"skqeedit_eslify10_longseq";
    std::error_code ec;
    std::filesystem::remove_all(skqe::platform::LongFsPath(temp), ec);
    Fixture(temp);
    std::filesystem::path o = temp / L"out";
    for (int i = 0; i < 5; ++i) o /= std::wstring(60, static_cast<wchar_t>(L'a' + i));
    int rc = 0;
    const std::string text = E4RunBoth(E4Run(temp, o), &rc);
    if (rc != 0) printf("%s\n", text.c_str());
    CHECK(rc == 0 && text.find("re-read:") != std::string::npos);
    const auto seq = o / L"seq" / L"Test.seq";
    CHECK(seq.wstring().size() > 270 && std::filesystem::exists(skqe::platform::LongFsPath(seq)));
    CHECK(text.find("the plugin cannot be read back") == std::string::npos);
    std::filesystem::remove_all(skqe::platform::LongFsPath(temp), ec);
}

void TestRunNoStartGameQuest() {
    auto temp = TestTemp() / L"skqeedit_eslify10_none";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    Fixture(temp, false);
    auto data = temp / L"Data";
    auto o = temp / L"out";
    int rc = 0;
    // no start-game quest and no old file: nothing, no note
    std::string text = E4RunBoth(E4Run(temp, o), &rc);
    CHECK(rc == 0 && !std::filesystem::exists(o / L"seq"));
    Value mf;
    CHECK(eslify6::Manifest(E4Project(o, false), &mf) == "done");
    CHECK(!AnyHas(ListOf(mf, "notes"), "SEQ:") && ListOf(mf, "pending").empty());
    // an old file exists: nothing is written, a WARN says it lists quests that no longer need it
    std::filesystem::remove_all(temp, ec);
    Fixture(temp, false);
    PutBytes(data / L"seq" / L"Test.seq", Le({0x01002000}));
    text = E4RunBoth(E4Run(temp, o), &rc);
    CHECK(rc == 0 && !std::filesystem::exists(o / L"seq" / L"Test.seq"));
    CHECK(eslify6::Manifest(E4Project(o, false), &mf) == "done");
    CHECK(AnyHas(ListOf(mf, "warnings"), "no start-game quest") && AnyHas(ListOf(mf, "warnings"), "no longer need it") && !AnyHas(ListOf(mf, "notes"), "no start-game quest"));
    CHECK(ListOf(mf, "pending").empty());
    CHECK(TextOf(data / L"seq" / L"Test.seq").size() == 4);  // the source file is untouched
    std::filesystem::remove_all(temp, ec);
}

// ---- the review's low findings ------------------------------------------------------------------------------------------------

// N1: the fault hooks do nothing unless SKQE_W_TEST_HOOKS is 1, and a hook's value is digits only.
void TestHooksInert() {
    auto temp = TestTemp() / L"skqeedit_eslify10_hooks";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    E4Fixture(temp);
    auto data = temp / L"Data";
    int rc = 0;
    auto o = temp / L"out";
    std::filesystem::create_directories(o / L"ESLification");
    std::filesystem::copy_file(data / L"Act.esp", o / L"Act.esp", ec);
    PutEnvW(L"SKQE_W_ESLIFY_FAIL_MOVE", L"1");  // no SKQE_W_TEST_HOOKS: ignored
    std::string out = E4RunBoth(E4Run(temp, o), &rc);
    PutEnvW(L"SKQE_W_ESLIFY_FAIL_MOVE", L"");
    CHECK(rc == 0 && out.find("rolled back") == std::string::npos);
    for (const wchar_t* bad : {L"1x", L"0x1", L" 1", L"-1", L"12345678901234567890"}) {
        std::filesystem::remove_all(temp / L"out2", ec);
        std::filesystem::create_directories(temp / L"out2" / L"ESLification");
        std::filesystem::copy_file(data / L"Act.esp", temp / L"out2" / L"Act.esp", ec);
        PutEnvW(L"SKQE_W_TEST_HOOKS", L"1");
        PutEnvW(L"SKQE_W_ESLIFY_FAIL_MOVE", bad);
        out = E4RunBoth(E4Run(temp, temp / L"out2"), &rc);
        PutEnvW(L"SKQE_W_ESLIFY_FAIL_MOVE", L"");
        PutEnvW(L"SKQE_W_TEST_HOOKS", L"");
        CHECK(rc == 0);
    }
    std::filesystem::remove_all(temp, ec);
}

// N2: a lock file that cannot be opened for another reason is not "another eslify run".
void TestLockOtherError() {
    auto temp = TestTemp() / L"skqeedit_eslify10_lock";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    E4Fixture(temp);
    auto o = temp / L"out";
    std::filesystem::create_directories(o / L"ESLification" / L"run.lock");  // a folder where the file should be
    int rc = 0;
    std::string out = E4RunBoth(E4Run(temp, o), &rc);
    CHECK(rc == 2 && out.find("cannot take the lock file") != std::string::npos && out.find("run.lock") != std::string::npos && out.find("another eslify run") == std::string::npos);
    std::filesystem::remove_all(temp, ec);
}

std::string ShaOf(const std::filesystem::path& p) {
    std::string h;
    FileSha256(p.wstring(), &h);
    return h;
}

std::string JsonPath(const std::filesystem::path& p) {
    std::string t = E4Narrow(p.wstring()), r;
    for (char c : t) r += c == '\\' ? std::string("\\\\") : std::string(1, c);
    return r;
}

std::string ManifestEntryJson(const std::string& path, const std::string& shaNew, const std::string& replaced) {
    return "{\"path\":\"" + path + "\",\"kind\":\"plugin\",\"source\":\"x\",\"sha256\":\"" + shaNew + "\"" + (replaced.empty() ? std::string() : ",\"replaced_sha256\":\"" + replaced + "\"") + "}";
}

// N3: the recovery text, and `eslify rollback` / `eslify finish` on a manifest in state "committing".
void TestRecovery() {
    auto temp = TestTemp() / L"skqeedit_eslify10_recover";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    E4Fixture(temp);
    auto data = temp / L"Data";
    auto o = temp / L"out";
    auto proj = o / L"ESLification" / L"projects" / L"Old_1";
    std::filesystem::create_directories(proj / L"backup");
    // Cfg.ini was replaced (old copy in backup, new one in out), New.txt is new, Same.txt had a file and was never touched (no backup), Gone.txt is new and absent
    const std::string oldAct = "old-act";
    PutText(o / L"Cfg.ini", "new-act");
    PutText(proj / L"backup" / L"Cfg.ini", oldAct);
    PutText(o / L"New.txt", "new-file");
    PutText(o / L"Same.txt", "same-file");
    PutText(o / L"New.txt.skqe-part", "cut short");
    const std::string shaOld = ShaOf(proj / L"backup" / L"Cfg.ini");
    WriteText(proj / L"out_manifest.json",
              "{\"format\":\"skqeedit-eslify-manifest\",\"state\":\"committing\",\"out\":\"" + JsonPath(o) + "\",\"project\":\"" + JsonPath(proj) + "\",\"data\":\"" + JsonPath(data) + "\",\"files\":[" +
                  ManifestEntryJson("Cfg.ini", ShaOf(o / L"Cfg.ini"), shaOld) + "," + ManifestEntryJson("New.txt", ShaOf(o / L"New.txt"), "") + "," +
                  ManifestEntryJson("Same.txt", ShaOf(o / L"Same.txt"), ShaOf(o / L"Same.txt")) + "," + ManifestEntryJson("Gone.txt", "00", "") + "]}");
    int rc = 0;
    // the next run is refused, and the text says what to do
    std::string out = E4RunBoth(E4Run(temp, o), &rc);
    CHECK(rc == 2 && out.find("backup") != std::string::npos && out.find(".skqe-part") != std::string::npos && out.find("replaced_sha256") != std::string::npos &&
          out.find("eslify rollback") != std::string::npos);
    // finish refuses: the files are not the listed ones
    out = E4RunBoth(L"eslify finish " + Q(proj), &rc);
    CHECK(rc == 2 && out.find("Gone.txt") != std::string::npos);
    CHECK(StrAt(ReadJsonFile(proj / L"out_manifest.json"), "state") == "committing");
    // rollback: the replaced file is back, the new one gone, the one with no backup left, the part file deleted
    out = E4RunBoth(L"eslify rollback " + Q(proj), &rc);
    if (rc != 0) printf("%s\n", out.c_str());
    CHECK(rc == 0);
    CHECK(TextOf(o / L"Cfg.ini") == oldAct && !std::filesystem::exists(o / L"New.txt") && TextOf(o / L"Same.txt") == "same-file" && !std::filesystem::exists(o / L"New.txt.skqe-part"));
    CHECK(StrAt(ReadJsonFile(proj / L"out_manifest.json"), "state") == "rolled_back");
    out = E4RunBoth(L"eslify rollback " + Q(proj), &rc);  // already done: nothing to do
    CHECK(rc == 2 && out.find("nothing to do") != std::string::npos);
    // and the next run is not blocked
    out = E4RunBoth(E4Run(temp, o), &rc);
    CHECK(rc == 0);
    // finish: a manifest whose files are all in place is marked done
    auto proj2 = o / L"ESLification" / L"projects" / L"Old_2";
    std::filesystem::create_directories(proj2);
    WriteText(proj2 / L"out_manifest.json",
              "{\"format\":\"skqeedit-eslify-manifest\",\"state\":\"committing\",\"out\":\"" + JsonPath(o) + "\",\"project\":\"" + JsonPath(proj2) + "\",\"plan\":\"" + JsonPath(temp / L"plan") +
                  "\",\"data\":\"" + JsonPath(data) + "\",\"files\":[" + ManifestEntryJson("Same.txt", ShaOf(o / L"Same.txt"), "") + "]}");
    std::filesystem::create_directories(temp / L"plan");
    out = E4RunBoth(L"eslify finish " + Q(proj2), &rc);
    CHECK(rc == 0 && StrAt(ReadJsonFile(proj2 / L"out_manifest.json"), "state") == "done");
    CHECK(std::filesystem::exists(temp / L"plan" / L"committed.txt"));  // finish marks the plan the run was given as used
    // the guards: a project the manifest does not name, a project outside the out folder's projects, a pex state path that is not <out>.pexpatch.state
    auto proj3 = o / L"ESLification" / L"projects" / L"Old_3";
    std::filesystem::create_directories(proj3);
    const std::string head = "{\"format\":\"skqeedit-eslify-manifest\",\"state\":\"committing\",\"out\":\"" + JsonPath(o) + "\",";
    WriteText(proj3 / L"out_manifest.json", head + "\"project\":\"" + JsonPath(proj2) + "\",\"data\":\"" + JsonPath(data) + "\",\"files\":[]}");
    out = E4RunBoth(L"eslify rollback " + Q(proj3), &rc);
    CHECK(rc == 2 && out.find("the manifest names the project") != std::string::npos && out.find("eslify rollback") != std::string::npos);
    WriteText(proj3 / L"out_manifest.json", head + "\"project\":\"" + JsonPath(proj3) + "\",\"data\":\"" + JsonPath(data) + "\",\"files\":[],\"pex_state\":{\"path\":\"" +
                                                JsonPath(temp / L"elsewhere.txt") + "\",\"sha256\":\"00\"}}");
    out = E4RunBoth(L"eslify rollback " + Q(proj3), &rc);
    CHECK(rc == 2 && out.find("pex_state path") != std::string::npos);
    auto outside = temp / L"outside_project";
    std::filesystem::create_directories(outside);
    WriteText(outside / L"out_manifest.json", head + "\"project\":\"" + JsonPath(outside) + "\",\"data\":\"" + JsonPath(data) + "\",\"files\":[]}");
    out = E4RunBoth(L"eslify finish " + Q(outside), &rc);
    CHECK(rc == 2 && out.find("not a project folder under") != std::string::npos && out.find("eslify finish") != std::string::npos);
    std::filesystem::remove_all(temp, ec);
}

// N4, N5, N7: a plan dir given with --replace-catalog-map is refused; a catalog map placed in the out folder after the plan is caught;
// a plugin name in plan.json that leaves its folder is refused.
void TestPlanInputs() {
    auto temp = TestTemp() / L"skqeedit_eslify10_plan";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    E4Fixture(temp);
    auto o = temp / L"out";
    int rc = 0;
    std::string out = E4RunBoth(E4Run(temp, o, L"--dry-run"), &rc);
    CHECK(rc == 0);
    const auto plan = E4Project(o, true);
    CHECK(!plan.empty());
    const auto before = E4OutsideProjects(o);
    out = E4RunBoth(L"eslify run " + Q(plan) + L" --out " + Q(o) + L" --no-scripts --replace-catalog-map", &rc);
    CHECK(rc == 2 && out.find("plan again with --replace-catalog-map") != std::string::npos);
    CHECK(E4OutsideProjects(o) == before);
    // a catalog map that appears in the out folder after the plan
    WriteText(o / L"ESLification" / L"Test.esp_FormIDMap.txt", "placed after the plan");
    out = E4RunBoth(L"eslify run " + Q(plan) + L" --out " + Q(o) + L" --no-scripts", &rc);
    CHECK(rc == 2 && out.find("was not in the out folder when the plan was made") != std::string::npos);
    CHECK(!std::filesystem::exists(o / L"Test.esp"));
    std::filesystem::remove(o / L"ESLification" / L"Test.esp_FormIDMap.txt", ec);
    // a plan with a plugin name that leaves its folder
    {
        std::string t = TextOf(plan / L"plan.json");
        const size_t d = t.find("\"dependents\"");
        const size_t k = d == std::string::npos ? d : t.find("\"Act.esp\"", d);
        CHECK(k != std::string::npos);
        if (k != std::string::npos) {
            t.insert(k + 1, "..\\\\");
            auto bad = temp / L"badplan";
            std::filesystem::create_directories(bad);
            WriteText(bad / L"plan.json", t);
            out = E4RunBoth(L"eslify run " + Q(bad) + L" --out " + Q(o) + L" --no-scripts", &rc);
            CHECK(rc == 2 && out.find("not a plain file name") != std::string::npos);
        }
    }
    std::filesystem::remove_all(temp, ec);
}

// N6: an option whose value is another option is "needs a value", for run, patch and scan.
void TestOptionValues() {
    auto temp = TestTemp() / L"skqeedit_eslify10_opts";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    E4Fixture(temp);
    int rc = 0;
    std::string out = E4RunBoth(L"eslify run --data " + Q(temp / L"Data") + L" --plugin Test.esp --out --dry-run", &rc);
    CHECK(rc == 2 && out.find("--out is required") != std::string::npos);
    out = E4RunBoth(L"eslify run --data --dry-run --plugin Test.esp --out " + Q(temp / L"out"), &rc);
    CHECK(rc == 2 && out.find("--data needs a value") != std::string::npos);
    out = E4RunBoth(L"eslify patch --data --dry-run --plugin Test.esp --out " + Q(temp / L"out"), &rc);
    CHECK(rc == 2 && out.find("--data needs a value") != std::string::npos);
    out = E4RunBoth(L"eslify patch --data " + Q(temp / L"Data") + L" --plugin Test.esp --out --dry-run", &rc);
    CHECK(rc == 2 && out.find("--out is required") != std::string::npos);
    out = E4RunBoth(L"eslify scan --data " + Q(temp / L"Data") + L" --report --no-scripts", &rc);
    CHECK(rc == 2 && out.find("--report needs a value") != std::string::npos);
    out = E4RunBoth(L"eslify scan --data --no-scripts", &rc);
    CHECK(rc == 2 && out.find("--data needs a value") != std::string::npos);
    CHECK(!std::filesystem::exists(temp / L"out"));
    std::filesystem::remove_all(temp, ec);
}

// A folder on another volume that this process can write to, or empty: Windows, a second fixed drive; Linux, /dev/shm (a tmpfs) when it is
// not the volume of the test folder.
std::filesystem::path MakeForeignVolumeFolder() {
    std::error_code ec;
    std::filesystem::path foreign;
#ifdef _WIN32
    wchar_t vol[MAX_PATH];
    GetVolumePathNameW(TestTemp().wstring().c_str(), vol, MAX_PATH);
    DWORD serial = 0;
    GetVolumeInformationW(vol, nullptr, 0, &serial, nullptr, nullptr, nullptr, 0);
    const DWORD drives = GetLogicalDrives();
    for (int i = 0; i < 26 && foreign.empty(); ++i) {
        if (!(drives & (1u << i))) continue;
        std::wstring root = std::wstring(1, static_cast<wchar_t>(L'A' + i)) + L":\\";
        if (GetDriveTypeW(root.c_str()) != DRIVE_FIXED) continue;
        DWORD s2 = 0;
        if (!GetVolumeInformationW(root.c_str(), nullptr, 0, &s2, nullptr, nullptr, nullptr, 0) || s2 == serial) continue;
        std::filesystem::path cand = std::filesystem::path(root) / (L"skqe_xvol_test_" + std::to_wstring(CurrentProcessId()));
        if (std::filesystem::create_directories(cand, ec)) foreign = cand;
    }
#else
    skqe::platform::FileIdentity a{}, b{};
    if (skqe::platform::IdentityOf(TestTemp(), &a) && skqe::platform::IdentityOf(std::filesystem::path(L"/dev/shm"), &b) && a.volume != b.volume) {
        std::filesystem::path cand = std::filesystem::path(L"/dev/shm") / (L"skqe_xvol_test_" + std::to_wstring(CurrentProcessId()));
        if (std::filesystem::create_directories(cand, ec)) foreign = cand;
    }
#endif
    return foreign;
}

// The cross-volume branch of the move: an out folder whose seq\ is a link onto another volume. The staged file (on the out folder's
// volume) moves into it by copy + rename of a .skqe-part file (so a file cut short never has the final name), a replaced file goes to the
// backup the same way. Skipped (said) when there is no second writable volume.
void TestCrossVolumeMove() {
    const std::filesystem::path foreign = MakeForeignVolumeFolder();
    if (foreign.empty()) {
        SKIP_TEST("no second writable volume: the cross-volume move is not tested");
        return;
    }
    namespace pl = skqe::platform;
    std::error_code ec;
    // The platform move never copies: across volumes it fails with the cross-device error and leaves nothing under the final name.
    {
        const auto from = TestTemp() / L"xvol_from.bin";
        WriteText(from, "bytes");
        const auto to = foreign / L"xvol_to.bin";
        CHECK(!pl::MoveNoCopy(from, to));
        CHECK(pl::ErrorIsCrossDevice(pl::LastError()));
        CHECK(!pl::Exists(to) && pl::Exists(from));
        pl::RemoveFile(from);
    }
    auto temp = TestTemp() / L"skqeedit_eslify10_xvol";
    std::filesystem::remove_all(temp, ec);
    Fixture(temp);
    auto o = temp / L"out";
    std::filesystem::create_directories(o / L"ESLification");
    PutBytes(foreign / L"Test.seq", Le({0x01009999}));  // an old file there: it is replaced (moved to the backup across volumes)
    if (!E4Junction(o / L"seq", foreign)) {
        SKIP_TEST("no folder link could be made: the cross-volume move is not tested");
        std::filesystem::remove_all(foreign, ec);
        return;
    }
    int rc = 0;
    std::string out = E4RunBoth(E4Run(temp, o), &rc);
    if (rc != 0) printf("%s\n", out.c_str());
    CHECK(rc == 0);
    CHECK(ReadBytes(foreign / L"Test.seq") == SeqBytes(EntriesOf(o / L"Test.esp")));
    CHECK(!std::filesystem::exists(foreign / L"Test.seq.skqe-part"));
    const auto proj = E4Project(o, false);
    CHECK(ReadBytes(proj / L"backup" / L"seq" / L"Test.seq") == Le({0x01009999}));
    CHECK(StrAt(ReadJsonFile(proj / L"out_manifest.json"), "state") == "done");
    // remove the link (not its contents) before the folders go
    std::filesystem::remove(o / L"seq", ec);
    std::filesystem::remove_all(foreign, ec);
    std::filesystem::remove_all(temp, ec);
}

// M1: a face copied from another NPC (00002001.nif names NPC 00002000's tint) is renumbered with the tint of the NPC it names; the
// mesh is not required to name its own NPC's new tint, and the re-read still fails on any old tint of a moved NPC.
void TestSharedFace() {
    if (!skqe::nif::Built()) {  // the run patches FaceGen meshes
        SKIP_TEST("TestSharedFace skipped: NIF support not built");
        return;
    }
    auto temp = TestTemp() / L"skqeedit_eslify10_shared";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    E4Fixture(temp);
    auto data = temp / L"Data";
    {
        const uint32_t self = 0x01000000;
        Bytes kw = Join({Sub("EDID", Str("K")), Sub("CNAM", Bytes{0, 0, 0, 0})});
        Bytes npcs = Join({Rec("NPC_", 0, self | 0x2000, Sub("EDID", Str("NpcA"))), Rec("NPC_", 0, self | 0x2001, Sub("EDID", Str("NpcB")))});
        Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 4, 0x9000)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
        WriteBytes(data / L"Test.esp", Join({Rec("TES4", 0, 0, tes4), Group(Label("NPC_"), 0, npcs),
                                              Group(Label("KYWD"), 0, Join({Rec("KYWD", 0, self | 0x2002, kw), Rec("KYWD", 0, self | 0x2003, kw)}))}));
    }
    const std::string tintA = "textures\\actors\\character\\facegendata\\facetint\\test.esp\\00002000.dds";
    const auto geom = data / L"Meshes" / L"Actors" / L"Character" / L"FaceGenData" / L"FaceGeom" / L"Test.esp";
    PutBytes(geom / L"00002000.nif", eslify5::FaceMesh(tintA));
    PutBytes(geom / L"00002001.nif", eslify5::FaceMesh(tintA));  // B's face names A's tint
    const auto tintDir = data / L"Textures" / L"Actors" / L"Character" / L"FaceGenData" / L"FaceTint" / L"Test.esp";
    PutBytes(tintDir / L"00002000.dds", eslify5::B("tintA"));
    auto o = temp / L"out";
    int rc = 0;
    std::string out = E4RunBoth(E4Run(temp, o), &rc);
    if (rc != 0) printf("%s\n", out.c_str());
    CHECK(rc == 0 && out.find("re-read:") != std::string::npos);
    MapDocument md;
    std::string err;
    CHECK(ReadMapDocument((o / L"ESLification" / L"Test.esp.json").wstring(), &md, &err));
    uint32_t newA = 0, newB = 0;
    for (const auto& r : md.rows) {
        if (r.oldId == 0x2000) newA = r.newId;
        if (r.oldId == 0x2001) newB = r.newId;
    }
    CHECK(newA >= 0x800 && newB >= 0x800 && newA != newB);
    const auto face = o / L"Meshes" / L"Actors" / L"Character" / L"FaceGenData" / L"FaceGeom" / L"Test.esp";
    const std::string tintNewA = "textures\\actors\\character\\facegendata\\facetint\\test.esp\\" + eslify6::Id6(newA) + ".dds";
    auto strsB = eslify5::LowerStrings(ReadBytes(face / E4Widen(eslify6::Id6(newB) + ".nif")));
    CHECK(eslify5::Has(strsB, tintNewA) && !eslify5::Has(strsB, tintA));
    std::filesystem::remove_all(temp, ec);
}

// H1: which copy of a compacted master the game loads. patch refuses (and scan reports) a master whose out copy fits but Data holds another
// one that wins, a foreign build of the compaction, and a partly renumbered plugin.
void TestFitStates() {
    auto temp = TestTemp() / L"skqeedit_eslify10_fit";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    eslify8::Fixture(temp);
    auto data = temp / L"Data";
    auto o = temp / L"out";
    std::filesystem::create_directories(o / L"ESLification");
    int rc = 0;
    // 1. the compacted copy is in the out folder, the reinstalled original in Data: Data wins in the game
    std::filesystem::copy_file(data / L"TgtA.esp", o / L"TgtA.esp", ec);
    WriteBytes(data / L"TgtA.esp", EslifyPlugin(1.71f, true, {0x2000, 0x2001, 0x2002, 0x2003}));
    std::string out = E4RunBoth(eslify8::PatchArgs(temp, o, L"Stale.esp"), &rc);
    CHECK(rc == 2 && out.find("refused") != std::string::npos && out.find("overridden in Data") != std::string::npos);
    CHECK(!std::filesystem::exists(o / L"Stale.esp"));
    out = E4RunBoth(eslify8::ScanArgs(temp, (L"--out " + Q(o)).c_str()), &rc);
    CHECK(out.find("overridden in Data") != std::string::npos || out.find("Data holds another copy") != std::string::npos);
    // 2. a plugin renumbered by hand: some old IDs are still its records, some new IDs are not
    std::filesystem::remove(o / L"TgtA.esp", ec);
    WriteBytes(data / L"TgtA.esp", EslifyPlugin(1.71f, true, {0x2000, 0x801, 0x802, 0x803}, {}, 0x201));
    out = E4RunBoth(eslify8::PatchArgs(temp, o, L"Stale.esp"), &rc);
    CHECK(rc == 2 && out.find("refused") != std::string::npos && out.find("partly renumbered") != std::string::npos);
    CHECK(out.find("ANOMALOUS") == std::string::npos);
    CHECK(!std::filesystem::exists(o / L"Stale.esp"));
    out = E4RunBoth(eslify8::ScanArgs(temp, L""), &rc);
    CHECK(out.find("partly renumbered") != std::string::npos);
    std::filesystem::remove_all(temp, ec);
}

// H1 case 2: another author's compacted release of the plugin, numbered differently, "fits" a map by IDs but is not the file the map
// document records (size / CRC32) and its records at the new IDs have other types or EDIDs.
void TestForeignCompaction() {
    auto temp = TestTemp() / L"skqeedit_eslify10_foreign";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    eslify8::Fixture(temp);
    auto data = temp / L"Data";
    // the map document of the real compaction: the rows with their types and EDIDs, and the identity of the real file
    MapDocument md;
    md.plugin = "TgtA.esp";
    const char* types[] = {"NPC_", "INFO", "DIAL", "KYWD"};
    const char* edids[] = {"Npc", "Line", "Topic", "K"};
    for (int i = 0; i < 4; ++i) {
        MapRow r;
        r.oldId = 0x2000 + i;
        r.newId = 0x800 + i;
        r.type = types[i];
        r.editorId = edids[i];
        md.rows.push_back(r);
    }
    IdentityOf((data / L"TgtA.esp").wstring(), &md.compacted);
    std::string err;
    CHECK(WriteMapDocument((data / L"ESLification" / L"TgtA.esp").wstring(), md, &err));
    int rc = 0;
    // the real file: in effect
    std::string out = E4RunBoth(eslify8::ScanArgs(temp, L""), &rc);
    CHECK(out.find("replaced since") == std::string::npos);
    // a foreign build: the same IDs, other EDIDs
    {
        const uint32_t self = 0x01000000;
        Bytes kw = Join({Sub("EDID", Str("OtherK")), Sub("CNAM", Bytes{0, 0, 0, 0})});
        Bytes npc = Rec("NPC_", 0, self | 0x800, Join({Sub("EDID", Str("OtherNpc"))}));
        Bytes dial = Rec("DIAL", 0, self | 0x802, Join({Sub("EDID", Str("OtherTopic"))}));
        Bytes info = Rec("INFO", 0, self | 0x801, Join({Sub("EDID", Str("OtherLine"))}));
        Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 5, 0x1000)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
        WriteBytes(data / L"TgtA.esp", Join({Rec("TES4", 0x201, 0, tes4), Group(Label("NPC_"), 0, npc), Group(Label("DIAL"), 0, Join({dial, Group(self | 0x802, 7, info)})),
                                              Group(Label("KYWD"), 0, Join({Rec("KYWD", 0, self | 0x803, kw), Rec("KYWD", 0, self | 0x900, kw)}))}));
    }
    out = E4RunBoth(eslify8::PatchArgs(temp, temp / L"out", L"Stale.esp"), &rc);
    CHECK(rc == 2 && out.find("refused") != std::string::npos && out.find("replaced since eslification") != std::string::npos);
    out = E4RunBoth(eslify8::ScanArgs(temp, L""), &rc);
    CHECK(out.find("replaced since") != std::string::npos);
    std::filesystem::remove_all(temp, ec);
}

// H1 again, for records without an editor ID: the map document holds a content hash of each (a placed reference's base and position, a
// navmesh's start, else the subrecord layout); a foreign compaction that swaps same-type records no longer passes. Without a hash or an
// EDID the check says so.
void TestForeignCompactionNoEdid() {
    auto temp = TestTemp() / L"skqeedit_eslify10_foreign_hash";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    eslify8::Fixture(temp);
    auto data = temp / L"Data";
    std::string hash803;
    {
        std::string err;
        auto pl = Plugin::Open((data / L"TgtA.esp").wstring(), g_catalog, &err);
        CHECK(pl != nullptr);
        if (!pl) return;
        const Record* rec = pl->Find(0x01000803);
        CHECK(rec != nullptr);
        if (rec) hash803 = skqe::edit::RecordIdentityHash(*pl, *rec);
    }
    CHECK(hash803.size() == 8);
    auto writeDoc = [&](bool withHash) {
        MapDocument md;
        md.plugin = "TgtA.esp";
        for (int i = 0; i < 4; ++i) {
            MapRow r;
            r.oldId = 0x2000 + i;
            r.newId = 0x800 + i;
            r.type = i == 0 ? "NPC_" : i == 1 ? "INFO" : i == 2 ? "DIAL" : "KYWD";
            if (withHash && i == 3) r.hash = hash803;
            md.rows.push_back(r);
        }
        IdentityOf((data / L"TgtA.esp").wstring(), &md.compacted);
        std::string err;
        return WriteMapDocument((data / L"ESLification" / L"TgtA.esp").wstring(), md, &err);
    };
    const Bytes real = ReadBytes(data / L"TgtA.esp");
    auto foreign = [&] {
        // the same IDs and types; the keyword at 0x803 has another layout
        const uint32_t self = 0x01000000;
        Bytes kw = Join({Sub("EDID", Str("K")), Sub("CNAM", Bytes{0, 0, 0, 0}), Sub("FULL", Str("x"))});
        Bytes npc = Rec("NPC_", 0, self | 0x800, Join({Sub("EDID", Str("Npc"))}));
        Bytes dial = Rec("DIAL", 0, self | 0x802, Join({Sub("EDID", Str("Topic"))}));
        Bytes info = Rec("INFO", 0, self | 0x801, Join({Sub("EDID", Str("Line"))}));
        Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 5, 0x1000)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
        WriteBytes(data / L"TgtA.esp", Join({Rec("TES4", 0x201, 0, tes4), Group(Label("NPC_"), 0, npc), Group(Label("DIAL"), 0, Join({dial, Group(self | 0x802, 7, info)})),
                                              Group(Label("KYWD"), 0, Join({Rec("KYWD", 0, self | 0x803, kw), Rec("KYWD", 0, self | 0x900, kw)}))}));
    };
    int rc = 0;
    // with the hash: replaced
    CHECK(writeDoc(true));
    foreign();
    std::string out = E4RunBoth(eslify8::ScanArgs(temp, L""), &rc);
    CHECK(out.find("replaced since") != std::string::npos);
    // without: it passes, and the note says the identity is only checked by type
    WriteBytes(data / L"TgtA.esp", real);
    CHECK(writeDoc(false));
    foreign();
    out = E4RunBoth(eslify8::ScanArgs(temp, L""), &rc);
    CHECK(out.find("replaced since") == std::string::npos && out.find("identity is not checked beyond the record types") != std::string::npos);
    // a map document that does not read: not in effect, said
    PutText(data / L"ESLification" / L"TgtA.esp.json", "{ not json");
    out = E4RunBoth(eslify8::ScanArgs(temp, L""), &rc);
    CHECK(out.find("identity not checked") != std::string::npos);
    std::filesystem::remove_all(temp, ec);
}

// M6, M7 and the commit of a patch: --master patches one master at a time; a patch that changes while it is being renumbered is refused;
// a failed move rolls a patch's commit back.
void TestPatchCommit() {
    auto temp = TestTemp() / L"skqeedit_eslify10_patch";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    eslify8::Fixture(temp);
    auto data = temp / L"Data";
    auto o = temp / L"out";
    int rc = 0;
    // M7: the patch changes after it was read (the hook touches an out copy only: Data's file is never written)
    std::filesystem::create_directories(o / L"ESLification");
    std::filesystem::copy_file(data / L"Both.esp", o / L"Both.esp", std::filesystem::copy_options::overwrite_existing, ec);
    const auto dataTree = E4Tree(data);
    PutEnvW(L"SKQE_W_TEST_HOOKS", L"1");
    PutEnvW(L"SKQE_W_ESLIFY_PATCH_TOUCH", L"1");
    std::string out = E4RunBoth(eslify8::PatchArgs(temp, o, L"Both.esp"), &rc);
    PutEnvW(L"SKQE_W_ESLIFY_PATCH_TOUCH", L"");
    PutEnvW(L"SKQE_W_TEST_HOOKS", L"");
    CHECK(rc == 2 && out.find("changed while it was being renumbered") != std::string::npos);
    CHECK(E4Tree(data) == dataTree);
    std::filesystem::remove(o / L"Both.esp", ec);
    std::filesystem::remove_all(o, ec);
    // the same hook with Data's copy as the patch: inert, Data untouched
    PutEnvW(L"SKQE_W_TEST_HOOKS", L"1");
    PutEnvW(L"SKQE_W_ESLIFY_PATCH_TOUCH", L"1");
    out = E4RunBoth(eslify8::PatchArgs(temp, o, L"Both.esp", L"--dry-run"), &rc);
    PutEnvW(L"SKQE_W_ESLIFY_PATCH_TOUCH", L"");
    PutEnvW(L"SKQE_W_TEST_HOOKS", L"");
    CHECK(out.find("changed while it was being renumbered") == std::string::npos && E4Tree(data) == dataTree);
    std::filesystem::remove_all(o, ec);
    // M6: one master at a time
    out = E4RunBoth(eslify8::PatchArgs(temp, o, L"Both.esp", L"--master TgtA.esp"), &rc);
    if (rc != 0) printf("%s\n", out.c_str());
    CHECK(rc == 0 && std::filesystem::exists(o / L"Both.esp"));
    {
        Bytes got = ReadBytes(o / L"Both.esp");
        CHECK(eslify8::Contains32(got, 0x01000800u) && !eslify8::Contains32(got, 0x01002000u));  // TgtA renumbered
        CHECK(eslify8::Contains32(got, 0x02003000u));                                              // TgtB not yet
    }
    out = E4RunBoth(eslify8::PatchArgs(temp, o, L"Both.esp", L"--master TgtB.esp"), &rc);
    CHECK(rc == 0);
    {
        Bytes got = ReadBytes(o / L"Both.esp");
        CHECK(eslify8::Contains32(got, 0x02000800u) && !eslify8::Contains32(got, 0x02003000u) && eslify8::Contains32(got, 0x01000800u));
    }
    out = E4RunBoth(eslify8::PatchArgs(temp, o, L"Both.esp", L"--master Nope.esp"), &rc);
    CHECK(rc == 2 && out.find("does not name that master") != std::string::npos);
    // a failed move rolls the commit back: the copy in the out folder is as it was
    eslify8::Fixture(temp);
    std::filesystem::remove_all(o, ec);
    std::filesystem::create_directories(o / L"ESLification");
    std::filesystem::copy_file(data / L"Both.esp", o / L"Both.esp", ec);
    const std::string before = ShaOf(o / L"Both.esp");
    PutEnvW(L"SKQE_W_TEST_HOOKS", L"1");
    PutEnvW(L"SKQE_W_ESLIFY_FAIL_MOVE", L"0");
    out = E4RunBoth(eslify8::PatchArgs(temp, o, L"Both.esp"), &rc);
    PutEnvW(L"SKQE_W_ESLIFY_FAIL_MOVE", L"");
    PutEnvW(L"SKQE_W_TEST_HOOKS", L"");
    CHECK(rc == 2 && out.find("rolled back") != std::string::npos);
    CHECK(ShaOf(o / L"Both.esp") == before);
    CHECK(StrAt(ReadJsonFile(E4Project(o, false, L"Both.esp") / L"out_manifest.json"), "state") == "rolled_back");
    // and the next patch is not blocked
    out = E4RunBoth(eslify8::PatchArgs(temp, o, L"Both.esp"), &rc);
    CHECK(rc == 0 && ShaOf(o / L"Both.esp") != before);
    std::filesystem::remove_all(temp, ec);
}

}  // namespace eslify10

void TestEslifySeq() {
    eslify10::TestSeqDifferences();
    eslify10::TestRunWritesSeq();
    eslify10::TestRunSeqOldFile();
    eslify10::TestRunNoStartGameQuest();
    eslify10::TestRunSeqLongPath();
    eslify10::TestHooksInert();
    eslify10::TestLockOtherError();
    eslify10::TestRecovery();
    eslify10::TestPlanInputs();
    eslify10::TestOptionValues();
    eslify10::TestCrossVolumeMove();
    eslify10::TestSharedFace();
    eslify10::TestFitStates();
    eslify10::TestForeignCompaction();
    eslify10::TestForeignCompactionNoEdid();
    eslify10::TestPatchCommit();
}
