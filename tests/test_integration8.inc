// integration-8: the findings of the third review (renumbering's next object ID, apply-map's floor, leveled list
// order, --data with a trailing separator, and the cheap Lows).

// A 1.71 plugin with a master: KYWD 000801, 005000, 005002 and an FLST 005001 naming Test.esp:000950, which no
// record holds (a broken own reference, as an edit elsewhere leaves after deleting a record).
Bytes DanglingAboveNext(uint32_t dangling = 0x950) {
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 4, 0x5900)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    auto kw = [](uint32_t id, const char* edid) { return Rec("KYWD", 0, id, Join({Sub("EDID", Str(edid)), Sub("CNAM", Bytes{0, 0, 0, 0})})); };
    Bytes flst = Join({Sub("EDID", Str("L")), Sub("LNAM", U32Bytes(0x01000000 | dangling))});
    return Join({Rec("TES4", 0, 0, tes4), Group(Label("FLST"), 0, Rec("FLST", 0, 0x01005001, flst)),
                 Group(Label("KYWD"), 0, Join({kw(0x01000801, "A"), kw(0x01005000, "B"), kw(0x01005002, "C")}))});
}

// M1: renumbering keeps the broken references' own IDs free and sets HEDR's next object ID past them, so the next
// record added (here, or by the Creation Kit counting from HEDR) does not take one.
void TestNextIdPastDangling() {
    {
        Fixture f(DanglingAboveNext());
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(r.ok && HasWarning(r, "not given out") && HasWarning(r, "past the own ID"));
        Bytes out = f.Out();
        std::string err;
        auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
        CHECK(p && p->info().nextObjectId == 0x951);  // integration-7: 0x802, below the broken reference's 000950
        CHECK(NumOf(out, 0x01000002, "LNAM") == 0x01000950);
        r = f.ed->Apply(Op(R"({"op":"add-record","type":"KYWD","edid":"New"})"));
        CHECK(r.ok);
        out = f.Out();
        p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
        CHECK(p && p->Find(0x01000950) == nullptr && p->Find(0x01000951) != nullptr);
    }
    {
        // renumber from 000800: the same.
        Fixture f(DanglingAboveNext());
        OpResult r = f.ed->Apply(Op(R"({"op":"renumber","start":"000800"})"));
        CHECK(r.ok);
        Bytes out = f.Out();
        std::string err;
        auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
        CHECK(p && p->info().nextObjectId == 0x951);
    }
    {
        // A broken reference below the new IDs changes nothing: the next object ID follows the records.
        Fixture f(DanglingAboveNext(0x700));
            OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(r.ok && !HasWarning(r, "past the own ID"));
        Bytes out = f.Out();
        std::string err;
        auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
        CHECK(p && p->info().nextObjectId == 0x802);
    }
}

// M2: apply-map on a 1.71 plugin with no masters refuses a new ID below 0x800 (the engine's own forms there), as
// renumber, add-record and change-formid do.
void TestApplyMapFloorWithoutMasters() {
    auto temp = TestTemp() / L"skqeedit_i8_floor";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    std::filesystem::create_directories(temp);
    WriteText(temp / L"map.csv", "# plugin: Test.esp\n# map source: manual\nold_id,new_id,type,editor_id,how\n000900,000100,KYWD,K,manual\n");
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 1, 0x901)), Sub("INTV", Bytes{1, 0, 0, 0})});
    Bytes in = Join({Rec("TES4", 0, 0, tes4), Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x00000900, Join({Sub("EDID", Str("K")), Sub("CNAM", Bytes{0, 0, 0, 0})})))});
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(MapOp(temp / L"map.csv").c_str()));
    CHECK(!r.ok && r.code == "bad_map" && r.message.find("no masters") != std::string::npos);
    CHECK(Same(f.Out(), in));
    r = f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000900","objectId":"000100"})"));
    CHECK(!r.ok && r.code == "low_id_needs_master");
    // With a master the same map is fine (1.71 allows 0x001 up).
    WriteText(temp / L"map2.csv", "# plugin: Test.esp\n# map source: manual\nold_id,new_id,type,editor_id,how\n000900,000100,KYWD,K,manual\n");
    Bytes tes4m = Join({Sub("HEDR", Hedr(1.71f, 1, 0x901)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    Fixture g(Join({Rec("TES4", 0, 0, tes4m), Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x01000900, Join({Sub("EDID", Str("K")), Sub("CNAM", Bytes{0, 0, 0, 0})})))}));
    r = g.ed->Apply(Op(MapOp(temp / L"map2.csv").c_str()));
    CHECK(r.ok);
    std::filesystem::remove_all(temp, ec);
}

