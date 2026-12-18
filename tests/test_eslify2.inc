// ESLification phase 2: the catalog map text (the catalog's own format), file stamps, `skqe-w eslify plan` and
// `skqe-w eslify verify`. Fixtures are hand-built plugins in a scratch Data folder.

// skqe-w with its exit code (RunSkqeedit gives the output only).
std::string RunSkqeeditRc(const std::wstring& args, int* rc) {
    const std::wstring exe = skqe::platform::ExePath();
    std::filesystem::path p = std::filesystem::path(exe).parent_path() / kSkqeWExe;
    *rc = -1;
    if (!std::filesystem::exists(p)) return {};
    std::string out;
    *rc = RunCaptured(L"\"" + p.wstring() + L"\" " + args, &out);
    return out;
}

// A dependent of Test.esp (masters Skyrim.esm = 0, Test.esp = 1): a WEAP of its own naming keywords, plus extra records.
Bytes EslifyDependent(float version, const Bytes& records, uint32_t count = 1) {
    Bytes tes4 = Join({Sub("HEDR", Hedr(version, count, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("MAST", Str("Test.esp")),
                       Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    return Join({Rec("TES4", 0, 0, tes4), records});
}

Bytes EslifyWeapGroup(std::initializer_list<Bytes> recs) {
    Bytes body;
    for (const Bytes& r : recs) body.insert(body.end(), r.begin(), r.end());
    return Group(Label("WEAP"), 0, body);
}

Value ReadJsonFile(const std::filesystem::path& p) {
    Value v;
    std::string err;
    Bytes b = ReadBytes(p);
    if (!ParseJson(std::string(b.begin(), b.end()), &v, &err)) {
        printf("  %ls: not JSON: %s\n", PW(p), PW(err));
        return Value::Map();
    }
    return v;
}

const Value* DependentOf(const Value& plan, const char* name) {
    const Value* deps = plan.Find("dependents");
    if (deps)
        for (const Value& d : deps->Items())
            if (StrAt(d, "plugin") == name) return &d;
    return nullptr;
}

int64_t IntAt(const Value& v, const char* key) {
    const Value* x = v.Find(key);
    int64_t n = -1;
    return x && x->ToInt(&n) ? n : -1;
}

// The catalog map text: reading (header lines, v1 and v2 rows, merge maps), writing, apply-map on it.
void TestEslifyMapText() {
    auto temp = TestTemp() / L"skqeedit_eslify2_map";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    std::filesystem::create_directories(temp / L"ESLification");
    // A compaction map as the catalog holds it, with a repeated !STAGING header line and a BOM.
    WriteText(temp / L"ESLification" / L"Test.esp_FormIDMap.txt",
              "\xEF\xBB\xBF# ESLification FormID Map v1 (emitted by the catalog tool)\r\n!PLUGIN=Test.esp\r\n!MASTERBYTE=01\r\n"
              "!UPDATEDMASTERINDEX=-1\r\n!UPDATEBYTE=0\r\n!CELLMASTER=\r\n!STAGING=Test.esp|D:\\Mods\\Test\\\r\n!STAGING=(asset source)|D:\\Mods\\Other\\\r\n"
              "01002000|01000800\r\n01002001|01000801\r\n");
    EslMap m;
    std::string err;
    CHECK(ReadEslMap((temp / L"ESLification" / L"Test.esp_FormIDMap.txt").wstring(), &m, &err));
    CHECK(m.Plugin() == "Test.esp" && m.Kind().empty() && m.IsCompaction() && m.rows.size() == 2);
    CHECK(m.rows[0].oldObj == 0x2000 && m.rows[0].newObj == 0x800 && m.rows[1].oldObj == 0x2001 && m.rows[1].newObj == 0x801);
    CHECK(m.header["MASTERBYTE"] == "01" && m.header.count("CELLMASTER") && m.header["CELLMASTER"].empty());
    CHECK(FindCatalogMap(temp.wstring(), "Test.esp") == (temp / L"ESLification" / L"Test.esp_FormIDMap.txt").wstring());
    CHECK(FindCatalogMap(temp.wstring(), "Nothing.esp").empty());
    // ReadMapDocument takes the .txt as a map document.
    MapDocument d;
    CHECK(ReadMapDocument((temp / L"ESLification" / L"Test.esp_FormIDMap.txt").wstring(), &d, &err) && d.plugin == "Test.esp" && d.rows.size() == 2 &&
          d.rows[0].oldId == 0x2000 && d.rows[0].newId == 0x800);
    // Version 2 merge map: read with flags, signature and editor ID; not applied.
    WriteText(temp / L"ESLification" / L"Old.esp_MergeMap.txt",
              "\xEF\xBB\xBF# ESLification FormID Map v2 (emitted by cm_MergePlugins v2)\r\n!FORMAT=2\r\n!KIND=MERGE\r\n!PLUGIN=Old.esp\r\n"
              "!NEWPLUGIN=Big.esp\r\n!PATCH=A.esp|patched\r\n!PATCH=B.esp|patched\r\n000800|0A1234|R|KYWD|SomeKeyword\r\n000801|000801|K|WEAP|SomeWeapon\r\n"
              "000802|0A5678|J|KYWD|Injected\r\n");
    EslMap mm;
    CHECK(ReadEslMap((temp / L"ESLification" / L"Old.esp_MergeMap.txt").wstring(), &mm, &err));
    CHECK(mm.Kind() == "MERGE" && !mm.IsCompaction() && mm.NewPlugin() == "Big.esp" && mm.rows.size() == 3 && mm.repeated.size() == 2);
    CHECK(mm.rows[0].oldObj == 0x800 && mm.rows[0].newObj == 0xA1234 && mm.rows[0].flags == "R" && mm.rows[0].signature == "KYWD" && mm.rows[0].editorId == "SomeKeyword");
    CHECK(mm.rows[2].flags == "J");
    CHECK(!ReadMapDocument((temp / L"ESLification" / L"Old.esp_MergeMap.txt").wstring(), &d, &err) && err.find("merge map") != std::string::npos);
    // The version and rename kinds read too.
    WriteText(temp / L"ESLification" / L"R.esp_RenameMap.txt", "# x\n!FORMAT=2\n!KIND=RENAME\n!PLUGIN=R.esp\n!NEWPLUGIN=R2.esp\n");
    EslMap rm;
    CHECK(ReadEslMap((temp / L"ESLification" / L"R.esp_RenameMap.txt").wstring(), &rm, &err) && rm.Kind() == "RENAME" && rm.NewPlugin() == "R2.esp" && rm.rows.empty());
    WriteText(temp / L"ESLification" / L"V.esp_VersionMap.txt", "!KIND=VERSION\n!PLUGIN=V.esp\n000800|000900|R\n");
    EslMap vm;
    CHECK(ReadEslMap((temp / L"ESLification" / L"V.esp_VersionMap.txt").wstring(), &vm, &err) && vm.Kind() == "VERSION" && vm.rows.size() == 1);
    // No !PLUGIN: refused.
    WriteText(temp / L"bad.txt", "000800|000900\n");
    CHECK(!ReadEslMap((temp / L"bad.txt").wstring(), &mm, &err) && err.find("!PLUGIN") != std::string::npos);

    // Writing: header lines, CRLF, only the records that change, own index in the row bytes; read back.
    MapDocument w;
    w.plugin = "Test.esp";
    w.rows.push_back({0x2000, 0x800, true, "KYWD", "A", "x"});
    w.rows.push_back({0x801, 0x801, true, "KYWD", "B", "unchanged"});
    w.rows.push_back({0x2002, 0x802, true, "KYWD", "C", "x"});
    std::string text = EslMapText(w, 0x1A);
    CHECK(text.compare(0, 3, "\xEF\xBB\xBF") == 0 && text.find("# ESLification FormID Map v1") == 3);
    CHECK(text.find("!PLUGIN=Test.esp\r\n!MASTERBYTE=1A\r\n!UPDATEDMASTERINDEX=-1\r\n!UPDATEBYTE=0\r\n!CELLMASTER=\r\n1A002000|1A000800\r\n1A002002|1A000802\r\n") != std::string::npos);
    CHECK(text.find("801") == std::string::npos);
    CHECK(WriteEslMap((temp / L"w.txt").wstring(), w, 0x1A, &err));
    EslMap back;
    CHECK(ReadEslMap((temp / L"w.txt").wstring(), &back, &err) && back.rows.size() == 2 && back.rows[1].oldObj == 0x2002 && back.header["MASTERBYTE"] == "1A");
    CHECK(!WriteEslMap(L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\Skyrim Special Edition\\Data\\x_FormIDMap.txt", w, 1, &err));

    // apply-map takes the .txt: on the target, and on a dependent.
    auto data = temp / L"Data";
    std::filesystem::create_directories(data);
    WriteBytes(data / L"Test.esp", EslifyPlugin(1.71f, true, {0x2000, 0x2001}));
    WriteBytes(data / L"Dep.esp", EslifyDependent(1.71f, EslifyWeapGroup({Rec("WEAP", 0, 0x02000800, Weap("W", {0x01002000, 0x01002001}))})));
    Value v = RunJson(L"apply-map " + Q(data / L"Test.esp") + L" --map " + Q(temp / L"ESLification" / L"Test.esp_FormIDMap.txt") + L" --out " + Q(temp / L"o1" / L"Test.esp") + L" --no-map-doc");
    CHECK(OkOf(v) && std::filesystem::exists(temp / L"o1" / L"Test.esp"));
    {
        Bytes b = ReadBytes(temp / L"o1" / L"Test.esp");
        std::string e2;
        auto p = Plugin::FromMemory(b.data(), b.size(), "Test.esp", g_catalog, &e2);
        CHECK(p && p->Find(0x01000800) && p->Find(0x01000801) && !p->Find(0x01002000));
    }
    v = RunJson(L"apply-map " + Q(data / L"Dep.esp") + L" --map " + Q(temp / L"ESLification" / L"Test.esp_FormIDMap.txt") + L" --out " + Q(temp / L"o2" / L"Dep.esp") + L" --no-map-doc --data " + Q(data));
    CHECK(OkOf(v));
    {
        Bytes b = ReadBytes(temp / L"o2" / L"Dep.esp");
        std::string e2;
        auto p = Plugin::FromMemory(b.data(), b.size(), "Dep.esp", g_catalog, &e2);
        bool found = false;
        if (p)
            for (const auto& f : p->Fields(*p->Find(0x02000800)))
                if (f.sig == "KWDA") {
                    std::string j;
                    WriteJson(f.value, &j);
                    found = j.find("000800") != std::string::npos && j.find("000801") != std::string::npos && j.find("002000") == std::string::npos;
                }
        CHECK(found);
    }
    // A merge map is refused by apply-map.
    v = RunJson(L"apply-map " + Q(data / L"Dep.esp") + L" --map " + Q(temp / L"ESLification" / L"Old.esp_MergeMap.txt") + L" --out " + Q(temp / L"o3" / L"Dep.esp") + L" --no-map-doc");
    CHECK(!OkOf(v) || !std::filesystem::exists(temp / L"o3" / L"Dep.esp"));
    CHECK(!std::filesystem::exists(temp / L"o3" / L"Dep.esp"));
    std::filesystem::remove_all(temp, ec);
}

void TestEslifyStamp() {
    auto temp = TestTemp() / L"skqeedit_eslify2_stamp";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    std::filesystem::create_directories(temp);
    WriteText(temp / L"a.bin", "123456789");
    FileStamp s;
    CHECK(StampFile((temp / L"a.bin").wstring(), &s));
    CHECK(s.size == 9 && s.crc32 == "CBF43926");
    WriteText(temp / L"b.bin", "abc");
    CHECK(StampFile((temp / L"b.bin").wstring(), &s) && s.sha256 == "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD");
    WriteText(temp / L"empty.bin", "");
    CHECK(StampFile((temp / L"empty.bin").wstring(), &s) && s.size == 0 && s.crc32 == "00000000" &&
          s.sha256 == "E3B0C44298FC1C149AFBF4C8996FB92427AE41E4649B934CA495991B7852B855");
    CHECK(!StampFile((temp / L"missing.bin").wstring(), &s));
    std::filesystem::remove_all(temp, ec);
}

// Replaces the first occurrence of `from` by `to` (same length) in a file.
bool PatchFile(const std::filesystem::path& p, const Bytes& from, const Bytes& to) {
    Bytes b = ReadBytes(p);
    auto it = std::search(b.begin(), b.end(), from.begin(), from.end());
    if (it == b.end() || from.size() != to.size()) return false;
    std::copy(to.begin(), to.end(), it);
    WriteBytes(p, b);
    return true;
}

void TestEslifyPlanAndVerify() {
    auto temp = TestTemp() / L"skqeedit_eslify2_plan";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    auto data = temp / L"Data";
    std::filesystem::create_directories(data);
    WriteBytes(data / L"Test.esp", EslifyPlugin(1.71f, true, {0x2000, 0x2001, 0x2002, 0x2003, 0x2004}));
    // Act: a WEAP naming two of the keywords, and a second record that names none.
    WriteBytes(data / L"Act.esp", EslifyDependent(1.71f, EslifyWeapGroup({Rec("WEAP", 0, 0x02000800, Weap("W", {0x01002000, 0x01002001})),
                                                                          Rec("WEAP", 0, 0x02000801, Weap("Other", {}))})));
    // Inact: not in the load order; it overrides a keyword.
    WriteBytes(data / L"Inact.esp", EslifyDependent(1.71f, Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x01002002, Join({Sub("EDID", Str("K")), Sub("CNAM", Bytes{0, 0, 0, 0})})))));
    // Anom: injects a keyword the target does not have.
    WriteBytes(data / L"Anom.esp", EslifyDependent(1.71f, Join({Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x01005555, Join({Sub("EDID", Str("Injected")), Sub("CNAM", Bytes{0, 0, 0, 0})}))),
                                                               EslifyWeapGroup({Rec("WEAP", 0, 0x02000800, Weap("W", {0x01002000}))})})));
    // Miss: names a keyword no record answers, and one that moves.
    WriteBytes(data / L"Miss.esp", EslifyDependent(1.71f, EslifyWeapGroup({Rec("WEAP", 0, 0x02000800, Weap("W", {0x01009999, 0x01002003}))})));
    // Free: no reference to the target at all (it only lists it as a master).
    WriteBytes(data / L"Free.esp", EslifyDependent(1.71f, EslifyWeapGroup({Rec("WEAP", 0, 0x02000800, Weap("W", {}))})));
    WriteText(temp / L"lo.txt", "*Test.esp\n*Act.esp\n*Anom.esp\n*Miss.esp\n*Free.esp\n");
    WriteText(temp / L"lo_all.txt", "*Test.esp\n*Act.esp\n*Inact.esp\n*Anom.esp\n*Miss.esp\n*Free.esp\n");
    const std::wstring plan = Q(temp / L"plan");
    int rc = 0;
    std::string out = RunSkqeeditRc(L"eslify plan --data " + Q(data) + L" --plugin Test.esp --load-order " + Q(temp / L"lo.txt") + L" --out-plan " + plan, &rc);
    CHECK(rc == 0 && out.find("eligible") != std::string::npos);
    CHECK(std::filesystem::exists(temp / L"plan" / L"plan.json") && std::filesystem::exists(temp / L"plan" / L"Test.esp.json") &&
          std::filesystem::exists(temp / L"plan" / L"Test.esp.csv") && std::filesystem::exists(temp / L"plan" / L"Test.esp_FormIDMap.txt"));
    Value p = ReadJsonFile(temp / L"plan" / L"plan.json");
    CHECK(StrAt(p, "format") == "skqeedit-eslify-plan");
    const Value* eligible = p.Find("eligible");
    CHECK(eligible && eligible->AsBool());
    const Value* t = p.Find("target");
    CHECK(t && StrAt(*t, "range") == "0x800-0xFFF" && IntAt(*t, "own_records") == 5 && IntAt(*t, "renumbered") == 5 && IntAt(*t, "kept") == 0 &&
          StrAt(*t, "next_object_id") == "000805" && IntAt(*t, "own_index") == 1 && t->Find("esl_flag")->AsBool());
    // The target visits its 5 own records; each is an override of itself, plus no references inside it.
    CHECK(t && IntAt(*t, "records_to_visit") == 5 && IntAt(*t, "expected_changes") == 5);
    const Value* counts = p.Find("counts");
    CHECK(counts && IntAt(*counts, "dependents") == 5 && IntAt(*counts, "to_update") == 3 && IntAt(*counts, "anomalous") == 1 && IntAt(*counts, "no_change") == 1 &&
          IntAt(*counts, "inactive") == 1);
    const Value* act = DependentOf(p, "Act.esp");
    CHECK(act && StrAt(*act, "status") == "update" && IntAt(*act, "records_to_visit") == 1 && IntAt(*act, "expected_changes") == 2 && act->Find("active")->AsBool() &&
          IntAt(*act, "master_index") == 1);
    const Value* inact = DependentOf(p, "Inact.esp");
    CHECK(inact && StrAt(*inact, "status") == "update" && !inact->Find("active")->AsBool() && IntAt(*inact, "overrides") == 1 && IntAt(*inact, "expected_changes") == 1);
    const Value* anom = DependentOf(p, "Anom.esp");
    CHECK(anom && StrAt(*anom, "status") == "anomalous" && IntAt(*anom, "injected_count") == 1 && StrAt(*anom, "apply_map_code") == "injected_records");
    CHECK(anom && anom->Find("injected_records") && anom->Find("injected_records")->Items().size() == 1 &&
          anom->Find("injected_records")->Items()[0].AsString() == "KYWD 005555");
    const Value* miss = DependentOf(p, "Miss.esp");
    CHECK(miss && StrAt(*miss, "status") == "update" && IntAt(*miss, "missing_refs") == 1 && IntAt(*miss, "expected_changes") == 1);
    const Value* free = DependentOf(p, "Free.esp");
    CHECK(free && StrAt(*free, "status") == "no_change" && IntAt(*free, "records_to_visit") == 0);
    CHECK(out.find("CRITICAL") != std::string::npos && out.find("ANOMALOUS") != std::string::npos && out.find("not active") != std::string::npos);
    // Every plugin read is stamped; the target's stamp is the file's.
    const Value* stamps = p.Find("stamps");
    CHECK(stamps && stamps->Items().size() == 6);
    {
        FileStamp s;
        CHECK(StampFile((data / L"Test.esp").wstring(), &s));
        bool ok = false;
        if (stamps)
            for (const Value& st : stamps->Items())
                if (StrAt(st, "plugin") == "Test.esp") ok = StrAt(st, "crc32") == s.crc32 && StrAt(st, "sha256") == s.sha256 && IntAt(st, "size") == static_cast<int64_t>(s.size);
        CHECK(ok);
    }
    // The placeholder for the outside files names the FaceGen / voice / SEQ files, nothing else.
    CHECK(p.Find("outside_files") && StrAt(*p.Find("outside_files"), "status").find("placeholder") == 0);
    // The map is in both formats and agrees with compact-light's.
    {
        EslMap m;
        std::string err;
        CHECK(ReadEslMap((temp / L"plan" / L"Test.esp_FormIDMap.txt").wstring(), &m, &err) && m.rows.size() == 5 && m.header["MASTERBYTE"] == "01" &&
              m.rows[0].oldObj == 0x2000 && m.rows[0].newObj == 0x800 && m.rows[4].newObj == 0x804);
        MapDocument d;
        CHECK(ReadMapDocument((temp / L"plan" / L"Test.esp.json").wstring(), &d, &err) && d.rows.size() == 5 && d.original.known);
    }
    // plan refuses to overwrite; --overwrite does.
    out = RunSkqeeditRc(L"eslify plan --data " + Q(data) + L" --plugin Test.esp --load-order " + Q(temp / L"lo.txt") + L" --out-plan " + plan, &rc);
    CHECK(rc == 2);
    out = RunSkqeeditRc(L"eslify plan --data " + Q(data) + L" --plugin Test.esp --load-order " + Q(temp / L"lo.txt") + L" --out-plan " + plan + L" --overwrite", &rc);
    CHECK(rc == 0);
    // Data is untouched by plan.
    CHECK(FilesIn(data) == 6);

    // The compacted set, made with compact-light --esl --dependents, passes verify.
    auto out1 = temp / L"c1";
    Value r = RunJson(L"compact-light " + Q(data / L"Test.esp") + L" --dependents --esl --load-order " + Q(temp / L"lo_all.txt") + L" --data " + Q(data) + L" --out " +
                      Q(out1 / L"Test.esp") + L" --no-map-doc");
    CHECK(OkOf(r));
    out = RunSkqeeditRc(L"eslify verify " + plan + L" --compacted " + Q(out1), &rc);
    CHECK(rc == 0 && out.find("RESULT: PASSED") != std::string::npos);
    CHECK(std::filesystem::exists(temp / L"plan" / L"verify.txt"));
    // Anomalous patches are not in the folder and not checked; a dependent not in the folder is a failure when active,
    // a warning when it is not.
    CHECK(!std::filesystem::exists(out1 / L"Anom.esp"));
    {
        auto c2 = temp / L"c2";
        std::filesystem::create_directories(c2);
        for (const auto& e : std::filesystem::directory_iterator(out1)) std::filesystem::copy_file(e.path(), c2 / e.path().filename());
        std::filesystem::remove(c2 / L"Inact.esp");
        out = RunSkqeeditRc(L"eslify verify " + plan + L" --compacted " + Q(c2), &rc);
        CHECK(rc == 0 && out.find("WARN  Inact.esp: not in the compacted folder") != std::string::npos);
        std::filesystem::remove(c2 / L"Act.esp");
        out = RunSkqeeditRc(L"eslify verify " + plan + L" --compacted " + Q(c2), &rc);
        CHECK(rc == 2 && out.find("FAIL  Act.esp: not in the compacted folder") != std::string::npos);
    }
    // Corruptions each fail it.
    auto corrupt = [&](const char* name, const std::function<bool(const std::filesystem::path&)>& f, const char* expect) {
        auto c = temp / (std::wstring(L"corrupt_") + std::wstring(name, name + strlen(name)));
        std::filesystem::create_directories(c);
        for (const auto& e : std::filesystem::directory_iterator(out1)) std::filesystem::copy_file(e.path(), c / e.path().filename());
        CHECK(f(c));
        std::string o = RunSkqeeditRc(L"eslify verify " + plan + L" --compacted " + Q(c), &rc);
        if (rc != 2 || o.find(expect) == std::string::npos) printf("  corruption %s: exit %d, output:\n%s\n", name, rc, o.c_str());
        CHECK(rc == 2 && o.find(expect) != std::string::npos);
    };
    // The ESL flag cleared on the target.
    corrupt("flag", [&](const std::filesystem::path& c) {
        Bytes b = ReadBytes(c / L"Test.esp");
        b[8] = static_cast<uint8_t>(b[8] & ~0x02);  // 0x200 is bit 1 of the second flag byte: byte 9
        b[9] = static_cast<uint8_t>(b[9] & ~0x02);
        WriteBytes(c / L"Test.esp", b);
        return true;
    }, "the ESL flag is not set");
    // A record the plan did not list, changed (Act's second WEAP: its editor ID).
    corrupt("unlisted", [&](const std::filesystem::path& c) { return PatchFile(c / L"Act.esp", Str("Other"), Str("Otter")); }, "changed but the plan did not list it");
    // An old FormID left in a listed record: Act's keyword 0x01000800 back to 0x01002000.
    corrupt("oldid", [&](const std::filesystem::path& c) {
        return PatchFile(c / L"Act.esp", Bytes{0x00, 0x08, 0x00, 0x01}, Bytes{0x00, 0x20, 0x00, 0x01});
    }, "still point at an old ID");
    // A listed record decoding to other values: Miss's second keyword moved to another new ID.
    corrupt("othervalue", [&](const std::filesystem::path& c) {
        return PatchFile(c / L"Miss.esp", Bytes{0x03, 0x08, 0x00, 0x01}, Bytes{0x02, 0x08, 0x00, 0x01});
    }, "does not decode to the planned values");
    // A record lost: the compacted Inact.esp is the original (its override still at the old ID).
    corrupt("original", [&](const std::filesystem::path& c) {
        std::filesystem::copy_file(data / L"Inact.esp", c / L"Inact.esp", std::filesystem::copy_options::overwrite_existing);
        return true;
    }, "Inact.esp: record 01002002");
    // The next object ID is not the planned one.
    corrupt("nextid", [&](const std::filesystem::path& c) {
        Bytes b = ReadBytes(c / L"Test.esp");
        // HEDR: 12 bytes (version, count, next ID) after the record header (24) and the "HEDR" subrecord header (6).
        const size_t at = 24 + 6 + 8;
        b[at] = 0x77;
        WriteBytes(c / L"Test.esp", b);
        return true;
    }, "next object ID is");
    // The original in Data changed since the plan: verify says so.
    {
        Bytes keep = ReadBytes(data / L"Act.esp");
        WriteBytes(data / L"Act.esp", EslifyDependent(1.71f, EslifyWeapGroup({Rec("WEAP", 0, 0x02000800, Weap("W", {0x01002000, 0x01002001, 0x01002004}))})));
        out = RunSkqeeditRc(L"eslify verify " + plan + L" --compacted " + Q(out1), &rc);
        CHECK(rc == 2 && out.find("changed since the plan was made") != std::string::npos);
        WriteBytes(data / L"Act.esp", keep);
    }
    // Files of the plan folder that are not the plan's own are never replaced; its own are.
    {
        auto TextOf = [](const std::filesystem::path& f) {
            Bytes b = ReadBytes(f);
            return std::string(b.begin(), b.end());
        };
        WriteText(temp / L"plan" / L"verify.txt", "my own notes\n");
        out = RunSkqeeditRc(L"eslify verify " + plan + L" --compacted " + Q(out1), &rc);
        CHECK(rc == 0 && TextOf(temp / L"plan" / L"verify.txt") == "my own notes\n");  // (said on stderr)
        std::filesystem::remove(temp / L"plan" / L"verify.txt");
        out = RunSkqeeditRc(L"eslify verify " + plan + L" --compacted " + Q(out1), &rc);
        CHECK(rc == 0 && TextOf(temp / L"plan" / L"verify.txt").compare(0, 21, "skqe-w eslify verify ") == 0);
        const std::wstring base = L"eslify plan --data " + Q(data) + L" --plugin Test.esp --load-order " + Q(temp / L"lo.txt") + L" --out-plan ";
        for (const wchar_t* foreign : {L"data_listing.txt", L"plan.sha256", L"Test.esp.csv", L"Test.esp.json", L"Test.esp_FormIDMap.txt", L"plan.json"}) {
            const auto dir = temp / (std::wstring(L"plan_foreign_") + foreign);
            std::filesystem::create_directories(dir);
            WriteText(dir / foreign, "my own notes\n");
            out = RunSkqeeditRc(base + Q(dir) + L" --overwrite", &rc);
            CHECK(rc == 2 && TextOf(dir / foreign) == "my own notes\n");
            if (rc != 2) printf("  plan over foreign %ls: exit %d: %s\n", foreign, rc, out.c_str());
            std::filesystem::remove(dir / foreign);
            out = RunSkqeeditRc(base + Q(dir), &rc);
            CHECK(rc == 0 && std::filesystem::exists(dir / L"plan.json"));
            out = RunSkqeeditRc(base + Q(dir) + L" --overwrite", &rc);  // its own files: replaced
            CHECK(rc == 0);
        }
    }
    // Not a plan.
    WriteText(temp / L"notaplan.json", "{\"a\":1}");
    out = RunSkqeeditRc(L"eslify verify " + Q(temp / L"notaplan.json") + L" --compacted " + Q(out1), &rc);
    CHECK(rc == 2);
    std::filesystem::remove_all(temp, ec);
}

void TestEslifyStops() {
    auto temp = TestTemp() / L"skqeedit_eslify2_stops";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    auto data = temp / L"Data";
    std::filesystem::create_directories(data);
    WriteText(temp / L"lo.txt", "*Test.esp\n*Old.esp\n");
    auto plan = [&](const char* sub, std::string* out, int* rc) {
        *out = RunSkqeeditRc(L"eslify plan --data " + Q(data) + L" --plugin Test.esp --load-order " + Q(temp / L"lo.txt") + L" --out-plan " + Q(temp / std::wstring(sub, sub + strlen(sub))),
                             rc);
        return ReadJsonFile(temp / std::wstring(sub, sub + strlen(sub)) / L"plan.json");
    };
    auto stopCodes = [](const Value& p) {
        std::string codes;
        if (const Value* s = p.Find("stop_reasons"))
            for (const Value& x : s->Items()) codes += StrAt(x, "code") + ";";
        return codes;
    };
    int rc = 0;
    std::string out;
    // Already light: STOP.
    WriteBytes(data / L"Test.esp", EslifyPlugin(1.71f, true, {0x2000, 0x2001}, {}, 0x200));
    {
        Value p = plan("p1", &out, &rc);
        CHECK(rc == 2 && stopCodes(p) == "already_light;" && !p.Find("eligible")->AsBool() && out.find("STOP already_light") != std::string::npos);
        CHECK(!std::filesystem::exists(temp / L"p1" / L"Test.esp.json"));
    }
    // 4,096 own records: too many.
    WriteBytes(data / L"Test.esp", EslifyPlugin(1.71f, true, EslifyIds(0x1000, 4096)));
    {
        Value p = plan("p2", &out, &rc);
        CHECK(rc == 2 && stopCodes(p) == "too_many_records;");
    }
    // 2,049 records with HEDR 1.70: resave first.
    WriteBytes(data / L"Test.esp", EslifyPlugin(1.70f, true, EslifyIds(0x1000, 2049)));
    {
        Value p = plan("p3", &out, &rc);
        CHECK(rc == 2 && stopCodes(p) == "too_many_records;" && out.find("resave in the Creation Kit first") != std::string::npos);
    }
    // A record naming a master index past the master list.
    WriteBytes(data / L"Test.esp", EslifyPlugin(1.71f, true, {0x2000, 0x2001}, {0x05000800}));
    {
        Value p = plan("p4", &out, &rc);
        CHECK(rc == 2 && stopCodes(p) == "bad_master_index;");
    }
    // 2,049 records at 1.71 land in 0x001-0xFFF: an old dependent that would receive an ID below 0x800 stops the plan.
    WriteBytes(data / L"Test.esp", EslifyPlugin(1.71f, true, EslifyIds(0x1000, 2049)));
    WriteBytes(data / L"Old.esp", EslifyDependent(1.70f, EslifyWeapGroup({Rec("WEAP", 0, 0x02000800, Weap("W", {0x01001000}))})));
    {
        Value p = plan("p5", &out, &rc);
        CHECK(rc == 2 && stopCodes(p) == "dependent_header;" && out.find("Resave it in the Creation Kit now") != std::string::npos);
    }
    // 2,048 records: 0x800-0xFFF, the old dependent is fine; the target is not in Data when the name is wrong.
    WriteBytes(data / L"Test.esp", EslifyPlugin(1.71f, true, EslifyIds(0x1000, 2048)));
    {
        Value p = plan("p6", &out, &rc);
        CHECK(rc == 0 && stopCodes(p).empty() && p.Find("eligible")->AsBool() && StrAt(*p.Find("target"), "range") == "0x800-0xFFF");
    }
    out = RunSkqeeditRc(L"eslify plan --data " + Q(data) + L" --plugin Nope.esp --out-plan " + Q(temp / L"p7"), &rc);
    CHECK(rc == 2 && out.find("target_missing") != std::string::npos);
    // An .esl file without the flag: planned, and no ESL flag is set.
    std::filesystem::remove(data / L"Old.esp");
    WriteBytes(data / L"Light.esl", EslifyPlugin(1.71f, true, {0x2000, 0x2001}));
    out = RunSkqeeditRc(L"eslify plan --data " + Q(data) + L" --plugin Light.esl --out-plan " + Q(temp / L"p8"), &rc);
    {
        Value p = ReadJsonFile(temp / L"p8" / L"plan.json");
        CHECK(rc == 0 && !p.Find("target")->Find("esl_flag")->AsBool() && p.Find("target")->Find("esl_file")->AsBool());
    }
    // Records already in range keep their IDs; the next object ID is the light plugin's rule (lowest free ID), not one
    // past the highest: the plan's number is the one a real compact-light run leaves, and verify agrees.
    {
        std::filesystem::remove(data / L"Light.esl");
        WriteBytes(data / L"Test.esp", EslifyPlugin(1.71f, true, {0x801, 0x900, 0x2000}));
        Value p = plan("p9", &out, &rc);
        CHECK(rc == 0 && StrAt(*p.Find("target"), "next_object_id") == "000802" && IntAt(*p.Find("target"), "kept") == 2);
        Value r = RunJson(L"compact-light " + Q(data / L"Test.esp") + L" --esl --out " + Q(temp / L"c9" / L"Test.esp") + L" --no-map-doc");
        CHECK(OkOf(r));
        out = RunSkqeeditRc(L"eslify verify " + Q(temp / L"p9") + L" --compacted " + Q(temp / L"c9"), &rc);
        CHECK(rc == 0 && out.find("next object ID 000802") != std::string::npos);
    }
    // Usage.
    out = RunSkqeeditRc(L"eslify plan --data " + Q(data), &rc);
    CHECK(rc == 2);
    out = RunSkqeeditRc(L"eslify nothing", &rc);
    CHECK(rc == 2);
    std::filesystem::remove_all(temp, ec);
}
