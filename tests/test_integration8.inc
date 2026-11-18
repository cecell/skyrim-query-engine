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
    // A file option ending in a separator names a folder: refused (exit 2), nothing written.
    CHECK(RunTool(L"list-dependents " + Q(data / L"Test.esp") + L" --load-order \"" + temp.wstring() + L"\\\\\"") == 2);
    CHECK(RunTool(L"set " + Q(data / L"Test.esp") + L" --form Test.esp:005000 --field EDID --value K2 --out \"" + (temp / L"o").wstring() + L"/\"") == 2);
    CHECK(!std::filesystem::exists(temp / L"o"));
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

// A light plugin (ESL flag) with HEDR 1.71, master Skyrim.esm, next object ID `next`, KYWDs at `ids` and, with
// `dangling`, an FLST (at the first free ID past them, 0xA00 by default) naming that own ID with no record.
Bytes LightPlugin(uint32_t next, std::initializer_list<uint32_t> ids, uint32_t dangling = 0, uint32_t flstId = 0xA00) {
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 0, next)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    Bytes kws;
    for (uint32_t id : ids) kws = Join({kws, Rec("KYWD", 0, 0x01000000 | id, Join({Sub("EDID", Str("K")), Sub("CNAM", Bytes{0, 0, 0, 0})}))});
    Bytes flst = dangling ? Group(Label("FLST"), 0, Rec("FLST", 0, 0x01000000 | flstId, Join({Sub("EDID", Str("L")), Sub("LNAM", U32Bytes(0x01000000 | dangling))})))
                          : Bytes{};
    return TrueCount(Join({Rec("TES4", 0x200, 0, tes4), flst, Group(Label("KYWD"), 0, kws)}));
}

uint32_t NextOf(const Bytes& out, const char* name = "Test.esp") {
    std::string err;
    auto p = Plugin::FromMemory(out.data(), out.size(), name, g_catalog, &err);
    return p ? p->info().nextObjectId & 0xFFFFFF : 0;
}

// A light plugin with HEDR 1.71 and a master: the next object ID is the lowest free ID from 0x001 up, past the own
// IDs broken references name (the Creation Kit steps past IDs records hold), not past the highest record; a kept
// record at 0xFFF no longer pushes it to 0x1000. check, refresh-header, set-header and add-record agree.
void TestLightNextObjectId() {
    {
        // compact-light: 0xFFF kept, 0x5000 moved to 0x001: next 0x002 (integration-7: 0x1000).
        Fixture f(LightPlugin(0x5001, {0xFFF, 0x5000}));
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(r.ok);
        Bytes out = f.Out();
        CHECK(NextOf(out) == 0x002);
        CheckReport c = CheckOf(out);
        CHECK(CountCode(c, "NEXT_OBJECT_ID") == 0 && CountCode(c, "NEXT_OBJECT_ID_LIGHT") == 0);
        r = f.ed->Apply(Op(R"({"op":"add-record","type":"KYWD","edid":"New"})"));
        CHECK(r.ok);
        std::string err;
        out = f.Out();
        auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
        CHECK(p && p->Find(0x01000002) != nullptr && NextOf(out) == 0x003);
    }
    {
        // A broken reference to 0x950: next past it, at the lowest free ID there.
        Fixture f(LightPlugin(0x5001, {0x951, 0x5000}, 0x950));
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(r.ok && HasWarning(r, "past the own ID"));
        CHECK(NextOf(f.Out()) == 0x952);
    }
    {
        // check and refresh-header: next past 0xFFF with room below (as Creation Club light plugins store it).
        Bytes in = LightPlugin(0x1500, {0x800, 0x801});
        CheckReport c = CheckOf(in);
        const Finding* l = FirstOf(c, "NEXT_OBJECT_ID_LIGHT");
        CHECK(l && l->what.find("000001 is the lowest free ID") != std::string::npos && l->fix == "refresh-header");
        CHECK(CountCode(c, "NEXT_OBJECT_ID") == 0);
        Fixture f(in);
        CHECK(f.ed->Apply(Op(R"({"op":"refresh-header"})")).ok);
        CHECK(NextOf(f.Out()) == 0x001);
        // A next below the highest record but free is fine in such a plugin; below a broken reference's ID it is not.
        CHECK(CountCode(CheckOf(LightPlugin(0x005, {0x800})), "NEXT_OBJECT_ID") == 0);
        Bytes below = LightPlugin(0x005, {0x800}, 0x900);
        CHECK(CountCode(CheckOf(below), "NEXT_OBJECT_ID") == 1);
        Fixture g(below);
        CHECK(g.ed->Apply(Op(R"({"op":"refresh-header"})")).ok);
        CHECK(NextOf(g.Out()) == 0x901);
    }
    {
        // set-header esl on a 1.71 plugin a renumbering left at 0x1000: back to the lowest free ID.
        Bytes in = LightPlugin(0x1000, {0x001, 0xFFF});
        in[9] = 0;  // clear the ESL flag (0x200): TES4 flags at byte 8
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"set-header","esl":true})"));
        CHECK(r.ok);
        CHECK(NextOf(f.Out()) == 0x002);
    }
    {
        // Full: every ID 0x001-0xFFF held. A note, not an error.
        Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 0, 0x1000)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
        Bytes kws;
        kws.reserve(4095 * 40);
        for (uint32_t id = 1; id <= 0xFFF; ++id) {
            Bytes k = Rec("KYWD", 0, 0x01000000 | id, Sub("CNAM", Bytes{0, 0, 0, 0}));
            kws.insert(kws.end(), k.begin(), k.end());
        }
        Bytes full = TrueCount(Join({Rec("TES4", 0x200, 0, tes4), Group(Label("KYWD"), 0, kws)}));
        CheckReport c = CheckOf(full);
        const Finding* l = FirstOf(c, "NEXT_OBJECT_ID_LIGHT");
        CHECK(l && l->what.find("the plugin is full") != std::string::npos && l->fix.empty() && l->severity == "note");
        Fixture f(full);
        CHECK(f.ed->Apply(Op(R"({"op":"refresh-header"})")).ok);
        CHECK(NextOf(f.Out()) == 0x1000);
    }
}

