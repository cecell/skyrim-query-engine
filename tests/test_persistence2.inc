// Persistence, second round (review 330): the load order's winning copy of a referrer whatever its masters (M1),
// make_persistent judged by owner file and object ID (M2), what --db can't search (M3), force does not pass
// persistence_needed (M4), message punctuation (L2), plugin-name case (L3), plugins the load order lists but that are
// not installed (L4), no empty cell copy left by make_persistent (L5), set of the record flags (L7), no internal
// document numbers in the repository's text (L1).

namespace persist2 {

using persist::Ref;
using persist::Top;
using persist::Interior;

// A plugin header: HEDR 1.71 and the masters given.
Bytes Header(std::initializer_list<const char*> masters, uint32_t flags = 0) {
    Bytes body = Sub("HEDR", Hedr(1.71f, 2, 0x900));
    for (const char* m : masters) body = Join({body, Sub("MAST", Str(m)), Sub("DATA", Bytes(8, 0))});
    return Rec("TES4", flags, 0, body);
}

// LA.esp: a temporary reference LA.esp:000810. LB.esp (master LA.esp): FLST LB.esp:000800 holding it. LC.esp (master
// LB.esp only): LB.esp:000800 overridden with no LNAM.
void WriteLoadOrderCase(const std::filesystem::path& data) {
    WriteBytes(data / L"LA.esp", Join({Header({}), Interior(0x00000801, Ref("REFR", 0, 0x00000810, 0x00000802))}));
    WriteBytes(data / L"LB.esp",
               Join({Header({"LA.esp"}), Top("FLST", Rec("FLST", 0, 0x01000800, Join({Sub("EDID", Str("LinkList")), Sub("LNAM", U32Bytes(0x00000810))})))}));
    WriteBytes(data / L"LC.esp", Join({Header({"LB.esp"}), Top("FLST", Rec("FLST", 0, 0x00000800, Sub("EDID", Str("LinkList"))))}));
}

bool HasText(const Value* list, const char* what) {
    if (!list) return false;
    for (const auto& x : list->Items())
        if (x.IsString() && x.AsString().find(what) != std::string::npos) return true;
    return false;
}

}  // namespace persist2

void TestPersistLoadOrderWinner() {
    using namespace persist2;
    auto dir = MenuTemp(L"persist_lo_winner");
    const auto data = dir / L"Data";
    std::filesystem::create_directories(data);
    WriteLoadOrderCase(data);
    const std::string txt = "*LA.esp\r\n*LB.esp\r\n*LC.esp\r\n";
    WriteBytes(dir / L"plugins.txt", Bytes(txt.begin(), txt.end()));
    const std::wstring base = L"why " + Q(data / L"LA.esp") + L" --form LA.esp:000810 --json";
    // M1: LC.esp's copy of the list wins; it has no link: no reason.
    Value v = RunJson(base + L" --load-order " + Q(dir / L"plugins.txt"));
    CHECK(OkOf(v) && v.Find("reasons") && v.Find("reasons")->Items().empty());
    const Value* scope = v.Find("scope");
    CHECK(scope && HasText(scope->Find("searched"), "LC.esp"));
    // L4: the base masters are listed by the load order but not installed: said.
    CHECK(scope && HasText(scope->Find("not_searched"), "Skyrim.esm: listed in the load order, not installed"));
    // The database agrees.
    const auto db = dir / L"lo.db";
    MenuRun b = RunMenuWith(EditExe().parent_path() / L"skqe.exe",
                            L"build-db --out " + Q(db) + L" --data " + Q(data) + L" --load-order " + Q(dir / L"plugins.txt"), "");
    CHECK(b.code == 0);
    v = RunJson(base + L" --db " + Q(db));
    CHECK(OkOf(v) && v.Find("reasons") && v.Find("reasons")->Items().empty());
    // M3: the database has no navmesh door links: said.
    scope = v.Find("scope");
    CHECK(scope && HasText(scope->Find("not_searched"), "navmesh door links"));
    // Without LC.esp the link counts in both.
    const std::string two = "*LA.esp\r\n*LB.esp\r\n";
    WriteBytes(dir / L"plugins2.txt", Bytes(two.begin(), two.end()));
    v = RunJson(base + L" --load-order " + Q(dir / L"plugins2.txt"));
    CHECK(OkOf(v) && v.Find("reasons") && v.Find("reasons")->Items().size() == 1);
}

