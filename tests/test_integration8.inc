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
        CHECK(NumOf(out, 0x01000802, "LNAM") == 0x01000950);  // 0x801 stays, 0x5000, 0x5001, 0x5002 take 0x800, 0x802, 0x803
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
        CHECK(p && p->info().nextObjectId == 0x804);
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
    std::vector<std::pair<std::wstring, std::wstring>> moves;
    std::string err;
#ifdef _WIN32
    WriteText(temp / L"a.tmp", "new A");
    skqe::platform::SetReadOnly((temp / L"a.tmp"), true);  // placed, it can't be deleted again
    moves = {{(temp / L"a.tmp").wstring(), (temp / L"A.esp").wstring()},
                                                                {(temp / L"missing.tmp").wstring(), (temp / L"B.esp").wstring()}};
    CHECK(!CommitFiles(moves, &err));
    CHECK(err.find("NOT put back") != std::string::npos && err.find("A.esp") != std::string::npos && err.find("every file was put back") == std::string::npos);
    skqe::platform::SetReadOnly((temp / L"A.esp"), false);
#else
    // Linux: a read-only file can be deleted (that is the folder's right), but the old file is not put back over a read-only one (as
    // MoveFileEx does not replace it): a placed new file that is read-only keeps its place, the rollback names it and where the old one is.
    WriteText(temp / L"A.esp", "old A");
    WriteText(temp / L"a.tmp", "new A");
    skqe::platform::SetReadOnly((temp / L"a.tmp"), true);
    moves = {{(temp / L"a.tmp").wstring(), (temp / L"A.esp").wstring()}, {(temp / L"missing.tmp").wstring(), (temp / L"B.esp").wstring()}};
    CHECK(!CommitFiles(moves, &err));
    CHECK(err.find("NOT put back") != std::string::npos && err.find("A.esp") != std::string::npos && err.find("every file was put back") == std::string::npos);
    skqe::platform::SetReadOnly((temp / L"A.esp"), false);
    skqe::platform::RemoveFile(temp / L"A.esp");
#endif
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
        // compact-light (force: the plugin is flagged light already): 0xFFF kept, 0x5000 moved to 0x800: next is one
        // past the highest new ID, 0x801, not 0x001 (a new record must stay in 0x800-0xFFF).
        Fixture f(LightPlugin(0x5001, {0xFFF, 0x5000}));
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light","force":true})"));
        CHECK(r.ok);
        Bytes out = f.Out();
        CHECK(NextOf(out) == 0x801);
        CheckReport c = CheckOf(out);
        CHECK(CountCode(c, "NEXT_OBJECT_ID") == 0 && CountCode(c, "NEXT_OBJECT_ID_LIGHT") == 0);
        r = f.ed->Apply(Op(R"({"op":"add-record","type":"KYWD","edid":"New"})"));
        CHECK(r.ok);
        std::string err;
        out = f.Out();
        auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
        CHECK(p && p->Find(0x01000801) != nullptr && NextOf(out) == 0x802);
    }
    {
        // A broken reference to 0x950: next past it, at the lowest free ID there.
        Fixture f(LightPlugin(0x5001, {0x951, 0x5000}, 0x950));
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light","force":true})"));
        CHECK(r.ok && HasWarning(r, "past the own ID"));
        CHECK(NextOf(f.Out()) == 0x952);
    }
    {
        // check and refresh-header: next past 0xFFF with room below (as Creation Club light plugins store it).
        Bytes in = LightPlugin(0x1500, {0x800, 0x801});
        CheckReport c = CheckOf(in);
        const Finding* l = FirstOf(c, "NEXT_OBJECT_ID_LIGHT");
        // A plugin in 0x800-0xFFF counts from 0x800 (as compact-light does), not from 0x001: a new record stays light.
        CHECK(l && l->what.find("000802 is the lowest free ID") != std::string::npos && l->fix == "refresh-header");
        CHECK(CountCode(c, "NEXT_OBJECT_ID") == 0);
        Fixture f(in);
        CHECK(f.ed->Apply(Op(R"({"op":"refresh-header"})")).ok);
        CHECK(NextOf(f.Out()) == 0x802);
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
        // add-sub of a second effect on the same record: the old layout too. (integration-8 review 311b: an EFIT
        // after an EFID that has one is a duplicate, refused; the second effect gets its own EFID first.)
        CHECK(f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"EFID","raw":"46230100"})")).ok);
        r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"EFIT","value":[9,0,4],"after":"EFID","occurrence":1})"));
        CHECK(r.ok);
        CHECK(BytesOf(f.Out(), 0x01000800, "EFIT", 1) == Join({U32Bytes(9), U32Bytes(0), U32Bytes(4)}));  // the second EFID's EFIT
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
                                    (loc ? L" --localized" : L"") + (masters ? L" --master Skyrim.esm" : L"") + L" --author \"Caf\u00e9\" --description D";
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
                // The Creation Kit's header: TES4 form version 44, HEDR first, INTV 1, the author as UTF-8 (translatable in xEdit's definitions).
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

// A plain plugin: MISC 000800 FULL `a`, MISC 000801 FULL `b` (bytes as given).
Bytes PlainTextPlugin(const std::string& a, const std::string& b) {
    auto misc = [](uint32_t id, const char* edid, const std::string& full) {
        return Rec("MISC", 0, 0x01000000 | id, Join({Sub("EDID", Str(edid)), Sub("FULL", Join({Bytes(full.begin(), full.end()), Bytes{0}})),
                                                     Sub("DATA", Bytes{1, 0, 0, 0, 0, 0, 0, 0x3F})}));
    };
    return Join({Tes4WithSkyrim(), Group(Label("MISC"), 0, Join({misc(0x800, "A", a), misc(0x801, "B", b)}))});
}

// New text is UTF-8, inline and in tables (the game reads text as UTF-8 in every language); text not touched keeps
// its bytes.
void TestNewTextIsUtf8() {
    Bytes in = PlainTextPlugin("caf\xE9", "Ring");
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":"caf\u00e9"})"));
    CHECK(r.ok && r.changes.size() == 1 && r.changes[0].what == "unchanged");  // the same text: bytes kept (Windows-1252)
    CHECK(Same(f.Out(), in));
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000801","field":"FULL","value":"na\u00efve \u2019"})"));
    CHECK(r.ok);
    CHECK(BytesOf(f.Out(), 0x01000801, "FULL") == Bytes({'n', 'a', 0xC3, 0xAF, 'v', 'e', ' ', 0xE2, 0x80, 0x99, 0}));  // was Windows-1252
    CHECK(BytesOf(f.Out(), 0x01000800, "FULL") == Bytes({'c', 'a', 'f', 0xE9, 0}));
}