// An LVLO: level, reference, count.
Bytes LvloAt(uint16_t level, uint32_t ref) { return Sub("LVLO", Join({Bytes{static_cast<uint8_t>(level), static_cast<uint8_t>(level >> 8), 0, 0}, U32Bytes(ref), Bytes{1, 0, 0, 0}})); }

// An LVLI 000800 with entries at levels 1, 1, 4, 37.
Bytes LeveledList() {
    Bytes body = Join({Sub("EDID", Str("LL")), Sub("LVLD", Bytes{0}), Sub("LVLF", Bytes{1}), Sub("LLCT", Bytes{4}), LvloAt(1, 0x00012001), LvloAt(1, 0x00012002),
                       LvloAt(4, 0x00012003), LvloAt(37, 0x00012004)});
    return OneRecord("LVLI", body);
}

std::vector<int64_t> LevelsOf(const Bytes& file) {
    std::vector<int64_t> out;
    for (int i = 0;; ++i) {
        int64_t v = NumOf(file, 0x01000800, "LVLO", i);
        if (v < 0) break;
        out.push_back(v & 0xFFFF);
    }
    return out;
}

// M3: leveled lists stay sorted by level (every list of the 80 Bethesda plugins is): add-sub puts a new entry after
// the entries of its level; a place given that unsorts the list, and a set of a level that does, are refused
// (order_semantic) unless force.
void TestLeveledListStaysSorted() {
    {
        Fixture f(LeveledList());
        OpResult r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"LVLO","value":{"level":1,"reference":"Skyrim.esm:089929","count":1}})"));
        CHECK(r.ok);
        Bytes out = f.Out();
        CHECK((LevelsOf(out) == std::vector<int64_t>{1, 1, 1, 4, 37}));
        CHECK(NumOf(out, 0x01000800, "LVLO", 2) == 1 && BytesOf(out, 0x01000800, "LVLO", 2) == Join({Bytes{1, 0, 0, 0}, U32Bytes(0x00089929), Bytes{1, 0, 0, 0}}));
        CHECK(NumOf(out, 0x01000800, "LLCT") == 5);
        r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"LVLO","raw":"050000000530010001000000"})"));
        CHECK(r.ok);
        CHECK((LevelsOf(f.Out()) == std::vector<int64_t>{1, 1, 1, 4, 5, 37}));
    }
    {
        // A place given that unsorts the list: refused; force places it there with a warning.
        Bytes in = LeveledList();
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"LVLO","raw":"010000000530010001000000","after":"LVLO"})"));
        CHECK(!r.ok && r.code == "order_semantic");
        CHECK(Same(f.Out(), in));
        r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"LVLO","raw":"010000000530010001000000","after":"LVLO","force":true})"));
        CHECK(r.ok && HasWarning(r, "sorted by level"));
        CHECK((LevelsOf(f.Out()) == std::vector<int64_t>{1, 1, 4, 37, 1}));
    }
    {
        // set of a level: refused when the list would be unsorted, fine within the neighbours' levels.
        Bytes in = LeveledList();
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"LVLO[0].level","value":99})"));
        CHECK(!r.ok && r.code == "order_semantic");
        CHECK(Same(f.Out(), in));
        r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"LVLO[2].level","value":30})"));
        CHECK(r.ok);
        CHECK((LevelsOf(f.Out()) == std::vector<int64_t>{1, 1, 30, 37}));
        r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"LVLO[0].level","value":99,"force":true})"));
        CHECK(r.ok && HasWarning(r, "sorted by level"));
    }
}

