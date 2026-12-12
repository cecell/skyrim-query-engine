// ESLification phase 3: `skqe-w eslify run` (plugins only here: --no-scripts, and the fixtures have no outside files; test_eslify6.inc has the outside files), the out
// folder rules, the project folder, backup, manifest, dry-run and the plan it leaves, the overlay of an earlier run.

std::string E4Narrow(const std::wstring& w) {
    return platform::ToUtf8(w);
}

std::wstring E4Widen(const std::string& s) {
    return platform::FromUtf8(s);
}

// skqe-w with its exit code and stdout + stderr together.
std::string E4RunBoth(const std::wstring& args, int* rc) {
    const std::wstring exe = skqe::platform::ExePath();
    std::filesystem::path p = std::filesystem::path(exe).parent_path() / kSkqeWExe;
    *rc = -1;
    if (!std::filesystem::exists(p)) return {};
    std::string out;
    *rc = RunCaptured(L"\"" + p.wstring() + L"\" " + args, &out, nullptr, true);
    return out;
}

// Every file under a folder with its SHA-256 (relative path, lower case, -> hash).
std::map<std::string, std::string> E4Tree(const std::filesystem::path& dir) {
    std::map<std::string, std::string> m;
    std::error_code ec;
    if (!std::filesystem::exists(dir, ec)) return m;
    for (auto it = std::filesystem::recursive_directory_iterator(dir, ec); it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        std::string sha;
        FileSha256(it->path().wstring(), &sha);
        std::string rel = E4Narrow(std::filesystem::relative(it->path(), dir, ec).wstring());
        for (auto& c : rel) c = c == '/' ? (char)92 : static_cast<char>(tolower(static_cast<unsigned char>(c)));  // (the tests name tree keys as Windows does)
        m[rel] = sha;
    }
    return m;
}

// The project folder of a plugin in an out folder (the last one by name: use it only where one run made the folder, E4ProjectOfRun otherwise);
// `dry`: the _dry-run ones or the others.
std::filesystem::path E4Project(const std::filesystem::path& out, bool dry, const wchar_t* plugin = L"Test.esp") {
    std::filesystem::path found;
    std::error_code ec;
    const std::filesystem::path projects = out / L"ESLification" / L"projects";
    if (!std::filesystem::exists(projects, ec)) return found;
    for (const auto& e : std::filesystem::directory_iterator(projects, ec)) {
        const std::wstring n = e.path().filename().wstring();
        const bool isDry = n.size() > 8 && n.compare(n.size() - 8, 8, L"_dry-run") == 0;
        if (n.rfind(std::wstring(plugin) + L"_", 0) == 0 && isDry == dry && (found.empty() || e.path() > found)) found = e.path();
    }
    return found;
}

// The project folder one run wrote, from that run's own output ("  manifest <project>\out_manifest.json"). A project folder name is the
// local time of the run (and _2, _3 for a second one in the same second), so the name order is the run order only while the wall clock
// never steps back: WSL2 steps it back by about a second when it re-syncs with the host, which made the later run's folder sort first
// and E4Project pick the run that stopped. Empty when the output names none (a run that stopped before its manifest, a dry run).
std::filesystem::path E4ProjectOfRun(const std::string& runOutput) {
    const std::string key = "  manifest ";
    const size_t at = runOutput.find(key);
    if (at == std::string::npos) return {};
    size_t end = runOutput.find_first_of("\r\n", at);
    if (end == std::string::npos) end = runOutput.size();
    return std::filesystem::path(E4Widen(runOutput.substr(at + key.size(), end - at - key.size()))).parent_path();
}

// The plan fixtures of phase 2: Test.esp (5 records), Act (update), Inact (update, not in the load order), Anom (injects),
// Miss (update, one reference no record answers), Free (no change).
void E4Fixture(const std::filesystem::path& temp) {
    auto data = temp / L"Data";
    std::filesystem::create_directories(data);
    WriteBytes(data / L"Test.esp", EslifyPlugin(1.71f, true, {0x2000, 0x2001, 0x2002, 0x2003, 0x2004}));
    WriteBytes(data / L"Act.esp", EslifyDependent(1.71f, EslifyWeapGroup({Rec("WEAP", 0, 0x02000800, Weap("W", {0x01002000, 0x01002001})),
                                                                          Rec("WEAP", 0, 0x02000801, Weap("Other", {}))})));
    WriteBytes(data / L"Inact.esp", EslifyDependent(1.71f, Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x01002002, Join({Sub("EDID", Str("K")), Sub("CNAM", Bytes{0, 0, 0, 0})})))));
    WriteBytes(data / L"Anom.esp", EslifyDependent(1.71f, Join({Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x01005555, Join({Sub("EDID", Str("Injected")), Sub("CNAM", Bytes{0, 0, 0, 0})}))),
                                                                EslifyWeapGroup({Rec("WEAP", 0, 0x02000800, Weap("W", {0x01002000}))})})));
    WriteBytes(data / L"Miss.esp", EslifyDependent(1.71f, EslifyWeapGroup({Rec("WEAP", 0, 0x02000800, Weap("W", {0x01009999, 0x01002003}))})));
    WriteBytes(data / L"Free.esp", EslifyDependent(1.71f, EslifyWeapGroup({Rec("WEAP", 0, 0x02000800, Weap("W", {}))})));
    WriteText(temp / L"lo.txt", "*Test.esp\n*Act.esp\n*Anom.esp\n*Miss.esp\n*Free.esp\n");
    WriteText(temp / L"lo_all.txt", "*Test.esp\n*Act.esp\n*Inact.esp\n*Anom.esp\n*Miss.esp\n*Free.esp\n");
}

std::wstring E4Run(const std::filesystem::path& temp, const std::filesystem::path& out, const wchar_t* more = L"", const wchar_t* plugin = L"Test.esp",
                   const wchar_t* lo = L"lo.txt") {
    return L"eslify run --data " + Q(temp / L"Data") + L" --plugin " + plugin + L" --load-order " + Q(temp / lo) + L" --out " + Q(out) + L" --no-scripts " + more;
}

const char* const kE4Sentence = "an empty folder, or a folder holding existing eslification projects (it has an ESLification\\ folder)";