void TestPersistNameCase() {
    using namespace persist2;
    // L3: plugins.txt names the dependent in another case than its file: both scopes report the file's own name.
    auto dir = MenuTemp(L"persist_case");
    const auto data = dir / L"Data";
    std::filesystem::create_directories(data);
    WriteLoadOrderCase(data);
    const std::string txt = "*la.ESP\r\n*lb.ESP\r\n";
    WriteBytes(dir / L"plugins.txt", Bytes(txt.begin(), txt.end()));
    const std::wstring base = L"why " + Q(data / L"LA.esp") + L" --form LA.esp:000810 --json";
    Value v = RunJson(base + L" --load-order " + Q(dir / L"plugins.txt"));
    const Value* r = v.Find("reasons");
    CHECK(r && r->Items().size() == 1);
    if (r && r->Items().size() == 1) {
        const Value* rf = r->Items()[0].Find("referrer");
        CHECK(rf && StrAt(*rf, "plugin") == "LB.esp" && StrAt(*rf, "form") == "LB.esp:000800");
    }
    const auto db = dir / L"case.db";
    MenuRun b = RunMenuWith(EditExe().parent_path() / L"skqe.exe",
                            L"build-db --out " + Q(db) + L" --data " + Q(data) + L" --load-order " + Q(dir / L"plugins.txt"), "");
    CHECK(b.code == 0);
    v = RunJson(base + L" --db " + Q(db));
    r = v.Find("reasons");
    CHECK(r && r->Items().size() == 1);
    if (r && r->Items().size() == 1) {
        const Value* rf = r->Items()[0].Find("referrer");
        CHECK(rf && StrAt(*rf, "plugin") == "LB.esp" && StrAt(*rf, "form") == "LB.esp:000800");
    }
}

void TestPersistMasterListOps() {
    using namespace persist2;
    // M2: P.esp (masters Skyrim.esm, A.esp) links to A.esp:000834 (temporary). add-master Update.esm moves A.esp's
    // index: no link is new, so nothing is asked and nothing is copied.
    auto dir = MenuTemp(L"persist_master_ops");
    WriteBytes(dir / L"Skyrim.esm", persist::LandMaster());
    WriteBytes(dir / L"Update.esm", Header({"Skyrim.esm"}, 1));
    WriteBytes(dir / L"A.esp", Join({Header({"Skyrim.esm"}), Interior(0x01000820, Ref("REFR", 0, 0x01000834, 0x00000A01))}));
    const Bytes p = Join({Header({"Skyrim.esm", "A.esp"}),
                          Interior(0x02000810, Ref("REFR", 0, 0x02000811, 0x00000A01, Sub("XLKR", Join({U32Bytes(0), U32Bytes(0x01000834)}))))});
    for (bool confirm : {false, true}) {
        Fixture f(p, "P.esp");
        f.ed->SetDataFolder(dir.wstring());
        OpResult r = f.ed->Apply(Op(confirm ? R"({"op":"add-master","name":"Update.esm","confirm":["make_persistent"]})"
                                            : R"({"op":"add-master","name":"Update.esm"})"));
        CHECK(r.ok && r.persistence.empty() && !HasWarning(r, "make_persistent"));
        bool copied = false;
        for (const auto& c : r.changes) copied = copied || c.what == "copy-as-override" || c.what == "set-flags";
        CHECK(!copied);
        // A link that is really new still asks.
        r = f.ed->Apply(Op(R"({"op":"set","form":"P.esp:000811","field":"XLKR.ref","value":"P.esp:000811"})"));
        CHECK(r.ok && r.persistence.empty());  // a self link is no reason
        r = f.ed->Apply(Op(R"({"op":"set","form":"P.esp:000811","field":"XLKR.ref","value":"A.esp:000834"})"));
        CHECK(r.ok && HasWarning(r, "make_persistent"));
    }
}

