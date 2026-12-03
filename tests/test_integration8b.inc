// integration-8, second round: the findings of the fourth review (quest alias fields, code pages, LVLO with COED,
// followers with two leaders, broken references under the light rule, the cheap Lows).

// A quest whose last alias is a reference alias right after a location alias (Skyrim.esm 03AC44's shape).
const char* kAliasLayout = "EDID DNAM ANAM ALLS ALID FNAM ALFL ALED ALST ALID FNAM ALFA VTCK ALED";

// H1: a field of the last reference alias goes inside it, not after its ALED; M5: a location-alias field when the
// last alias is a reference alias (no item for it) is refused, never written outside every alias.
void TestAliasFieldsStayInAlias() {
    CHECK(PlaceIn("QUST", kAliasLayout, "ALRT") == 12);  // before VTCK
    CHECK(PlaceIn("QUST", kAliasLayout, "ALFR") == 11);  // before ALFA
    CHECK(PlaceIn("QUST", kAliasLayout, "ALUA") == 12);
    std::string why;
    CHECK(PlaceIn("QUST", kAliasLayout, "ALFL", &why) == SIZE_MAX && why.rfind("ambiguous_position", 0) == 0);
    CHECK(PlaceIn("QUST", kAliasLayout, "KNAM", &why) == SIZE_MAX);
    // The last alias a location alias: its field goes in.
    CHECK(PlaceIn("QUST", "EDID DNAM ANAM ALST ALID FNAM ALED ALLS ALID FNAM ALFA ALED", "ALFL") == 10);
    // On a record: add-sub ALRT lands before VTCK, and removing the alias takes it along.
    auto sub4 = [](const char* s, uint32_t v) { return Sub(s, U32Bytes(v)); };
    Bytes body = Join({Sub("EDID", Str("Q")), Sub("DNAM", Bytes(12, 0)), sub4("ANAM", 2), sub4("ALLS", 0), Sub("ALID", Str("Loc")), sub4("FNAM", 0),
                       sub4("ALFL", 0x00012345), Sub("ALED", Bytes{}), sub4("ALST", 1), Sub("ALID", Str("Ref")), sub4("FNAM", 1), sub4("ALFA", 1),
                       sub4("VTCK", 0), Sub("ALED", Bytes{})});
    Fixture f(OneRecord("QUST", body));
    OpResult r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"ALRT","raw":"8D320100"})"));
    CHECK(r.ok);
    CHECK(SigsOf(f.Out(), 0x01000800) == "EDID DNAM ANAM ALLS ALID FNAM ALFL ALED ALST ALID FNAM ALFA ALRT VTCK ALED");
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"ALST"})"));
    CHECK(r.ok && SigsOf(f.Out(), 0x01000800) == "EDID DNAM ANAM ALLS ALID FNAM ALFL ALED");
}