// convert-text-utf8: inline text and string table entries that are not UTF-8 become UTF-8 (Windows-1252 unless a code
// page is given); ASCII and UTF-8 are left alone; every conversion is reported with its bytes; IDs stay.
void TestConvertTextUtf8() {
    {
        // Inline: a Windows-1252 name converted, a UTF-8 one left; then nothing left to convert.
        Fixture f(PlainTextPlugin("caf\xE9", "na\xC3\xAFve"));
        OpResult r = f.ed->Apply(Op(R"({"op":"convert-text-utf8"})"));
        CHECK(r.ok);
        CHECK(r.changes.size() == 1 && r.changes[0].what == "convert-text-utf8" && r.changes[0].before == "\"636166E900\"" &&
              r.changes[0].after == "\"636166C3A900\"");
        CHECK(BytesOf(f.Out(), 0x01000800, "FULL") == Bytes({'c', 'a', 'f', 0xC3, 0xA9, 0}));
        CHECK(BytesOf(f.Out(), 0x01000801, "FULL") == Bytes({'n', 'a', 0xC3, 0xAF, 'v', 'e', 0}));
        // Read back: the reader shows the same text as before.
        CHECK(FieldJson(f.Out(), 0x01000800, "FULL").find("caf\xC3\xA9") != std::string::npos);
        r = f.ed->Apply(Op(R"({"op":"convert-text-utf8"})"));
        CHECK(r.ok && r.changes.size() == 1 && r.changes[0].what == "unchanged");
        // Another code page: 1251 C6 is Cyrillic Zhe.
        Fixture g(PlainTextPlugin("\xC6", "x"));
        CHECK(g.ed->Apply(Op(R"({"op":"convert-text-utf8","codepage":1251})")).ok);
        CHECK(BytesOf(g.Out(), 0x01000800, "FULL") == Bytes({0xD0, 0x96, 0}));
        // A byte Windows-1252 leaves undefined: refused, nothing changes.
        Bytes bad = PlainTextPlugin("a\x81", "caf\xE9");
        Fixture h(bad);
        r = h.ed->Apply(Op(R"({"op":"convert-text-utf8"})"));
        CHECK(!r.ok && r.code == "bad_text");
        CHECK(Same(h.Out(), bad));
    }
    {
        // Tables: a Windows-1252 entry, a mixed table (only its non-UTF-8 entry changes), the IDs kept; all three
        // tables written together; read back as the same text.
        LocDir d(L"skqeedit_i8_convert");
        WriteBytes(d.in / L"L.esp", LocPlugin());
        Bytes dl = Table(1, {{3, "D\xE9sc"}});
        d.Tables("L", "english", Table(0, {{1, "caf\xE9"}, {2, "Bo\xC3\xB6k"}}), dl, Table(2, {}));
        FileFixture f(d.in / L"L.esp");
        OpResult r = f.ed->Apply(Op(R"({"op":"convert-text-utf8"})"));
        CHECK(r.ok && r.changes.size() == 2);
        SaveOptions so;
        std::string why;
        CHECK(f.ed->Save((d.out / L"L.esp").wstring(), so, &why));
        CHECK(d.OutTable("L_english.STRINGS") == Table(0, {{1, "caf\xC3\xA9"}, {2, "Bo\xC3\xB6k"}}));
        CHECK(d.OutTable("L_english.DLSTRINGS") == Table(1, {{3, "D\xC3\xA9sc"}}));
        CHECK(d.OutHas("L_english.ILSTRINGS"));
        CHECK(Same(ReadBytes(d.out / L"L.esp"), ReadBytes(d.in / L"L.esp")));  // the plugin's IDs are untouched
        FileFixture back(d.out / L"L.esp");
        r = back.ed->Apply(Op(R"({"op":"set","form":"L.esp:000800","field":"FULL","value":"caf\u00e9"})"));
        CHECK(r.ok && r.changes.size() == 1 && r.changes[0].what == "unchanged");
    }
    {
        // An all-UTF-8 table: unchanged, no table written.
        LocDir d(L"skqeedit_i8_convert_utf8");
        WriteBytes(d.in / L"L.esp", LocPlugin());
        d.Tables("L", "english", Table(0, {{1, "caf\xC3\xA9"}, {2, "Book"}}), Table(1, {{3, "Desc"}}), Table(2, {}));
        FileFixture f(d.in / L"L.esp");
        OpResult r = f.ed->Apply(Op(R"({"op":"convert-text-utf8"})"));
        CHECK(r.ok && r.changes.size() == 1 && r.changes[0].what == "unchanged");
        CHECK(f.ed->TableOutputs((d.out / L"L.esp").wstring()).empty());
    }
}

// Where add-sub (no after / before) puts `sig` in a record of `rt` with these signatures (space separated).
size_t PlaceIn(const char* rt, const char* sigs, const char* sig, std::string* why = nullptr) {
    Fixture f(Tes4WithSkyrim());
    std::vector<Sig> v;
    std::string s = sigs;
    for (size_t p = 0; p + 4 <= s.size(); p += 5) v.push_back(MakeSig(s.substr(p, 4).c_str()));
    std::string w;
    size_t at = f.ed->PlacementOf(rt, v, MakeSig(sig), &w);
    if (why) *why = w;
    return at;
}

// New subrecords go where the Creation Kit writes them (check 4 of the catalog types study: 622,542 of 18,267,833
// test insertions on real records landed elsewhere before; the placement proof's count is in the integration-8 notes).
void TestPlacementFollowsCk() {
    // CELL.FULL is the cell's name, after EDID (not the end of the record, where a map marker's name would go).
    CHECK(PlaceIn("CELL", "EDID DATA XCLL LTMP XCLW XOWN", "FULL") == 1);
    // Members of grouped extra data stay with their leader, in their order.
    CHECK(PlaceIn("REFR", "NAME XMRK FNAM TNAM XOWN DATA", "FULL") == 3);
    CHECK(PlaceIn("REFR", "NAME XPRD INAM PDTO XOWN DATA", "XPPA") == 2);
    CHECK(PlaceIn("ACHR", "NAME XRMR INAM XLRM XOWN DATA", "LNAM") == 2);
    CHECK(PlaceIn("PGRE", "NAME XMRK FNAM XOWN DATA", "TNAM") == 3);
    // A group's member at its rank, not at the item's end; followers among themselves (MODT before MODS).
    CHECK(PlaceIn("INFO", "ENAM CNAM TRDT NAM2 NAM3 CTDA", "NAM1") == 3);
    CHECK(PlaceIn("STAT", "EDID OBND MODL MODS DNAM", "MODT") == 3);
    CHECK(PlaceIn("ARMO", "EDID OBND FULL MOD2 MO2S", "MO2T") == 4);
    // A field written at several positions anchors by the copy it is: PACK's data inputs and entries.
    CHECK(PlaceIn("PACK", "EDID PKDT PSDT PKCU ANAM CNAM ANAM CNAM UNAM UNAM POBA INAM PDTO", "XNAM") == 10);
    CHECK(PlaceIn("PACK", "EDID PKDT PKCU ANAM CNAM", "PSDT") == 2);
    // WRLD: NAM0 / NAM9 after DATA (the early-exit copies at 3-4 are no place for an ordinary world).
    CHECK(PlaceIn("WRLD", "EDID RNAM MHDT WCTR DATA NAM0 NAM9", "FULL") == 3);
    CHECK(PlaceIn("WRLD", "EDID FULL DATA ZNAM", "NAM0") == 3);
    // WTHR: each cloud texture has its row; LNAM after them.
    CHECK(PlaceIn("WTHR", "EDID 00TX 10TX MNAM", "LNAM") == 3);
    CHECK(PlaceIn("WTHR", "EDID 00TX 20TX LNAM", "10TX") == 2);
    // FLOR SNAM: the harvest sound (the only one the loader keeps), after PFIG.
    std::string why;
    CHECK(PlaceIn("FLOR", "EDID OBND FULL PNAM FNAM PFIG PFPC", "SNAM", &why) == 6);
    // A follower goes with the last of its leaders; "after" with "occurrence" names another (an effect's conditions).
    Bytes spel = Join({Sub("EDID", Str("S")), Sub("EFID", U32Bytes(0x00012346)), Sub("EFIT", Join({U32Bytes(3), U32Bytes(0), U32Bytes(10)})),
                       Sub("EFID", U32Bytes(0x00012347)), Sub("EFIT", Join({U32Bytes(3), U32Bytes(0), U32Bytes(10)}))});
    Fixture f(OneRecord("SPEL", spel));
    CHECK(f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"CTDA","raw":"000000000000803F4800000045230100000000000000000000000000FFFFFFFF"})")).ok);
    CHECK(SigsOf(f.Out(), 0x01000800) == "EDID EFID EFIT EFID EFIT CTDA");
    CHECK(f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"CTDA","after":"EFID","occurrence":0,"raw":"000000000000803F4800000045230100000000000000000000000000FFFFFFFF"})")).ok);
    CHECK(SigsOf(f.Out(), 0x01000800) == "EDID EFID EFIT CTDA EFID EFIT CTDA");
}

