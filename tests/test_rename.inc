// The rename skqeedit -> skqe-w: the environment variables SKQE_W_* with the old SKQEEDIT_* names as aliases, the default journal
// folder and its fallback to the old one, an old journal that still reads, and the program's own text. Included by test_edit.cpp
// after the journal tests.

namespace rename_tests {

std::wstring EnvOf(const wchar_t* name) {
    const wchar_t* v = GetEnvW(name);
    return v ? std::wstring(v) : std::wstring();
}

// Sets (or, with an empty value, removes) an environment variable and puts the old value back when it goes out of scope.
struct EnvGuard {
    std::wstring name, old;
    bool had;
    EnvGuard(const wchar_t* n, const wchar_t* v) : name(n), old(EnvOf(n)), had(!old.empty()) { PutEnvW(n, v && *v ? v : nullptr); }
    ~EnvGuard() { PutEnvW(name.c_str(), had ? old.c_str() : nullptr); }
};

void TestEnvAlias() {
    JournalSettings& cfg = JournalConfig();
    const std::wstring savedFolder = cfg.folder;
    cfg.folder.clear();
    {   // the old name still works
        EnvGuard a(L"SKQE_W_JOURNAL", L""), b(L"SKQEEDIT_JOURNAL", L"/old_journal");
        CHECK(JournalFolder() == L"/old_journal");
    }
    {   // the new name works
        EnvGuard a(L"SKQE_W_JOURNAL", L"/new_journal"), b(L"SKQEEDIT_JOURNAL", L"");
        CHECK(JournalFolder() == L"/new_journal");
    }
    {   // both set: the new name wins
        EnvGuard a(L"SKQE_W_JOURNAL", L"/new_journal"), b(L"SKQEEDIT_JOURNAL", L"/old_journal");
        CHECK(JournalFolder() == L"/new_journal");
    }
    {   // the helper itself, for another variable
        EnvGuard a(L"SKQE_W_JOURNAL_RECORDS", L""), b(L"SKQEEDIT_JOURNAL_RECORDS", L"7");
        std::wstring v;
        CHECK(skqe::edit::SkqeWEnv("SKQE_W_JOURNAL_RECORDS", &v) && v == L"7");
        EnvGuard c(L"SKQE_W_JOURNAL_RECORDS", L"9");
        CHECK(skqe::edit::SkqeWEnv("SKQE_W_JOURNAL_RECORDS", &v) && v == L"9");
    }
    cfg.folder = savedFolder;
}

void TestJournalFolderFallback() {
    namespace fs = std::filesystem;
    JournalSettings& cfg = JournalConfig();
    const std::wstring savedFolder = cfg.folder;
    cfg.folder.clear();
    const fs::path root = TestTemp() / L"skqeedit_rename_appdata";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root);
    // (LOCALAPPDATA on Windows, XDG_DATA_HOME on Linux: where the per-user data lives)
    EnvGuard a(L"SKQE_W_JOURNAL", L""), b(L"SKQEEDIT_JOURNAL", L""), c(L"LOCALAPPDATA", root.wstring().c_str()), d(L"XDG_DATA_HOME", root.wstring().c_str());
    // neither folder: the new name
    CHECK(fs::path(JournalFolder()) == root / L"skqe-w" / L"journal");
    // only the old folder: it is used as it is (nothing is moved)
    fs::create_directories(root / L"skqeedit" / L"journal");
    CHECK(fs::path(JournalFolder()) == root / L"skqeedit" / L"journal");
    CHECK(fs::exists(root / L"skqeedit" / L"journal") && !fs::exists(root / L"skqe-w"));
    // both: the new one
    fs::create_directories(root / L"skqe-w" / L"journal");
    CHECK(fs::path(JournalFolder()) == root / L"skqe-w" / L"journal");
#ifndef _WIN32
    // Linux: %LOCALAPPDATA% is no folder of this system (a Windows-style value inherited through WSLENV, Wine or Proton): the journal goes
    // under $XDG_DATA_HOME, and nothing is made in the current folder under that text.
    {
        EnvGuard w(L"LOCALAPPDATA", L"C:\\Users\\x\\AppData\\Local");
        CHECK(fs::path(JournalFolder()) == root / L"skqe-w" / L"journal");
    }
#endif
    fs::remove_all(root, ec);
    cfg.folder = savedFolder;
}

// A journal written under the old name (its tool-version key is "skqeedit") reads and rolls back as before.
void TestOldJournalReads() {
    using namespace jn;
    namespace fs = std::filesystem;
    Bytes in = SamplePlugin();
    auto dir = Folder("rename_oldjournal");
    Saved s = Apply(in, {R"({"op":"set","form":"Test.esp:000800","field":"EDID","value":"Renamed"})"}, dir);
    CHECK(s.ok && s.out != in);
    // the key a group carries now, and the old one put back into every journal file
    int rewritten = 0;
    for (const auto& e : fs::directory_iterator(JournalOf(dir))) {
        if (e.path().extension() != L".jsonl") continue;
        std::ifstream f(e.path(), std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        f.close();
        CHECK(text.find("\"skqe_w\"") != std::string::npos && text.find("\"skqeedit\"") == std::string::npos);
        for (size_t at = 0; (at = text.find("\"skqe_w\"", at)) != std::string::npos; ++rewritten) text.replace(at, 8, "\"skqeedit\"");
        std::ofstream o(e.path(), std::ios::binary | std::ios::trunc);
        o << text;
    }
    CHECK(rewritten >= 1);
    CHECK(Count(dir, {}) >= 1);
    bool ok = false;
    CHECK(RolledBack(dir, {}, s.out, &ok) == in && ok);
}

// The program says skqe-w: --version, the usage and the log help, the ops text; not skqeedit.
void TestProgramName() {
    const std::string ver = RunSkqeedit(L"--version");
    if (ver.empty()) {
        printf("FAILED: skqe-w not found next to the tests\n");
        ++g_failed;
        return;
    }
    CHECK(ver.rfind("skqe-w ", 0) == 0);
    for (const wchar_t* args : {L"help", L"log --help", L"ops"}) {
        const std::string t = RunSkqeedit(args);
        CHECK(!t.empty());
        std::string low = t;
        for (char& ch : low) ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
        if (low.find("skqeedit") != std::string::npos) printf("  the old name is in the output of: %ls\n", args);
        CHECK(low.find("skqeedit") == std::string::npos);
        CHECK(t.find("skqe-w") != std::string::npos || std::wstring(args) == L"ops");
    }
}

}  // namespace rename_tests

void RunRenameTests() {
    rename_tests::TestEnvAlias();
    rename_tests::TestJournalFolderFallback();
    rename_tests::TestOldJournalReads();
    rename_tests::TestProgramName();
}