void TestEslifyRunOutRules() {
    auto temp = TestTemp() / L"skqeedit_eslify4_rules";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    E4Fixture(temp);
    auto data = temp / L"Data";
    const auto dataBefore = E4Tree(data);
    int rc = 0;
    std::string out;
    // --out missing.
    out = E4RunBoth(L"eslify run --data " + Q(data) + L" --plugin Test.esp --load-order " + Q(temp / L"lo.txt") + L" --dry-run", &rc);
    CHECK(rc == 2 && out.find("eslify run: --out is required: ") != std::string::npos && out.find(kE4Sentence) != std::string::npos);
    // A folder with other things in it, no ESLification\ folder: refused with the same sentence, and left as it was.
    std::filesystem::create_directories(temp / L"foreign");
    WriteText(temp / L"foreign" / L"x.txt", "mine");
    out = E4RunBoth(E4Run(temp, temp / L"foreign", L"--dry-run"), &rc);
    CHECK(rc == 2 && out.find(kE4Sentence) != std::string::npos);
    CHECK(FilesIn(temp / L"foreign") == 1 && !std::filesystem::exists(temp / L"foreign" / L"ESLification"));
    // A plain file is no folder.
    WriteText(temp / L"afile", "x");
    out = E4RunBoth(E4Run(temp, temp / L"afile", L"--dry-run"), &rc);
    CHECK(rc == 2 && out.find(kE4Sentence) != std::string::npos);
    // Inside Data (or Data itself): refused.
    out = E4RunBoth(E4Run(temp, data / L"sub", L"--dry-run"), &rc);
    CHECK(rc == 2 && out.find("inside Data") != std::string::npos);
    out = E4RunBoth(E4Run(temp, data, L"--dry-run"), &rc);
    CHECK(rc == 2 && out.find("inside Data") != std::string::npos);
    CHECK(E4Tree(data) == dataBefore && !std::filesystem::exists(data / L"sub"));
    // An empty folder, one that does not exist (made with its parents), and one holding projects: all accepted.
    std::filesystem::create_directories(temp / L"empty");
    out = E4RunBoth(E4Run(temp, temp / L"empty", L"--dry-run"), &rc);
    CHECK(rc == 0);
    CHECK(!E4Project(temp / L"empty", true).empty());
    out = E4RunBoth(E4Run(temp, temp / L"new" / L"deeper", L"--dry-run"), &rc);
    CHECK(rc == 0 && !E4Project(temp / L"new" / L"deeper", true).empty());
    out = E4RunBoth(E4Run(temp, temp / L"empty", L"--dry-run"), &rc);
    CHECK(rc == 0);
    {
        size_t projects = 0;
        for (const auto& e : std::filesystem::directory_iterator(temp / L"empty" / L"ESLification" / L"projects", ec)) projects += e.is_directory(ec);
        CHECK(projects == 2);  // two runs in the same second get two folders
    }
    // A folder with an empty ESLification\ folder (how the user's existing mod folder is adopted).
    std::filesystem::create_directories(temp / L"adopt" / L"ESLification");
    WriteText(temp / L"adopt" / L"readme.txt", "x");
    out = E4RunBoth(E4Run(temp, temp / L"adopt", L"--dry-run"), &rc);
    CHECK(rc == 0);
    CHECK(E4Tree(data) == dataBefore);
    std::filesystem::remove_all(temp, ec);
}

void TestEslifyRunPlugins() {
    auto temp = TestTemp() / L"skqeedit_eslify4_run";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    E4Fixture(temp);
    auto data = temp / L"Data";
    const auto dataBefore = E4Tree(data);
    auto o = temp / L"out";
    int rc = 0;
    std::string out = E4RunBoth(E4Run(temp, o), &rc);
    if (rc != 0) printf("%s\n", out.c_str());
    CHECK(rc == 0 && out.find("RESULT: PASSED") != std::string::npos);
    // The target and every dependent that needed an update; not the anomalous one, not the one that needs no change.
    for (const wchar_t* n : {L"Test.esp", L"Act.esp", L"Inact.esp", L"Miss.esp"}) CHECK(std::filesystem::exists(o / n));
    CHECK(!std::filesystem::exists(o / L"Anom.esp") && !std::filesystem::exists(o / L"Free.esp"));
    // The same bytes compact-light --dependents writes.
    auto ref = temp / L"ref";
    Value r = RunJson(L"compact-light " + Q(data / L"Test.esp") + L" --dependents --esl --load-order " + Q(temp / L"lo_all.txt") + L" --data " + Q(data) + L" --out " +
                      Q(ref / L"Test.esp") + L" --no-map-doc");
    CHECK(OkOf(r));
    for (const wchar_t* n : {L"Test.esp", L"Act.esp", L"Inact.esp", L"Miss.esp"}) CHECK(ReadBytes(o / n) == ReadBytes(ref / n));
    {
        Bytes b = ReadBytes(o / L"Test.esp");
        CHECK(b.size() > 10 && (b[9] & 0x02) != 0);  // the ESL flag
    }
    // The catalog map and the map document.
    const auto cat = o / L"ESLification";
    EslMap em;
    std::string err;
    CHECK(ReadEslMap((cat / L"Test.esp_FormIDMap.txt").wstring(), &em, &err) && em.rows.size() == 5 && em.header["MASTERBYTE"] == "01" && em.rows[0].newObj == 0x800);
    MapDocument md;
    CHECK(ReadMapDocument((cat / L"Test.esp.json").wstring(), &md, &err) && md.rows.size() == 5 && md.original.known && md.compacted.known && md.dependents.size() == 3 &&
          md.anomalous.size() == 1 && md.anomalous[0].plugin == "Anom.esp");
    CHECK(std::filesystem::exists(cat / L"Test.esp.csv"));
    {
        FileIdentity id;
        CHECK(IdentityOf((o / L"Test.esp").wstring(), &id) && id.crc32 == md.compacted.crc32);
    }
    // The project folder.
    const auto proj = E4Project(o, false);
    CHECK(!proj.empty());
    for (const wchar_t* n : {L"plan.json", L"plan.sha256", L"data_listing.txt", L"Test.esp.json", L"Test.esp.csv", L"Test.esp_FormIDMap.txt", L"verify.txt", L"run.txt", L"out_manifest.json"})
        CHECK(std::filesystem::exists(proj / n));
    CHECK(!std::filesystem::exists(proj / L"staging") && !std::filesystem::exists(proj / L"would_write.txt"));
    // Manifest: every file written, its kind, source and SHA-256.
    Value mf = ReadJsonFile(proj / L"out_manifest.json");
    std::map<std::string, const Value*> byPath;
    if (const Value* files = mf.Find("files"))
        for (const Value& f : files->Items()) byPath[StrAt(f, "path")] = &f;
    CHECK(byPath.size() == 7);
    for (const char* n : {"Test.esp", "Act.esp", "Inact.esp", "Miss.esp"}) {
        auto it = byPath.find(n);
        CHECK(it != byPath.end() && StrAt(*it->second, "kind") == "plugin" && StrAt(*it->second, "source") == "loose" && !it->second->Find("replaced_sha256"));
    }
    for (const char* n : {"ESLification\\Test.esp_FormIDMap.txt", "ESLification\\Test.esp.json", "ESLification\\Test.esp.csv"}) {
        auto it = byPath.find(n);
        CHECK(it != byPath.end() && StrAt(*it->second, "kind") == "map" && StrAt(*it->second, "source") == "generated");
    }
    for (const auto& [path, v] : byPath) {
        std::string sha;
        CHECK(FileSha256((o / E4Widen(path)).wstring(), &sha) && sha == StrAt(*v, "sha256"));
    }
    CHECK(StrAt(mf, "plugin") == "Test.esp" && !mf.Find("dry_run"));
    // The injection report: the anomalous patch, untouched, its injected records named.
    {
        const Value* ir = mf.Find("injection_report");
        CHECK(ir && ir->Items().size() == 1 && StrAt(ir->Items()[0], "plugin") == "Anom.esp");
        const Value* recs = ir ? ir->Items()[0].Find("records") : nullptr;
        CHECK(recs && recs->Items().size() == 1 && recs->Items()[0].AsString() == "KYWD 005555");
        std::string text;
        Bytes rb = ReadBytes(proj / L"run.txt");
        text.assign(rb.begin(), rb.end());
        CHECK(text.find("INJECTION REPORT") != std::string::npos && text.find("Anom.esp") != std::string::npos && text.find("KYWD 005555") != std::string::npos &&
              text.find("RESULT: PASSED") != std::string::npos);
        CHECK(out.find("INJECTION REPORT") != std::string::npos);
    }
    // Data is untouched, and so are the plugins the run does not write.
    CHECK(E4Tree(data) == dataBefore);
    // Run again: the target in the out folder is light now.
    out = E4RunBoth(E4Run(temp, o), &rc);
    CHECK(rc == 2 && out.find("already_light") != std::string::npos);
    std::filesystem::remove_all(temp, ec);
}