// H2: convert-text-utf8 reads each language in its own code page (russian 1251), refuses a language with none known
// unless codepages names it, and leaves UTF-8 entries alone.
void TestConvertCodePagePerLanguage() {
    LocDir d(L"skqeedit_i8b_codepages");
    WriteBytes(d.in / L"L.esp", LocPlugin());
    d.Tables("L", "english", Table(0, {{1, "caf\xE9"}, {2, "Book"}}), Table(1, {{3, "Desc"}}), Table(2, {}));
    d.Tables("L", "russian", Table(0, {{1, "\xCF\xF0\xE8\xE2\xE5\xF2" "abcdef"}, {2, "\xD0\x9A\xD0\xBD"}}), Table(1, {{3, "Desc"}}), Table(2, {}));
    {
        FileFixture f(d.in / L"L.esp");
        OpResult r = f.ed->Apply(Op(R"({"op":"convert-text-utf8"})"));
        CHECK(r.ok && r.changes.size() == 2 && HasWarning(r, "russian: 1 entry read as code page 1251"));
        SaveOptions so;
        std::string why;
        CHECK(f.ed->Save((d.out / L"L.esp").wstring(), so, &why));
        // Cyrillic as UTF-8 (was Latin mojibake C3 8F C3 B0 ..), the UTF-8 entry as it was.
        CHECK(d.OutTable("L_russian.STRINGS") == Table(0, {{1, "\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82" "abcdef"}, {2, "\xD0\x9A\xD0\xBD"}}));
        CHECK(d.OutTable("L_english.STRINGS") == Table(0, {{1, "caf\xC3\xA9"}, {2, "Book"}}));
    }
    // A language with no known code page holding text that is not UTF-8: refused; codepages names its page.
    LocDir c(L"skqeedit_i8b_codepages_zh");
    WriteBytes(c.in / L"L.esp", LocPlugin());
    c.Tables("L", "english", Table(0, {{1, "Ring"}, {2, "Book"}}), Table(1, {{3, "Desc"}}), Table(2, {}));
    c.Tables("L", "chinese", Table(0, {{1, "\xC4\xE3\xBA\xC3"}, {2, "Book"}}), Table(1, {{3, "Desc"}}), Table(2, {}));
    FileFixture g(c.in / L"L.esp");
    OpResult r = g.ed->Apply(Op(R"({"op":"convert-text-utf8"})"));
    CHECK(!r.ok && r.code == "bad_op" && r.message.find("chinese") != std::string::npos);
    r = g.ed->Apply(Op(R"({"op":"convert-text-utf8","codepages":{"chinese":936}})"));
    CHECK(r.ok && r.changes.size() == 1);
}

// M1: a COED added right after a new LVLO goes with that LVLO, wherever its level put it; M2: add-record writes a
// leveled list sorted by level, each entry with its COED.
void TestLvloWithCoed() {
    Bytes body = Join({Sub("EDID", Str("LL")), Sub("LVLD", Bytes{0}), Sub("LVLF", Bytes{1}), Sub("LLCT", Bytes{3}), LvloAt(1, 0x00012EB7),
                       LvloAt(5, 0x00012EB7), LvloAt(10, 0x00012EB7)});
    Fixture f(OneRecord("LVLI", body));
    CHECK(f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"LVLO","raw":"010000008239010007000000"})")).ok);
    // (review 311b: the target is named, not remembered) with no entry named and several entries: refused.
    OpResult q = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"COED","raw":"AAAAAAAA000000000000803F"})"));
    CHECK(!q.ok && q.code == "ambiguous_position");
    CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"EDID","value":"LL2"})")).ok);  // any op between
    CHECK(f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"COED","raw":"AAAAAAAA000000000000803F","entry":"Skyrim.esm:013982"})")).ok);
    Bytes out = f.Out();
    CHECK(SigsOf(out, 0x01000800) == "EDID LVLD LVLF LLCT LVLO LVLO COED LVLO LVLO");
    CHECK(NumOf(out, 0x01000800, "LVLO", 1) == 1 && BytesOf(out, 0x01000800, "LVLO", 1)[4] == 0x82);
    Fixture g(Tes4WithSkyrim());
    OpResult r = g.ed->Apply(Op(R"({"op":"add-record","type":"LVLI","edid":"N","objectId":"000900","subs":[{"sig":"LVLD","raw":"00"},{"sig":"LVLF","raw":"01"},
        {"sig":"LVLO","raw":"0A000000B72E010001000000"},{"sig":"COED","raw":"AAAAAAAA000000000000803F"},
        {"sig":"LVLO","raw":"01000000B72E010001000000"},{"sig":"COED","raw":"BBBBBBBB000000000000803F"}]})"));
    CHECK(r.ok);
    out = g.Out();
    CHECK(SigsOf(out, 0x01000900) == "EDID LVLD LVLF LLCT LVLO COED LVLO COED");
    CHECK(NumOf(out, 0x01000900, "LVLO", 0) == 1 && BytesOf(out, 0x01000900, "COED", 0)[0] == 0xBB);
}