// remove-sub of a group's first subrecord takes the group (the same follower table add-sub places by); a follower
// alone may still go.
void TestRemoveSubTakesGroup() {
    struct Case {
        const char* rt;
        Bytes body;
        const char* sig;
        const char* left;
    };
    Bytes data24(24, 0);
    std::vector<Case> cases = {
        {"QUST", Join({Sub("EDID", Str("Q")), Sub("ALST", U32Bytes(0)), Sub("ALCO", U32Bytes(0x00012345)), Sub("ALCA", U32Bytes(0)), Sub("ALCL", U32Bytes(0)),
                       Sub("ALED", Bytes{})}),
         "ALCO", "EDID ALST ALED"},
        {"WEAP", Join({Sub("EDID", Str("W")), Sub("EITM", U32Bytes(0x00012345)), Sub("EAMT", Bytes{5, 0}), Sub("DATA", Bytes(10, 0))}), "EITM", "EDID DATA"},
        {"NPC_", Join({Sub("EDID", Str("N")), Sub("TINI", Bytes{1, 0}), Sub("TINC", Bytes(4, 0)), Sub("TINV", U32Bytes(0)), Sub("TIAS", Bytes{0, 0}),
                       Sub("TINI", Bytes{2, 0})}),
         "TINI", "EDID TINI"},
        {"NPC_", Join({Sub("EDID", Str("N")), Sub("CSDT", U32Bytes(0)), Sub("CSDI", U32Bytes(0x00012345)), Sub("CSDC", Bytes{50})}), "CSDI", "EDID CSDT"},
        {"INFO", Join({Sub("ENAM", Bytes(4, 0)), Sub("TRDT", Bytes(24, 0)), Sub("NAM1", Bytes{0}), Sub("NAM2", Bytes{0}), Sub("NAM3", Bytes{0}),
                       Sub("SNAM", U32Bytes(0x00012345))}),
         "TRDT", "ENAM"},
    };
    for (const auto& c : cases) {
        Fixture f(OneRecord(c.rt, c.body));
        Value op = Value::Map();
        op.Set("op", Value::Str("remove-sub"));
        op.Set("form", Value::Str("Test.esp:000800"));
        op.Set("sig", Value::Str(c.sig));
        op.Set("occurrence", Value::Int(0));
        OpResult r = f.ed->Apply(op);
        if (!r.ok) printf("remove-sub %s %s: %s\n", c.rt, c.sig, r.message.c_str());
        CHECK(r.ok);
        std::string got = SigsOf(f.Out(), 0x01000800);
        if (got != c.left) printf("remove-sub %s %s left %s\n", c.rt, c.sig, got.c_str());
        CHECK(got == c.left);
    }
    // Placed references: a map marker and patrol data with all their members.
    Bytes cell = Join({Sub("EDID", Str("C")), Sub("DATA", Bytes{1, 0})});
    Bytes refr = Join({Sub("NAME", U32Bytes(0x00000F00)), Sub("XMRK", Bytes{}), Sub("FNAM", Bytes{1}), Sub("FULL", Str("M")), Sub("TNAM", Bytes{1, 0}),
                       Sub("XOWN", U32Bytes(0x00012345)), Sub("DATA", data24)});
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 4, 0x803)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    Bytes in = Join({Rec("TES4", 0, 0, tes4), Group(Label("CELL"), 0, Group(0, 2, Group(0, 3, Join({Rec("CELL", 0, 0x01000800, cell),
                     Group(0x01000800, 6, Group(0x01000800, 9, Rec("REFR", 0, 0x01000801, refr)))}))))});
    Fixture g(in);
    CHECK(g.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000801","sig":"FULL"})")).ok);  // a follower alone
    CHECK(SigsOf(g.Out(), 0x01000801) == "NAME XMRK FNAM TNAM XOWN DATA");
    CHECK(g.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000801","sig":"XMRK"})")).ok);
    CHECK(SigsOf(g.Out(), 0x01000801) == "NAME XOWN DATA");
}

// An added text field with no value is the empty text: one NUL (a plain plugin), or string ID 0 (a localized one).
void TestAddSubEmptyText() {
    struct Case {
        const char* rt;
        const char* sig;
    };
    for (const Case& c : {Case{"TXST", "TX05"}, Case{"DIAL", "FULL"}, Case{"INFO", "RNAM"}, Case{"HDPT", "FULL"}, Case{"MGEF", "DNAM"},
                          Case{"STAT", "MODL"}, Case{"QUST", "NNAM"}}) {
        Fixture f(OneRecord(c.rt, Sub("EDID", Str("X"))));
        Value op = Value::Map();
        op.Set("op", Value::Str("add-sub"));
        op.Set("form", Value::Str("Test.esp:000800"));
        op.Set("sig", Value::Str(c.sig));
        OpResult r = f.ed->Apply(op);
        if (!r.ok) printf("add-sub %s.%s: %s\n", c.rt, c.sig, r.message.c_str());
        CHECK(r.ok && BytesOf(f.Out(), 0x01000800, c.sig) == Bytes{0});
    }
    LocDir d(L"skqeedit_i8_emptytext");
    WriteBytes(d.in / L"L.esp", LocPlugin());
    d.Tables("L", "english", Table(0, {{1, "Ring"}, {2, "Book"}}), Table(1, {{3, "Desc"}}), Table(2, {}));
    FileFixture f(d.in / L"L.esp");
    OpResult r = f.ed->Apply(Op(R"({"op":"add-sub","form":"L.esp:000802","sig":"FULL"})"));
    Bytes out;
    f.doc->Serialize(&out);
    CHECK(r.ok && BytesOf(out, 0x00000802, "FULL") == Bytes(4, 0));
}

// ---- Text encodings, as xEdit splits them: translatable text and VMAD String values are UTF-8, every other text is
// Windows-1252 (xEdit: a string def that is not translatable is read and written in the general code page, 1252 by default;
// only VMAD String values are UTF-8). A character with no Windows-1252 code is refused there; input that is no UTF-8, or
// holds a NUL, is refused everywhere. -------------------------------------------------------------------------------------

// The bytes EncodeLeaf (as the ops call it) gives a text leaf of `type` for `utf8`, the leaf holding `cur` now; {0xEE x3}
// when it is refused.
Bytes TextLeafBytes(const char* type, const std::string& utf8, const Bytes& cur = {}, std::string* why = nullptr) {
    auto p = PatternOf((std::string("{\"t\":\"") + type + "\"}").c_str());
    Bytes enc;
    std::string err;
    if (!EncodeLeaf(*p, Value::Str(utf8), cur.empty() ? nullptr : cur.data(), cur.size(), false, &enc, &err, true)) {
        if (why) *why = err;
        return {0xEE, 0xEE, 0xEE};
    }
    return enc;
}