void TestPersistForceAndText() {
    using namespace persist;
    bool opsOk = false;
    const Bytes file = ReasonPlugin(&opsOk);
    if (!opsOk) return;
    {
        // M4: force does not pass persistence_needed; only its confirm kind does.
        Fixture f(file);
        OpResult r = f.ed->Apply(Op(R"({"op":"set-flags","form":"Test.esp:00082C","clear":"0x400","force":true})"));
        CHECK(!r.ok && r.code == "persistence_needed");
        // L2: no "." before ":" or a second ".".
        CHECK(r.message.find(".:") == std::string::npos && r.message.find("..") == std::string::npos);
        r = f.ed->Apply(Op(R"({"op":"set-flags","form":"Test.esp:00082C","clear":"0x400","force":true,"confirm":["persistence_needed"]})"));
        CHECK(r.ok);
    }
    {
        // L2: the make_persistent warning.
        Fixture f(file);
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000850","field":"XLKR.ref","value":"Test.esp:00087B"})"));
        CHECK(r.ok && HasWarning(r, "make_persistent"));
        for (const auto& w : r.warnings) CHECK(w.find(".:") == std::string::npos && w.find("..") == std::string::npos);
    }
    {
        // L2: check's text for the persistence findings.
        const auto dir = WriteLandData(L"persist_text");
        CheckReport rep = CheckBytes(file.data(), file.size(), "Test.esp", g_data, PersistOptions(dir, 2));
        std::vector<Finding> mine;
        for (const auto& fd : rep.findings)
            if (fd.code.rfind("P-", 0) == 0) mine.push_back(fd);
        CHECK(mine.size() > 10);
        rep.findings = mine;
        const std::string log = CheckLog(rep);
        CHECK(log.find("..") == std::string::npos && log.find(".:") == std::string::npos);
    }
    {
        // L7: the record header's flags are not a field of set.
        Fixture f(file);
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:00082C","field":"Record Header.flags","value":0})"));
        CHECK(!r.ok && r.code == "bad_field" && Has(r.message, "set-flags") && !Has(r.message, "has no Reco"));
    }
}

void TestPersistNoEmptyCellCopy() {
    using namespace persist;
    // L5: making a master's exterior reference persistent copies it (with its grid cell) and moves it to the world's
    // persistent cell; the grid cell copy, empty and as the master has it, goes again.
    const auto dir = WriteLandData(L"persist_cell_copy");
    bool opsOk = false;
    const Bytes file = ReasonPlugin(&opsOk);
    if (!opsOk) return;
    Fixture f(file);
    f.ed->SetDataFolder(dir.wstring());
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000850","field":"XLKR.ref","value":"Skyrim.esm:000913","confirm":["make_persistent"]})"));
    CHECK(r.ok);
    const Bytes out = f.Out();
    CHECK(!GroupsOf(out, 0x00000913).empty() && GroupsOf(out, 0x00000913)[0].first == 8);
    CHECK(SubsOf(out, 0x00000910).empty());
}

void TestNoInternalDocNumbers() {
    // L1: the repository's text names no internal document ("doc 3NN").
    const std::filesystem::path root = std::filesystem::path(g_testDataDir).parent_path().parent_path();
    std::vector<std::filesystem::path> files = {root / L"README.md", root / L"SKQEEDIT_REFERENCE.md"};
    for (const wchar_t* sub : {L"src", L"tools", L"data"}) {
        std::error_code ec;
        for (auto it = std::filesystem::recursive_directory_iterator(root / sub, ec); !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
            const auto ext = it->path().extension().wstring();
            if (ext == L".cpp" || ext == L".h" || ext == L".inc" || ext == L".csv" || ext == L".md" || ext == L".py") files.push_back(it->path());
        }
    }
    CHECK(files.size() > 20);
    const std::string word = std::string("do") + "c ";
    for (const auto& p : files) {
        const Bytes b = ReadBytes(p);
        const std::string s(b.begin(), b.end());
        for (size_t at = s.find(word); at != std::string::npos; at = s.find(word, at + 1)) {
            const bool numbered = at + 6 < s.size() && isdigit(static_cast<unsigned char>(s[at + 4])) && isdigit(static_cast<unsigned char>(s[at + 5])) &&
                                  isdigit(static_cast<unsigned char>(s[at + 6]));
            if (numbered) printf("  internal document number in %ls\n", p.c_str());
            CHECK(!numbered);
        }
    }
}

void RunPersistence330Tests() {
    TestPersistLoadOrderWinner();
    TestPersistNameCase();
    TestPersistMasterListOps();
    TestPersistForceAndText();
    TestPersistNoEmptyCellCopy();
    TestNoInternalDocNumbers();
}
