// Snapshots: standard file names and the stamp, the settings file (--settings, keys, precedence), the stats file of diagnostic
// mode, and pruning the output folder. Everything runs on temp folders, with SKQE_SETTINGS_DIR / --settings pointing at temp
// files: never the real settings.json or a real output folder. Pruning runs through a fake recycle function, so the real
// Recycle Bin is never touched. Included by test_skqe.cpp after the byte builders (Bytes, Header, Group, Weapon).
#include <algorithm>

#include "settings.h"
#include "side_files.h"
#include "snapshot.h"

namespace snaptest {

namespace fs = std::filesystem;

struct ScopedEnv {
    std::wstring name, old;
    bool had = false;
    ScopedEnv(const wchar_t* n, const std::wstring& value, bool set = true) : name(n) {
        const std::string n8 = skqe::platform::ToUtf8(n);
        had = skqe::platform::GetEnv(n8.c_str(), &old);
        skqe::platform::SetEnv(n8.c_str(), set ? value : std::wstring());
    }
    ~ScopedEnv() { skqe::platform::SetEnv(skqe::platform::ToUtf8(name).c_str(), had ? old : std::wstring()); }
};

std::string ReadAll(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

void Touch(const fs::path& p, size_t bytes) {
    std::ofstream f(p, std::ios::binary);
    f << std::string(bytes, 'x');
}

bool Has(const std::string& text, const std::string& what) { return text.find(what) != std::string::npos; }

std::wstring Q(const fs::path& p) { return L"\"" + p.wstring() + L"\""; }

// ---------------------------------------------------------------- names, stamps

void TestNames() {
    CHECK(skqe::IsValidStamp("2026-11-23_141500"));
    CHECK(skqe::IsValidStamp("2000-01-01_000000"));
    CHECK(!skqe::IsValidStamp("2026-11-23_14150"));      // short
    CHECK(!skqe::IsValidStamp("2026-11-23-141500"));     // wrong separator
    CHECK(!skqe::IsValidStamp("2026-13-23_141500"));     // month
    CHECK(!skqe::IsValidStamp("2026-11-32_141500"));     // day
    CHECK(!skqe::IsValidStamp("2026-11-23_241500"));     // hour
    CHECK(!skqe::IsValidStamp("2026-11-23_146000"));     // minute
    CHECK(!skqe::IsValidStamp("2026-11-23_141560"));     // second
    CHECK(!skqe::IsValidStamp("2026-11-23_14150x"));
    CHECK(!skqe::IsValidStamp(""));
    CHECK(skqe::IsValidStamp(skqe::NowStamp()));

    CHECK(skqe::SanitizeDesc("Before Patch") == "before-patch");
    CHECK(skqe::SanitizeDesc("  A   B!! ") == "a-b");
    CHECK(skqe::SanitizeDesc("v1.2_final") == "v12final");    // anything outside [a-z0-9-] is dropped
    CHECK(skqe::SanitizeDesc("\xC3\x84\xC3\x96") == "");       // non-ASCII is dropped
    CHECK(skqe::SanitizeDesc("---x---") == "x");
    CHECK(skqe::SanitizeDesc("") == "");
    const std::string longDesc = skqe::SanitizeDesc(std::string(30, 'a') + " " + std::string(30, 'b'));
    CHECK(longDesc.size() == 40 && longDesc.substr(0, 30) == std::string(30, 'a') && longDesc[30] == '-');
    CHECK(skqe::SanitizeDesc(std::string(39, 'a') + " zzz") == std::string(39, 'a'));  // cut at 40 leaves a '-': trimmed

    CHECK(skqe::SnapshotFileName("2026-11-23_141500", "plugin", "") == L"2026-11-23_141500_plugin.db");
    CHECK(skqe::SnapshotFileName("2026-11-23_141500", "assets", "before-patch") == L"2026-11-23_141500_assets_before-patch.db");

    skqe::ParsedName pn;
    CHECK(skqe::ParseSnapshotName(L"2026-11-23_141500_plugin.db", &pn) && pn.stamp == "2026-11-23_141500" && pn.kind == "plugin" && pn.desc.empty() && pn.ext == "db");
    CHECK(skqe::ParseSnapshotName(L"2026-11-23_141500_assets_x-1.txt", &pn) && pn.kind == "assets" && pn.desc == "x-1" && pn.ext == "txt");
    CHECK(!skqe::ParseSnapshotName(L"2026-11-23_141500_other.db", nullptr));
    CHECK(!skqe::ParseSnapshotName(L"2026-11-23_141500_plugin.db.building", nullptr));
    CHECK(!skqe::ParseSnapshotName(L"2026-11-23_141500_plugin_Up.db", nullptr));
    CHECK(!skqe::ParseSnapshotName(L"2026-11-23_141500_plugin_.db", nullptr));
    CHECK(!skqe::ParseSnapshotName(L"2026-13-23_141500_plugin.db", nullptr));
    CHECK(!skqe::ParseSnapshotName(L"skyrim.db", nullptr));
    CHECK(!skqe::ParseSnapshotName(L"notes.txt", nullptr));

    CHECK(skqe::StatsPath(L"C:\\x\\2026-11-23_141500_plugin.db") == L"C:\\x\\2026-11-23_141500_plugin.txt");
    CHECK(skqe::StatsPath(L"C:\\x\\a.txt") == L"C:\\x\\a.stats.txt");  // never the database itself
    CHECK(skqe::StatsPath(L"C:\\x\\a") == L"C:\\x\\a.txt");
    // Finding 10d: the same file in another case is still the database itself.
    CHECK(skqe::StatsPath(L"C:\\x\\a.TXT") == L"C:\\x\\a.stats.txt" && skqe::StatsPath(L"C:\\x\\A.Txt") == L"C:\\x\\A.stats.txt");
}

void TestStampSource() {
    std::string stamp, err;
    ScopedEnv none(L"SKQE_BUILD_STAMP", L"", false);
    CHECK(skqe::ResolveStamp("", &stamp, &err) && skqe::IsValidStamp(stamp));  // now
    CHECK(skqe::ResolveStamp("2026-01-02_030405", &stamp, &err) && stamp == "2026-01-02_030405");
    CHECK(!skqe::ResolveStamp("yesterday", &stamp, &err) && err.find("--stamp") != std::string::npos);
    {
        ScopedEnv env(L"SKQE_BUILD_STAMP", L"2026-05-06_070809");
        CHECK(skqe::ResolveStamp("", &stamp, &err) && stamp == "2026-05-06_070809");
        CHECK(skqe::ResolveStamp("2026-01-02_030405", &stamp, &err) && stamp == "2026-01-02_030405");  // the flag wins
    }
    {
        ScopedEnv env(L"SKQE_BUILD_STAMP", L"nonsense");
        CHECK(!skqe::ResolveStamp("", &stamp, &err) && err.find("SKQE_BUILD_STAMP") != std::string::npos);
    }
}

void TestOutPath(const fs::path& tmp) {
    const fs::path dir = tmp / "outpath";
    tfs::create_directories(dir);
    const std::string stamp = "2026-01-02_030405";
    std::wstring path;
    bool standard = false;
    std::string err;
    // Omitted: the output.dir folder (created), a standard name.
    CHECK(skqe::ResolveOutPath(L"", (dir / "newdir").wstring(), "plugin", stamp, "", &path, &standard, &err));
    CHECK(standard && path == (dir / "newdir" / L"2026-01-02_030405_plugin.db").wstring() && tfs::is_directory(dir / "newdir"));
    // A folder: the same inside it.
    tfs::create_directories(dir / "existing");
    CHECK(skqe::ResolveOutPath((dir / "existing").wstring(), L"", "assets", stamp, "pre", &path, &standard, &err));
    CHECK(standard && path == (dir / "existing" / L"2026-01-02_030405_assets_pre.db").wstring());
    // A folder beats output.dir.
    CHECK(skqe::ResolveOutPath((dir / "existing").wstring(), (dir / "newdir").wstring(), "assets", stamp, "", &path, &standard, &err));
    CHECK(path == (dir / "existing" / L"2026-01-02_030405_assets.db").wstring());
    // A file path (not there yet, or there): as given, as before; output.dir is not used.
    CHECK(skqe::ResolveOutPath((dir / "x.db").wstring(), (dir / "newdir").wstring(), "plugin", stamp, "d", &path, &standard, &err));
    CHECK(!standard && path == (dir / "x.db").wstring());
    Touch(dir / "there.db", 3);
    CHECK(skqe::ResolveOutPath((dir / "there.db").wstring(), L"", "plugin", stamp, "", &path, &standard, &err));
    CHECK(!standard && path == (dir / "there.db").wstring());
    // Neither: no path (the caller says what is missing).
    CHECK(skqe::ResolveOutPath(L"", L"", "plugin", stamp, "", &path, &standard, &err));
    CHECK(path.empty() && !standard);
}

// ---------------------------------------------------------------- settings

void TestSettingsFile(const fs::path& tmp) {
    const fs::path home = tmp / "settings_home";
    tfs::create_directories(home);
    ScopedEnv dirEnv(L"SKQE_SETTINGS_DIR", home.wstring());
    skqe::SetSettingsFileOverride(L"");
    CHECK(!skqe::SettingsFileOverridden());
    CHECK(skqe::SettingsFile() == (home / "settings.json").wstring());

    std::string err;
    CHECK(skqe::SetSetting("output.dir", "D:\\snapshots", &err));
    CHECK(tfs::exists(home / "settings.json"));

    // --settings: another file, in a folder that does not exist yet; the default file is neither read nor written.
    const fs::path other = tmp / "elsewhere" / "deep" / "mine.json";
    skqe::SetSettingsFileOverride(other.wstring());
    CHECK(skqe::SettingsFileOverridden() && skqe::SettingsFile() == other.wstring());
    CHECK(skqe::GetSetting("output.dir").empty());
    CHECK(skqe::SetSetting("output.dir", "E:\\other", &err) && skqe::GetSetting("output.dir") == "E:\\other");
    CHECK(tfs::exists(other));
    CHECK(ReadAll(home / "settings.json").find("D:") != std::string::npos && ReadAll(home / "settings.json").find("E:") == std::string::npos);
    CHECK(skqe::SetSetting("diagnostic", "on", &err) && skqe::DiagnosticSetting());
    CHECK(skqe::SetSetting("output.max_gb", "0.5", &err) && skqe::OutputMaxBytes() == 536870912);
    CHECK(skqe::SetSetting("output.max_gb", "300", &err) && skqe::OutputMaxBytes() == 300ll * 1024 * 1024 * 1024);
    CHECK(skqe::SetSetting("output.max_gb", "0", &err) && skqe::OutputMaxBytes() == 0);
    CHECK(skqe::SetSetting("output.max_gb", "", &err) && skqe::GetSetting("output.max_gb").empty() && skqe::OutputMaxBytes() == 0);
    CHECK(skqe::AllSettings().size() == 2);
    // A relative override becomes absolute.
    skqe::SetSettingsFileOverride(L"rel.json");
#ifdef _WIN32
    CHECK(skqe::SettingsFile().size() > 8 && skqe::SettingsFile().find(L':') != std::wstring::npos);
#else
    CHECK(skqe::SettingsFile().size() > 8 && skqe::SettingsFile()[0] == L'/');
#endif
    skqe::SetSettingsFileOverride(L"");
    CHECK(skqe::GetSetting("output.dir") == "D:\\snapshots" && !skqe::DiagnosticSetting());

    // Finding 10c: numbers and booleans written by hand are read as their text.
    {
        const fs::path hand = tmp / "settings_hand.json";
        std::ofstream(hand, std::ios::binary) << "{\"output.max_gb\": 20, \"diagnostic\": true, \"build.threads\": 8, \"x.f\": 0.5, \"x.off\": false, \"x.n\": null, \"x.l\": [1], \"output.dir\": \"D:\\\\s\"}";
        skqe::SetSettingsFileOverride(hand.wstring());
        CHECK(skqe::GetSetting("output.max_gb") == "20" && skqe::OutputMaxBytes() == 20ll * 1024 * 1024 * 1024);
        CHECK(skqe::GetSetting("diagnostic") == "on" && skqe::DiagnosticSetting());
        CHECK(skqe::GetSetting("build.threads") == "8" && skqe::GetSetting("x.f") == "0.5" && skqe::GetSetting("x.off") == "off");
        CHECK(skqe::GetSetting("x.n").empty() && skqe::GetSetting("x.l").empty() && skqe::GetSetting("output.dir") == "D:\\s");
        CHECK(skqe::AllSettings().size() == 6);
        std::ofstream(hand, std::ios::binary) << "{\"diagnostic\": false}";
        CHECK(!skqe::DiagnosticSetting());
        std::ofstream(hand, std::ios::binary) << "{\"diagnostic\": \"true\"}";
        CHECK(skqe::DiagnosticSetting());
        skqe::SetSettingsFileOverride(L"");
    }

    // Values the known keys accept.
    CHECK(skqe::ValidateSetting("diagnostic", "on").empty() && skqe::ValidateSetting("diagnostic", "off").empty());
    CHECK(!skqe::ValidateSetting("diagnostic", "yes").empty());
    CHECK(skqe::ValidateSetting("build.threads", "16").empty() && !skqe::ValidateSetting("build.threads", "0").empty() &&
          !skqe::ValidateSetting("build.threads", "x").empty());
    CHECK(skqe::ValidateSetting("output.max_gb", "0.25").empty() && !skqe::ValidateSetting("output.max_gb", "-1").empty() &&
          !skqe::ValidateSetting("output.max_gb", "big").empty());
    CHECK(!skqe::ValidateSetting("build.manager", "steam").empty() && skqe::ValidateSetting("build.manager", "mo2").empty());
    CHECK(skqe::ValidateSetting("anything.else", "x").empty());
    bool hasAll = true;
    for (const char* k : {"output.dir", "output.max_gb", "diagnostic", "build.data", "build.load_order", "build.threads", "build.staging", "build.mo2", "build.profile"}) {
        bool found = false;
        for (const auto& s : skqe::KnownSettings()) found = found || std::string(s.key) == k;
        hasAll = hasAll && found;
    }
    CHECK(hasAll);
}

// ---------------------------------------------------------------- pruning (a fake recycle function)

void TestPrune(const fs::path& tmp) {
    // Three sets of three files (2100 bytes each), and a file that is no snapshot (50 bytes).
    const char* stamps[3] = {"2026-01-01_000000", "2026-01-02_000000", "2026-01-03_000000"};
    auto make = [&](const fs::path& dir) {
        std::error_code ec;
        tfs::remove_all(dir, ec);
        tfs::create_directories(dir / "sub");
        for (const char* s : stamps) {
            Touch(dir / (std::string(s) + "_plugin.db"), 1000);
            Touch(dir / (std::string(s) + "_assets.db"), 1000);
            Touch(dir / (std::string(s) + "_plugin.txt"), 100);
        }
        Touch(dir / "notes.txt", 50);
        Touch(dir / "sub" / "2026-01-01_000000_plugin.db", 10);  // a subfolder: counted, never removed
    };
    std::vector<std::wstring> seen;
    skqe::RecycleFn fake = [&](const std::wstring& path, std::string*) {
        seen.push_back(fs::path(path).filename().wstring());
        std::error_code ec;
        return tfs::remove(path, ec);
    };
    const int64_t total = 3 * 2100 + 50 + 10;  // 6360
    const fs::path dir = tmp / "prune";

    // Under the limit, no limit: nothing.
    make(dir);
    auto r = skqe::PruneSnapshots(dir.wstring(), total, stamps[2], fake);
    CHECK(r.moved.empty() && r.warning.empty() && r.folderBytesBefore == total);
    r = skqe::PruneSnapshots(dir.wstring(), 0, stamps[2], fake);
    CHECK(r.moved.empty() && seen.empty());

    // Over by a little: the oldest set goes, all three of its files; the others stay.
    r = skqe::PruneSnapshots(dir.wstring(), total - 1, stamps[2], fake);
    CHECK(r.moved.size() == 3 && r.setsMoved == 1 && r.warning.empty());
    CHECK(r.folderBytesAfter == total - 2100 && r.folderBytesBefore == total);
    CHECK(seen.size() == 3);
    for (const auto& n : seen) CHECK(n.rfind(L"2026-01-01_000000", 0) == 0);
    CHECK(!tfs::exists(dir / "2026-01-01_000000_plugin.db") && !tfs::exists(dir / "2026-01-01_000000_assets.db") && !tfs::exists(dir / "2026-01-01_000000_plugin.txt"));
    CHECK(tfs::exists(dir / "2026-01-02_000000_plugin.db") && tfs::exists(dir / "2026-01-03_000000_plugin.db"));
    CHECK(tfs::exists(dir / "notes.txt") && tfs::exists(dir / "sub" / "2026-01-01_000000_plugin.db"));

    // Oldest first, and it stops as soon as the folder fits.
    make(dir);
    seen.clear();
    r = skqe::PruneSnapshots(dir.wstring(), 2200, stamps[2], fake);  // needs both older sets gone: 6360 - 4200 = 2160
    CHECK(r.moved.size() == 6 && r.setsMoved == 2 && r.warning.empty() && r.folderBytesAfter == 2160);
    CHECK(seen.size() == 6 && seen[0].rfind(L"2026-01-01", 0) == 0 && seen[3].rfind(L"2026-01-02", 0) == 0);
    CHECK(tfs::exists(dir / "2026-01-03_000000_plugin.db"));

    // The set just written is never removed, however small the limit: a warning, the rest is gone.
    make(dir);
    seen.clear();
    r = skqe::PruneSnapshots(dir.wstring(), 1, stamps[2], fake);
    CHECK(r.moved.size() == 6 && !r.warning.empty());
    CHECK(tfs::exists(dir / "2026-01-03_000000_plugin.db") && tfs::exists(dir / "2026-01-03_000000_assets.db") && tfs::exists(dir / "2026-01-03_000000_plugin.txt"));
    CHECK(tfs::exists(dir / "notes.txt"));

    // The set being written need not be the newest: it is skipped wherever it stands.
    make(dir);
    seen.clear();
    r = skqe::PruneSnapshots(dir.wstring(), total - 1, stamps[0], fake);
    CHECK(r.moved.size() == 3 && seen[0].rfind(L"2026-01-02", 0) == 0);
    CHECK(tfs::exists(dir / "2026-01-01_000000_plugin.db") && !tfs::exists(dir / "2026-01-02_000000_plugin.db") && tfs::exists(dir / "2026-01-03_000000_plugin.db"));

    // A file the bin cannot take: a warning, pruning stops, nothing is deleted any other way.
    make(dir);
    int calls = 0;
    skqe::RecycleFn refuse = [&](const std::wstring&, std::string* why) {
        ++calls;
        *why = "it is bigger than the Recycle Bin allows";
        return false;
    };
    r = skqe::PruneSnapshots(dir.wstring(), 100, stamps[2], refuse);
    CHECK(calls == 1 && r.moved.empty() && r.warning.find("Recycle Bin") != std::string::npos);
    for (const char* s : stamps) CHECK(tfs::exists(dir / (std::string(s) + "_plugin.db")));
    // Failing in the middle of a set: what went before stays moved and is reported; the rest is untouched.
    make(dir);
    seen.clear();
    int n = 0;
    skqe::RecycleFn second = [&](const std::wstring& path, std::string* why) {
        if (++n == 2) {
            *why = "no";
            return false;
        }
        std::error_code ec;
        return tfs::remove(path, ec);
    };
    r = skqe::PruneSnapshots(dir.wstring(), 100, stamps[2], second);
    CHECK(r.moved.size() == 1 && !r.warning.empty() && n == 2);
    CHECK(tfs::exists(dir / "2026-01-02_000000_plugin.db"));

    // Names that are not snapshots are never touched, even over the limit.
    const fs::path odd = tmp / "prune_odd";
    std::error_code ec;
    tfs::remove_all(odd, ec);
    tfs::create_directories(odd);
    Touch(odd / "skyrim.db", 5000);
    Touch(odd / "2026-01-01_000000_plugin.db.building", 5000);
    Touch(odd / "2026-01-02_000000_plugin.db", 10);
    Touch(odd / "2025-12-31_000000_plugin.db", 10);
    seen.clear();
    r = skqe::PruneSnapshots(odd.wstring(), 100, "2026-01-09_000000", fake);
    CHECK(r.moved.size() == 1 && tfs::exists(odd / "skyrim.db") && tfs::exists(odd / "2026-01-01_000000_plugin.db.building"));
    CHECK(!tfs::exists(odd / "2025-12-31_000000_plugin.db") && tfs::exists(odd / "2026-01-02_000000_plugin.db"));  // the newest set stays
    CHECK(r.orphans.empty() && r.notPrunableBytes >= 10000);  // the fresh .building is not an orphan yet; both count as not prunable

    // Finding 4a: an older --stamp (a rebuild of an old set) than the sets in the folder: the newest set is not recycled.
    make(dir);
    seen.clear();
    r = skqe::PruneSnapshots(dir.wstring(), 100, "2026-01-01_000000", fake);  // the run's stamp is the oldest
    CHECK(tfs::exists(dir / "2026-01-01_000000_plugin.db") && tfs::exists(dir / "2026-01-03_000000_plugin.db") && !tfs::exists(dir / "2026-01-02_000000_plugin.db"));
    CHECK(r.moved.size() == 3 && !r.warning.empty());

    // Finding 4b: a non-standard --out inside the folder (and a stamp that no set has): it stays, and the newest standard set
    // is not a candidate either.
    make(dir);
    seen.clear();
    Touch(dir / "test.db", 4000);
    skqe::PruneOptions po;
    po.keepFile = (dir / "test.db").wstring();
    r = skqe::PruneSnapshots(dir.wstring(), 100, "2026-02-01_000000", fake, po);
    CHECK(tfs::exists(dir / "test.db") && tfs::exists(dir / "2026-01-03_000000_plugin.db") && tfs::exists(dir / "2026-01-03_000000_assets.db"));
    CHECK(!tfs::exists(dir / "2026-01-01_000000_plugin.db") && !tfs::exists(dir / "2026-01-02_000000_plugin.db") && r.moved.size() == 6);
    // A standard-named keepFile protects its own set, wherever it stands (case of the path does not matter).
    make(dir);
    seen.clear();
    po.keepFile = (dir / "2026-01-01_000000_plugin.db").wstring();
    r = skqe::PruneSnapshots(dir.wstring(), 100, "2026-02-01_000000", fake, po);
    CHECK(tfs::exists(dir / "2026-01-01_000000_plugin.db") && tfs::exists(dir / "2026-01-03_000000_plugin.db") && !tfs::exists(dir / "2026-01-02_000000_plugin.db"));

    // Finding 5: orphan temp files of a killed build. An old one (not held open) goes with its set; a fresh one stays.
    const fs::path orph = tmp / "prune_orphan";
    tfs::remove_all(orph, ec);
    tfs::create_directories(orph);
    auto age = [&](const fs::path& f, int hours) { tfs::last_write_time(f, fs::file_time_type::clock::now() - std::chrono::hours(hours)); };
    Touch(orph / "2026-01-01_000000_plugin.db", 1000);
    Touch(orph / "2026-01-01_000000_plugin.db.building", 3000);   // old orphan of the oldest set
    age(orph / "2026-01-01_000000_plugin.db.building", 2);
    Touch(orph / "2026-01-02_000000_plugin.db.early", 2000);      // orphan alone in its stamp, old
    age(orph / "2026-01-02_000000_plugin.db.early", 5);
    Touch(orph / "2026-01-03_000000_plugin.db.building", 2500);   // fresh: a build may be running
    Touch(orph / "2026-01-04_000000_plugin.db", 1000);            // the newest set
    Touch(orph / "2026-01-05_000000_assets.db.building-journal", 700);  // old but held open below: in use
    age(orph / "2026-01-05_000000_assets.db.building-journal", 3);
#ifdef _WIN32
    HANDLE held = CreateFileW((orph / "2026-01-05_000000_assets.db.building-journal").c_str(), GENERIC_READ | GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(held != INVALID_HANDLE_VALUE);
    seen.clear();
    r = skqe::PruneSnapshots(orph.wstring(), 1, "2026-02-01_000000", fake);
    if (held != INVALID_HANDLE_VALUE) CloseHandle(held);
    CHECK(r.orphans.size() == 2);  // the .building (2 h) and the .early (5 h); not the fresh one, not the one in use
#else
    // Linux cannot see that another program holds a file open (no sharing modes): the journal counts as an orphan.
    fprintf(stderr, "skipped: snapshots: an orphan held open by another program (Linux has no sharing modes to see it by)\n");
    seen.clear();
    r = skqe::PruneSnapshots(orph.wstring(), 1, "2026-02-01_000000", fake);
    CHECK(r.orphans.size() == 3);  // the .building, the .early and the journal; not the fresh one
#endif
    CHECK(!tfs::exists(orph / "2026-01-01_000000_plugin.db") && !tfs::exists(orph / "2026-01-01_000000_plugin.db.building"));
    CHECK(!tfs::exists(orph / "2026-01-02_000000_plugin.db.early"));
    CHECK(tfs::exists(orph / "2026-01-03_000000_plugin.db.building"));  // fresh: not touched
    CHECK(tfs::exists(orph / "2026-01-04_000000_plugin.db"));           // the newest standard set
#ifdef _WIN32
    CHECK(tfs::exists(orph / "2026-01-05_000000_assets.db.building-journal"));  // held open
    CHECK(r.moved.size() == 3 && r.notPrunableBytes == 2500 + 700);
#else
    CHECK(!tfs::exists(orph / "2026-01-05_000000_assets.db.building-journal"));  // an orphan here (see above)
    CHECK(r.moved.size() == 4 && r.notPrunableBytes == 2500);
#endif
    // The orphan counts toward the limit, so it can make the difference: 1000 + 3000 + 1000 = 5000 over a limit of 4500.
    const fs::path orph2 = tmp / "prune_orphan2";
    tfs::remove_all(orph2, ec);
    tfs::create_directories(orph2);
    Touch(orph2 / "2026-01-01_000000_plugin.db", 1000);
    Touch(orph2 / "2026-01-01_000000_plugin.db.building", 3000);
    age(orph2 / "2026-01-01_000000_plugin.db.building", 2);
    Touch(orph2 / "2026-01-02_000000_plugin.db", 1000);
    r = skqe::PruneSnapshots(orph2.wstring(), 4500, "2026-02-01_000000", fake);
    CHECK(r.moved.size() == 2 && r.setsMoved == 1 && r.folderBytesAfter == 1000 && tfs::exists(orph2 / "2026-01-02_000000_plugin.db"));
    // The set of this run is never touched, not even its orphan.
    Touch(orph2 / "2026-01-01_000000_plugin.db.building", 3000);
    age(orph2 / "2026-01-01_000000_plugin.db.building", 2);
    r = skqe::PruneSnapshots(orph2.wstring(), 100, "2026-01-01_000000", fake);
    CHECK(r.moved.empty() && tfs::exists(orph2 / "2026-01-01_000000_plugin.db.building"));

    // Finding 6: the pieces of RecycleToBin's checks, with plain values.
    const uint64_t GB = 1000ull * 1000 * 1000;
    CHECK(skqe::DefaultRecycleCapacity(0) == 0);
    CHECK(skqe::DefaultRecycleCapacity(20 * GB) == 2 * GB);                       // 10% below 40 GB
    CHECK(skqe::DefaultRecycleCapacity(40 * GB) == 4 * GB);
    CHECK(skqe::DefaultRecycleCapacity(100 * GB) == 4 * GB + 3 * GB);             // 10% of 40 + 5% of 60
    CHECK(skqe::DefaultRecycleCapacity(100 * GB) < 100 * GB / 10);                // below the old 10% assumption (the review's case)
    CHECK(skqe::DefaultRecycleCapacity(1000 * GB) == 4 * GB + 48 * GB);
    CHECK(!skqe::RecycleBlockedByPolicy(-1, -1) && !skqe::RecycleBlockedByPolicy(0, 0) && !skqe::RecycleBlockedByPolicy(0, -1));
    CHECK(skqe::RecycleBlockedByPolicy(1, -1) && skqe::RecycleBlockedByPolicy(-1, 1) && skqe::RecycleBlockedByPolicy(0, 1) &&
          skqe::RecycleBlockedByPolicy(1, 0));
    CHECK(!skqe::PathTooLongForBin(std::wstring(L"C:\\") + std::wstring(100, L'a')));
#ifdef _WIN32
    CHECK(skqe::PathTooLongForBin(std::wstring(L"C:\\") + std::wstring(260, L'a')) && skqe::PathTooLongForBin(std::wstring(MAX_PATH, L'a')));
#else
    CHECK(!skqe::PathTooLongForBin(std::wstring(L"/") + std::wstring(4000, L'a')));  // the trash has no path limit
#endif
#ifdef _WIN32  // (Linux's trash has no path limit: nothing to refuse)
    {   // a real file under a long folder name: refused with a message, never touched
        fs::path deep = tmp / "prune_long";
        for (int i = 0; i < 6; ++i) deep /= std::string(60, static_cast<char>('a' + i));
        std::error_code e3;
        tfs::create_directories(deep, e3);
        if (!e3) {
            const fs::path f = deep / "x.db";
            const std::wstring ext = L"\\\\?\\" + f.wstring();
            std::ofstream(skqe::platform::ResolveCase(ext), std::ios::binary) << "x";
            std::string w2;
            CHECK(!skqe::RecycleToBin(f.wstring(), &w2) && w2.find("longer") != std::string::npos);
            CHECK(tfs::exists(ext));
            tfs::remove_all(L"\\\\?\\" + (tmp / "prune_long").wstring(), e3);
        }
    }
#endif

    // The real recycle function refuses what it cannot judge, before touching anything.
    std::string why;
    CHECK(!skqe::RecycleToBin((tmp / "no_such_file.db").wstring(), &why) && !why.empty());
}

// ---------------------------------------------------------------- the stats file on a tiny load order

struct Tiny {
    fs::path root, data, plugins;
};

Tiny MakeTiny(const fs::path& tmp, const char* name) {
    Tiny t;
    t.root = tmp / name;
    std::error_code ec;
    tfs::remove_all(t.root, ec);
    t.data = t.root / "Data";
    tfs::create_directories(t.data);
    auto write = [&](const char* file, const Bytes& b) {
        std::ofstream f(t.data / file, std::ios::binary);
        f.write(reinterpret_cast<const char*>(b.b.data()), static_cast<std::streamsize>(b.size()));
    };
    Bytes skyrim = Header({});
    skyrim.b[8] = 1;  // ESM
    write("Skyrim.esm", skyrim);
    write("X.esp", Header({"Skyrim.esm"}).add(Group("WEAP", 0, Weapon(0x01000801, "XW", 3))));
    t.plugins = t.root / "plugins.txt";
    std::ofstream(t.plugins) << "*X.esp\n";
    return t;
}

int64_t CountRows(const fs::path& db, const char* sql) {
    sqlite3* h = nullptr;
    int64_t n = -1;
    if (sqlite3_open_v2(db.string().c_str(), &h, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK) {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(h, sql, -1, &st, nullptr) == SQLITE_OK && sqlite3_step(st) == SQLITE_ROW) n = sqlite3_column_int64(st, 0);
        if (st) sqlite3_finalize(st);
    }
    if (h) sqlite3_close(h);
    return n;
}

// The table lines of a stats text: "name rows", between "# tables" and "total rows:".
std::vector<std::pair<std::string, int64_t>> TableLines(const std::string& text, int64_t* total) {
    std::vector<std::pair<std::string, int64_t>> out;
    std::istringstream in(text);
    std::string line;
    bool inTables = false;
    while (std::getline(in, line)) {
        if (line == "# tables") {
            inTables = true;
            continue;
        }
        if (line.rfind("total rows: ", 0) == 0) {
            if (total) *total = atoll(line.c_str() + 12);
            break;
        }
        if (!inTables) continue;
        const size_t sp = line.rfind(' ');
        out.emplace_back(line.substr(0, sp), atoll(line.c_str() + sp + 1));
    }
    return out;
}

void CheckStatsText(const std::string& text, const fs::path& db, const char* kind, const char* stamp) {
    CHECK(Has(text, "file: " + db.filename().string() + "\n"));
    CHECK(Has(text, std::string("kind: ") + kind + "\n"));
    CHECK(Has(text, "stamp: ") && (!*stamp || Has(text, std::string("stamp: ") + stamp + "\n")));
    CHECK(Has(text, "skqe: ") && Has(text, "command line: ") && Has(text, "settings file: ") && Has(text, "threads: ") && Has(text, "build time: "));
    CHECK(Has(text, "file size: " + std::to_string(tfs::file_size(db)) + " bytes"));
    CHECK(Has(text, "committed"));  // a phase line
    CHECK(Has(text, "# tables\n") && Has(text, "# indexes\n") && Has(text, "# comments\n"));
    int64_t total = -1;
    const auto tables = TableLines(text, &total);
    CHECK(tables.size() > 5);
    int64_t sum = 0;
    bool sorted = true;
    for (size_t i = 0; i < tables.size(); ++i) {
        sum += tables[i].second;
        if (i && !(tables[i - 1].first < tables[i].first)) sorted = false;
    }
    CHECK(sum == total && sorted);
    // The counts come from the finished database.
    for (const auto& [name, rows] : tables) {
        const std::string sql = "SELECT count(*) FROM \"" + name + "\"";
        CHECK(CountRows(db, sql.c_str()) == rows);
    }
}

void TestStatsText(const fs::path& tmp) {
    const Tiny t = MakeTiny(tmp, "stats_text");
    BuildOptions o;
    o.out = (t.root / "x.db").wstring();
    o.data = t.data.wstring();
    o.loadOrderFile = t.plugins.wstring();
    o.quiet = true;
    std::vector<std::string> phases;
    o.phaseLog = &phases;
    std::string err;
    CHECK(BuildDb(o, &err) == 0);
    CHECK(!phases.empty() && phases.back().find("done:") != std::string::npos);  // the quiet build still logged its phases

    skqe::StatsInput in;
    in.db = o.out;
    in.kind = "plugin";
    in.stamp = "2026-02-03_040506";
    in.version = "9.9";
    in.commit = "abc1234";
    in.commandLine = "build-db --x";
    in.settingsFile = "C:\\s.json";
    in.settingsOverridden = true;
    in.lines = {"data: D"};
    in.threads = 4;
    in.seconds = 1.5;
    in.phases = phases;
    in.phases.push_back("[  9.99s] warning: something");
    in.phases.push_back("  detail line");
    in.comments = {"first", "second"};
    skqe::PruneResult pr;
    pr.limitBytes = 1 << 30;
    pr.folderBytesBefore = 2 << 30;
    pr.folderBytesAfter = 1 << 29;
    pr.moved = {L"C:\\o\\2026-01-01_000000_plugin.db", L"C:\\o\\2026-01-01_000000_plugin.txt"};
    pr.notPrunableBytes = 3 << 20;
    pr.orphans = {L"C:\\o\\2026-01-01_000000_plugin.db.building"};
    in.pruned = &pr;
    std::string text;
    CHECK(skqe::BuildStatsText(in, &text, &err));
    CheckStatsText(text, fs::path(o.out), "plugin", "2026-02-03_040506");
    CHECK(Has(text, "skqe: 9.9 (commit abc1234)\n") && Has(text, "command line: build-db --x\n") && Has(text, "settings file: C:\\s.json (--settings)\n"));
    CHECK(Has(text, "data: D\n") && Has(text, "threads: 4\n") && Has(text, "build time: 1.50 s\n"));
    CHECK(Has(text, "plugins in the load order: " + std::to_string(CountRows(o.out, "SELECT count(*) FROM plugins WHERE load_order >= 0")) + "\n"));
    CHECK(Has(text, "warnings: 1") && !Has(text, "something") && !Has(text, "detail line"));
    CHECK(Has(text, "# comments\nfirst\nsecond\n"));
    CHECK(Has(text, "moved to the Recycle Bin: 2026-01-01_000000_plugin.db\n") && Has(text, "moved to the Recycle Bin: 2026-01-01_000000_plugin.txt\n"));
    CHECK(Has(text, "not prunable: 3.0 MB") && Has(text, "orphan temp file of an interrupted build: 2026-01-01_000000_plugin.db.building\n"));
    in.comments.clear();
    in.pruned = nullptr;
    CHECK(skqe::BuildStatsText(in, &text, &err) && Has(text, "# comments\nnone\n") && !Has(text, "Recycle Bin"));

    std::wstring written;
    CHECK(skqe::WriteStatsFile(in, &written, &err) && written == (t.root / "x.txt").wstring() && tfs::exists(written));
    in.db = (t.root / "missing.db").wstring();
    CHECK(!skqe::BuildStatsText(in, &text, &err) && !err.empty());

    {   // Finding 10d: a database named x.TXT: the stats text goes to x.stats.txt, never over the database
        const fs::path up = t.root / "casey.TXT";
        std::error_code ce;
        tfs::copy_file(fs::path(o.out), up, fs::copy_options::overwrite_existing, ce);
        in.db = up.wstring();
        const auto before = tfs::file_size(up);
        CHECK(skqe::WriteStatsFile(in, &written, &err) && written == (t.root / "casey.stats.txt").wstring());
        CHECK(tfs::file_size(up) == before && ReadAll(up) != ReadAll(written));
    }
}

// ---------------------------------------------------------------- the command line (skqe.exe next to the tests)

struct Run {
    int code = 9999;
    std::string output;  // stdout and stderr
};

Run RunSkqe(const fs::path& exe, const std::wstring& args, const fs::path& tmp) {
    Run r;
    const fs::path log = tmp / "run.log";
    std::wstring cmd = Q(exe) + L" " + args;
    if (getenv("SKQE_TEST_TRACE")) fprintf(stderr, "  run: %ls\n", cmd.c_str());
    r.code = skqe::platform::RunCommandLine(cmd, log, 600000);
    r.output = ReadAll(log);
    r.output.erase(std::remove(r.output.begin(), r.output.end(), '\r'), r.output.end());
    if (getenv("SKQE_TEST_TRACE")) fprintf(stderr, "  -> %d %s\n", r.code, r.output.substr(0, 400).c_str());
    return r;
}

std::vector<std::string> Names(const fs::path& dir) {
    std::vector<std::string> v;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) v.push_back(it->path().filename().string());
    std::sort(v.begin(), v.end());
    return v;
}

void TestCli(const fs::path& tmp) {
    const std::wstring exeBuf = skqe::platform::ExePath();
    const fs::path skqe = fs::path(exeBuf).parent_path() / (std::wstring(L"skqe") + ::skqe::platform::kExeSuffix);
    if (!tfs::exists(skqe)) {
        fprintf(stderr, "FAIL snapshots: %s not found (build the skqe target)\n", ::skqe::platform::ToUtf8(skqe.wstring()).c_str());
        ++g_failed;
        return;
    }
    const fs::path work = tmp / "cli";
    tfs::create_directories(work);
    // The real settings and a stamp from the outside never leak in.
    ScopedEnv home(L"SKQE_SETTINGS_DIR", (work / "real_settings_stand_in").wstring());
    ScopedEnv noStamp(L"SKQE_BUILD_STAMP", L"", false);
    ScopedEnv local(L"LOCALAPPDATA", (work / "localappdata").wstring());
    ScopedEnv dbq(L"SKQE_DBQ_STATE", (work / "dbq_state").wstring());
    const Tiny t = MakeTiny(tmp, "cli_tiny");
    const std::wstring dl = L"--data " + Q(t.data) + L" --load-order " + Q(t.plugins);
    const std::string kStamp = "2026-03-04_050607";
    const std::wstring wStamp = L"2026-03-04_050607";

    // --out as a folder: a standard name; no diagnostic, no stats file.
    {
        const fs::path out = work / "o1";
        tfs::create_directories(out);
        Run r = RunSkqe(skqe, L"build-db " + dl + L" --out " + Q(out) + L" --stamp " + wStamp + L" --quiet", work);
        CHECK(r.code == 0);
        CHECK(Names(out) == std::vector<std::string>{kStamp + "_plugin.db"});
    }
    // --desc, sanitized.
    {
        const fs::path out = work / "o2";
        tfs::create_directories(out);  // an --out that is not an existing folder is a file path
        Run r = RunSkqe(skqe, L"build-db " + dl + L" --out " + Q(out) + L" --stamp " + wStamp + L" --desc \"Before Patch!\" --quiet", work);
        CHECK(r.code == 0);
        CHECK(Names(out) == std::vector<std::string>{kStamp + "_plugin_before-patch.db"});
    }
    // --out as a file path: exactly as before (the name given), the stamp is not used; --diagnostic gives a .txt beside it.
    {
        const fs::path out = work / "o3";
        tfs::create_directories(out);
        Run r = RunSkqe(skqe, L"build-db " + dl + L" --out " + Q(out / "mine.db") + L" --diagnostic --desc ignored --quiet", work);
        CHECK(r.code == 0);
        CHECK(Names(out) == (std::vector<std::string>{"mine.db", "mine.txt"}));
        CheckStatsText(ReadAll(out / "mine.txt"), out / "mine.db", "plugin", "");  // the stamp line is whatever "now" was
    }
    // No --out: the output.dir setting, in a settings file of --settings (placed before the command, too).
    const fs::path settings = work / "my settings.json";
    const fs::path outDir = work / "o4";
    {
        Run r = RunSkqe(skqe, L"settings set output.dir " + Q(outDir) + L" --settings " + Q(settings), work);
        CHECK(r.code == 0 && tfs::exists(settings));
        CHECK(!tfs::exists(work / "real_settings_stand_in" / "settings.json"));
        r = RunSkqe(skqe, L"--settings " + Q(settings) + L" settings set diagnostic on", work);
        CHECK(r.code == 0);
        r = RunSkqe(skqe, L"settings set diagnostic maybe --settings " + Q(settings), work);
        CHECK(r.code == 2 && ReadAll(settings).find("on") != std::string::npos);  // refused, unchanged
        r = RunSkqe(skqe, L"settings --settings " + Q(settings), work);
        CHECK(r.code == 0 && Has(r.output, "settings file: " + settings.string()) && Has(r.output, "output.dir") && Has(r.output, "diagnostic ") && Has(r.output, " on\n"));
        r = RunSkqe(skqe, L"settings get output.dir --settings " + Q(settings), work);
        CHECK(r.code == 0 && Has(r.output, outDir.string()));
    }
    {
        // Settings drive the build: output.dir, build.data, build.load_order, build.threads and diagnostic on. The command
        // line is only the build.
        auto set = [&](const wchar_t* k, const fs::path& v) { return RunSkqe(skqe, std::wstring(L"settings set ") + k + L" " + Q(v) + L" --settings " + Q(settings), work).code; };
        CHECK(set(L"build.data", t.data) == 0 && set(L"build.load_order", t.plugins) == 0);
        CHECK(RunSkqe(skqe, L"settings set build.threads 1 --settings " + Q(settings), work).code == 0);
        Run r = RunSkqe(skqe, L"build-db --stamp " + wStamp + L" --comment \"first note\" --comment second --settings " + Q(settings) + L" --quiet", work);
        CHECK(r.code == 0);
        CHECK(Names(outDir) == (std::vector<std::string>{kStamp + "_plugin.db", kStamp + "_plugin.txt"}));
        const std::string text = ReadAll(outDir / (kStamp + "_plugin.txt"));
        CheckStatsText(text, outDir / (kStamp + "_plugin.db"), "plugin", kStamp.c_str());
        CHECK(Has(text, "threads: 1\n"));                                                  // build.threads
        CHECK(Has(text, "settings file: " + settings.string() + " (--settings)\n"));
        CHECK(Has(text, "data: " + t.data.string()) && Has(text, "load order file: " + t.plugins.string()));
        CHECK(Has(text, "command line: build-db --stamp " + kStamp) && Has(text, "--comment \"first note\""));
        CHECK(Has(text, "# comments\nfirst note\nsecond\n"));
        CHECK(Has(text, "skqe: ") && !Has(text, "commit unknown"));

        // A flag beats the key: --threads 2 over build.threads 1; --no-diagnostic over diagnostic on.
        r = RunSkqe(skqe, L"build-db --stamp 2026-03-04_050608 --threads 2 --diagnostic --settings " + Q(settings) + L" --quiet", work);
        CHECK(r.code == 0 && Has(ReadAll(outDir / "2026-03-04_050608_plugin.txt"), "threads: 2\n"));
        r = RunSkqe(skqe, L"build-db --stamp 2026-03-04_050609 --no-diagnostic --settings " + Q(settings) + L" --quiet", work);
        CHECK(r.code == 0 && tfs::exists(outDir / "2026-03-04_050609_plugin.db") && !tfs::exists(outDir / "2026-03-04_050609_plugin.txt"));
        // --data on the command line beats build.data (a folder with no plugin of the order: the build still runs, on it).
        const fs::path emptyData = work / "emptydata";
        tfs::create_directories(emptyData);
        r = RunSkqe(skqe, L"build-db --stamp 2026-03-04_050610 --data " + Q(emptyData) + L" --plugins none.esp --diagnostic --settings " + Q(settings) + L" --quiet", work);
        const std::string text2 = ReadAll(outDir / "2026-03-04_050610_plugin.txt");
        CHECK(Has(text2, "data: " + emptyData.string()) && Has(text2, "load order file: (--plugins)"));  // --plugins also beats build.load_order

        // Output folder limit not reached: the stats file says nothing moved.
        CHECK(RunSkqe(skqe, L"settings set output.max_gb 300 --settings " + Q(settings), work).code == 0);
        r = RunSkqe(skqe, L"build-db --stamp 2026-03-04_050611 --settings " + Q(settings) + L" --quiet", work);
        CHECK(r.code == 0 && Has(ReadAll(outDir / "2026-03-04_050611_plugin.txt"), "moved to the Recycle Bin: none\n"));
        CHECK(RunSkqe(skqe, L"settings unset output.max_gb --settings " + Q(settings), work).code == 0 && !Has(ReadAll(settings), "max_gb"));
    }

    // One stamp for a pair: SKQE_BUILD_STAMP, and --stamp over it. The assets database has its own stats file.
    {
        const fs::path out = work / "o5";
        tfs::create_directories(out);
        {
            ScopedEnv env(L"SKQE_BUILD_STAMP", L"2026-06-07_080910");
            Run a = RunSkqe(skqe, L"build-db " + dl + L" --out " + Q(out) + L" --quiet", work);
            Run b = RunSkqe(skqe, L"build-assets --data " + Q(t.data) + L" --out " + Q(out) + L" --diagnostic --desc Full --quiet", work);
            CHECK(a.code == 0 && b.code == 0);
            Run c = RunSkqe(skqe, L"build-db " + dl + L" --out " + Q(out) + L" --stamp 2026-06-07_080911 --quiet", work);
            CHECK(c.code == 0);
        }
        CHECK(Names(out) == (std::vector<std::string>{"2026-06-07_080910_assets_full.db", "2026-06-07_080910_assets_full.txt", "2026-06-07_080910_plugin.db",
                                                      "2026-06-07_080911_plugin.db"}));
        const std::string text = ReadAll(out / "2026-06-07_080910_assets_full.txt");
        CheckStatsText(text, out / "2026-06-07_080910_assets_full.db", "assets", "2026-06-07_080910");
        const fs::path adb = out / "2026-06-07_080910_assets_full.db";
        CHECK(Has(text, "roots: " + std::to_string(CountRows(adb, "SELECT count(*) FROM roots")) + ", archives: " +
                            std::to_string(CountRows(adb, "SELECT count(*) FROM archives")) + ", files: " + std::to_string(CountRows(adb, "SELECT count(*) FROM files")) + "\n"));
        CHECK(Has(text, "skqe: ") && Has(text, "command line: build-assets "));
    }
    // A bad stamp is refused, from the flag and from the environment; nothing is written.
    {
        const fs::path out = work / "o6";
        Run r = RunSkqe(skqe, L"build-db " + dl + L" --out " + Q(out) + L" --stamp 2026-99-99_999999 --quiet", work);
        CHECK(r.code == 2 && Has(r.output, "--stamp") && !tfs::exists(out));
        ScopedEnv env(L"SKQE_BUILD_STAMP", L"soon");
        r = RunSkqe(skqe, L"build-assets --data " + Q(t.data) + L" --out " + Q(out) + L" --quiet", work);
        CHECK(r.code == 2 && Has(r.output, "SKQE_BUILD_STAMP") && !tfs::exists(out));
    }
    // Neither --out nor output.dir: refused with the way out.
    {
        const fs::path emptySettings = work / "empty.json";
        Run r = RunSkqe(skqe, L"build-db " + dl + L" --settings " + Q(emptySettings) + L" --quiet", work);
        CHECK(r.code == 2 && Has(r.output, "output.dir"));
    }
    // Help documents the keys.
    {
        Run r = RunSkqe(skqe, L"help settings", work);
        CHECK(r.code == 0);
        for (const char* k : {"output.dir", "output.max_gb", "diagnostic", "build.data", "build.load_order", "build.threads", "build.staging", "build.mo2", "--settings"})
            CHECK(Has(r.output, k));
        r = RunSkqe(skqe, L"build-db --help", work);
        CHECK(Has(r.output, "--desc") && Has(r.output, "--stamp") && Has(r.output, "SKQE_BUILD_STAMP") && Has(r.output, "--diagnostic") && Has(r.output, "--comment"));
    }
}

// ---------------------------------------------------------------- never over a file the command did not write

void PutFile(const fs::path& p, const std::string& text) {
    std::ofstream f(p, std::ios::binary);
    f << text;
}

void TestSideFileRules(const fs::path& tmp) {
    const fs::path d = tmp / "sidefiles";
    tfs::create_directories(d / "sub");
    const fs::path list = d / "plugins.txt";
    PutFile(list, "*X.esp\n");
    std::string why;

    // One file under other spellings.
    CHECK(skqe::SameFilePath(list.wstring(), (d / "sub" / ".." / "plugins.txt").wstring()));
    CHECK(skqe::SameFilePath((d / "new.db").wstring(), (d / "sub" / ".." / "new.db").wstring()));
    CHECK(!skqe::SameFilePath(list.wstring(), (d / "other.txt").wstring()));
    std::error_code ec;
    std::filesystem::create_hard_link(list, d / "hard.txt", ec);
    if (!ec) CHECK(skqe::SameFilePath(list.wstring(), (d / "hard.txt").wstring()));
#ifdef _WIN32
    CHECK(skqe::SameFilePath(list.wstring(), (d / "PLUGINS.TXT").wstring()));
    CHECK(skqe::SameFilePath((d / "New.db").wstring(), (d / "new.DB").wstring()));
#endif

    // The stats file: nothing there, or the database's own stats file.
    const std::wstring db = (d / "plugins.db").wstring();
    std::wstring path;
    std::string note;
    CHECK(skqe::ChooseStatsPath(db, {}, &path, &note, &why) && path == (d / "plugins.stats.txt").wstring());
    CHECK(Has(note, "plugins.txt exists and was not written by this command"));
    PutFile(d / "a.txt", "file: a.db\nkind: plugin\n");
    CHECK(skqe::ChooseStatsPath((d / "a.db").wstring(), {}, &path, &note, &why) && path == (d / "a.txt").wstring() && note.empty());
    // ... CRLF (an editor saved it), but not another database's, not a "file:" line alone, and not an input.
    PutFile(d / "a.txt", "file: a.db\r\nkind: plugin\r\n");
    CHECK(skqe::ChooseStatsPath((d / "a.db").wstring(), {}, &path, &note, &why) && path == (d / "a.txt").wstring());
    CHECK(skqe::ChooseStatsPath((d / "a.db").wstring(), {(d / "a.txt").wstring()}, &path, &note, &why) && path == (d / "a.stats.txt").wstring() &&
          Has(note, "is an input of this run"));
    for (const char* other : {"file: b.db\nkind: plugin\n", "file: a.db\nmy notes\n", "file: a.db", "*X.esp\n"}) {
        PutFile(d / "a.txt", other);
        CHECK(skqe::ChooseStatsPath((d / "a.db").wstring(), {}, &path, &note, &why) && path == (d / "a.stats.txt").wstring());
    }
    // Both taken: none.
    PutFile(d / "plugins.stats.txt", "mine\n");
    CHECK(!skqe::ChooseStatsPath(db, {}, &path, &note, &why) && Has(why, "not written: ") && Has(why, "plugins.stats.txt exists"));

    // Databases.
    CHECK(!skqe::MayWriteDatabase(list.wstring(), {}, &why) && Has(why, "is not a database"));
    CHECK(!skqe::MayWriteDatabase(list.wstring(), {(d / "sub" / ".." / "plugins.txt").wstring()}, &why) && Has(why, "is an input of this run"));
    CHECK(skqe::MayWriteDatabase((d / "none.db").wstring(), {}, &why));
    PutFile(d / "empty.db", "");
    PutFile(d / "zeros.db", std::string(4096, '\0'));
    PutFile(d / "sql.db", std::string("SQLite format 3\0", 16) + "rest");
    for (const char* ok : {"empty.db", "sql.db"}) CHECK(skqe::MayWriteDatabase((d / ok).wstring(), {}, &why));
    CHECK(!skqe::MayWriteDatabase((d / "zeros.db").wstring(), {}, &why) && skqe::MayWriteDatabase((d / "zeros.db").wstring(), {}, &why, true));

    // Reports named on the command line: any other file is replaced, as asked.
    PutFile(d / "old.csv", "a,b\n");
    PutFile(d / "some.esp", "TES4....");
    PutFile(d / "some.bsa", std::string("BSA\0....", 8));
    CHECK(skqe::MayWriteReport((d / "old.csv").wstring(), {}, &why));
    CHECK(skqe::MayWriteReport((d / "none.csv").wstring(), {}, &why));
    CHECK(!skqe::MayWriteReport((d / "old.csv").wstring(), {(d / "old.csv").wstring()}, &why) && Has(why, "is an input"));
    CHECK(!skqe::MayWriteReport(list.wstring(), {}, &why) && Has(why, "is a load order file"));
    CHECK(!skqe::MayWriteReport((d / "some.esp").wstring(), {}, &why) && Has(why, "is a plugin or an archive"));
    CHECK(!skqe::MayWriteReport((d / "some.bsa").wstring(), {}, &why));

    // Tables in an output folder: the header says whose it is.
    CHECK(skqe::MayWriteTable((d / "none.csv").wstring(), "a,b", &why) && skqe::MayWriteTable((d / "old.csv").wstring(), "a,b", &why));
    // ... or the header of another version of it: the same first column, names of the same kind, half of the columns
    CHECK(skqe::MayWriteTable((d / "old.csv").wstring(), "a,b,c", &why));
    CHECK(!skqe::MayWriteTable((d / "old.csv").wstring(), "x,y,z", &why) && Has(why, "was not written by this command") && Has(why, "give another output folder"));
    PutFile(d / "notes.csv", "a,my notes here\n1,2\n");
    CHECK(!skqe::MayWriteTable((d / "notes.csv").wstring(), "a,b,c,d", &why));
    // Every table is checked before any is opened.
    CHECK(!skqe::MayWriteTables({{(d / "old.csv").wstring(), "a,b"}, {(d / "notes.csv").wstring(), "a,b,c,d"}}, &why) && Has(why, "notes.csv"));
    PutFile(d / "disk.img", std::string(4096, '\0'));
    CHECK(!skqe::MayWriteDatabase((d / "disk.img").wstring(), {}, &why) && Has(why, "give another --out"));

    PutFile(d / "x.db.building", std::string(4096, '\0'));  // an unfinished build's own temp file
    CHECK(skqe::MayBuildDatabase((d / "x.db").wstring(), {L".building"}, {}, &why));
    for (const char* name : {"a.strings", "a.ILSTRINGS", "a.dlstrings", "Skyrim.ini", "a.pex"}) {
        PutFile(d / name, "x");
        CHECK(!skqe::MayWriteReport((d / name).wstring(), {}, &why) && Has(why, "game or mod file"));
    }
}

// The command line: `build-db --out plugins.db --load-order plugins.txt` beside the load order, and the like.
void TestCliOverwrite(const fs::path& tmp) {
    const fs::path skqe = fs::path(skqe::platform::ExePath()).parent_path() / (std::wstring(L"skqe") + ::skqe::platform::kExeSuffix);
    if (!tfs::exists(skqe)) return;  // TestCli has said it
    const fs::path work = tmp / "overwrite";
    tfs::create_directories(work);
    ScopedEnv home(L"SKQE_SETTINGS_DIR", (work / "settings_stand_in").wstring());
    ScopedEnv noStamp(L"SKQE_BUILD_STAMP", L"", false);
    ScopedEnv local(L"LOCALAPPDATA", (work / "localappdata").wstring());
    const Tiny t = MakeTiny(tmp, "overwrite_tiny");
    const std::wstring data = L"--data " + Q(t.data);
    const std::string kList = "# my load order\n*X.esp\n";
    const fs::path list = work / "plugins.txt";
    PutFile(list, kList);
    const std::wstring dl = data + L" --load-order " + Q(list);

    // The reported loss: the stats file of plugins.db is plugins.txt, the load order.
    const fs::path db = work / "plugins.db";
    Run r = RunSkqe(skqe, L"build-db " + dl + L" --out " + Q(db) + L" --diagnostic", work);
    CHECK(r.code == 0 && ReadAll(list) == kList);
    CHECK(Has(ReadAll(work / "plugins.stats.txt"), "file: plugins.db\n"));
    CHECK(Has(r.output, "stats: ") && Has(r.output, "plugins.stats.txt (") && Has(r.output, "plugins.txt is an input of this run"));
    // Again: its own stats file is replaced.
    r = RunSkqe(skqe, L"build-db " + dl + L" --out " + Q(db) + L" --diagnostic --comment again --quiet", work);
    CHECK(r.code == 0 && ReadAll(list) == kList && Has(ReadAll(work / "plugins.stats.txt"), "# comments\nagain\n"));
    // Both names taken: none written, said, the build still succeeds.
    PutFile(work / "plugins.stats.txt", "mine\n");
    r = RunSkqe(skqe, L"build-db " + dl + L" --out " + Q(db) + L" --diagnostic --quiet", work);
    CHECK(r.code == 0 && ReadAll(list) == kList && ReadAll(work / "plugins.stats.txt") == "mine\n");
    CHECK(Has(r.output, "build-db: stats file: not written: "));

    // --out that is the load order, or any other file that is not a database: refused before anything is written.
    for (const char* command : {"build-db", "build-assets"}) {
        const std::wstring c = skqe::platform::FromUtf8(command);
        r = RunSkqe(skqe, c + L" " + dl + L" --out " + Q(list), work);
        CHECK(r.code != 0 && ReadAll(list) == kList && Has(r.output, "nothing was written"));
        r = RunSkqe(skqe, c + L" " + data + L" --out " + Q(t.data / "X.esp"), work);
        CHECK(r.code != 0 && Has(r.output, "is not a database"));
        const fs::path temp = work / (std::string(command) + ".db.building");
        PutFile(temp, "notes\n");
        r = RunSkqe(skqe, c + L" " + dl + L" --out " + Q(work / (std::string(command) + ".db")), work);
        CHECK(r.code != 0 && ReadAll(temp) == "notes\n" && !tfs::exists(work / (std::string(command) + ".db")));
    }
    CHECK(!tfs::exists(work / "plugins.txt.building") && !tfs::exists(work / "plugins.txt.early"));
    const fs::path corpusOut = work / "corpus.txt";
    PutFile(corpusOut, "notes\n");
    r = RunSkqe(skqe, L"corpus build --in " + Q(t.data) + L" --out " + Q(corpusOut), work);
    CHECK(r.code != 0 && ReadAll(corpusOut) == "notes\n");

    // A settings file that is not one.
    r = RunSkqe(skqe, L"settings set diagnostic on --settings " + Q(list), work);
    CHECK(r.code != 0 && ReadAll(list) == kList);

    // Text outputs never go onto an input, a plugin or a load order.
    const std::string esp = ReadAll(t.data / "X.esp");
    r = RunSkqe(skqe, L"export " + Q(t.data / "X.esp") + L" --type WEAP --out " + Q(t.data / "X.esp"), work);
    CHECK(r.code == 2 && ReadAll(t.data / "X.esp") == esp && Has(r.output, "export --out: refused: "));
    r = RunSkqe(skqe, L"export --load-order " + Q(list) + L" " + data + L" --type WEAP --out " + Q(list), work);
    CHECK(r.code == 2 && ReadAll(list) == kList);
    r = RunSkqe(skqe, L"info " + Q(t.data / "X.esp") + L" --out " + Q(list), work);
    CHECK(r.code == 2 && ReadAll(list) == kList && Has(r.output, "is a load order file"));
    r = RunSkqe(skqe, L"bash-tags " + Q(t.data / "X.esp") + L" " + data + L" --out " + Q(list), work);
    CHECK(r.code == 2 && ReadAll(list) == kList);
    r = RunSkqe(skqe, L"info " + Q(t.data / "X.esp") + L" --out " + Q(work / "info.txt"), work);
    CHECK(r.code == 0 && tfs::exists(work / "info.txt"));

    // dump-strings names its files after the plugin.
    const fs::path dump = work / "dump";
    tfs::create_directories(dump);
    PutFile(dump / "X.strings.json", "{\"mine\": 1}\n");
    r = RunSkqe(skqe, L"dump-strings " + Q(t.data / "X.esp") + L" --out-dir " + Q(dump), work);
    CHECK(r.code != 0 && ReadAll(dump / "X.strings.json") == "{\"mine\": 1}\n" && !tfs::exists(dump / "X.strings_by_form.json"));
    tfs::remove(dump / "X.strings.json");
    r = RunSkqe(skqe, L"dump-strings " + Q(t.data / "X.esp") + L" --out-dir " + Q(dump), work);
    CHECK(r.code == 0);
    r = RunSkqe(skqe, L"dump-strings " + Q(t.data / "X.esp") + L" --out-dir " + Q(dump), work);
    CHECK(r.code == 0);  // its own files are replaced
    // ... with texts in them too (WEAP "XW" has an editor ID only, so a plugin with a name is made).
    const fs::path named = work / "Named.esp";
    {
        const Bytes b = Header({}).add(Group("WEAP", 0, Rec("WEAP", 0x00000801, Sub("EDID", Zstring("N")).add(Sub("FULL", Zstring("A name"))))));
        std::ofstream f(named, std::ios::binary);
        f.write(reinterpret_cast<const char*>(b.b.data()), static_cast<std::streamsize>(b.size()));
    }
    for (int i = 0; i < 2; ++i) {
        r = RunSkqe(skqe, L"dump-strings " + Q(named) + L" --out-dir " + Q(dump), work);
        CHECK(r.code == 0 && Has(ReadAll(dump / "Named.strings.json"), "A name"));
    }
}

void RunAll(const fs::path& tmp) {
    skqe::SetSettingsFileOverride(L"");
    const bool trace = getenv("SKQE_TEST_TRACE") != nullptr;
    auto step = [&](const char* name, auto&& fn) {
        if (trace) fprintf(stderr, "snapshots: %s\n", name);
        fn();
    };
    step("names", [&] { TestNames(); });
    step("stamp source", [&] { TestStampSource(); });
    step("out path", [&] { TestOutPath(tmp); });
    step("settings file", [&] { TestSettingsFile(tmp); });
    step("prune", [&] { TestPrune(tmp); });
    step("stats text", [&] { TestStatsText(tmp); });
    step("command line", [&] { TestCli(tmp); });
    step("side file rules", [&] { TestSideFileRules(tmp); });
    step("command line, overwrite", [&] { TestCliOverwrite(tmp); });
}

}  // namespace snaptest

void TestSnapshots() {
    auto tmp = tfs::temp_directory_path() / ("skqe_tests_snap_" + std::to_string(skqe::platform::ProcessId()));
    std::error_code ec;
    tfs::remove_all(tmp, ec);
    tfs::create_directories(tmp);
    snaptest::RunAll(tmp);
    skqe::SetSettingsFileOverride(L"");
    tfs::remove_all(tmp, ec);
}