// The FULL bytes after the header of the first FULL in a plugin file (the plugins xEdit wrote for the comparison hold one).
bool FullBytesOf(const std::filesystem::path& file, Bytes* out) {
    Bytes b = ReadBytes(file);
    for (size_t i = 0; i + 6 <= b.size(); ++i) {
        if (std::memcmp(b.data() + i, "FULL", 4) != 0) continue;
        const size_t n = b[i + 4] | b[i + 5] << 8;
        if (i + 6 + n > b.size()) return false;
        out->assign(b.begin() + static_cast<std::ptrdiff_t>(i) + 6, b.begin() + static_cast<std::ptrdiff_t>(i) + 6 + static_cast<std::ptrdiff_t>(n));
        return true;
    }
    return false;
}

Bytes MiscWithModl(const std::string& modl) {
    return OneRecord("MISC", Join({Sub("EDID", Str("A")), Sub("FULL", Str("x")), Sub("MODL", Join({Bytes(modl.begin(), modl.end()), Bytes{0}})),
                                   Sub("DATA", Bytes{1, 0, 0, 0, 0, 0, 0, 0x3F})}));
}

void TestUtf8EveryTextField() {
    // Translatable text (lstring): UTF-8, whatever the field held.
    struct Sample {
        const char* name;
        std::string text;
        Bytes utf8;
        Bytes cp1252;  // empty: no Windows-1252 code
    };
    const std::vector<Sample> samples = {
        {"e-acute", "caf\xC3\xA9", {'c', 'a', 'f', 0xC3, 0xA9}, {'c', 'a', 'f', 0xE9}},
        {"euro", "\xE2\x82\xAC" "5", {0xE2, 0x82, 0xAC, '5'}, {0x80, '5'}},  // 0x80 in Windows-1252
        {"curly quote", "\xE2\x80\x99quote", {0xE2, 0x80, 0x99, 'q', 'u', 'o', 't', 'e'}, {0x92, 'q', 'u', 'o', 't', 'e'}},  // 0x92
        {"cyrillic", "\xD0\x9F\xD1\x80\xD0\xB8", {0xD0, 0x9F, 0xD1, 0x80, 0xD0, 0xB8}, {}},
        {"cjk", "\xE6\x97\xA5\xE6\x9C\xAC", {0xE6, 0x97, 0xA5, 0xE6, 0x9C, 0xAC}, {}},
        {"ascii", "plain", {'p', 'l', 'a', 'i', 'n'}, {'p', 'l', 'a', 'i', 'n'}},
    };
    for (const Sample& s : samples) {
        Bytes u = s.utf8;
        u.push_back(0);
        CHECK(TextLeafBytes("lstring", s.text) == u);
        CHECK(TextLeafBytes("lstring", s.text, {'o', 'l', 'd', 0xE9, 0}) == u);
        // Everything else (a zstring: a file path, an identifier, a condition string): Windows-1252, or refused.
        std::string why;
        Bytes z = TextLeafBytes("zstring", s.text, {}, &why);
        if (s.cp1252.empty()) {
            CHECK(z == Bytes({0xEE, 0xEE, 0xEE}) && why.find("Windows-1252") != std::string::npos);
        } else {
            Bytes w = s.cp1252;
            w.push_back(0);
            CHECK(z == w);
            CHECK(TextLeafBytes("zstring", s.text, {'o', 'l', 'd', 0xC3, 0xA9, 0}) == w);  // old UTF-8 bytes: the new text is still Windows-1252
        }
        // A counted string is Windows-1252 like a zstring (only a VMAD String value is UTF-8: TestCountedStrings).
        for (const auto& [type, width] : {std::pair<const char*, int>{"str8", 1}, {"str16", 2}, {"str32", 4}}) {
            Bytes got = TextLeafBytes(type, s.text);
            if (s.cp1252.empty()) {
                CHECK(got == Bytes({0xEE, 0xEE, 0xEE}));
                continue;
            }
            Bytes want;
            for (int k = 0; k < width; ++k) want.push_back(static_cast<uint8_t>(s.cp1252.size() >> (8 * k)));
            want.insert(want.end(), s.cp1252.begin(), s.cp1252.end());
            CHECK(got == want);
        }
    }
    // Input that is no UTF-8 (an ops file saved as ANSI) or holds a NUL: refused, never written as it is.
    for (const char* type : {"lstring", "zstring", "str16"}) {
        std::string why;
        CHECK(TextLeafBytes(type, "caf\xE9", {}, &why) == Bytes({0xEE, 0xEE, 0xEE}) && why.find("UTF-8") != std::string::npos);
        CHECK(TextLeafBytes(type, std::string("ab\0cd", 5), {}, &why) == Bytes({0xEE, 0xEE, 0xEE}) && why.find("NUL") != std::string::npos);
    }
    // The rebuild path (EncodeSubrecord's, for a database) is not changed: it keeps the canonical Windows-1252 it verified.
    {
        auto p = PatternOf(R"({"t":"zstring"})");
        Bytes enc;
        std::string err;
        CHECK(EncodeLeaf(*p, Value::Str("caf\xC3\xA9"), nullptr, 0, false, &enc, &err) && enc == Bytes({'c', 'a', 'f', 0xE9, 0}));
    }
    // Text the field already holds keeps its stored bytes, in either encoding; other text is written by the rule of its kind.
    CHECK(TextLeafBytes("zstring", "caf\xC3\xA9", {'c', 'a', 'f', 0xE9, 0}) == Bytes({'c', 'a', 'f', 0xE9, 0}));
    CHECK(TextLeafBytes("zstring", "caf\xC3\xA9", {'c', 'a', 'f', 0xC3, 0xA9, 0}) == Bytes({'c', 'a', 'f', 0xC3, 0xA9, 0}));
    CHECK(TextLeafBytes("lstring", "\xE2\x82\xAC" "5", {0x80, '5', 0}) == Bytes({0x80, '5', 0}));
    CHECK(TextLeafBytes("str16", "caf\xC3\xA9", {4, 0, 'c', 'a', 'f', 0xE9}) == Bytes({4, 0, 'c', 'a', 'f', 0xE9}));
    CHECK(TextLeafBytes("zstring", "caf\xC3\xA9s", {'c', 'a', 'f', 0xE9, 0}) == Bytes({'c', 'a', 'f', 0xE9, 's', 0}));
    CHECK(TextLeafBytes("lstring", "caf\xC3\xA9s", {'c', 'a', 'f', 0xE9, 0}) == Bytes({'c', 'a', 'f', 0xC3, 0xA9, 's', 0}));
}