void TestEslifyRunNotEligible() {
    auto temp = TestTemp() / L"skqeedit_eslify4_stop";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    E4Fixture(temp);
    WriteBytes(temp / L"Data" / L"Test.esp", EslifyPlugin(1.71f, true, {0x2000, 0x2001}, {}, 0x200));  // already light
    auto o = temp / L"out";
    int rc = 0;
    std::string out = E4RunBoth(E4Run(temp, o), &rc);
    CHECK(rc == 2 && out.find("STOP already_light") != std::string::npos);
    const auto proj = E4Project(o, false);
    CHECK(!proj.empty() && std::filesystem::exists(proj / L"plan.json") && std::filesystem::exists(proj / L"run.txt"));
    // Nothing but the project folder was written.
    for (const auto& [rel, sha] : E4Tree(o)) CHECK(rel.rfind("eslification\\projects\\", 0) == 0);
    CHECK(!std::filesystem::exists(proj / L"staging"));
    std::filesystem::remove_all(temp, ec);
}

void TestEslifyRunDryAndPlan() {
    auto temp = TestTemp() / L"skqeedit_eslify4_dry";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    E4Fixture(temp);
    auto data = temp / L"Data";
    const auto dataBefore = E4Tree(data);
    auto o = temp / L"out";
    int rc = 0;
    std::string out = E4RunBoth(E4Run(temp, o, L"--dry-run"), &rc);
    CHECK(rc == 0);
    const auto dry = E4Project(o, true);
    CHECK(!dry.empty() && std::filesystem::exists(dry / L"would_write.txt") && std::filesystem::exists(dry / L"plan.json") && std::filesystem::exists(dry / L"run.txt"));
    // A dry run writes the project folder only.
    for (const auto& [rel, sha] : E4Tree(o)) CHECK(rel.rfind("eslification\\projects\\", 0) == 0);
    CHECK(!std::filesystem::exists(o / L"Test.esp") && !std::filesystem::exists(dry / L"staging") && !std::filesystem::exists(dry / L"out_manifest.json"));
    {
        Bytes b = ReadBytes(dry / L"would_write.txt");
        std::string t(b.begin(), b.end());
        for (const char* n : {"Test.esp", "Act.esp", "Inact.esp", "Miss.esp", "ESLification\\Test.esp_FormIDMap.txt", "ESLification\\Test.esp.json", "ESLification\\Test.esp.csv"})
            CHECK(t.find(n) != std::string::npos);
        CHECK(t.find("Anom.esp") != std::string::npos && t.find("not touched") != std::string::npos);
    }
    {
        Value p = ReadJsonFile(dry / L"plan.json");
        CHECK(StrAt(p, "overlay") == E4Narrow(std::filesystem::absolute(o).wstring()) && p.Find("outside_files") && StrAt(*p.Find("outside_files"), "status") == "inventoried");
        const Value* st = p.Find("stamps");
        CHECK(st && !st->Items().empty() && !StrAt(st->Items()[0], "path").empty());
    }
    // plan-check accepts it (the stamp of plan.json was renewed), then run <plan dir> makes the real run.
    out = E4RunBoth(L"eslify plan-check " + Q(dry), &rc);
    CHECK(rc == 0);
    out = E4RunBoth(L"eslify run " + Q(dry) + L" --out " + Q(o) + L" --no-scripts", &rc);
    if (rc != 0) printf("%s\n", out.c_str());
    CHECK(rc == 0 && out.find("RESULT: PASSED") != std::string::npos);
    for (const wchar_t* n : {L"Test.esp", L"Act.esp", L"Inact.esp", L"Miss.esp"}) CHECK(std::filesystem::exists(o / n));
    CHECK(!E4Project(o, false).empty() && std::filesystem::exists(E4Project(o, false) / L"out_manifest.json") && std::filesystem::exists(dry / L"would_write.txt"));
    CHECK(E4Tree(data) == dataBefore);
    // A plan made for one out folder is not run into another.
    std::filesystem::create_directories(temp / L"other");
    out = E4RunBoth(L"eslify run " + Q(dry) + L" --out " + Q(temp / L"other") + L" --no-scripts", &rc);
    CHECK(rc == 2 && out.find("another out folder") != std::string::npos);
    CHECK(FilesIn(temp / L"other") == 0);
    // A plan of `eslify plan` (no overlay) is not run either.
    out = E4RunBoth(L"eslify plan --data " + Q(data) + L" --plugin Test.esp --load-order " + Q(temp / L"lo.txt") + L" --out-plan " + Q(temp / L"plain"), &rc);
    CHECK(rc == 0);
    out = E4RunBoth(L"eslify run " + Q(temp / L"plain") + L" --out " + Q(temp / L"other") + L" --no-scripts", &rc);
    CHECK(rc == 2 && out.find("without --overlay") != std::string::npos);
    std::filesystem::remove_all(temp, ec);
}

