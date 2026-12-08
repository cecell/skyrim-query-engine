// The safety guards on every system: nothing skqe-w writes may land in --data or in a game folder, whatever way the write is
// named (a link under the out folder that leads into --data, `<link>/..`, a /save into a subfolder of --data), a run lock is never
// made inside --data, and a message that names a path with non-ASCII letters is printed. Each case is an escape that worked on Linux
// before the guards read a path the way the kernel does (a Skyrim-relative path joined with backslashes was one file name, `..` after
// a link was taken lexically, the menu compared text with a backslash appended). On Windows the same cases pass as they always did.
// Included after test_pathsep.inc.

namespace guards {

using eslify5::PutText;
using eslify5::TextOf;

// A game-like folder: ...\Skyrim Special Edition\Data (the guard knows it by its name).
std::filesystem::path MakeGame(const std::filesystem::path& temp) {
    auto data = temp / L"game" / L"Skyrim Special Edition" / L"Data";
    std::filesystem::create_directories(data / L"sub");
    return data;
}

// A link under the out folder at a content folder (out\SKSE) that leads into --data: nothing is written there, nothing in Data changes.
void TestRunContentFolderLinkIntoData() {
    auto temp = TestTemp() / L"skqeedit_guards_content";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    E4Fixture(temp);
    auto data = temp / L"Data";
    PutText(data / L"SKSE" / L"Plugins" / L"SkyPatcher" / L"a.ini", "Test.esp|2003\r\nfrom=data\r\n");
    PutText(data / L"SKSE" / L"Plugins" / L"SkyPatcher" / L"b.ini", "Test.esp|2004\r\n");
    const auto before = E4Tree(data);
    int rc = 0;
    // The control: into a clean out folder the run writes the renumbered config (so it is the guard that stops the linked run).
    {
        auto clean = temp / L"out_clean";
        std::string out = E4RunBoth(E4Run(temp, clean), &rc);
        CHECK(rc == 0);
        CHECK(skqe::platform::Exists(clean / L"SKSE" / L"Plugins" / L"SkyPatcher" / L"a.ini"));
        CHECK(E4Tree(data) == before);
    }
    // a link at the content folder itself (out\SKSE), and one deeper (out\SKSE\Plugins, a real folder above it)
    for (int depth = 1; depth <= 2; ++depth) {
        auto o = temp / (L"out_link_" + std::to_wstring(depth));
        const std::filesystem::path rel = depth == 1 ? std::filesystem::path(L"SKSE") : std::filesystem::path(L"SKSE") / L"Plugins";
        std::filesystem::create_directories(o / L"ESLification");
        if (depth == 2) std::filesystem::create_directories(o / L"SKSE");
        const auto beforeLink = E4Tree(data);
        if (!MakeDirLink(o / rel, data / rel)) {
            SKIP_TEST("no folder link could be made: the content folder link test is not run");
            continue;
        }
        std::string out = E4RunBoth(E4Run(temp, o), &rc);
        if (rc != 2) printf("%s\n", out.c_str());
        CHECK(rc == 2 && out.find("inside Data") != std::string::npos);
        CHECK(E4Tree(data) == beforeLink);
    }
    std::filesystem::remove_all(temp, ec);
}

// out\ESLification is a link into --data: refused up front, naming --out; the run lock is never created (and deleted) in Data.
void TestRunLockNeverInData() {
    auto temp = TestTemp() / L"skqeedit_guards_lock";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    E4Fixture(temp);
    auto data = temp / L"Data";
    const auto before = E4Tree(data);
    auto o = temp / L"out";
    std::filesystem::create_directories(o);
    if (!MakeDirLink(o / L"ESLification", data)) {
        SKIP_TEST("no folder link could be made: the run lock test is not run");
        std::filesystem::remove_all(temp, ec);
        return;
    }
    // Data's modification time goes far back: a lock file made and deleted there would bring it forward again.
    std::filesystem::last_write_time(data, std::filesystem::file_time_type::clock::now() - std::chrono::hours(5), ec);
    const auto stamp = std::filesystem::last_write_time(data, ec);
    int rc = 0;
    for (const wchar_t* more : {L"", L"--dry-run"}) {
        std::string out = E4RunBoth(E4Run(temp, o, more), &rc);
        CHECK(rc == 2 && out.find("--out ") != std::string::npos && out.find("inside Data") != std::string::npos);
        CHECK(out.find("run.txt") == std::string::npos && out.find("lock file") == std::string::npos);  // refused before the lock and the project
        CHECK(std::filesystem::last_write_time(data, ec) == stamp);
        CHECK(E4Tree(data) == before);
        CHECK(!skqe::platform::Exists(data / L"run.lock") && !skqe::platform::Exists(data / L"projects"));
    }
    std::filesystem::remove_all(temp, ec);
}

// `<link>/..` is the parent of what the link points to, not the link's own parent: every output a command writes is guarded by the
// path the kernel opens. safe\link leads into a game Data folder's subfolder; safe\link\..\x is the game's Data folder.
void TestOutputThroughLinkDotDot() {
    auto temp = TestTemp() / L"skqeedit_guards_dotdot";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    E4Fixture(temp);
    auto game = MakeGame(temp);
    auto safe = temp / L"safe";
    std::filesystem::create_directories(safe);
    if (!MakeDirLink(safe / L"link", game / L"sub")) {
        SKIP_TEST("no folder link could be made: the link/.. test is not run");
        std::filesystem::remove_all(temp, ec);
        return;
    }
    const auto plugin = temp / L"x.esp";
    WriteBytes(plugin, pathsep::Target());
    const auto before = E4Tree(temp / L"game");
    const auto noDotDot = std::filesystem::path(safe / L"link" / L"..");
    int rc = 0;
    // The controls: straight into Data, and through the link without `..`, are refused.
    std::string out = E4RunBoth(L"roundtrip " + Q(plugin) + L" --csv " + Q(game / L"direct.csv"), &rc);
    CHECK(rc == 2 && out.find("refused") != std::string::npos && !std::filesystem::exists(game / L"direct.csv"));
    out = E4RunBoth(L"roundtrip " + Q(plugin) + L" --csv " + Q(safe / L"link" / L"viaLink.csv"), &rc);
    CHECK(rc == 2 && out.find("refused") != std::string::npos && !std::filesystem::exists(game / L"sub" / L"viaLink.csv"));
    // Through `link/..`: Linux refuses (the path is Data's); Windows folds `..` away before the kernel sees it (the file goes beside the link).
    out = E4RunBoth(L"roundtrip " + Q(plugin) + L" --csv " + Q(noDotDot / L"dotdot.csv"), &rc);
    CHECK(!std::filesystem::exists(game / L"dotdot.csv"));
    if (skqe::platform::kSep == L'/') CHECK(rc == 2 && out.find("refused") != std::string::npos);
    out = E4RunBoth(L"generate-seq " + Q(plugin) + L" --out-dir " + Q(noDotDot), &rc);
    CHECK(!std::filesystem::exists(game / L"seq") && !std::filesystem::exists(game / L"Test.seq"));
    out = E4RunBoth(L"generate-seq " + Q(plugin) + L" --out " + Q(noDotDot / L"Test.seq"), &rc);
    CHECK(!std::filesystem::exists(game / L"Test.seq"));
    out = E4RunBoth(L"eslify scan --data " + Q(temp / L"Data") + L" --report " + Q(noDotDot / L"scan_report.txt") + L" --no-scripts", &rc);
    CHECK(!std::filesystem::exists(game / L"scan_report.txt"));
    out = E4RunBoth(L"navmesh-report " + Q(plugin) + L" --out " + Q(noDotDot / L"nav.txt"), &rc);
    CHECK(!std::filesystem::exists(game / L"nav.txt"));
    out = E4RunBoth(L"strings decompile " + Q(plugin) + L" --out " + Q(noDotDot / L"strings.json"), &rc);
    CHECK(!std::filesystem::exists(game / L"strings.json"));
    // eslify run: the out folder itself is `link/..`.
    out = E4RunBoth(E4Run(temp, noDotDot), &rc);
    if (skqe::platform::kSep == L'/') CHECK(rc == 2);
    CHECK(!std::filesystem::exists(game / L"ESLification") && !std::filesystem::exists(game / L"Test.esp"));
    CHECK(E4Tree(temp / L"game") == before);
    std::filesystem::remove_all(temp, ec);
}

// The edit menu: /save into --data or any folder below it is refused (the rule for a --data that is not itself a game folder); a folder
// that only starts with the same letters is not inside it; a link into it, and `<link>/..`, are refused too.
void TestMenuSaveInsideDataSubfolder() {
    auto temp = MenuTemp(L"menu_save_datasub");
    const auto in = temp / L"in" / L"Test.esp";
    std::filesystem::create_directories(in.parent_path());
    WriteBytes(in, FlagPlugin());
    const auto data = temp / L"Data";
    std::filesystem::create_directories(data / L"sub" / L"deeper");
    std::filesystem::create_directories(temp / L"Data2");
    std::filesystem::create_directories(temp / L"safe");
    const bool linked = MakeDirLink(temp / L"safe" / L"link", data / L"sub");
    const int n = MenuNumber(in, "Test.esp:000800", "ACBS.Level");
    const auto ok = temp / L"Data2" / L"ok.esp";
    std::string script = Line(n) + "5\n";
    for (const auto& f : {data / L"copy1.esp", data / L"sub" / L"copy2.esp", data / L"sub" / L"deeper" / L"copy3.esp"}) script += "/save " + Line(f);
    if (linked) {
        script += "/save " + Line(temp / L"safe" / L"link" / L"copy4.esp");
        script += "/save " + Line(temp / L"safe" / L"link" / L".." / L"copy5.esp");
    }
    script += "/save " + Line(ok) + "/exit\n";
    MenuRun r = RunPerson(L"edit " + Q(in) + L" --form Test.esp:000800 --data " + Q(data), script);
    CHECK(r.code == 0);
    CHECK(!std::filesystem::exists(data / L"copy1.esp"));
    CHECK(!std::filesystem::exists(data / L"sub" / L"copy2.esp"));
    CHECK(!std::filesystem::exists(data / L"sub" / L"deeper" / L"copy3.esp"));
    if (linked) {
        CHECK(!std::filesystem::exists(data / L"sub" / L"copy4.esp"));
        CHECK(!std::filesystem::exists(data / L"copy5.esp") && !std::filesystem::exists(data / L"sub" / L"copy5.esp"));
    } else {
        SKIP_TEST("no folder link could be made: the menu's link cases are not run");
    }
    CHECK(Has(r.out, "inside the --data folder"));
    CHECK(std::filesystem::exists(ok));  // (Data2 starts like Data but is not inside it)
    CHECK(BytesOf(ReadBytes(ok), 0x01000800, "ACBS").size() >= 10);
}

// A message that names a path with letters beyond ASCII is printed whole (in the C locale glibc drops the whole line), in the console
// text and in what the run says.
void TestNonAsciiPathMessages() {
    if (skqe::platform::kSep == L'\\') {
        SKIP_TEST("the console text of a non-ASCII path is read by the Windows console code page tests, not here");
        return;
    }
    auto temp = TestTemp() / L"skqeedit_guards_utf8";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    std::filesystem::create_directories(temp);
    const std::string cafe = "Caf\xC3\xA9";
    const std::wstring wcafe = skqe::platform::FromUtf8(cafe);
    int rc = 0;
    // an input that cannot be opened: the message names it
    std::string out = E4RunBoth(L"generate-seq " + Q(temp / wcafe / L"x.esp") + L" --out-dir " + Q(temp / L"o"), &rc);
    CHECK(rc == 2 && out.find("cannot open file") != std::string::npos && out.find(cafe) != std::string::npos);
    // an unknown option: the same
    out = E4RunBoth(L"generate-seq --" + wcafe, &rc);
    CHECK(rc == 2 && out.find("unknown option --" + cafe) != std::string::npos);
    // a run into an out folder with such a name: its lines name it, and so does the run's own log
    E4Fixture(temp);
    const auto o = temp / (L"out_" + wcafe);
    out = E4RunBoth(E4Run(temp, o), &rc);
    CHECK(rc == 0 && out.find("RESULT: PASSED") != std::string::npos && out.find("out_" + cafe) != std::string::npos);
    const auto proj = E4Project(o, false);
    CHECK(!proj.empty());
    std::filesystem::remove_all(temp, ec);
}

// The run lock: a lock file that is no file (a folder in its place) is another failure than "another run holds it"; two takers never both
// hold it, also while one lets go (the file is deleted while still held); it names the process that holds it (Linux can read it).
void TestRunLockMechanism() {
    auto temp = TestTemp() / L"skqeedit_guards_lockfile";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    std::filesystem::create_directories(temp);
    namespace pl = skqe::platform;
    const auto lock = temp / L"run.lock";
    {
        pl::FileLock a, b;
        CHECK(a.LockTemporary(lock, "eslify run, process 1\r\n"));
        CHECK(!b.LockTemporary(lock, "x") && b.Held());  // held by a: said so
        if (pl::kSep == L'/') {
            std::vector<uint8_t> text;
            CHECK(pl::ReadWholeFile(lock, &text) && std::string(text.begin(), text.end()) == "eslify run, process 1\r\n");
        }
        a.Unlock();
        CHECK(!pl::Exists(lock));  // a temporary lock goes with the lock
        CHECK(b.LockTemporary(lock, "y"));
    }
    CHECK(!pl::Exists(lock));
    // not held, cannot be made: the error is the system's, captured at the failing call (a missing folder; a folder in the file's place)
    {
        pl::FileLock c;
        CHECK(!c.LockTemporary(temp / L"missing" / L"run.lock", "x") && !c.Held() && pl::ErrorIsNotFound(c.Error()));
        std::filesystem::create_directories(lock);
        pl::FileLock d;
        CHECK(!d.LockTemporary(lock, "x") && !d.Held() && d.Error() != 0);
        std::filesystem::remove(lock, ec);
    }
    // never two holders: threads take, hold for a moment and let go, over and over
    {
        std::atomic<int> holders{0}, most{0}, taken{0};
        auto work = [&]() {
            for (int i = 0; i < 400; ++i) {
                pl::FileLock l;
                if (!l.LockTemporary(lock, "z")) continue;
                const int now = ++holders;
                int seen = most.load();
                while (now > seen && !most.compare_exchange_weak(seen, now)) {
                }
                ++taken;
                --holders;
                l.Unlock();
            }
        };
        std::vector<std::thread> pool;
        for (int t = 0; t < 4; ++t) pool.emplace_back(work);
        for (auto& t : pool) t.join();
        CHECK(most.load() == 1 && taken.load() > 0);
        CHECK(!pl::Exists(lock));
    }
    // a run lock file that is a folder: the run says it cannot take the lock (not "another run is using it")
    {
        E4Fixture(temp);
        auto o = temp / L"out";
        std::filesystem::create_directories(o / L"ESLification" / L"run.lock");
        int rc = 0;
        std::string out = E4RunBoth(E4Run(temp, o), &rc);
        CHECK(rc == 2 && out.find("cannot take the lock file") != std::string::npos && out.find("another eslify run") == std::string::npos);
    }
    std::filesystem::remove_all(temp, ec);
}

// An option that names a FOLDER is guarded as the folder: a game Data folder itself, a subfolder of it and a link into it are all refused for
// navmesh-report --out, patch-decisions --csv-dir, bashed-patch compare --out and the journal folder (--journal); nothing is written there.
// (The guard used to look at the option's parent only, so a Data folder known by its name passed.)
void TestFolderOptionsGuarded() {
    auto temp = TestTemp() / L"skqeedit_guards_folders";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    std::filesystem::create_directories(temp);
    auto game = MakeGame(temp);
    auto safe = temp / L"safe";
    std::filesystem::create_directories(safe);
    const bool linked = MakeDirLink(safe / L"link", game);
    if (!linked) SKIP_TEST("no folder link could be made: the link case of the folder options is not run");
    const auto plugin = temp / L"x.esp";
    WriteBytes(plugin, pathsep::Target());
    WriteText(temp / L"in.json", "{}");
    std::vector<std::filesystem::path> folders = {game, game / L"sub", game / L"newfolder"};
    if (linked) {
        folders.push_back(safe / L"link");
        folders.push_back(safe / L"link" / L"sub");
    }
    for (const auto& folder : folders) {
        const auto before = E4Tree(temp / L"game");
        int rc = 0;
        std::string out = E4RunBoth(L"navmesh-report " + Q(plugin) + L" --out " + Q(folder), &rc);
        CHECK(rc == 2 && out.find("refused") != std::string::npos);
        out = E4RunBoth(L"patch-decisions " + Q(plugin) + L" --data " + Q(temp) + L" --db " + Q(temp / L"d.db") + L" --csv-dir " + Q(folder), &rc);
        CHECK(rc == 2 && out.find("refused") != std::string::npos);
        out = E4RunBoth(L"bashed-patch compare --input " + Q(temp / L"in.json") + L" --patch " + Q(plugin) + L" --data " + Q(temp) + L" --out " + Q(folder), &rc);
        CHECK(rc == 2 && out.find("refused") != std::string::npos);
        // the journal folder: the save goes through, the journal is not written there (and says so)
        out = E4RunBoth(L"new-plugin " + Q(temp / L"n.esp") + L" --overwrite --journal " + Q(folder), &rc);
        CHECK(out.find("journal was not written") != std::string::npos || out.find("--journal: never writes") != std::string::npos);
        CHECK(E4Tree(temp / L"game") == before);
        CHECK(!std::filesystem::exists(game / L"newfolder"));
        std::filesystem::remove(temp / L"n.esp", ec);
    }
    // the same options into a folder that is no game folder still work (the guard is not a blanket refusal)
    {
        int rc = 0;
        std::string out = E4RunBoth(L"navmesh-report " + Q(plugin) + L" --out " + Q(temp / L"report"), &rc);
        CHECK(rc == 0 && std::filesystem::exists(temp / L"report"));
    }
    std::filesystem::remove_all(temp, ec);
}

}  // namespace guards

void TestGuards() {
    guards::TestRunContentFolderLinkIntoData();
    guards::TestRunLockNeverInData();
    guards::TestOutputThroughLinkDotDot();
    guards::TestMenuSaveInsideDataSubfolder();
    guards::TestNonAsciiPathMessages();
    guards::TestRunLockMechanism();
    guards::TestFolderOptionsGuarded();
}