// The not-light rule meets check: a next object ID below a broken reference's own ID is noted, and refresh-header
// raises it past it (the shape integration-7's compact-light left).
void TestCheckNextPastDangling() {
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 0, 0x802)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    Bytes in = TrueCount(Join({Rec("TES4", 0, 0, tes4), Group(Label("FLST"), 0, Rec("FLST", 0, 0x01000801, Join({Sub("EDID", Str("L")), Sub("LNAM", U32Bytes(0x01000950))})))}));
    CheckReport c = CheckOf(in);
    const Finding* n = FirstOf(c, "NEXT_OBJECT_ID");
    CHECK(n && n->what.find("000950") != std::string::npos);
    Fixture f(in);
    CHECK(f.ed->Apply(Op(R"({"op":"refresh-header"})")).ok);
    CHECK(NextOf(f.Out()) == 0x951);
}

// --no-map-doc stays, with a note that it is not recommended.
void TestNoMapDocNote() {
    auto temp = TestTemp() / L"skqeedit_i8_nomapdoc";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    std::filesystem::create_directories(temp);
    WriteBytes(temp / L"Test.esp", SamplePlugin());
    WriteText(temp / L"ops.json", R"([{"op":"change-formid","form":"Test.esp:000800","objectId":"000900"}])");
    Value v = RunJson(L"apply " + Q(temp / L"Test.esp") + L" --ops " + Q(temp / L"ops.json") + L" --out " + Q(temp / L"out" / L"Test.esp") + L" --no-map-doc");
    CHECK(OkOf(v) && StrAt(v, "note").find("Not recommended") != std::string::npos);
    CHECK(!std::filesystem::exists(temp / L"out" / L"skqe-ESLification"));
    std::filesystem::remove_all(temp, ec);
}

// One record of `type` at form version `version` in a plugin with master Skyrim.esm.
Bytes RecordAtVersion(const char* type, const Bytes& body, uint16_t version) {
    return Join({Tes4WithSkyrim(), Group(Label(type), 0, Rec(type, 0, 0x01000800, body, version))});
}