void TestEslifyRunStaleAndVerifyFail() {
    auto temp = TestTemp() / L"skqeedit_eslify4_stale";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    E4Fixture(temp);
    auto data = temp / L"Data";
    int rc = 0;
    std::string out;
    // A plugin added to Data after the plan: refused, nothing written.
    {
        auto o = temp / L"out_a";
        out = E4RunBoth(E4Run(temp, o, L"--dry-run"), &rc);
        CHECK(rc == 0);
        const auto dry = E4Project(o, true);
        WriteBytes(data / L"Zz New.esp", EslifyDependent(1.71f, EslifyWeapGroup({Rec("WEAP", 0, 0x02000800, Weap("W", {0x01002000}))})));
        out = E4RunBoth(L"eslify run " + Q(dry) + L" --out " + Q(o) + L" --no-scripts", &rc);
        CHECK(rc == 2 && out.find("Zz New.esp (added)") != std::string::npos);
        CHECK(!std::filesystem::exists(o / L"Test.esp") && E4Project(o, false).empty());
        for (const auto& [rel, sha] : E4Tree(o)) CHECK(rel.rfind("eslification\\projects\\", 0) == 0);
        std::filesystem::remove(data / L"Zz New.esp");
        // A plugin put into the out folder after the plan is noticed too (the listing covers the overlay).
        WriteBytes(o / L"Yy.esp", EslifyDependent(1.71f, EslifyWeapGroup({Rec("WEAP", 0, 0x02000800, Weap("W", {0x01002000}))})));
        out = E4RunBoth(L"eslify run " + Q(dry) + L" --out " + Q(o) + L" --no-scripts", &rc);
        CHECK(rc == 2 && out.find("Yy.esp (added)") != std::string::npos);
        CHECK(!std::filesystem::exists(o / L"Test.esp"));
    }
    // A plan whose numbering the staged plugins do not follow fails verify: staging is removed, the out folder is unchanged.
    {
        auto o = temp / L"out_b";
        out = E4RunBoth(E4Run(temp, o, L"--dry-run"), &rc);
        CHECK(rc == 0);
        const auto dry = E4Project(o, true);
        Bytes b = ReadBytes(dry / L"plan.json");
        std::string text(b.begin(), b.end());
        const size_t at = text.find("\"000805\"");
        CHECK(at != std::string::npos);
        if (at != std::string::npos) text.replace(at, 8, "\"000806\"");
        WriteText(dry / L"plan.json", text);
        std::string sha;
        CHECK(FileSha256((dry / L"plan.json").wstring(), &sha));
        WriteText(dry / L"plan.sha256", sha + "\n");
        out = E4RunBoth(L"eslify run " + Q(dry) + L" --out " + Q(o) + L" --no-scripts", &rc);
        CHECK(rc == 2 && out.find("FAIL") != std::string::npos && out.find("RESULT: FAILED") != std::string::npos);
        for (const auto& [rel, s] : E4Tree(o)) CHECK(rel.rfind("eslification\\projects\\", 0) == 0);
        const auto proj = E4Project(o, false);
        CHECK(!proj.empty() && std::filesystem::exists(proj / L"verify.txt") && std::filesystem::exists(proj / L"run.txt") && std::filesystem::exists(proj / L"plan.json"));
        CHECK(!std::filesystem::exists(proj / L"staging") && !std::filesystem::exists(proj / L"out_manifest.json"));
    }
    std::filesystem::remove_all(temp, ec);
}

void TestEslifyRunBackup() {
    auto temp = TestTemp() / L"skqeedit_eslify4_backup";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    E4Fixture(temp);
    auto o = temp / L"out";
    std::filesystem::create_directories(o / L"ESLification");
    WriteText(o / L"ESLification" / L"Test.esp_FormIDMap.txt", "an older map");
    WriteText(o / L"ESLification" / L"Test.esp.json", "{}");
    int rc = 0;
    // An existing catalog map that is not the new numbering stops the run (M4), unless --replace-catalog-map says to replace it.
    std::string out = E4RunBoth(E4Run(temp, o), &rc);
    CHECK(rc == 2 && out.find("catalog_map_differs") != std::string::npos && out.find("--replace-catalog-map") != std::string::npos);
    CHECK(!std::filesystem::exists(o / L"Test.esp"));
    out = E4RunBoth(E4Run(temp, o, L"--replace-catalog-map"), &rc);
    CHECK(rc == 0);
    // (the second run's own project: the stopped first run has one too, and the name order of the two is the clock's)
    const auto proj = E4ProjectOfRun(out);
    CHECK(!proj.empty() && std::filesystem::exists(proj / L"out_manifest.json") && proj.parent_path() == o / L"ESLification" / L"projects");
    const std::string oldMap = "an older map", oldJson = "{}";
    CHECK(ReadBytes(proj / L"backup" / L"ESLification" / L"Test.esp_FormIDMap.txt") == Bytes(oldMap.begin(), oldMap.end()));
    CHECK(ReadBytes(proj / L"backup" / L"ESLification" / L"Test.esp.json") == Bytes(oldJson.begin(), oldJson.end()));
    CHECK(!std::filesystem::exists(proj / L"backup" / L"Test.esp"));
    Value mf = ReadJsonFile(proj / L"out_manifest.json");
    int replaced = 0;
    if (const Value* files = mf.Find("files"))
        for (const Value& f : files->Items()) {
            const std::string path = StrAt(f, "path");
            if (path == "ESLification\\Test.esp_FormIDMap.txt" || path == "ESLification\\Test.esp.json") {
                // SHA-256 of "an older map" / "{}".
                std::string sha;
                FileSha256((proj / L"backup" / E4Widen(path)).wstring(), &sha);
                CHECK(StrAt(f, "replaced_sha256") == sha && !sha.empty());
                ++replaced;
            } else {
                CHECK(!f.Find("replaced_sha256"));
            }
        }
    CHECK(replaced == 2);
    // The new text map is the map, not the old text.
    EslMap em;
    std::string err;
    CHECK(ReadEslMap((o / L"ESLification" / L"Test.esp_FormIDMap.txt").wstring(), &em, &err) && em.rows.size() == 5);
    std::filesystem::remove_all(temp, ec);
}

