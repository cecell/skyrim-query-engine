// ESLification phase 3: `skqeedit eslify run` (plugins only: the outside-files pass is the empty default here), the out
// folder rules, the project folder, backup, manifest, dry-run and the plan it leaves, the overlay of an earlier run.

std::string E4Narrow(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n - 1 : 0), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring E4Widen(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n - 1 : 0), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

// skqeedit with its exit code and stdout + stderr together.
std::string E4RunBoth(const std::wstring& args, int* rc) {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::filesystem::path p = std::filesystem::path(exe).parent_path() / L"skqeedit.exe";
    *rc = -1;
    if (!std::filesystem::exists(p)) return {};
    std::wstring cmd = L"\"\"" + p.wstring() + L"\" " + args + L" 2>&1\"";
    FILE* f = _wpopen(cmd.c_str(), L"rb");
    if (!f) return {};
    std::string out;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
    *rc = _pclose(f);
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
        for (auto& c : rel) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        m[rel] = sha;
    }
    return m;
}

// The project folder of a plugin in an out folder (the last one by name); `dry`: the _dry-run ones or the others.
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
    return L"eslify run --data " + Q(temp / L"Data") + L" --plugin " + plugin + L" --load-order " + Q(temp / lo) + L" --out " + Q(out) + L" " + more;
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
    out = E4RunBoth(L"eslify run " + Q(dry) + L" --out " + Q(o), &rc);
    if (rc != 0) printf("%s\n", out.c_str());
    CHECK(rc == 0 && out.find("RESULT: PASSED") != std::string::npos);
    for (const wchar_t* n : {L"Test.esp", L"Act.esp", L"Inact.esp", L"Miss.esp"}) CHECK(std::filesystem::exists(o / n));
    CHECK(!E4Project(o, false).empty() && std::filesystem::exists(E4Project(o, false) / L"out_manifest.json") && std::filesystem::exists(dry / L"would_write.txt"));
    CHECK(E4Tree(data) == dataBefore);
    // A plan made for one out folder is not run into another.
    std::filesystem::create_directories(temp / L"other");
    out = E4RunBoth(L"eslify run " + Q(dry) + L" --out " + Q(temp / L"other"), &rc);
    CHECK(rc == 2 && out.find("another out folder") != std::string::npos);
    CHECK(FilesIn(temp / L"other") == 0);
    // A plan of `eslify plan` (no overlay) is not run either.
    out = E4RunBoth(L"eslify plan --data " + Q(data) + L" --plugin Test.esp --load-order " + Q(temp / L"lo.txt") + L" --out-plan " + Q(temp / L"plain"), &rc);
    CHECK(rc == 0);
    out = E4RunBoth(L"eslify run " + Q(temp / L"plain") + L" --out " + Q(temp / L"other"), &rc);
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
        out = E4RunBoth(L"eslify run " + Q(dry) + L" --out " + Q(o), &rc);
        CHECK(rc == 2 && out.find("Zz New.esp (added)") != std::string::npos);
        CHECK(!std::filesystem::exists(o / L"Test.esp") && E4Project(o, false).empty());
        for (const auto& [rel, sha] : E4Tree(o)) CHECK(rel.rfind("eslification\\projects\\", 0) == 0);
        std::filesystem::remove(data / L"Zz New.esp");
        // A plugin put into the out folder after the plan is noticed too (the listing covers the overlay).
        WriteBytes(o / L"Yy.esp", EslifyDependent(1.71f, EslifyWeapGroup({Rec("WEAP", 0, 0x02000800, Weap("W", {0x01002000}))})));
        out = E4RunBoth(L"eslify run " + Q(dry) + L" --out " + Q(o), &rc);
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
        out = E4RunBoth(L"eslify run " + Q(dry) + L" --out " + Q(o), &rc);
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
    std::string out = E4RunBoth(E4Run(temp, o), &rc);
    CHECK(rc == 0);
    const auto proj = E4Project(o, false);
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

void RunEslify4Tests() {
    TestEslifyRunOutRules();
    TestEslifyRunPlugins();
    TestEslifyRunNotEligible();
    TestEslifyRunDryAndPlan();
    TestEslifyRunStaleAndVerifyFail();
    TestEslifyRunBackup();
    TestEslifyRunOverlay();
}