// One field name, two layouts by form version: a write uses the layout of the record's own form version (a new
// record's is 44), never the other one's bytes; set-form-version alone changes the layout.
void TestWriteUsesOwnLayout() {
    // PERK quest-stage entry: stage is one byte below form version 43, two bytes from 43 on.
    Bytes questData = Join({U32Bytes(0x00012345), Bytes{5, 0xAA, 0xBB, 0xCC}});
    Bytes perk = Join({Sub("EDID", Str("P")), Sub("DATA", Bytes{0, 1, 1, 1, 0}), Sub("PRKE", Bytes{0, 0, 0}), Sub("DATA", questData), Sub("PRKF", Bytes{})});
    {
        Fixture f(RecordAtVersion("PERK", perk, 40));
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DATA[1].stage","value":7})"));
        CHECK(r.ok);
        CHECK(BytesOf(f.Out(), 0x01000800, "DATA", 1) == Join({U32Bytes(0x00012345), Bytes{7, 0xAA, 0xBB, 0xCC}}));  // one byte, the rest kept
        r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DATA[1].stage","value":300})"));
        CHECK(!r.ok);  // does not fit the old layout's byte; never written as the new layout's two bytes
    }
    {
        Fixture f(RecordAtVersion("PERK", perk, 44));
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DATA[1].stage","value":300})"));
        CHECK(r.ok);
        CHECK(BytesOf(f.Out(), 0x01000800, "DATA", 1) == Join({U32Bytes(0x00012345), Bytes{0x2C, 0x01, 0xBB, 0xCC}}));
    }
    // Effect magnitude (EFIT [0]; the three values are named by place): a whole number below form version 22, a float from 22 on.
    Bytes spel = Join({Sub("EDID", Str("S")), Sub("EFID", U32Bytes(0x00012346)), Sub("EFIT", Join({U32Bytes(3), U32Bytes(0), U32Bytes(10)}))});
    {
        Fixture f(RecordAtVersion("SPEL", spel, 21));
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"EFIT[0].[0]","value":7})"));
        CHECK(r.ok);
        CHECK(BytesOf(f.Out(), 0x01000800, "EFIT") == Join({U32Bytes(7), U32Bytes(0), U32Bytes(10)}));
        // add-sub of a second effect on the same record: the old layout too.
        r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"EFIT","value":[9,0,4],"after":"EFID"})"));
        CHECK(r.ok);
        CHECK(BytesOf(f.Out(), 0x01000800, "EFIT", 0) == Join({U32Bytes(9), U32Bytes(0), U32Bytes(4)}));  // right after the EFID
    }
    {
        Fixture f(RecordAtVersion("SPEL", spel, 44));
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"EFIT[0].[0]","value":7})"));
        CHECK(r.ok);
        CHECK(BytesOf(f.Out(), 0x01000800, "EFIT") == Join({F32Bytes(7), U32Bytes(0), U32Bytes(10)}));
    }
    {
        // A new record is form version 44: its effect's magnitude is a float.
        Fixture f(Tes4WithSkyrim());
        OpResult r = f.ed->Apply(Op(R"({"op":"add-record","type":"SPEL","edid":"N","objectId":"000900"})"));
        CHECK(r.ok);
        r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000900","sig":"EFID","value":"Skyrim.esm:012346"})"));
        CHECK(r.ok);
        r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000900","sig":"EFIT","value":[7,0,0]})"));
        CHECK(r.ok);
        CHECK(BytesOf(f.Out(), 0x01000900, "EFIT") == Join({F32Bytes(7), U32Bytes(0), U32Bytes(0)}));
    }
    {
        // set-form-version changes the version only; the next write then uses the new version's layout.
        Fixture f(RecordAtVersion("SPEL", spel, 21));
        CHECK(f.ed->Apply(Op(R"({"op":"set-form-version","form":"Test.esp:000800","version":44})")).ok);
        CHECK(BytesOf(f.Out(), 0x01000800, "EFIT") == Join({U32Bytes(3), U32Bytes(0), U32Bytes(10)}));
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"EFIT[0].[0]","value":7})")).ok);
        CHECK(BytesOf(f.Out(), 0x01000800, "EFIT") == Join({F32Bytes(7), U32Bytes(0), U32Bytes(10)}));
    }
}