// A placed reference REFR 000801 in an interior cell, with these subrecords.
Bytes RefrWith(const Bytes& refr) {
    Bytes cell = Join({Sub("EDID", Str("C")), Sub("DATA", Bytes{1, 0})});
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 4, 0x803)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    return Join({Rec("TES4", 0, 0, tes4), Group(Label("CELL"), 0, Group(0, 2, Group(0, 3, Join({Rec("CELL", 0, 0x01000800, cell),
                 Group(0x01000800, 6, Group(0x01000800, 9, Rec("REFR", 0, 0x01000801, refr)))}))))});
}

// M3: a follower with two leaders goes to the one nearest the end (a room marker's INAM after a patrol); a member the
// item holds once is never added a second time.
void TestFollowerTwoLeaders() {
    Bytes refr = Join({Sub("NAME", U32Bytes(0x00000F00)), Sub("XPRD", F32Bytes(5)), Sub("XPPA", Bytes{}), Sub("INAM", U32Bytes(0)),
                       Sub("PDTO", Join({U32Bytes(0), U32Bytes(0)})), Sub("XRMR", Bytes(4, 0)), Sub("LNAM", U32Bytes(0x00012345)), Sub("DATA", Bytes(24, 0))});
    Fixture f(RefrWith(refr));
    OpResult r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000801","sig":"INAM","raw":"11111111"})"));
    CHECK(r.ok && SigsOf(f.Out(), 0x01000801) == "NAME XPRD XPPA INAM PDTO XRMR LNAM INAM DATA");
    Bytes patrol = Join({Sub("NAME", U32Bytes(0x00000F00)), Sub("XPRD", F32Bytes(5)), Sub("XPPA", Bytes{}), Sub("INAM", U32Bytes(0)),
                         Sub("PDTO", Join({U32Bytes(0), U32Bytes(0)})), Sub("DATA", Bytes(24, 0))});
    Bytes in = RefrWith(patrol);
    Fixture g(in);
    r = g.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000801","sig":"PDTO","raw":"0000000000000000"})"));
    CHECK(!r.ok && r.code == "duplicate_member");
    CHECK(Same(g.Out(), in));
    // A follower that is a list (activate parents XAPR after XAPD) takes another entry.
    Bytes parents = Join({Sub("NAME", U32Bytes(0x00000F00)), Sub("XAPD", Bytes{0}), Sub("XAPR", Join({U32Bytes(0x00012345), F32Bytes(0)})),
                          Sub("DATA", Bytes(24, 0))});
    Fixture h(RefrWith(parents));
    r = h.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000801","sig":"XAPR","raw":"4623010000000000"})"));
    CHECK(r.ok && SigsOf(h.Out(), 0x01000801) == "NAME XAPD XAPR XAPR DATA");
}

// M4: under the light rule, add-record never takes an ID a broken reference names, and a forced delete of a record
// still referenced moves the next object ID past the freed ID.
void TestLightSkipsBrokenReferences() {
    {
        Fixture f(LightPlugin(0x003, {0x001, 0x002}, 0x005));
        for (const char* e : {"N1", "N2", "N3"}) {
            std::string op = std::string("{\"op\":\"add-record\",\"type\":\"KYWD\",\"edid\":\"") + e + "\"}";
            CHECK(f.ed->Apply(Op(op.c_str())).ok);
        }
        Bytes out = f.Out();
        std::string err;
        auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
        CHECK(p && p->Find(0x01000005) == nullptr && p->Find(0x01000003) && p->Find(0x01000004) && p->Find(0x01000006));
    }
    {
        // The review's case: KYWD 001 002 005, FLST naming 005, next 003; 005 deleted (force), three records added.
        Fixture f(LightPlugin(0x003, {0x001, 0x002, 0x005}, 0x005, 0x006));
        OpResult r = f.ed->Apply(Op(R"({"op":"delete-record","form":"Test.esp:000005","force":true})"));
        CHECK(r.ok);
        CHECK(NextOf(f.Out()) == 0x007);  // past 005 and the FLST at 006
        for (const char* e : {"M1", "M2", "M3"}) {
            std::string op = std::string("{\"op\":\"add-record\",\"type\":\"KYWD\",\"edid\":\"") + e + "\"}";
            CHECK(f.ed->Apply(Op(op.c_str())).ok);
        }
        Bytes out = f.Out();
        std::string err;
        auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
        CHECK(p && p->Find(0x01000005) == nullptr && NumOf(out, 0x01000006, "LNAM") == 0x01000005);
    }
}