// M4: list-dependents with --data ending in a separator still finds Skyrim.ccc beside the Data folder.
void TestDependentsDataTrailingSeparator() {
    auto temp = TestTemp() / L"skqeedit_i8_ccc";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    auto data = temp / L"Data";
    std::filesystem::create_directories(data);
    WriteBytes(data / L"Test.esp", KywdTarget({{0x01005000, "K"}}));
    Bytes dtes4 = Join({Sub("HEDR", Hedr(1.71f, 2, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("MAST", Str("Test.esp")),
                        Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    Bytes kw = Join({Sub("EDID", Str("K")), Sub("CNAM", Bytes{1, 0, 0, 0})});
    WriteBytes(data / L"ccDep.esl", Join({Rec("TES4", 0x201, 0, dtes4), Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x01005000, kw))}));
    WriteText(temp / L"Skyrim.ccc", "ccDep.esl\r\n");
    WriteText(temp / L"plugins.txt", "*Test.esp\n");
    // On a command line a backslash before the closing quote is doubled ("...\Data\\" passes ...\Data\).
    for (const wchar_t* sep : {L"", L"\\\\", L"/"}) {
        Value v = RunJson(L"list-dependents " + Q(data / L"Test.esp") + L" --load-order " + Q(temp / L"plugins.txt") + L" --data \"" + data.wstring() + sep + L"\"");
        CHECK(OkOf(v));
        const Value* d = v.Find("dependents");
        CHECK(d && d->kind() == Value::Kind::List && d->Items().size() == 1);
        if (d && d->Items().size() == 1) CHECK(StrAt(d->Items()[0], "plugin") == "ccDep.esl");
    }
    std::filesystem::remove_all(temp, ec);
}

// L1 + L5: one --map-doc for two map documents is refused up front, with a clear message; the output folder the
// run made goes again.
void TestOneMapDocTwoMaps() {
    auto temp = TestTemp() / L"skqeedit_i8_mapdoc";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    std::filesystem::create_directories(temp);
    WriteText(temp / L"map.csv", "# plugin: Test.esp\nold_id,new_id,type,editor_id,how\n000900,000800,WEAP,W,test\n000901,000801,KYWD,K,test\n000950,000950,KYWD,Keep,unchanged\n");
    WriteBytes(temp / L"Dep.esp", MapDependent(Join({Rec("WEAP", 0, 0x01000900, Weap("W", {0x01000901})), Rec("WEAP", 0, 0x02005000, Weap("Mine", {}))})));
    WriteText(temp / L"ops.json", "[{\"op\":\"apply-map\",\"map\":\"" + JsonPath(temp / L"map.csv") + "\"},{\"op\":\"compact-light\"}]");
    Value v = RunJson(L"apply " + Q(temp / L"Dep.esp") + L" --ops " + Q(temp / L"ops.json") + L" --out " + Q(temp / L"out" / L"Dep.esp") + L" --map-doc " +
                      Q(temp / L"out" / L"one.json"));
    CHECK(!OkOf(v) && StrAt(v, "save_error").find("--map-doc names one file") != std::string::npos);
    CHECK(!std::filesystem::exists(temp / L"out"));
    // Without --map-doc both documents are written, each to its place.
    v = RunJson(L"apply " + Q(temp / L"Dep.esp") + L" --ops " + Q(temp / L"ops.json") + L" --out " + Q(temp / L"out" / L"Dep.esp"));
    CHECK(OkOf(v));
    CHECK(std::filesystem::exists(temp / L"out" / L"skqe-ESLification" / L"Test.esp.json") &&
          std::filesystem::exists(temp / L"out" / L"skqe-ESLification" / L"Dep.esp.json"));
    std::filesystem::remove_all(temp, ec);
}

// L5: a save that fails after its output folders were made leaves none of them behind.
void TestFailedSaveLeavesNoFolder() {
    auto temp = TestTemp() / L"skqeedit_i8_folders";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    std::filesystem::create_directories(temp);
    WriteBytes(temp / L"Test.esp", SamplePlugin());
    WriteText(temp / L"ops.json", R"([{"op":"change-formid","form":"Test.esp:000800","objectId":"000900"}])");
    WriteText(temp / L"blocker", "a file, so no folder can be made under it");
    int code = RunTool(L"apply " + Q(temp / L"Test.esp") + L" --ops " + Q(temp / L"ops.json") + L" --out " + Q(temp / L"new1" / L"a" / L"Out.esp") +
                       L" --map-doc " + Q(temp / L"blocker" / L"map"));
    CHECK(code == 1);
    CHECK(!std::filesystem::exists(temp / L"new1"));
    std::filesystem::remove_all(temp, ec);
}

// L2: set CTDA[n].reference to a non-zero value on a condition whose run on is not Reference (2) is refused (force:
// a warning), as add-condition refuses it; run on 5 keeps its alias in param3.
void TestSetConditionReferenceNeedsRunOn2() {
    Bytes body = Join({Sub("EDID", Str("X")), Sub("CTDA", Ctda(0, kOne, 72, 0x00012345)), Sub("CTDA", Ctda(0, kOne, 72, 0x00012345, 0, 2, 0x00014))});
    Bytes in = OneRecord("MESG", body);
    // Run on 5 with alias 2 in param3 (as Skyrim.esm 10557C stores it).
    Bytes runOn5 = Ctda(0, kOne, 72, 0x00012345, 0, 5, 0, 2);
    Bytes in5 = OneRecord("MESG", Join({Sub("EDID", Str("X")), Sub("CTDA", runOn5)}));
    Fixture f(in5);
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"CTDA[0].reference","value":20})"));
    CHECK(!r.ok && r.code == "bad_value" && r.message.find("param3") != std::string::npos);
    CHECK(Same(f.Out(), in5));
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"CTDA[0].reference","value":20,"force":true})"));
    CHECK(r.ok && HasWarning(r, "run on 5"));
    // Run on 2: a reference is what it holds.
    Fixture g(in);
    r = g.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"CTDA[1].reference","value":"Skyrim.esm:000015"})"));
    CHECK(r.ok);
}