// new-plugin: every combination of version, flags and masters gives a plugin that check, selfcheck and roundtrip pass
// with nothing to say, with the header the Creation Kit writes for an empty plugin.
void TestNewPlugin() {
    auto temp = TestTemp() / L"skqeedit_i8_new";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    std::filesystem::create_directories(temp / L"Data");
    Bytes skyrim = TrueCount(Join({Rec("TES4", 1, 0, Join({Sub("HEDR", Hedr(1.71f, 0, 0x800)), Sub("INTV", U32Bytes(1))}))}));
    WriteBytes(temp / L"Data" / L"Skyrim.esm", skyrim);
    WriteBytes(temp / L"Data" / L"Update.esm", TrueCount(Join({Rec("TES4", 1, 0, Join({Sub("HEDR", Hedr(1.71f, 0, 0x800)), Sub("MAST", Str("Skyrim.esm")),
                                                                                          Sub("DATA", Bytes(8, 0)), Sub("INTV", U32Bytes(1))}))})));
    int n = 0;
    for (int version = 0; version < 2; ++version)
        for (int flags = 0; flags < 8; ++flags)
            for (int masters = 0; masters < 2; ++masters) {
                const bool esm = flags & 1, esl = flags & 2, loc = flags & 4;
                std::wstring name = L"N" + std::to_wstring(n++) + (esm ? L".esm" : L".esp");
                std::wstring args = L"new-plugin " + Q(temp / name) + (version ? L" --version 1.70" : L"") + (esm ? L" --esm" : L"") + (esl ? L" --esl" : L"") +
                                    (loc ? L" --localized" : L"") + (masters ? L" --master Skyrim.esm" : L"") + L" --author \"Café\" --description D";
                Value v = RunJson(args);
                CHECK(OkOf(v));
                Bytes out = ReadBytes(temp / name);
                std::string nm(name.begin(), name.end());
                // Only what an empty plugin always gets: its master is not used yet, and 1.70 is noted (a CK save
                // writes 1.71). No error, no warning.
                CheckReport c = CheckOf(out, nm.c_str(), (temp / L"Data").wstring());
                size_t other = 0;
                for (const auto& f : c.findings) {
                    if ((f.code == "MASTER_UNUSED" && masters) || (f.code == "HEDR_170" && version)) continue;
                    ++other;
                    printf("new-plugin %s: %s %s\n", nm.c_str(), f.code.c_str(), f.what.c_str());
                }
                CHECK(other == 0);
                SelfCheck sc = RunSelfCheck((temp / name).wstring(), g_catalog);
                CHECK(sc.refused.empty() && sc.traceDiffers == 0 && sc.tableProblem.empty());
                RoundTripResult rt = RoundTrip((temp / name).wstring(), RoundTripOptions{});
                CHECK(rt.opened && rt.l0 && rt.l1 && rt.l2 && rt.hedrCountMatches);
                // The Creation Kit's header: TES4 form version 44, HEDR first, INTV 1, the author as UTF-8.
                CHECK(out.size() > 24 && out[20] == 44 && std::string(out.begin() + 24, out.begin() + 28) == "HEDR");
                CHECK(Tes4Sub(out, "INTV") == U32Bytes(1) && Tes4Sub(out, "CNAM") == Bytes({'C', 'a', 'f', 0xC3, 0xA9, 0}));
                std::string err;
                auto p = Plugin::FromMemory(out.data(), out.size(), nm, g_catalog, &err);
                CHECK(p && p->info().nextObjectId == (esl && !version && masters ? 0x001u : 0x800u));
            }
    // An existing file is kept unless --overwrite; masters with --data are placed by the load order rules and DATA
    // holds the file's size.
    CHECK(RunTool(L"new-plugin " + Q(temp / L"N0.esp")) != 0);
    Value v = RunJson(L"new-plugin " + Q(temp / L"M.esp") + L" --master Update.esm --master Skyrim.esm --data " + Q(temp / L"Data"));
    CHECK(OkOf(v));
    Bytes m = ReadBytes(temp / L"M.esp");
    std::string err;
    auto p = Plugin::FromMemory(m.data(), m.size(), "M.esp", g_catalog, &err);
    CHECK(p && p->masters().size() == 2 && p->masters()[0] == "Skyrim.esm" && p->masters()[1] == "Update.esm");
    CHECK(Tes4Sub(m, "DATA") == Join({U32Bytes(static_cast<uint32_t>(skyrim.size())), U32Bytes(0)}));
    CHECK(RunTool(L"new-plugin " + Q(temp / L"M.esp") + L" --overwrite") == 0);
    std::filesystem::remove_all(temp, ec);
}

void RunIntegration8Tests() {
    TestNewPlugin();
    TestWriteUsesOwnLayout();
    TestLightNextObjectId();
    TestCheckNextPastDangling();
    TestNoMapDocNote();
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