// Lows: L1 a path is Windows-1252 as xEdit writes it (only translatable text and VMAD String values are UTF-8); L6 bytes after a text's NUL stay; L7
// new-plugin writes CNAM DEFAULT without an author.
void TestReview311Lows() {
    Fixture f(PlainTextPlugin("Ring", "Book"));
    CHECK(f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"MODL","value":"caf\u00e9.nif"})")).ok);
    CHECK(BytesOf(f.Out(), 0x01000800, "MODL") == Bytes({'c', 'a', 'f', 0xE9, '.', 'n', 'i', 'f', 0}));
    // L6: a converted name keeps the bytes after its NUL (a malformed field) as they were.
    Fixture g(PlainTextPlugin(std::string("caf\xE9\0xy", 7), "Book"));
    OpResult r = g.ed->Apply(Op(R"({"op":"convert-text-utf8"})"));
    CHECK(r.ok && BytesOf(g.Out(), 0x01000800, "FULL") == Bytes({'c', 'a', 'f', 0xC3, 0xA9, 0, 'x', 'y', 0}));
    auto temp = TestTemp() / L"skqeedit_i8b_np";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    std::filesystem::create_directories(temp);
    CHECK(OkOf(RunJson(L"new-plugin " + Q(temp / L"N.esp"))));
    CHECK(Tes4Sub(ReadBytes(temp / L"N.esp"), "CNAM") == Bytes({'D', 'E', 'F', 'A', 'U', 'L', 'T', 0}));
    std::filesystem::remove_all(temp, ec);
}

// Review 311b. H1: a new alias (ALST / ALLS) goes after the last alias's ALED, never inside it; a quest's aliases built
// one add-sub at a time stay separate items.
void TestNewLeaderAfterItems() {
    CHECK(PlaceIn("QUST", kAliasLayout, "ALST") == 14);
    CHECK(PlaceIn("QUST", kAliasLayout, "ALLS") == 14);
    CHECK(PlaceIn("QUST", "EDID DNAM ANAM ALST ALID FNAM ALED ALLS ALID FNAM ALFA ALED", "ALLS") == 12);
    // A reference alias after the last reference alias's ALED (between two aliases, as before review 311): never inside.
    CHECK(PlaceIn("QUST", "EDID DNAM ANAM ALST ALID FNAM ALED ALLS ALID FNAM ALFA ALED", "ALST") == 7);
    // Skyrim.esm 03AC44's shape on a record: the new ALST after the last ALED, the old alias untouched.
    auto sub4 = [](const char* s, uint32_t v) { return Sub(s, U32Bytes(v)); };
    Bytes body = Join({Sub("EDID", Str("Q")), Sub("DNAM", Bytes(12, 0)), sub4("ANAM", 8), sub4("ALST", 0), Sub("ALID", Str("DartVictim")), sub4("FNAM", 0),
                       sub4("ALFA", 1), Sub("ALRT", U32Bytes(0x0001328D)), sub4("VTCK", 0), Sub("ALED", Bytes{})});
    Fixture f(OneRecord("QUST", body));
    CHECK(f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"ALST","raw":"07000000"})")).ok);
    Bytes out = f.Out();
    CHECK(SigsOf(out, 0x01000800) == "EDID DNAM ANAM ALST ALID FNAM ALFA ALRT VTCK ALED ALST");
    CHECK(NumOf(out, 0x01000800, "ALST", 0) == 0 && NumOf(out, 0x01000800, "ALST", 1) == 7);
    // A new quest, two aliases one add-sub at a time.
    Fixture g(Tes4WithSkyrim());
    CHECK(g.ed->Apply(Op(R"({"op":"add-record","type":"QUST","edid":"Q2","objectId":"000900"})")).ok);
    for (const char* op : {R"({"op":"add-sub","form":"Test.esp:000900","sig":"ALST","raw":"00000000"})",
                           R"({"op":"add-sub","form":"Test.esp:000900","sig":"ALFR","raw":"14000000"})",
                           R"({"op":"add-sub","form":"Test.esp:000900","sig":"VTCK","raw":"00000000"})",
                           R"({"op":"add-sub","form":"Test.esp:000900","sig":"ALED","raw":"","after":"VTCK"})",
                           R"({"op":"add-sub","form":"Test.esp:000900","sig":"ALST","raw":"01000000"})",
                           R"({"op":"add-sub","form":"Test.esp:000900","sig":"ALFR","raw":"15000000"})",
                           R"({"op":"add-sub","form":"Test.esp:000900","sig":"VTCK","raw":"00000000"})"}) {
        OpResult r = g.ed->Apply(Op(op));
        CHECK(r.ok);
        if (!r.ok) std::printf("  %s: %s\n", r.code.c_str(), r.message.c_str());
    }
    out = g.Out();
    std::string sigs = SigsOf(out, 0x01000900);
    CHECK(sigs.size() > 34 && sigs.compare(sigs.size() - 34, 34, "ALST ALFR VTCK ALED ALST ALFR VTCK") == 0);
    CHECK(NumOf(out, 0x01000900, "ALFR", 0) == 0x14 && NumOf(out, 0x01000900, "ALFR", 1) == 0x15);
}