// Through the ops: set, add-sub, add-record, add-condition, set-header.
void TestUtf8Ops() {
    const std::string F = R"("form":"Test.esp:000800")";
    {  // a path (MODL) is Windows-1252, display text (FULL) UTF-8; the same text again changes nothing
        Fixture f(MiscWithModl("old"));
        OpResult r = f.ed->Apply(Op(("{\"op\":\"set\"," + F + ",\"field\":\"MODL\",\"value\":\"caf\\u00e9 \\u20ac \\u2019\"}").c_str()));
        CHECK(r.ok);
        CHECK(BytesOf(f.Out(), 0x01000800, "MODL") == Bytes({'c', 'a', 'f', 0xE9, ' ', 0x80, ' ', 0x92, 0}));
        r = f.ed->Apply(Op(("{\"op\":\"set\"," + F + ",\"field\":\"MODL\",\"value\":\"caf\\u00e9 \\u20ac \\u2019\"}").c_str()));
        CHECK(r.ok && r.changes.size() == 1 && r.changes[0].what == "unchanged");
        r = f.ed->Apply(Op(("{\"op\":\"set\"," + F + ",\"field\":\"FULL\",\"value\":\"\\u2019quote \\u0416 \\u65e5\"}").c_str()));
        CHECK(r.ok);
        CHECK(BytesOf(f.Out(), 0x01000800, "FULL") == Bytes({0xE2, 0x80, 0x99, 'q', 'u', 'o', 't', 'e', ' ', 0xD0, 0x96, ' ', 0xE6, 0x97, 0xA5, 0}));
        // A path with a character that has no Windows-1252 code is refused, nothing changes.
        const Bytes before = f.Out();
        r = f.ed->Apply(Op(("{\"op\":\"set\"," + F + ",\"field\":\"MODL\",\"value\":\"\\u0416.nif\"}").c_str()));
        CHECK(!r.ok && r.code == "bad_value" && r.message.find("Windows-1252") != std::string::npos);
        CHECK(Same(f.Out(), before));
        // A NUL in a path: refused by set, add-sub and add-record alike.
        r = f.ed->Apply(Op(("{\"op\":\"set\"," + F + ",\"field\":\"MODL\",\"value\":\"ab\\u0000cd.nif\"}").c_str()));
        CHECK(!r.ok && r.code == "bad_value");
        r = f.ed->Apply(Op(R"({"op":"add-record","type":"MISC","edid":"Nul","subs":[{"sig":"MODL","value":"ab\u0000cd.nif"}]})"));
        CHECK(!r.ok && r.code == "bad_value");
        CHECK(Same(f.Out(), before));
    }
    {  // text that is no UTF-8 (an ops file saved in an ANSI code page): refused, never written as it is
        Fixture f(MiscWithModl("old"));
        OpResult r = f.ed->Apply(Op("{\"op\":\"set\",\"form\":\"Test.esp:000800\",\"field\":\"MODL\",\"value\":\"caf\xE9.nif\"}"));
        CHECK(!r.ok && r.code == "bad_value");
        r = f.ed->Apply(Op("{\"op\":\"set\",\"form\":\"Test.esp:000800\",\"field\":\"FULL\",\"value\":\"caf\xE9\"}"));
        CHECK(!r.ok && r.code == "bad_value");
        r = f.ed->Apply(Op("{\"op\":\"add-record\",\"type\":\"MISC\",\"edid\":\"Ansi\",\"subs\":[{\"sig\":\"MODL\",\"value\":\"caf\xE9.nif\"}]}"));
        CHECK(!r.ok && r.code == "bad_value");
    }
    {  // old Windows-1252 text: setting the text it shows keeps its bytes (a path and a name alike)
        Bytes in = MiscWithModl("caf\xE9");
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(("{\"op\":\"set\"," + F + ",\"field\":\"MODL\",\"value\":\"caf\\u00e9\"}").c_str()));
        CHECK(r.ok && r.changes.size() == 1 && r.changes[0].what == "unchanged");
        CHECK(Same(f.Out(), in));
        r = f.ed->Apply(Op(("{\"op\":\"set\"," + F + ",\"field\":\"MODL\",\"value\":\"caf\\u00e9s\"}").c_str()));
        CHECK(r.ok);
        CHECK(BytesOf(f.Out(), 0x01000800, "MODL") == Bytes({'c', 'a', 'f', 0xE9, 's', 0}));
    }
    {  // add-sub of a path, and add-record with a path sub
        Fixture f(OneRecord("MISC", Join({Sub("EDID", Str("A")), Sub("DATA", Bytes{1, 0, 0, 0, 0, 0, 0, 0x3F})})));
        OpResult r = f.ed->Apply(Op(("{\"op\":\"add-sub\"," + F + ",\"sig\":\"MODL\",\"value\":\"\\u20ac5\"}").c_str()));
        CHECK(r.ok);
        CHECK(BytesOf(f.Out(), 0x01000800, "MODL") == Bytes({0x80, '5', 0}));
        r = f.ed->Apply(Op(R"({"op":"add-record","type":"MISC","edid":"B","subs":[{"sig":"MODL","value":"\u00e9"},{"sig":"FULL","value":"\u00e9"},{"sig":"DATA","raw":"0100000000000000"}]})"));
        CHECK(r.ok);
        bool found = false;
        for (uint32_t id = 0x01000801; id < 0x01000810 && !found; ++id)
            found = BytesOf(f.Out(), id, "MODL") == Bytes({0xE9, 0}) && BytesOf(f.Out(), id, "FULL") == Bytes({0xC3, 0xA9, 0});
        CHECK(found);
    }
    {  // add-condition: CIS1 text is Windows-1252 too (not display text); a character with no code there is refused
        Fixture f(ConditionPlugin("INFO", Join({Sub("ENAM", Bytes(4, 0))})));
        OpResult r = f.ed->Apply(Op(R"({"op":"add-condition","form":"Test.esp:000804","condition":{"type_flags":0,"comp_value":1,"func_idx":256},"cis1":"caf\u00e9"})"));
        CHECK(r.ok);
        CHECK(BytesOf(f.Out(), 0x01000804, "CIS1") == Bytes({'c', 'a', 'f', 0xE9, 0}));
        Fixture g(ConditionPlugin("INFO", Join({Sub("ENAM", Bytes(4, 0))})));
        r = g.ed->Apply(Op(R"({"op":"add-condition","form":"Test.esp:000804","condition":{"type_flags":0,"comp_value":1,"func_idx":256},"cis1":"\u0416"})"));
        CHECK(!r.ok && r.code == "bad_value");
    }
    {  // convert-text-utf8 and the new default agree for display text: the same bytes for the same text
        Fixture conv(PlainTextPlugin("caf\xE9 \x80 \x92", "x"));
        CHECK(conv.ed->Apply(Op(R"({"op":"convert-text-utf8"})")).ok);
        Fixture set(PlainTextPlugin("old", "x"));
        CHECK(set.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":"caf\u00e9 \u20ac \u2019"})")).ok);
        CHECK(BytesOf(conv.Out(), 0x01000800, "FULL") == BytesOf(set.Out(), 0x01000800, "FULL"));
    }
    {  // set-header: the author is translatable (UTF-8), the same text again keeps its bytes (also a stored Windows-1252 one)
        Fixture f(Tes4WithSkyrim());
        OpResult r = f.ed->Apply(Op(R"({"op":"set-header","author":"Ren\u00e9"})"));
        CHECK(r.ok);
        CHECK(Tes4Sub(f.Out(), "CNAM") == Bytes({'R', 'e', 'n', 0xC3, 0xA9, 0}));
        r = f.ed->Apply(Op(R"({"op":"set-header","author":"Ren\u00e9"})"));
        CHECK(r.ok && r.changes.size() == 1 && r.changes[0].what == "unchanged");
        r = f.ed->Apply(Op(R"({"op":"set-header","author":"\u0416\u65e5"})"));
        CHECK(r.ok);
        CHECK(Tes4Sub(f.Out(), "CNAM") == Bytes({0xD0, 0x96, 0xE6, 0x97, 0xA5, 0}));
        r = f.ed->Apply(Op("{\"op\":\"set-header\",\"description\":\"caf\xE9\"}"));
        CHECK(!r.ok && r.code == "bad_value");
    }
}