// A dependent of two plugins: Dep.esp masters Skyrim.esm, Test.esp, Test2.esp; one WEAP naming a keyword of each.
Bytes E4DepOfTwo() {
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 1, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("MAST", Str("Test.esp")), Sub("DATA", Bytes(8, 0)),
                       Sub("MAST", Str("Test2.esp")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    return Join({Rec("TES4", 0, 0, tes4), EslifyWeapGroup({Rec("WEAP", 0, 0x03000800, Weap("W", {0x01002000, 0x02003000}))})});
}

bool E4Has(const Bytes& b, std::initializer_list<uint8_t> needle) {
    const Bytes n(needle);
    return std::search(b.begin(), b.end(), n.begin(), n.end()) != b.end();
}

void TestEslifyRunOverlay() {
    auto temp = TestTemp() / L"skqeedit_eslify4_overlay";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    auto data = temp / L"Data";
    std::filesystem::create_directories(data);
    WriteBytes(data / L"Test.esp", EslifyPlugin(1.71f, true, {0x2000, 0x2001}));
    WriteBytes(data / L"Test2.esp", EslifyPlugin(1.71f, true, {0x3000, 0x3001}));
    WriteBytes(data / L"Dep.esp", E4DepOfTwo());
    WriteText(temp / L"lo.txt", "*Test.esp\n*Test2.esp\n*Dep.esp\n");
    const auto dataBefore = E4Tree(data);
    auto o = temp / L"out";
    int rc = 0;
    std::string out = E4RunBoth(E4Run(temp, o), &rc);
    CHECK(rc == 0);
    Bytes dep1 = ReadBytes(o / L"Dep.esp");
    CHECK(E4Has(dep1, {0x00, 0x08, 0x00, 0x01}) && !E4Has(dep1, {0x00, 0x20, 0x00, 0x01}) && E4Has(dep1, {0x00, 0x30, 0x00, 0x02}));
    // The second target: its plan reads Dep.esp from the out folder.
    out = E4RunBoth(E4Run(temp, o, L"", L"Test2.esp"), &rc);
    if (rc != 0) printf("%s\n", out.c_str());
    CHECK(rc == 0);
    Bytes dep2 = ReadBytes(o / L"Dep.esp");
    CHECK(E4Has(dep2, {0x00, 0x08, 0x00, 0x01}) && E4Has(dep2, {0x00, 0x08, 0x00, 0x02}) && !E4Has(dep2, {0x00, 0x30, 0x00, 0x02}));
    CHECK(std::filesystem::exists(o / L"Test.esp") && std::filesystem::exists(o / L"Test2.esp"));
    const auto proj2 = E4Project(o, false, L"Test2.esp");
    CHECK(!proj2.empty());
    // The earlier copy went to the backup; the plan read the out folder's copy.
    CHECK(ReadBytes(proj2 / L"backup" / L"Dep.esp") == dep1);
    {
        Value p = ReadJsonFile(proj2 / L"plan.json");
        bool fromOut = false;
        if (const Value* st = p.Find("stamps"))
            for (const Value& s : st->Items())
                if (StrAt(s, "plugin") == "Dep.esp") fromOut = StrAt(s, "path") == E4Narrow((std::filesystem::absolute(o) / L"Dep.esp").wstring());
        CHECK(fromOut);
        Value mf = ReadJsonFile(proj2 / L"out_manifest.json");
        bool depSource = false, depReplaced = false;
        if (const Value* files = mf.Find("files"))
            for (const Value& f : files->Items())
                if (StrAt(f, "path") == "Dep.esp") {
                    depSource = StrAt(f, "source") == "out";
                    std::string sha;
                    FileSha256((proj2 / L"backup" / L"Dep.esp").wstring(), &sha);
                    depReplaced = StrAt(f, "replaced_sha256") == sha;
                }
        CHECK(depSource && depReplaced);
    }
    // The target of the first run is in the out folder, light: planning it again stops.
    out = E4RunBoth(E4Run(temp, o), &rc);
    CHECK(rc == 2 && out.find("already_light") != std::string::npos);
    CHECK(E4Tree(data) == dataBefore);
    std::filesystem::remove_all(temp, ec);
}

// ---- review round: stale and used plans, the commit, locks, junctions, the journal ------------------------------------

// Test.esp, Test2.esp and Dep.esp (a dependent of both) in Data, as the overlay test has them.
void E4OverlayFixture(const std::filesystem::path& temp) {
    auto data = temp / L"Data";
    std::filesystem::create_directories(data);
    WriteBytes(data / L"Test.esp", EslifyPlugin(1.71f, true, {0x2000, 0x2001}));
    WriteBytes(data / L"Test2.esp", EslifyPlugin(1.71f, true, {0x3000, 0x3001}));
    WriteBytes(data / L"Dep.esp", E4DepOfTwo());
    WriteText(temp / L"lo.txt", "*Test.esp\n*Test2.esp\n*Dep.esp\n");
}

std::string E4Sha(const std::filesystem::path& p) {
    std::string sha;
    FileSha256(p.wstring(), &sha);
    return sha;
}

// The out folder's files other than the projects (what a refused or rolled back run must leave as it was).
std::map<std::string, std::string> E4OutsideProjects(const std::filesystem::path& out) {
    auto t = E4Tree(out);
    for (auto it = t.begin(); it != t.end();) {
        if (it->first.rfind("eslification\\projects\\", 0) == 0) it = t.erase(it);
        else ++it;
    }
    return t;
}

bool E4Junction(const std::filesystem::path& link, const std::filesystem::path& target) { return MakeDirLink(link, target);
}

size_t E4ProjectCount(const std::filesystem::path& out) {
    size_t n = 0;
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(out / L"ESLification" / L"projects", ec)) n += e.is_directory(ec);
    return n;
}