// Review 311b lows. L1: an explicit place does not let a member the item holds once in twice (force writes it, with a
// warning). L3: a field of an alias on a quest with no alias says to add the alias first.
void TestReview311bLows() {
    Bytes body = Join({Sub("EDID", Str("N")), Sub("TINI", Bytes{1, 0}), Sub("TINC", Bytes(4, 0)), Sub("TINV", U32Bytes(50)), Sub("TIAS", Bytes{0, 0}),
                       Sub("TINI", Bytes{2, 0}), Sub("TINC", Bytes(4, 0)), Sub("TINV", U32Bytes(50)), Sub("TIAS", Bytes{0, 0})});
    Bytes in = OneRecord("NPC_", body);
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"TINC","raw":"01020304","after":"TINI","occurrence":0})"));
    CHECK(!r.ok && r.code == "duplicate_member");
    CHECK(Same(f.Out(), in));
    r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"TINC","raw":"01020304","after":"TINI","occurrence":0,"force":true})"));
    CHECK(r.ok && !r.warnings.empty());
    std::string why;
    CHECK(PlaceIn("QUST", "EDID DNAM ANAM", "ALFR", &why) == SIZE_MAX && why.find("add the item") != std::string::npos);
}

// Review 311b L4: check finds an alias's field standing outside every alias (here after the last ALED).
void TestCheckMemberOutsideItem() {
    auto sub4 = [](const char* s, uint32_t v) { return Sub(s, U32Bytes(v)); };
    Bytes good = Join({Sub("EDID", Str("Q")), Sub("DNAM", Bytes(12, 0)), sub4("ANAM", 1), sub4("ALST", 0), Sub("ALID", Str("R")), sub4("FNAM", 0),
                       sub4("ALRT", 0x0001328D), Sub("ALED", Bytes{})});
    Bytes bad = Join({Sub("EDID", Str("Q")), Sub("DNAM", Bytes(12, 0)), sub4("ANAM", 1), sub4("ALST", 0), Sub("ALID", Str("R")), sub4("FNAM", 0),
                      Sub("ALED", Bytes{}), sub4("ALRT", 0x0001328D)});
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 2, 0x802)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
    Bytes file = Join({Rec("TES4", 0, 0, tes4), Group(Label("QUST"), 0, Join({Rec("QUST", 0, 0x01000800, good), Rec("QUST", 0, 0x01000801, bad)}))});
    CheckReport r = CheckOf(TrueCount(file));
    CHECK(CountCode(r, "MEMBER_OUTSIDE_ITEM") == 1);
    if (const Finding* x = FirstOf(r, "MEMBER_OUTSIDE_ITEM")) CHECK(x->form == "Test.esp:000801" && x->field == "ALRT" && x->severity == "warning");
    CHECK(UnknownCheckCodes({"MEMBER_OUTSIDE_ITEM"}).empty());
    CHECK(CountCode(r, "ITEM_NOT_CLOSED") == 0);
    // ITEM_NOT_CLOSED: review 311b's H1 output (a new ALST inside the alias, which then has no ALED of its own) and an
    // alias the record ends in.
    Bytes split = Join({Sub("EDID", Str("Q")), Sub("DNAM", Bytes(12, 0)), sub4("ANAM", 8), sub4("ALST", 0), sub4("ALST", 7), Sub("ALID", Str("R")),
                        sub4("FNAM", 0), Sub("ALED", Bytes{})});
    Bytes open = Join({Sub("EDID", Str("Q")), Sub("DNAM", Bytes(12, 0)), sub4("ANAM", 1), sub4("ALST", 0), Sub("ALID", Str("R"))});
    file = Join({Rec("TES4", 0, 0, tes4), Group(Label("QUST"), 0, Join({Rec("QUST", 0, 0x01000800, good), Rec("QUST", 0, 0x01000801, split),
                                                                       Rec("QUST", 0, 0x01000802, open)}))});
    r = CheckOf(TrueCount(file));
    CHECK(CountCode(r, "ITEM_NOT_CLOSED") == 2 && CountCode(r, "MEMBER_OUTSIDE_ITEM") == 0);
    bool split3 = false, open3 = false;
    for (const auto& x : r.findings) {
        if (x.code != "ITEM_NOT_CLOSED") continue;
        split3 = split3 || (x.form == "Test.esp:000801" && x.what.find("(subrecord 3)") != std::string::npos);
        open3 = open3 || (x.form == "Test.esp:000802" && x.what.find("(subrecord 3)") != std::string::npos);
    }
    CHECK(split3 && open3);
    CHECK(UnknownCheckCodes({"ITEM_NOT_CLOSED"}).empty());
}