// L3: a rollback that can't put a file back says so, naming it, instead of claiming everything was put back.
void TestCommitRollbackReported() {
    auto temp = TestTemp() / L"skqeedit_i8_commit";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    std::filesystem::create_directories(temp);
    WriteText(temp / L"a.tmp", "new A");
    SetFileAttributesW((temp / L"a.tmp").c_str(), FILE_ATTRIBUTE_READONLY);  // placed, it can't be deleted again
    std::vector<std::pair<std::wstring, std::wstring>> moves = {{(temp / L"a.tmp").wstring(), (temp / L"A.esp").wstring()},
                                                                {(temp / L"missing.tmp").wstring(), (temp / L"B.esp").wstring()}};
    std::string err;
    CHECK(!CommitFiles(moves, &err));
    CHECK(err.find("NOT put back") != std::string::npos && err.find("A.esp") != std::string::npos && err.find("every file was put back") == std::string::npos);
    SetFileAttributesW((temp / L"A.esp").c_str(), FILE_ATTRIBUTE_NORMAL);
    // Nothing in the way: everything is put back, and said so.
    WriteText(temp / L"c.tmp", "new C");
    WriteText(temp / L"C.esp", "old C");
    moves = {{(temp / L"c.tmp").wstring(), (temp / L"C.esp").wstring()}, {(temp / L"missing.tmp").wstring(), (temp / L"D.esp").wstring()}};
    err.clear();
    CHECK(!CommitFiles(moves, &err));
    CHECK(err.find("every file was put back") != std::string::npos);
    Bytes c = ReadBytes(temp / L"C.esp");
    CHECK(std::string(c.begin(), c.end()) == "old C");
    std::filesystem::remove_all(temp, ec);
}

// L6: a plugin without masters names the engine's own forms below 0x800 (the player 000014): no broken reference.
void TestEngineFormsNotDangling() {
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 2, 0x5002)), Sub("INTV", Bytes{1, 0, 0, 0})});
    Bytes flst = Join({Sub("EDID", Str("L")), Sub("LNAM", U32Bytes(0x00000014))});
    Bytes in = Join({Rec("TES4", 0, 0, tes4), Group(Label("FLST"), 0, Rec("FLST", 0, 0x00005001, flst)),
                     Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x00005000, Join({Sub("EDID", Str("K")), Sub("CNAM", Bytes{0, 0, 0, 0})})))});
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
    CHECK(r.ok && !HasWarning(r, "not given out"));
    CHECK(NumOf(f.Out(), 0x00000801, "LNAM") == 0x00000014);
}

// L4: add-sub's "not checked" warning names every type the field holds.
void TestNotCheckedNamesAllTypes() {
    Fixture f(LeveledList());
    OpResult r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"LVLO","value":{"level":40,"reference":"Skyrim.esm:089929","count":1}})"));
    CHECK(r.ok && HasWarning(r, "one of ALCH, AMMO, ARMO"));
}

void RunIntegration8Tests() {
    TestNextIdPastDangling();
    TestApplyMapFloorWithoutMasters();
    TestLeveledListStaysSorted();
    TestDependentsDataTrailingSeparator();
    TestOneMapDocTwoMaps();
    TestFailedSaveLeavesNoFolder();
    TestSetConditionReferenceNeedsRunOn2();
    TestCommitRollbackReported();
    TestEngineFormsNotDangling();
    TestNotCheckedNamesAllTypes();
}