// What xEdit does, from its source: a string that is not translatable is written in the general code page (1252 by
// default), only translatable text (here: an lstring left inline) and VMAD String values in UTF-8. Our FULL matches the
// bytes xEdit wrote in a plain plugin (cx_503_0009 to 0011, a setting in which translatable text is UTF-8); a MODL is the
// Windows-1252 text. When SKQE_XEDIT_CORPUS names the Data folder that holds those plugins, they are read too.
void TestUtf8MatchesXedit() {
    const wchar_t* corpus = GetEnvW(L"SKQE_XEDIT_CORPUS");
    const std::filesystem::path dir = corpus ? corpus : L"";
    struct Case {
        const wchar_t* file;
        const char* json;
        Bytes want;     // what xEdit's plugin holds (FULL)
        Bytes wantModl; // the same text as a path: Windows-1252
    };
    const std::vector<Case> cases = {
        {L"cx_503_0009.esp", "Caf\\u00e9", {'C', 'a', 'f', 0xC3, 0xA9, 0}, {'C', 'a', 'f', 0xE9, 0}},
        {L"cx_503_0010.esp", "\\u2019quote", {0xE2, 0x80, 0x99, 'q', 'u', 'o', 't', 'e', 0}, {0x92, 'q', 'u', 'o', 't', 'e', 0}},
        {L"cx_503_0011.esp", "\\u20ac5", {0xE2, 0x82, 0xAC, '5', 0}, {0x80, '5', 0}},
    };
    for (const Case& c : cases) {
        const std::string value = c.json;
        Fixture f(MiscWithModl("x"));
        const std::string op = "{\"op\":\"set\",\"form\":\"Test.esp:000800\",\"field\":\"FULL\",\"value\":\"" + value + "\"}";
        CHECK(f.ed->Apply(Op(op.c_str())).ok);
        CHECK(BytesOf(f.Out(), 0x01000800, "FULL") == c.want);
        const std::string op2 = "{\"op\":\"set\",\"form\":\"Test.esp:000800\",\"field\":\"MODL\",\"value\":\"" + value + "\"}";
        CHECK(f.ed->Apply(Op(op2.c_str())).ok);
        CHECK(BytesOf(f.Out(), 0x01000800, "MODL") == c.wantModl);
        Bytes xedit;
        std::error_code ec;
        if (corpus && std::filesystem::exists(dir / c.file, ec)) {
            CHECK(FullBytesOf(dir / c.file, &xedit));
            CHECK(xedit == c.want);
            CHECK(BytesOf(f.Out(), 0x01000800, "FULL") == xedit);
        }
    }
}

// VMAD: String property values are UTF-8 (xEdit's VMAD encoding); script, fragment file and property names are Windows-1252
// like any identifier; untouched ones, and a value set to the text it shows, keep their bytes.
void TestUtf8Vmad() {
    const uint32_t id = 0x01000800;
    Bytes old = Join({Bytes{4, 0}, Bytes{'c', 'a', 'f', 0xE9}});
    Bytes vm = Join({VmadHead(1), ScriptBytes("A", 0, 1, PropBytes("S", 2, old))});
    Fixture f(OneRecord("ACTI", Join({Sub("EDID", Str("Act")), Sub("VMAD", vm)})));
    OpResult r = f.ed->Apply(Op(R"({"op":"vmad-set-property","form":"Test.esp:000800","script":"A","property":"S","value":"caf\u00e9"})"));
    CHECK(r.ok);
    CHECK(BytesOf(f.Out(), id, "VMAD") == vm);  // the same text: its bytes stay
    r = f.ed->Apply(Op(R"({"op":"vmad-set-property","form":"Test.esp:000800","script":"A","property":"S","value":"caf\u00e9s"})"));
    CHECK(r.ok);
    CHECK(BytesOf(f.Out(), id, "VMAD") == Join({VmadHead(1), ScriptBytes("A", 0, 1, PropBytes("S", 2, Join({Bytes{6, 0}, Bytes{'c', 'a', 'f', 0xC3, 0xA9, 's'}})))}));
    struct Sample {
        const char* json;
        Bytes utf8;
    };
    const std::vector<Sample> samples = {
        {"\\u20ac5", {0xE2, 0x82, 0xAC, '5'}},
        {"\\u0416", {0xD0, 0x96}},
        {"\\u65e5\\u672c", {0xE6, 0x97, 0xA5, 0xE6, 0x9C, 0xAC}},
        {"\\u2019q", {0xE2, 0x80, 0x99, 'q'}},
    };
    for (const Sample& s : samples) {
        Bytes plain = Join({VmadHead(1), ScriptBytes("A", 0, 0, Bytes{})});
        Fixture g(OneRecord("ACTI", Join({Sub("EDID", Str("Act")), Sub("VMAD", plain)})));
        const std::string add = std::string(R"({"op":"vmad-add-property","form":"Test.esp:000800","script":"A","property":"S","type":"String","value":")") + s.json + "\"}";
        OpResult a = g.ed->Apply(Op(add.c_str()));
        CHECK(a.ok);
        Bytes want = Join({Bytes{static_cast<uint8_t>(s.utf8.size()), 0}, s.utf8});
        CHECK(BytesOf(g.Out(), id, "VMAD") == Join({VmadHead(1), ScriptBytes("A", 0, 1, PropBytes("S", 2, want))}));
    }
    {  // names: Windows-1252 (forced, as they are not Papyrus names); no code for the character: refused
        Bytes plain = Join({VmadHead(1), ScriptBytes("A", 0, 0, Bytes{})});
        Fixture g(OneRecord("ACTI", Join({Sub("EDID", Str("Act")), Sub("VMAD", plain)})));
        OpResult a = g.ed->Apply(Op(R"({"op":"vmad-set-script","form":"Test.esp:000800","script":"A","name":"\u00e9","force":true})"));
        CHECK(a.ok);
        Bytes got = BytesOf(g.Out(), id, "VMAD");
        const Bytes name = {1, 0, 0xE9};
        CHECK(std::search(got.begin(), got.end(), name.begin(), name.end()) != got.end());
        a = g.ed->Apply(Op(R"({"op":"vmad-set-script","form":"Test.esp:000800","script":0,"name":"\u0416","force":true})"));
        CHECK(!a.ok && a.code == "bad_value");
        a = g.ed->Apply(Op(R"({"op":"vmad-add-property","form":"Test.esp:000800","script":0,"property":"\u65e5","type":"Int","value":1,"force":true})"));
        CHECK(!a.ok && a.code == "bad_value");
    }
    {  // uniqueness compares the names as text: Caf + e acute (stored 1252) and the forced UTF-8 input are the same name
        Bytes two = Join({VmadHead(1), ScriptBytes("Caf\xE9", 0, 0, Bytes{})});
        Fixture g(OneRecord("ACTI", Join({Sub("EDID", Str("Act")), Sub("VMAD", two)})));
        OpResult a = g.ed->Apply(Op(R"({"op":"vmad-add-script","form":"Test.esp:000800","script":"Caf\u00e9"})"));
        CHECK(!a.ok);  // not a Papyrus name: force
        a = g.ed->Apply(Op(R"({"op":"vmad-add-script","form":"Test.esp:000800","script":"Caf\u00e9","force":true})"));
        bool second = false;
        for (const std::string& w : a.warnings) second = second || w.find("a second") != std::string::npos;
        CHECK(a.ok && second);
    }
}