// H1: a dry-run plan that read a plugin from Data is refused once the out folder holds a newer copy of it; a plan that was run
// is not run again.
void TestEslifyRunStalePlanAndReuse() {
    auto temp = TestTemp() / L"skqeedit_eslify4_h1";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    E4OverlayFixture(temp);
    auto data = temp / L"Data";
    const auto dataBefore = E4Tree(data);
    auto o = temp / L"out";
    int rc = 0;
    std::string out = E4RunBoth(E4Run(temp, o, L"--dry-run", L"Test2.esp"), &rc);
    CHECK(rc == 0);
    const auto dry2 = E4Project(o, true, L"Test2.esp");
    out = E4RunBoth(E4Run(temp, o), &rc);  // Test.esp: writes out\Dep.esp (the first renumbering)
    CHECK(rc == 0);
    const std::string depSha = E4Sha(o / L"Dep.esp");
    const auto before = E4OutsideProjects(o);
    out = E4RunBoth(L"eslify plan-check " + Q(dry2), &rc);
    CHECK(rc == 2 && out.find("Dep.esp") != std::string::npos && out.find("a newer copy") != std::string::npos);
    out = E4RunBoth(L"eslify run " + Q(dry2) + L" --out " + Q(o) + L" --no-scripts", &rc);
    CHECK(rc == 2 && out.find("stale or refused") != std::string::npos && out.find("a newer copy") != std::string::npos);
    CHECK(E4Sha(o / L"Dep.esp") == depSha && !std::filesystem::exists(o / L"Test2.esp") && E4OutsideProjects(o) == before);
    // A plan that was run is not run again.
    auto o2 = temp / L"out2";
    out = E4RunBoth(E4Run(temp, o2, L"--dry-run"), &rc);
    CHECK(rc == 0);
    const auto dry = E4Project(o2, true);
    out = E4RunBoth(L"eslify run " + Q(dry) + L" --out " + Q(o2) + L" --no-scripts", &rc);
    CHECK(rc == 0);
    CHECK(std::filesystem::exists(dry / L"committed.txt"));
    const size_t projects = E4ProjectCount(o2);
    const auto after = E4Tree(o2);
    out = E4RunBoth(L"eslify run " + Q(dry) + L" --out " + Q(o2) + L" --no-scripts", &rc);
    CHECK(rc == 2 && out.find("already run") != std::string::npos);
    // The committed project itself is no plan to run either.
    out = E4RunBoth(L"eslify run " + Q(E4Project(o2, false)) + L" --out " + Q(o2) + L" --no-scripts", &rc);
    CHECK(rc == 2 && out.find("already run") != std::string::npos);
    CHECK(E4Tree(o2) == after && E4ProjectCount(o2) == projects);
    // L4: a committed project is not verified again (its plan no longer describes what the run read); the refusal says so.
    out = E4RunBoth(L"eslify verify " + Q(E4Project(o2, false)) + L" --compacted " + Q(o2), &rc);
    CHECK(rc == 2 && out.find("already wrote into its out folder") != std::string::npos);
    CHECK(E4Tree(data) == dataBefore);
    std::filesystem::remove_all(temp, ec);
}