// Review 311b L5: when an op writes only some languages' tables, strings_note names them and says the others are not
// beside the output (not "no string tables were written").
void TestStringsNoteSomeLanguages() {
    LocDir d(L"skqeedit_i8c_note");
    WriteBytes(d.in / L"L.esp", LocPlugin());
    d.Tables("L", "english", Table(0, {{1, "Ring"}, {2, "Book"}}), Table(1, {{3, "Desc"}}), Table(2, {}));
    d.Tables("L", "russian", Table(0, {{1, "\xCF\xF0\xE8\xE2\xE5\xF2"}, {2, "Book"}}), Table(1, {{3, "Desc"}}), Table(2, {}));
    WriteText(d.root / L"ops.json", "[{\"op\":\"convert-text-utf8\"}]");
    Value v = RunJson(L"apply " + Q(d.in / L"L.esp") + L" --ops " + Q(d.root / L"ops.json") + L" --out " + Q(d.out / L"L.esp"));
    CHECK(OkOf(v));
    std::string note = StrAt(v, "strings_note");
    CHECK(note.find("string tables written: L_russian.") != std::string::npos);
    CHECK(note.find("no string tables were written") == std::string::npos);
    CHECK(d.OutHas("L_russian.STRINGS") && !d.OutHas("L_english.STRINGS"));
}