// A counted string is Windows-1252 unless it is a VMAD String property value: a script or property name, a fragment file
// name and a MODS / DMDS 3D name are identifiers, a String value is text. Decided by the leaf, through the generic set path.
void TestCountedStrings() {
    auto leafBytes = [](const char* rt, const char* sig, const Bytes& data, const std::string& find, const std::string& text, std::string* why) {
        const Pattern* pat = g_data.catalog->Find(rt, sig);
        RecordContext rc(rt, 44, false);
        const DecodeContext& ctx = rc.Next(sig, data.data(), data.size());
        std::vector<TraceLeaf> leaves;
        TraceSubrecord(*pat, data.data(), data.size(), ctx, &leaves);
        for (const TraceLeaf& l : leaves) {
            if (!l.pattern || !l.value.IsString() || l.value.AsString() != find) continue;
            Bytes cur(data.begin() + static_cast<std::ptrdiff_t>(l.offset), data.begin() + static_cast<std::ptrdiff_t>(l.offset + l.size));
            Bytes enc;
            std::string err;
            if (!EncodeLeaf(*l.pattern, Value::Str(text), cur.data(), cur.size(), false, &enc, &err, true)) {
                if (why) *why = err;
                return Bytes({0xEE, 0xEE, 0xEE});
            }
            return enc;
        }
        return Bytes({0xDD, 0xDD, 0xDD});
    };
    Bytes vm = Join({VmadHead(1), ScriptBytes("Scr", 0, 1, PropBytes("Prop", 2, Join({Bytes{3, 0}, Bytes{'v', 'a', 'l'}})))});
    std::string why;
    const std::string cafe = "Caf\xC3\xA9", cyr = "\xD0\x96", cjk = "\xE6\x97\xA5";
    // the script name and the property name: Windows-1252, refused without a code
    CHECK(leafBytes("ACTI", "VMAD", vm, "Scr", cafe, &why) == Bytes({4, 0, 'C', 'a', 'f', 0xE9}));
    CHECK(leafBytes("ACTI", "VMAD", vm, "Prop", cafe, &why) == Bytes({4, 0, 'C', 'a', 'f', 0xE9}));
    CHECK(leafBytes("ACTI", "VMAD", vm, "Scr", cjk, &why) == Bytes({0xEE, 0xEE, 0xEE}) && why.find("Windows-1252") != std::string::npos);
    CHECK(leafBytes("ACTI", "VMAD", vm, "Prop", cyr, &why) == Bytes({0xEE, 0xEE, 0xEE}));
    // the String value: UTF-8
    CHECK(leafBytes("ACTI", "VMAD", vm, "val", cafe, &why) == Bytes({5, 0, 'C', 'a', 'f', 0xC3, 0xA9}));
    CHECK(leafBytes("ACTI", "VMAD", vm, "val", cjk, &why) == Bytes({3, 0, 0xE6, 0x97, 0xA5}));
    // an element of a String array: UTF-8 like the scalar String value
    Bytes vma = Join({VmadHead(1), ScriptBytes("Scr", 0, 1, PropBytes("Arr", 12, Join({U32Bytes(2), Bytes{3, 0}, Bytes{'a', 'b', 'c'}, Bytes{1, 0}, Bytes{'z'}})))});
    CHECK(leafBytes("ACTI", "VMAD", vma, "abc", cafe, &why) == Bytes({5, 0, 'C', 'a', 'f', 0xC3, 0xA9}));
    CHECK(leafBytes("ACTI", "VMAD", vma, "abc", cyr, &why) == Bytes({2, 0, 0xD0, 0x96}));
    CHECK(leafBytes("ACTI", "VMAD", vma, "z", cjk, &why) == Bytes({3, 0, 0xE6, 0x97, 0xA5}));
    CHECK(leafBytes("ACTI", "VMAD", vma, "Arr", cjk, &why) == Bytes({0xEE, 0xEE, 0xEE}));  // the property name stays Windows-1252
    // a fourcc takes no NUL among its four characters (every text type refuses it)
    {
        Bytes pdto = Join({Bytes{1, 0, 0, 0}, Bytes{'A', 'B', 'C', 'D'}});
        std::string nulWhy;
        CHECK(leafBytes("ACHR", "PDTO", pdto, "ABCD", std::string("AB D", 4), &nulWhy) == Bytes({0xEE, 0xEE, 0xEE}) && nulWhy.find("NUL") != std::string::npos);
        CHECK(leafBytes("ACHR", "PDTO", pdto, "ABCD", "WXYZ", &nulWhy) == Bytes({'W', 'X', 'Y', 'Z'}));
    }
    // a MODS 3D name (a counted string of 4 bytes' length): Windows-1252
    Bytes mods = Join({U32Bytes(1), U32Bytes(3), Bytes{'N', 'o', 'd'}, U32Bytes(0x00012345), U32Bytes(0)});
    CHECK(leafBytes("ACTI", "MODS", mods, "Nod", "Nod\xC3\xA9", &why) == Bytes({4, 0, 0, 0, 'N', 'o', 'd', 0xE9}));
    CHECK(leafBytes("ACTI", "MODS", mods, "Nod", cjk, &why) == Bytes({0xEE, 0xEE, 0xEE}));
    // QUST FLTR is translatable in xEdit's definitions: UTF-8; a MODL is not
    {
        Fixture f(OneRecord("QUST", Join({Sub("EDID", Str("Q")), Sub("FLTR", Str("old")), Sub("DNAM", Bytes(12, 0))})));
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"FLTR","value":"\u65e5\u672c"})"));
        CHECK(r.ok);
        CHECK(BytesOf(f.Out(), 0x01000800, "FLTR") == Bytes({0xE6, 0x97, 0xA5, 0xE6, 0x9C, 0xAC, 0}));
    }
}

// A fixed-size value keeps its size: raw bytes of another length are refused, even as the subrecord's last value
// (where they would otherwise grow or shrink it), unless forced.
void TestRawKeepsFixedSize() {
    const Bytes in = SamplePlugin();
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DATA.damage","value":"raw:070000"})"));
    CHECK(!r.ok && r.code == "bad_value" && r.message.find("2 bytes") != std::string::npos);
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DATA.damage","value":"raw:07"})"));
    CHECK(!r.ok && r.code == "bad_value");
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DATA.value","value":"raw:1A000000FF"})"));
    CHECK(!r.ok && r.code == "bad_value");
    CHECK(Same(f.Out(), in));
    // the right length is written exactly
    CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DATA.damage","value":"raw:0900"})")).ok);
    CHECK(BytesOf(f.Out(), 0x01000800, "DATA") == Bytes({25, 0, 0, 0, 0, 0, 0x40, 0x40, 9, 0}));
    // forced: written, with a warning
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DATA.damage","value":"raw:070000","force":true})"));
    CHECK(r.ok && !r.warnings.empty());
    CHECK(BytesOf(f.Out(), 0x01000800, "DATA").size() == 11);
}

