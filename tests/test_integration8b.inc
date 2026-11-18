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
    CHECK(f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"COED","raw":"AAAAAAAA000000000000803F"})")).ok);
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

// Lows: L1 a path keeps the old encoding (only text fields are UTF-8); L6 bytes after a text's NUL stay; L7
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

void RunIntegration8bTests() {
    TestAliasFieldsStayInAlias();
    TestConvertCodePagePerLanguage();
    TestLvloWithCoed();
    TestFollowerTwoLeaders();
    TestLightSkipsBrokenReferences();
    TestReview311Lows();
}