// H2: an out file that is a hard link of a Data file (a mod manager's deploy) is never written into: moved away, not
// overwritten; and when it cannot be moved (open in another program) the run stops before touching anything.
void TestEslifyRunHardlinkedDestination() {
    auto temp = TestTemp() / L"skqeedit_eslify4_hardlink";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    E4Fixture(temp);
    auto data = temp / L"Data";
    auto o = temp / L"out";
    std::filesystem::create_directories(o / L"ESLification");
    const bool linked = skqe::platform::HardLink((o / L"Act.esp"), (data / L"Act.esp"));
    if (!linked) {
        printf("  (no hard link could be made: H2 not run)\n");
        std::filesystem::remove_all(temp, ec);
        return;
    }
    const auto dataBefore = E4Tree(data);
    const auto outBefore = E4OutsideProjects(o);
    int rc = 0;
#ifdef _WIN32
    {
        HANDLE h = CreateFileW((o / L"Act.esp").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(h != INVALID_HANDLE_VALUE);
        std::string out = E4RunBoth(E4Run(temp, o), &rc);
        CHECK(rc == 2 && out.find("Act.esp") != std::string::npos && out.find("cannot be replaced") != std::string::npos);
        CHECK(E4Tree(data) == dataBefore && E4OutsideProjects(o) == outBefore);
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
#else
    SKIP_TEST("a destination held open without delete sharing is a Windows case (the hard link part runs here)");
#endif
    const Bytes oldAct = ReadBytes(data / L"Act.esp");
    std::string out = E4RunBoth(E4Run(temp, o), &rc);
    CHECK(rc == 0);
    CHECK(E4Tree(data) == dataBefore);
    CHECK(ReadBytes(o / L"Act.esp") != oldAct);
    CHECK(ReadBytes(E4Project(o, false) / L"backup" / L"Act.esp") == oldAct);
    std::filesystem::remove_all(temp, ec);
}

// H3: a junction under the out folder that leads into --data: nothing is written there.
void TestEslifyRunJunctionIntoData() {
    auto temp = TestTemp() / L"skqeedit_eslify4_junction";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    E4Fixture(temp);
    auto data = temp / L"Data";
    const auto dataBefore = E4Tree(data);
    int rc = 0;
    for (int layout = 0; layout < 2; ++layout) {
        auto o = temp / (layout ? L"out_b" : L"out_a");
        std::filesystem::create_directories(layout ? o / L"ESLification" : o);
        if (!E4Junction(layout ? o / L"ESLification" / L"projects" : o / L"ESLification", data)) {
            printf("  (no junction could be made: H3 not run)\n");
            break;
        }
        for (const wchar_t* more : {L"", L"--dry-run"}) {
            std::string out = E4RunBoth(E4Run(temp, o, more), &rc);
            CHECK(rc == 2 && out.find("inside Data") != std::string::npos);
            CHECK(E4Tree(data) == dataBefore);
        }
    }
    std::filesystem::remove_all(temp, ec);
}

// M1: a file already in the out folder byte for byte is listed as unchanged, with its own hash as the replaced one.
void TestEslifyRunUnchangedInManifest() {
    auto temp = TestTemp() / L"skqeedit_eslify4_unchanged";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    E4Fixture(temp);
    auto o1 = temp / L"out1", o2 = temp / L"out2";
    int rc = 0;
    std::string out = E4RunBoth(E4Run(temp, o1), &rc);
    CHECK(rc == 0);
    std::filesystem::create_directories(o2 / L"ESLification");
    std::filesystem::copy_file(o1 / L"ESLification" / L"Test.esp_FormIDMap.txt", o2 / L"ESLification" / L"Test.esp_FormIDMap.txt", ec);
    const std::string csvSha = E4Sha(o2 / L"ESLification" / L"Test.esp_FormIDMap.txt");
    out = E4RunBoth(E4Run(temp, o2), &rc);
    CHECK(rc == 0);
    const auto proj = E4Project(o2, false);
    Value mf = ReadJsonFile(proj / L"out_manifest.json");
    int unchanged = 0, others = 0;
    if (const Value* files = mf.Find("files"))
        for (const Value& f : files->Items()) {
            const Value* u = f.Find("unchanged");
            if (StrAt(f, "path") == "ESLification\\Test.esp_FormIDMap.txt") {
                CHECK(u && u->kind() == Value::Kind::Bool && u->AsBool() && StrAt(f, "replaced_sha256") == csvSha && StrAt(f, "sha256") == csvSha);
                ++unchanged;
            } else {
                CHECK(!u && !f.Find("replaced_sha256"));
                ++others;
            }
        }
    CHECK(unchanged == 1 && others == 6);
    CHECK(StrAt(mf, "state") == "done");
    CHECK(!std::filesystem::exists(proj / L"backup" / L"ESLification" / L"Test.esp_FormIDMap.txt"));
    CHECK(out.find("1 unchanged") != std::string::npos);
    std::filesystem::remove_all(temp, ec);
}

// M2 / M5: a run that fails while it commits over files already in the out folder puts them back; a committing manifest of an
// earlier run that did not finish refuses the next run; a destination that cannot be replaced stops the run before any move.
void TestEslifyRunJournalAndRollback() {
    auto temp = TestTemp() / L"skqeedit_eslify4_journal";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    E4Fixture(temp);
    auto data = temp / L"Data";
    auto o = temp / L"out";
    std::filesystem::create_directories(o / L"ESLification");
    for (const wchar_t* n : {L"Act.esp", L"Miss.esp"}) std::filesystem::copy_file(data / n, o / n, ec);
    const auto before = E4OutsideProjects(o);
    int rc = 0;
    // A failure on the second move: the first replaced file is restored, nothing new is left behind.
    PutEnvW(L"SKQE_W_TEST_HOOKS", L"1");
    PutEnvW(L"SKQE_W_ESLIFY_FAIL_MOVE", L"1");
    std::string out = E4RunBoth(E4Run(temp, o), &rc);
    PutEnvW(L"SKQE_W_ESLIFY_FAIL_MOVE", L"");
    PutEnvW(L"SKQE_W_TEST_HOOKS", L"");
    CHECK(rc == 2 && out.find("rolled back") != std::string::npos && out.find("nothing was written") == std::string::npos);
    CHECK(E4OutsideProjects(o) == before);
    {
        const auto proj = E4Project(o, false);
        Value mf = ReadJsonFile(proj / L"out_manifest.json");
        CHECK(StrAt(mf, "state") == "rolled_back");
    }
    // The next run is not blocked by a rolled back one.
    out = E4RunBoth(E4Run(temp, o), &rc);
    CHECK(rc == 0 && E4Sha(o / L"Act.esp") != E4Sha(data / L"Act.esp"));
    {
        Value mf = ReadJsonFile(E4Project(o, false) / L"out_manifest.json");
        CHECK(StrAt(mf, "state") == "done");
    }
    // A manifest that says "committing" (a run that died) refuses the next one and says how to recover.
    auto o2 = temp / L"out2";
    std::filesystem::create_directories(o2 / L"ESLification" / L"projects" / L"Old_1");
    WriteText(o2 / L"ESLification" / L"projects" / L"Old_1" / L"out_manifest.json", "{\"format\":\"skqeedit-eslify-manifest\",\"state\":\"committing\",\"files\":[]}");
    const auto before2 = E4Tree(o2);
    out = E4RunBoth(E4Run(temp, o2), &rc);
    CHECK(rc == 2 && out.find("committing") != std::string::npos && out.find("Old_1") != std::string::npos && out.find("recover") != std::string::npos);
    CHECK(E4Tree(o2) == before2);
    // A destination that is open in another program (no delete sharing) stops the run before the first move.
    auto o3 = temp / L"out3";
    std::filesystem::create_directories(o3 / L"ESLification");
    for (const wchar_t* n : {L"Act.esp", L"Miss.esp"}) std::filesystem::copy_file(data / n, o3 / n, ec);
    const auto before3 = E4OutsideProjects(o3);
#ifdef _WIN32
    HANDLE h = CreateFileW((o3 / L"Miss.esp").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(h != INVALID_HANDLE_VALUE);
    out = E4RunBoth(E4Run(temp, o3), &rc);
    CHECK(rc == 2 && out.find("Miss.esp") != std::string::npos && out.find("cannot be replaced") != std::string::npos && out.find("nothing was written") != std::string::npos);
    CHECK(E4OutsideProjects(o3) == before3);
    {
        const auto proj = E4Project(o3, false);
        CHECK(!std::filesystem::exists(proj / L"backup") || E4Tree(proj / L"backup").empty());
        CHECK(!std::filesystem::exists(proj / L"out_manifest.json"));  // refused before anything was journalled
    }
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
#else
    SKIP_TEST("a destination open without delete sharing is a Windows case");
#endif
    std::filesystem::remove_all(temp, ec);
}

// M3: one run at a time per out folder; a lock file left by a dead run does not block.
void TestEslifyRunLock() {
    auto temp = TestTemp() / L"skqeedit_eslify4_lock";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    E4Fixture(temp);
    auto o = temp / L"out";
    std::filesystem::create_directories(o / L"ESLification");
    int rc = 0;
    skqe::platform::FileLock held;
    CHECK(held.Lock(o / L"ESLification" / L"run.lock", false));  // another run holds the lock
    std::string out = E4RunBoth(E4Run(temp, o), &rc);
    CHECK(rc == 2 && out.find("another eslify run") != std::string::npos);
    CHECK(E4Tree(o).size() == 1 && E4Tree(o).count("eslification\\run.lock"));
    held.Unlock();
    // The leftover file (its process is gone) is no lock; the run removes it when it ends.
    WriteText(o / L"ESLification" / L"run.lock", "left behind");
    out = E4RunBoth(E4Run(temp, o), &rc);
    CHECK(rc == 0);
    CHECK(!std::filesystem::exists(o / L"ESLification" / L"run.lock"));
    std::filesystem::remove_all(temp, ec);
}

// M4: the catalog map of the target is read from the out folder first; a different one stops the plan.
void TestEslifyRunCatalogMapDiffers() {
    auto temp = TestTemp() / L"skqeedit_eslify4_catalog";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    E4Fixture(temp);
    auto o = temp / L"out";
    std::filesystem::create_directories(o / L"ESLification");
    auto writeMap = [&](const char* rows) {
        WriteText(o / L"ESLification" / L"Test.esp_FormIDMap.txt",
                  std::string("\xEF\xBB\xBF# ESLification FormID Map v1\r\n!PLUGIN=Test.esp\r\n!MASTERBYTE=01\r\n!STAGING=Test.esp|D:\\Mods\\Test\\\r\n") + rows);
    };
    int rc = 0;
    // A map that numbers the records differently.
    writeMap("01002000|01000801\r\n01002001|01000800\r\n01002002|01000802\r\n01002003|01000803\r\n01002004|01000804\r\n");
    const auto before = E4OutsideProjects(o);
    std::string out = E4RunBoth(E4Run(temp, o, L"--dry-run"), &rc);
    CHECK(rc == 2 && out.find("catalog_map_differs") != std::string::npos);
    out = E4RunBoth(E4Run(temp, o), &rc);
    CHECK(rc == 2 && out.find("catalog_map_differs") != std::string::npos);
    CHECK(E4OutsideProjects(o) == before && !std::filesystem::exists(o / L"Test.esp"));
    // The same numbering: no stop.
    writeMap("01002000|01000800\r\n01002001|01000801\r\n01002002|01000802\r\n01002003|01000803\r\n01002004|01000804\r\n");
    out = E4RunBoth(E4Run(temp, o), &rc);
    CHECK(rc == 0);
    std::filesystem::remove_all(temp, ec);
}

// L1: --out as the last argument, with no value, gets the required sentence. L2: --out in a game folder writes nothing.
void TestEslifyRunOutArgs() {
    auto temp = TestTemp() / L"skqeedit_eslify4_outargs";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    E4Fixture(temp);
    int rc = 0;
    std::string out = E4RunBoth(L"eslify run --data " + Q(temp / L"Data") + L" --plugin Test.esp --out", &rc);
    CHECK(rc == 2 && out.find("eslify run: --out is required: ") != std::string::npos && out.find(kE4Sentence) != std::string::npos);
    auto game = temp / L"fakegame";
    std::filesystem::create_directories(game / L"Data");
    WriteText(game / L"SkyrimSE.exe", "x");
    for (const auto& g : {game / L"Data", game / L"Data" / L"sub", game}) {
        out = E4RunBoth(E4Run(temp, g), &rc);
        CHECK(rc == 2);
        CHECK(FilesIn(game / L"Data") == 0 && !std::filesystem::exists(game / L"ESLification") && !std::filesystem::exists(game / L"Data" / L"ESLification"));
    }
    std::filesystem::remove_all(temp, ec);
}

// A target with the .esl extension and no ESL flag: renumbered, no flag set, the run completes.
void TestEslifyRunEslTarget() {
    auto temp = TestTemp() / L"skqeedit_eslify4_esltarget";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    E4Fixture(temp);
    auto data = temp / L"Data";
    std::filesystem::rename(data / L"Test.esp", data / L"Test.esl", ec);
    // The dependent names Test.esl as its master.
    WriteBytes(data / L"Act.esp", [] {
        Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 1, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("MAST", Str("Test.esl")), Sub("DATA", Bytes(8, 0)),
                           Sub("INTV", Bytes{1, 0, 0, 0})});
        return Join({Rec("TES4", 0, 0, tes4), EslifyWeapGroup({Rec("WEAP", 0, 0x02000800, Weap("W", {0x01002000, 0x01002001}))})});
    }());
    for (const wchar_t* n : {L"Inact.esp", L"Anom.esp", L"Miss.esp", L"Free.esp"}) std::filesystem::remove(data / n, ec);
    WriteText(temp / L"lo.txt", "*Test.esl\n*Act.esp\n");
    auto o = temp / L"out";
    int rc = 0;
    std::string out = E4RunBoth(E4Run(temp, o, L"", L"Test.esl"), &rc);
    if (rc != 0) printf("%s\n", out.c_str());
    CHECK(rc == 0 && out.find("RESULT: PASSED") != std::string::npos);
    Bytes b = ReadBytes(o / L"Test.esl");
    CHECK(b.size() > 10 && (b[9] & 0x02) == 0);
    CHECK(std::filesystem::exists(o / L"Act.esp") && std::filesystem::exists(o / L"ESLification" / L"Test.esl.json"));
    std::filesystem::remove_all(temp, ec);
}

// The masters of a TES4 header whose ONAM list is past 65535 bytes (stored after an XXXX size subrecord), as a big patch has.
void TestEslifyHeaderMastersXxxx() {
    Bytes hedr = F32Bytes(1.71f);
    U32(&hedr, 1);
    U32(&hedr, 0x800);
    Bytes onam(70000, 0);
    Bytes big;
    U32(&big, static_cast<uint32_t>(onam.size()));
    Bytes onamSub = {'O', 'N', 'A', 'M', 0, 0};  // size 0: the XXXX before it holds the real size
    onamSub.insert(onamSub.end(), onam.begin(), onam.end());
    Bytes intv;
    U32(&intv, 1);
    const Bytes body = Join({Sub("HEDR", hedr), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("MAST", Str("Update.esm")),
                             Sub("DATA", Bytes(8, 0)), Sub("XXXX", big), onamSub, Sub("INTV", intv)});
    Bytes file = {'T', 'E', 'S', '4'};
    U32(&file, static_cast<uint32_t>(body.size()));
    U32(&file, 1);
    U32(&file, 0);
    U32(&file, 0);
    U32(&file, 44);
    file = Join({file, body});
    const auto path = TestTemp() / L"xxxx_header.esm";
    WriteBytes(path, file);
    std::vector<std::string> ms;
    std::string why;
    CHECK(skqe::edit::ReadTes4Masters(path.wstring(), &ms, &why));
    CHECK(ms == (std::vector<std::string>{"Skyrim.esm", "Update.esm"}));
    // negative: the ONAM cut short is still refused.
    file.resize(file.size() - 5000);
    WriteBytes(path, file);
    CHECK(!skqe::edit::ReadTes4Masters(path.wstring(), &ms, &why) && !why.empty());
}

void RunEslify4Tests() {
    TestEslifyHeaderMastersXxxx();
    TestEslifyRunOutRules();
    TestEslifyRunPlugins();
    TestEslifyRunNotEligible();
    TestEslifyRunDryAndPlan();
    TestEslifyRunStaleAndVerifyFail();
    TestEslifyRunBackup();
    TestEslifyRunOverlay();
    TestEslifyRunStalePlanAndReuse();
    TestEslifyRunHardlinkedDestination();
    TestEslifyRunJunctionIntoData();
    TestEslifyRunUnchangedInManifest();
    TestEslifyRunJournalAndRollback();
    TestEslifyRunLock();
    TestEslifyRunCatalogMapDiffers();
    TestEslifyRunOutArgs();
    TestEslifyRunEslTarget();
}