// A path in a fixed-length slot (STAT MNAM: four windows of 260 bytes) is written into its slot, zeros to its end;
// longer than the slot is refused.
void TestTextInFixedWindow() {
    auto slot = [](const std::string& s) {
        Bytes b(260, 0);
        std::copy(s.begin(), s.end(), b.begin());
        return b;
    };
    const Bytes mnam = Join({slot("LOD\\A.nif"), slot("LOD\\B.nif"), slot(""), slot("")});
    Fixture f(OneRecord("STAT", Join({Sub("EDID", Str("S")), Sub("MNAM", mnam)})));
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"MNAM[0]","value":"LOD\\Longer\\Name.nif"})"));
    CHECK(r.ok);
    CHECK(BytesOf(f.Out(), 0x01000800, "MNAM") == Join({slot("LOD\\Longer\\Name.nif"), slot("LOD\\B.nif"), slot(""), slot("")}));
    CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"MNAM[1]","value":"x.nif"})")).ok);
    CHECK(BytesOf(f.Out(), 0x01000800, "MNAM") == Join({slot("LOD\\Longer\\Name.nif"), slot("x.nif"), slot(""), slot("")}));
    const std::string tooLong(260, 'a');
    r = f.ed->Apply(Op((R"({"op":"set","form":"Test.esp:000800","field":"MNAM[2]","value":")" + tooLong + R"("})").c_str()));
    CHECK(!r.ok && r.code == "bad_value" && r.message.find("at most 260") != std::string::npos);
    CHECK(BytesOf(f.Out(), 0x01000800, "MNAM").size() == 1040);
}

// describe --type lists the record type's own fields: a union on the record type gives only that type's arm, and arms
// that hold another kind of value at one path are each listed.
void TestDescribeTypeArms() {
    auto leaves = [](const char* type, const char* field) {
        Value out;
        std::string text, err;
        std::set<std::string> got;
        if (!Editor::DescribeTypeField(*g_data.catalog, type, field, true, &out, &text, &err)) return got;
        for (const Value& l : out.Find("leaves")->Items()) got.insert(l.Find("field")->AsString() + " " + l.Find("type")->AsString());
        return got;
    };
    const auto scen = leaves("SCEN", "VMAD"), qust = leaves("QUST", "VMAD"), perk = leaves("PERK", "VMAD");
    // SCEN: a phase fragment is [phase, uint32, bool, script, function]
    CHECK(scen.count("VMAD[4][5][n][0] enum_uint8") && scen.count("VMAD[4][5][n][1] uint32") && scen.count("VMAD[4][5][n][2] bool") &&
          scen.count("VMAD[4][5][n][3] str16") && scen.count("VMAD[4][5][n][4] str16"));
    // QUST: [4][5] is the alias list, never SCEN's phases; a fragment is [stage, index, bool, script, function]
    CHECK(!qust.count("VMAD[4][5][n][0] enum_uint8") && !qust.count("VMAD[4][5][n][4] str16"));
    CHECK(qust.count("VMAD[4][1] uint16") && !qust.count("VMAD[4][1] flags") && qust.count("VMAD[4][3][n][0] uint32"));
    // PERK: [4][3][n] is [index, bool, script, function]
    CHECK(perk.count("VMAD[4][3][n][0] uint32") && perk.count("VMAD[4][3][n][1] bool") && !perk.count("VMAD[4][5][n][0] enum_uint8"));
    // a property value: every kind at its one path
    CHECK(qust.count("VMAD[3][n][3][n][3] str16") && qust.count("VMAD[3][n][3][n][3] int32") && qust.count("VMAD[3][n][3][n][3] float32") &&
          qust.count("VMAD[3][n][3][n][3] bool"));
}

// A value whose bytes read back through another arm of the union (PACK PNAM: four bytes are a number when they hold 0
// or 1, else text) is refused: a number written that reads back as text is not what was asked.
void TestReadbackSameKind() {
    const Bytes in = OneRecord("PACK", Join({Sub("EDID", Str("P")), Sub("ANAM", Str("x")), Sub("PNAM", U32Bytes(1))}));
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"PNAM","value":1431655765})"));
    CHECK(!r.ok && r.code == "readback" && r.message.find("zstring") != std::string::npos);
    CHECK(Same(f.Out(), in));
    // a value that stays a number is written
    CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"PNAM","value":0})")).ok);
    CHECK(BytesOf(f.Out(), 0x01000800, "PNAM") == U32Bytes(0));
    // exact bytes and force still write it
    CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"PNAM","value":"raw:55555555"})")).ok);
    CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"PNAM","value":"raw:00000000"})")).ok);
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"PNAM","value":1431655765,"force":true})"));
    CHECK(r.ok && !r.warnings.empty());
}

// The three small gaps: a warning given once, add-record's list order for a subrecord a type holds at several
// places, and vmad-set-object-format.
void TestSmallGaps() {
    // a warning is given once in a result, however many catalog rows say it
    {
        Fixture f(OneRecord("PERK", Join({Sub("EDID", Str("P")), Sub("PRKE", Bytes{2, 0, 0}), Sub("DATA", Bytes{0x1D, 3, 3}),
                                         Sub("EPFT", Bytes{1}), Sub("EPFD", U32Bytes(0x3F800000)), Sub("PRKF", Bytes{})})));
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"EPFT.type","value":5,"force":true})"));
        std::set<std::string> uniq(r.warnings.begin(), r.warnings.end());
        CHECK(uniq.size() == r.warnings.size());
    }
    // add-record: ANAM twice in a PACK goes in the order given
    {
        Fixture f(SamplePlugin());
        OpResult r = f.ed->Apply(Op(R"({"op":"add-record","type":"PACK","edid":"PNew","subs":[{"sig":"ANAM","raw":"426F6F6C00"},{"sig":"CNAM","raw":"01"},{"sig":"ANAM","raw":"496E7400"}]})"));
        CHECK(r.ok);
        if (r.ok) CHECK(SigsOf(f.Out(), 0x01000803) == "EDID ANAM CNAM ANAM");
    }
    // vmad-set-object-format: every Object value and Object[] element takes the other byte order, both ways
    {
        const Bytes obj2 = {0, 0, 0xFF, 0xFF, 0x45, 0x23, 0x01, 0x00}, obj1 = {0x45, 0x23, 0x01, 0x00, 0xFF, 0xFF, 0, 0};
        auto vm = [&](uint16_t fmt, const Bytes& o) {
            return Join({VmadHead(1, 5, fmt), ScriptBytes("Scr", 0, 2, Join({PropBytes("O", 1, o), PropBytes("A", 11, Join({U32Bytes(1), o}))}))});
        };
        const Bytes in = OneRecord("ACTI", Join({Sub("EDID", Str("A")), Sub("VMAD", vm(2, obj2))}));
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"vmad-set-object-format","form":"Test.esp:000800","format":1})"));
        CHECK(r.ok);
        CHECK(BytesOf(f.Out(), 0x01000800, "VMAD") == vm(1, obj1));
        CHECK(f.ed->Apply(Op(R"({"op":"vmad-set-object-format","form":"Test.esp:000800","format":2})")).ok);
        CHECK(Same(f.Out(), in));
        r = f.ed->Apply(Op(R"({"op":"vmad-set-object-format","form":"Test.esp:000800","format":3})"));
        CHECK(!r.ok && r.code == "bad_op");
    }
}

void RunUtf8TextTests() {
    TestSmallGaps();
    TestReadbackSameKind();
    TestDescribeTypeArms();
    TestTextInFixedWindow();
    TestCountedStrings();
    TestRawKeepsFixedSize();
    TestUtf8Vmad();
    TestUtf8EveryTextField();
    TestUtf8Ops();
    TestUtf8MatchesXedit();
}

void RunIntegration8Tests() {
    RunUtf8TextTests();
    TestPlacementFollowsCk();
    TestRemoveSubTakesGroup();
    TestAddSubEmptyText();
    TestNewTextIsUtf8();
    TestConvertTextUtf8();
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