// Review 311c. L1: a COED placed after (or before) "LVLO" without occurrence in a list of several entries is refused,
// as one with no place is; L2: entry is refused wherever it means nothing; L3: a new alias without its ALED says so.
void TestReview311cLows() {
    Bytes body = Join({Sub("EDID", Str("LL")), Sub("LVLD", Bytes{0}), Sub("LVLF", Bytes{1}), Sub("LLCT", Bytes{3}), LvloAt(1, 0x00012EB7),
                       LvloAt(5, 0x00012EB7), LvloAt(10, 0x00012EB7)});
    Bytes in = OneRecord("LVLI", body);
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"COED","raw":"AAAAAAAA000000000000803F","after":"LVLO"})"));
    CHECK(!r.ok && r.code == "ambiguous_position" && r.message.find("occurrence") != std::string::npos);
    r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"COED","raw":"AAAAAAAA000000000000803F","before":"LVLO"})"));
    CHECK(!r.ok && r.code == "ambiguous_position");
    CHECK(Same(f.Out(), in));
    r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"COED","raw":"AAAAAAAA000000000000803F","after":"LVLO","occurrence":1})"));
    CHECK(r.ok && SigsOf(f.Out(), 0x01000800) == "EDID LVLD LVLF LLCT LVLO LVLO COED LVLO");
    // One entry: after "LVLO" names it.
    Fixture g(OneRecord("LVLI", Join({Sub("EDID", Str("L1")), Sub("LVLD", Bytes{0}), Sub("LVLF", Bytes{1}), Sub("LLCT", Bytes{1}), LvloAt(1, 0x00012EB7)})));
    r = g.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"COED","raw":"AAAAAAAA000000000000803F","after":"LVLO"})"));
    CHECK(r.ok && SigsOf(g.Out(), 0x01000800) == "EDID LVLD LVLF LLCT LVLO COED");
    // L2: entry on an LVLO, on a container's COED, and with after: refused.
    Fixture h(in);
    r = h.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"LVLO","raw":"010000008239010007000000","entry":"Skyrim.esm:013982"})"));
    CHECK(!r.ok && r.code == "bad_op" && r.message.find("entry") != std::string::npos);
    r = h.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"COED","raw":"AAAAAAAA000000000000803F","entry":"Skyrim.esm:012EB7","after":"LVLO","occurrence":0})"));
    CHECK(!r.ok && r.code == "bad_op");
    CHECK(Same(h.Out(), in));
    Bytes cont = Join({Sub("EDID", Str("C")), Sub("COCT", U32Bytes(2)), Sub("CNTO", Join({U32Bytes(0x00012EB7), U32Bytes(1)})),
                       Sub("CNTO", Join({U32Bytes(0x00013982), U32Bytes(1)})), Sub("DATA", Bytes(5, 0))});
    Bytes cin = OneRecord("CONT", cont);
    Fixture c(cin);
    r = c.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"COED","raw":"AAAAAAAA000000000000803F","entry":"Skyrim.esm:012EB7"})"));
    CHECK(!r.ok && r.code == "bad_op");
    CHECK(Same(c.Out(), cin));
    // L3: a new alias's ALST warns that its ALED is to come; a field added to a closed alias does not.
    auto sub4 = [](const char* s, uint32_t v) { return Sub(s, U32Bytes(v)); };
    Bytes q = Join({Sub("EDID", Str("Q")), Sub("DNAM", Bytes(12, 0)), sub4("ANAM", 1), sub4("ALST", 0), Sub("ALID", Str("R")), sub4("FNAM", 0),
                    Sub("ALED", Bytes{})});
    Fixture k(OneRecord("QUST", q));
    r = k.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"ALST","raw":"01000000"})"));
    CHECK(r.ok && HasWarning(r, "ALST opens an item that ends with ALED"));
    // (an ALRT belongs to the alias's ALFA fill type: with none the add is refused, see test_crash_rules.inc)
    Bytes q2 = Join({Sub("EDID", Str("Q")), Sub("DNAM", Bytes(12, 0)), sub4("ANAM", 1), sub4("ALST", 0), Sub("ALID", Str("R")), sub4("FNAM", 0),
                     sub4("ALFA", 0), Sub("ALED", Bytes{})});
    Fixture m(OneRecord("QUST", q2));
    r = m.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"ALRT","raw":"8D320100"})"));
    CHECK(r.ok && !HasWarning(r, "ends with ALED"));
}

void RunIntegration8bTests() {
    TestAliasFieldsStayInAlias();
    TestConvertCodePagePerLanguage();
    TestLvloWithCoed();
    TestFollowerTwoLeaders();
    TestLightSkipsBrokenReferences();
    TestReview311Lows();
    TestNewLeaderAfterItems();
    TestReview311bLows();
    TestCheckMemberOutsideItem();
    TestStringsNoteSomeLanguages();
    TestReview311cLows();
}
