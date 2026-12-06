// Tests of the integration-7 fixes: included by test_edit.cpp inside its namespace.

// H2: run on quest alias (5), package data (6) and event data (7) hold their index in parameter 3 (offset 28) and a
// reference of 0, as every such condition of the Bethesda plugins (Skyrim.esm 10557C: run on 5, reference 0, param3 2).
void TestRunOnIndexInParam3() {
    const uint32_t id = 0x01000804;
    // 10557C's first two conditions: one on the subject, then one on alias 2.
    Bytes body = Join({Sub("EDID", Str("Q")), Sub("CTDA", Ctda(0, kOne, 372, 0x01000803)), Sub("CTDA", Ctda(0, kOne, 566, 0, 0, 5, 0, 2))});
    Fixture f(ConditionPlugin("QUST", body));
    // To run on 5 with index 4: ... 05000000 00000000 04000000.
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000804","field":"CTDA[0].run_on","value":5,"param3":4})"));
    CHECK(r.ok);
    CHECK(BytesOf(f.Out(), id, "CTDA", 0) == Ctda(0, kOne, 372, 0x01000803, 0, 5, 0, 4));
    // The index as "reference" is refused (it is no reference).
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000804","field":"CTDA[1].run_on","value":6,"reference":4})"));
    CHECK(!r.ok && r.code == "bad_op");
    // Without an index: refused.
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000804","field":"CTDA[1].run_on","value":7})"));
    CHECK(!r.ok && r.code == "needs_value");
    // Away from 5: parameter 3 goes back to -1, with a warning naming the old index.
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000804","field":"CTDA[1].run_on","value":0})"));
    CHECK(r.ok && HasWarning(r, "param3"));
    CHECK(BytesOf(f.Out(), id, "CTDA", 1) == Ctda(0, kOne, 566, 0, 0, 0, 0, 0xFFFFFFFF));
    // add-condition: the index in param3; a reference with run on 5 is refused (named or raw).
    r = f.ed->Apply(Op(R"({"op":"add-condition","form":"Test.esp:000804","condition":{"type_flags":0,"comp_value":1,"func_idx":566,"run_on":5,"param3":3}})"));
    CHECK(r.ok);
    CHECK(BytesOf(f.Out(), id, "CTDA", 2) == Ctda(0, kOne, 566, 0, 0, 5, 0, 3));
    r = f.ed->Apply(Op(R"({"op":"add-condition","form":"Test.esp:000804","condition":{"type_flags":0,"comp_value":1,"func_idx":566,"run_on":5,"reference":3}})"));
    CHECK(!r.ok && r.code == "bad_op");
    r = f.ed->Apply(Op(R"({"op":"add-condition","form":"Test.esp:000804","raw":"000000000000803F3602000000000000000000000500000003000000FFFFFFFF"})"));
    CHECK(!r.ok);
}

// `add` placed before the first subrecord `sig` of a record body (walked subrecord by subrecord).
Bytes InsertBeforeSub(const Bytes& body, const char* sig, const Bytes& add) {
    size_t pos = 0;
    while (pos + 6 <= body.size()) {
        if (std::memcmp(body.data() + pos, sig, 4) == 0) break;
        pos += 6 + static_cast<size_t>(body[pos + 4] | body[pos + 5] << 8);
    }
    Bytes out(body.begin(), body.begin() + static_cast<std::ptrdiff_t>(pos));
    out.insert(out.end(), add.begin(), add.end());
    out.insert(out.end(), body.begin() + static_cast<std::ptrdiff_t>(pos), body.end());
    return out;
}

// H3: a package data input that a condition names (run on package data with the ID in parameter 3, or the 0x08 flag
// with the ID in a parameter, as Skyrim.esm 01C338) is not removed: refused, force removes it and names the condition.
void TestPackageInputNamedByCondition() {
    // PackBody's inputs have IDs 0, 3, 7; input 0 is used by no procedure.
    for (const Bytes& cond : {Ctda(0, kOne, 566, 0, 0, 6, 0, 0), Ctda(8, kOne, 639, 0, 7)}) {
        Bytes in = OneRecord("PACK", InsertBeforeSub(PackBody(), "PKCU", Sub("CTDA", cond)));
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"ANAM","occurrence":0})"));
        CHECK(!r.ok && r.code == "linked_subrecord" && r.message.find("CTDA[0]") != std::string::npos);
        CHECK(Same(f.Out(), in));
        r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"ANAM","occurrence":0,"force":true})"));
        CHECK(r.ok && HasWarning(r, "CTDA[0]"));
        CHECK(NumOf(f.Out(), kItemId, "PKCU") == 2);
    }
    // A condition whose parameter 1 is 0 without the package data flag names no input: removed.
    Fixture g(OneRecord("PACK", InsertBeforeSub(PackBody(), "PKCU", Sub("CTDA", Ctda(0, kOne, 72, 0)))));
    OpResult r = g.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"ANAM","occurrence":0})"));
    CHECK(r.ok);
}

// H4: a quest alias that an objective target (QSTA), another alias (ALCA) or a condition (run on 5 with the alias in
// parameter 3, or GetIsAliasRef) names is not removed: refused; force removes it and names what still names it.
void TestQuestAliasNamedElsewhere() {
    const Bytes objective = Join({Sub("QOBJ", Bytes{1, 0}), Sub("FNAM", U32Bytes(0)), Sub("NNAM", Str("Obj")), Sub("QSTA", Join({U32Bytes(5), U32Bytes(0)}))});
    const Bytes runOn5 = Sub("CTDA", Ctda(0, kOne, 72, 0x14, 0, 5, 0, 5));
    const Bytes aliasRef = Sub("CTDA", Ctda(0, kOne, 566, 5));
    const Bytes alca = Sub("ALCA", Bytes{5, 0, 0, 0x80});
    std::vector<std::pair<Bytes, const char*>> cases = {
        {InsertBeforeSub(QuestBody(QuestVmad()), "ANAM", objective), "QSTA[0]"},
        {InsertBeforeSub(QuestBody(QuestVmad()), "INDX", runOn5), "CTDA[0]"},
        {InsertBeforeSub(QuestBody(QuestVmad()), "INDX", aliasRef), "CTDA[0]"},
        {InsertBeforeSub(QuestBody(QuestVmad()), "ALST", alca), "ALCA"},
    };
    for (const auto& c : cases) {
        Bytes in = OneRecord("QUST", c.first);
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"ALST","occurrence":1})"));
        CHECK(!r.ok && r.code == "linked_subrecord" && r.message.find(c.second) != std::string::npos);
        CHECK(Same(f.Out(), in));
        r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"ALST","occurrence":1,"force":true})"));
        CHECK(r.ok && HasWarning(r, c.second));
    }
    // Alias 0 is named by none of them: removed.
    Fixture g(OneRecord("QUST", InsertBeforeSub(QuestBody(QuestVmad()), "ANAM", objective)));
    OpResult r = g.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"ALST","occurrence":0})"));
    CHECK(r.ok);
}

// M6: add-condition "after" an effect's EFID lands after its EFIT, never between them; after a quest objective's QOBJ
// (whose conditions are its targets') it is refused.
void TestAddConditionAfterKeepsFollowers() {
    const uint32_t id = 0x01000804;
    const char* cond = R"("condition":{"type_flags":0,"comp_value":1,"func_idx":72,"param1":"Test.esp:000803"})";
    Bytes spel = Join({Sub("EDID", Str("S")), Sub("SPIT", Bytes(36, 0)), Sub("EFID", U32Bytes(0x00012001)), Sub("EFIT", Bytes(12, 0)),
                       Sub("EFID", U32Bytes(0x00012002)), Sub("EFIT", Bytes(12, 0))});
    Fixture f(ConditionPlugin("SPEL", spel));
    OpResult r = f.ed->Apply(Op((std::string(R"({"op":"add-condition","form":"Test.esp:000804","list":{"after":"EFID"},)") + cond + "}").c_str()));
    CHECK(r.ok);
    CHECK(SigsOf(f.Out(), id) == "EDID SPIT EFID EFIT CTDA EFID EFIT");
    // A second one after the same EFID joins that list.
    r = f.ed->Apply(Op((std::string(R"({"op":"add-condition","form":"Test.esp:000804","list":{"after":"EFID"},)") + cond + "}").c_str()));
    CHECK(r.ok);
    CHECK(SigsOf(f.Out(), id) == "EDID SPIT EFID EFIT CTDA CTDA EFID EFIT");
    Bytes qust = Join({Sub("EDID", Str("Q")), Sub("DNAM", Bytes(12, 0)), Sub("NEXT", Bytes{}), Sub("QOBJ", Bytes{1, 0}), Sub("FNAM", U32Bytes(0)),
                       Sub("NNAM", Str("Obj")), Sub("QSTA", Bytes(8, 0)), Sub("ANAM", U32Bytes(0))});
    Bytes qin = ConditionPlugin("QUST", qust);
    Fixture g(qin);
    r = g.ed->Apply(Op((std::string(R"({"op":"add-condition","form":"Test.esp:000804","list":{"after":"QOBJ"},)") + cond + "}").c_str()));
    CHECK(!r.ok && r.code == "ambiguous_position");
    CHECK(Same(g.Out(), qin));
}

// M8: a perk fragment's index is the one an entry's EPF3 names (Skyrim.esm 02BA1D: six entries, the only EPF3, on
// entry 4, names fragment 0). Index 3 (an entry's place, no EPF3 names it) is refused; force adds it with a warning.
void TestPerkFragmentByEpf3() {
    Bytes entry = Join({Sub("PRKE", Bytes{2, 0, 0}), Sub("DATA", Bytes{0, 0, 0}), Sub("EPFT", Bytes{1}), Sub("PRKF", Bytes{})});
    Bytes withFrag = Join({Sub("PRKE", Bytes{2, 0, 0}), Sub("DATA", Bytes{0, 0, 0}), Sub("EPFT", Bytes{4}), Sub("EPF2", Str("")),
                           Sub("EPF3", Bytes{0, 0, 0, 0}), Sub("PRKF", Bytes{})});
    Bytes sec = Join({Bytes{2}, W16("PRKF_P"), Bytes{1, 0}, U32Bytes(0), Bytes{1}, W16("PRKF_P"), W16("Fragment_0")});
    Bytes perk = Join({Sub("EDID", Str("P")), Sub("VMAD", Join({VmadHead(0), sec})), Sub("DATA", Bytes(5, 0)), entry, entry, entry, entry, withFrag, entry});
    Bytes in = OneRecord("PERK", perk);
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"vmad-add-fragment","form":"Test.esp:000800","index":3,"fragment":"Fragment_3"})"));
    CHECK(!r.ok && r.code == "not_found");
    CHECK(Same(f.Out(), in));
    r = f.ed->Apply(Op(R"({"op":"vmad-add-fragment","form":"Test.esp:000800","index":3,"fragment":"Fragment_3","force":true})"));
    CHECK(r.ok && HasWarning(r, "EPF3"));
}

// L3: a quest stage fragment names a log entry the stage has; a stage with no log entry (no QSDT) takes none.
void TestQuestFragmentNeedsLogEntry() {
    Bytes sec = Join({Bytes{2}, Bytes{0, 0}, W16("QF_Q"), Bytes{0, 0}});
    Bytes qust = Join({Sub("EDID", Str("Q")), Sub("VMAD", Join({VmadHead(0), sec})), Sub("DNAM", Bytes(12, 0)), Sub("INDX", Bytes{10, 0, 0, 0}),
                       Sub("INDX", Bytes{20, 0, 0, 0}), Sub("QSDT", Bytes{0}), Sub("ANAM", U32Bytes(0))});
    Fixture f(OneRecord("QUST", qust));
    OpResult r = f.ed->Apply(Op(R"({"op":"vmad-add-fragment","form":"Test.esp:000800","stage":10,"fragment":"Fragment_0"})"));
    CHECK(!r.ok && r.code == "not_found");
    r = f.ed->Apply(Op(R"({"op":"vmad-add-fragment","form":"Test.esp:000800","stage":20,"fragment":"Fragment_0"})"));
    CHECK(r.ok);
}

// M9: a perk entry's condition tab (PRKC) is an item with its conditions: removing tab 1 takes its conditions, tab 0
// keeps its own.
void TestRemovePerkConditionTab() {
    Bytes perk = Join({Sub("EDID", Str("P")), Sub("DATA", Bytes(5, 0)), Sub("PRKE", Bytes{2, 0, 0}), Sub("DATA", Bytes{0, 0, 0}),
                       Sub("PRKC", Bytes{0}), Sub("CTDA", Ctda(0, kOne, 72, 7)), Sub("CTDA", Ctda(0, kOne, 72, 8)), Sub("PRKC", Bytes{1}),
                       Sub("CTDA", Ctda(0, kOne, 72, 9)), Sub("CTDA", Ctda(0, kOne, 72, 10)), Sub("CTDA", Ctda(0, kOne, 72, 11)), Sub("EPFT", Bytes{1}),
                       Sub("EPFD", Bytes(4, 0)), Sub("PRKF", Bytes{})});
    Fixture f(OneRecord("PERK", perk));
    OpResult r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"PRKC","occurrence":1})"));
    CHECK(r.ok);
    CHECK(SigsOf(f.Out(), kItemId) == "EDID DATA PRKE DATA PRKC CTDA CTDA EPFT EPFD PRKF");
    CHECK(BytesOf(f.Out(), kItemId, "CTDA", 1) == Ctda(0, kOne, 72, 8));
}

// H8: table text is compared as text. integration-8 (the game reads every table as UTF-8): new entries are always
// UTF-8, whatever the table holds; this test pinned integration-7's follow-the-table rule and was corrected.
void TestTableTextEncoding() {
    {
        // A Windows-1252 table (E9 = e acute): the same text is "unchanged" and no table is written; new text is
        // written as UTF-8 (was: Windows-1252), with a warning naming the entries that are not UTF-8; Cyrillic is
        // written too (was: refused). The old entry keeps its bytes.
        LocDir d(L"skqeedit_tests_i7_cp1252");
        WriteBytes(d.in / L"L.esp", LocPlugin());
        d.Tables("L", "english", Table(0, {{1, "caf\xE9"}, {2, "Book"}}), Table(1, {{3, "Desc"}}), Table(2, {}));
        FileFixture f(d.in / L"L.esp");
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000800","field":"FULL","value":"caf\u00e9"})"));
        CHECK(r.ok && r.changes.size() == 1 && r.changes[0].what == "unchanged");
        CHECK(f.ed->TableOutputs((d.out / L"L.esp").wstring()).empty());
        r = f.ed->Apply(Op(R"({"op":"add-sub","form":"L.esp:000802","sig":"FULL","value":"na\u00efve \u2019"})"));
        CHECK(r.ok && HasWarning(r, "holds 1 entry that is not UTF-8"));
        r = f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000801","field":"FULL","value":"\u0416"})"));
        CHECK(r.ok);
        SaveOptions so;
        std::string why;
        CHECK(f.ed->Save((d.out / L"L.esp").wstring(), so, &why));
        CHECK(d.OutTable("L_english.STRINGS") == Table(0, {{1, "caf\xE9"}, {2, "\xD0\x96"}, {4, "na\xC3\xAFve \xE2\x80\x99"}}));
    }
    {
        // A UTF-8 table (as Skyrim.esm's english tables): new text stays UTF-8; the same text is unchanged.
        LocDir d(L"skqeedit_tests_i7_utf8");
        WriteBytes(d.in / L"L.esp", LocPlugin());
        d.Tables("L", "english", Table(0, {{1, "caf\xC3\xA9"}, {2, "Book"}}), Table(1, {{3, "Desc"}}), Table(2, {}));
        FileFixture f(d.in / L"L.esp");
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000800","field":"FULL","value":"caf\u00e9"})"));
        CHECK(r.ok && r.changes[0].what == "unchanged");
        r = f.ed->Apply(Op(R"({"op":"add-sub","form":"L.esp:000802","sig":"FULL","value":"\u0416"})"));
        CHECK(r.ok);
        SaveOptions so;
        std::string why;
        CHECK(f.ed->Save((d.out / L"L.esp").wstring(), so, &why));
        CHECK(d.OutTable("L_english.STRINGS") == Table(0, {{1, "caf\xC3\xA9"}, {2, "Book"}, {4, "\xD0\x96"}}));
    }
    {
        // ASCII-only STRINGS, a Windows-1252 DLSTRINGS: UTF-8 (was: the other tables decided, Windows-1252); a table
        // holding both encodings takes UTF-8 text with a warning (was: refused).
        LocDir d(L"skqeedit_tests_i7_sibling");
        WriteBytes(d.in / L"L.esp", LocPlugin());
        d.Tables("L", "english", Table(0, {{1, "Ring"}, {2, "Book"}}), Table(1, {{3, "D\xE9sc"}}), Table(2, {}));
        FileFixture f(d.in / L"L.esp");
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000800","field":"FULL","value":"R\u00efng"})"));
        CHECK(r.ok);
        LocDir m(L"skqeedit_tests_i7_mixed");
        WriteBytes(m.in / L"L.esp", LocPlugin());
        m.Tables("L", "english", Table(0, {{1, "caf\xE9"}, {2, "caf\xC3\xA9"}}), Table(1, {{3, "Desc"}}), Table(2, {}));
        FileFixture g(m.in / L"L.esp");
        r = g.ed->Apply(Op(R"({"op":"set","form":"L.esp:000800","field":"FULL","value":"R\u00efng"})"));
        CHECK(r.ok && HasWarning(r, "holds 1 entry that is not UTF-8"));
        r = g.ed->Apply(Op(R"({"op":"set","form":"L.esp:000800","field":"FULL","value":"Ring"})"));
        CHECK(r.ok);
        SaveOptions so;
        std::string why;
        CHECK(f.ed->Save((d.out / L"L.esp").wstring(), so, &why));
        CHECK(d.OutTable("L_english.STRINGS") == Table(0, {{1, "R\xC3\xAFng"}, {2, "Book"}}));
    }
}

// M1: a new string ID is above every ID of every language's tables, so it never takes another language's entry; the
// warning about the other languages says so.
void TestNewStringIdAllLanguages() {
    LocDir d(L"skqeedit_tests_i7_ids");
    WriteBytes(d.in / L"L.esp", LocPlugin());
    d.Tables("L", "english", Table(0, {{1, "Ring"}}), Table(1, {}), Table(2, {}));
    d.Tables("L", "french", Table(0, {{1, "Anneau"}, {5, "Bouclier FR"}}), Table(1, {}), Table(2, {}));
    FileFixture f(d.in / L"L.esp");
    OpResult r = f.ed->Apply(Op(R"({"op":"add-sub","form":"L.esp:000802","sig":"FULL","value":"Bee"})"));
    CHECK(r.ok && HasWarning(r, "free in every language"));
    SaveOptions so;
    std::string why;
    CHECK(f.ed->Save((d.out / L"L.esp").wstring(), so, &why));
    CHECK(SubId(ReadBytes(d.out / L"L.esp"), 0x802, "FULL") == 6);
}

// M2: add-record's subs follow add-sub's rules for text fields: in a localized plugin text gets a new entry and an ID
// must have text in its table; a plugin that is not localized refuses a string ID.
void TestAddRecordLocalizedText() {
    LocDir d(L"skqeedit_tests_i7_addrec");
    WriteBytes(d.in / L"L.esp", LocPlugin());
    d.Tables("L", "english", Table(0, {{1, "Ring"}, {2, "Book"}}), Table(1, {{3, "Desc"}}), Table(2, {}));
    FileFixture f(d.in / L"L.esp");
    OpResult r = f.ed->Apply(Op(R"({"op":"add-record","type":"MISC","edid":"NewMisc","subs":[{"sig":"FULL","value":99999}]})"));
    CHECK(!r.ok && r.code == "string_dangling");
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"MISC","edid":"NewMisc","subs":[{"sig":"FULL","value":"Text name"}]})"));
    CHECK(r.ok);
    SaveOptions so;
    std::string why;
    CHECK(f.ed->Save((d.out / L"L.esp").wstring(), so, &why));
    CHECK(d.OutTable("L_english.STRINGS") == Table(0, {{1, "Ring"}, {2, "Book"}, {4, "Text name"}}));
    Fixture p(OneRecord("MISC", Join({Sub("EDID", Str("M"))})));
    r = p.ed->Apply(Op(R"({"op":"add-record","type":"MISC","edid":"Plain","subs":[{"sig":"FULL","value":"[LSTRING:0x00000005]"}]})"));
    CHECK(!r.ok && r.code == "bad_value");
}

// L12: a text edit followed by delocalize writes no tables beside the plain output.
void TestDelocalizedWritesNoTables() {
    LocDir d(L"skqeedit_tests_i7_deloc");
    WriteBytes(d.in / L"L.esp", LocPlugin());
    d.Tables("L", "english", Table(0, {{1, "Ring"}, {2, "Book"}}), Table(1, {{3, "Desc"}}), Table(2, {}));
    FileFixture f(d.in / L"L.esp");
    CHECK(f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000800","field":"FULL","value":"New Ring"})")).ok);
    CHECK(f.ed->Apply(Op(R"({"op":"delocalize"})")).ok);
    CHECK(f.ed->TableOutputs((d.out / L"L.esp").wstring()).empty());
}

// H6: clean-masters keeps the last master while an own object ID below 0x800 is in use (as remove-master refuses),
// and refuses an LE plugin; check reports a plugin left with no masters and a low own ID.
void TestCleanMastersLowIdAndLe() {
    auto plugin = [](float version, uint32_t ownId) {
        Bytes tes4 = Join({Sub("HEDR", Hedr(version, 1, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
        return Join({Rec("TES4", 0, 0, tes4), Group(Label("KYWD"), 0, Rec("KYWD", 0, ownId, Join({Sub("EDID", Str("LowKw"))})))});
    };
    Bytes in = plugin(1.71f, 0x01000100);
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"remove-master","name":"Skyrim.esm"})"));
    CHECK(!r.ok && r.code == "low_id_needs_master");
    r = f.ed->Apply(Op(R"({"op":"clean-masters"})"));
    CHECK(r.ok && f.ed->masters() == std::vector<std::string>{"Skyrim.esm"} && HasWarning(r, "below 0x800"));
    CHECK(Same(f.Out(), in));
    Fixture le(plugin(0.94f, 0x01000900));
    r = le.ed->Apply(Op(R"({"op":"clean-masters"})"));
    CHECK(!r.ok && r.code == "le_format");
    // What clean-masters used to leave: no masters, an own record at 000100 and a FormID 00000007.
    Bytes stranded = Join({Rec("TES4", 0, 0, Join({Sub("HEDR", Hedr(1.71f, 2, 0x801)), Sub("INTV", Bytes{1, 0, 0, 0})})),
                           Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x00000100, Join({Sub("EDID", Str("LowKw"))}))),
                           Group(Label("FLST"), 0, Rec("FLST", 0, 0x00000800, Join({Sub("EDID", Str("L")), Sub("LNAM", U32Bytes(0x00000007))})))});
    CheckReport c = CheckOf(TrueCount(stranded));
    CHECK(CountCode(c, "LOW_ID_NO_MASTER") == 2);
    CHECK(FirstOf(c, "LOW_ID_NO_MASTER") && FirstOf(c, "LOW_ID_NO_MASTER")->severity == "error");
}

// M3: remove-master --redirect to a listed master without its file is refused (the forms can't be checked); force
// redirects with a warning.
void TestRedirectNeedsData() {
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 1, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("MAST", Str("A.esp")),
                       Sub("DATA", Bytes(8, 0)), Sub("MAST", Str("B.esp")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    Bytes in = Join({Rec("TES4", 0, 0, tes4), Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x01005900, Join({Sub("EDID", Str("AKw"))})))});
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"remove-master","name":"A.esp","redirect":"B.esp"})"));
    CHECK(!r.ok && r.code == "needs_data");
    CHECK(Same(f.Out(), in));
    r = f.ed->Apply(Op(R"({"op":"remove-master","name":"A.esp","redirect":"B.esp","force":true})"));
    CHECK(r.ok && HasWarning(r, "not checked"));
}

// An ESM with an own interior cell holding a temporary override of Skyrim.esm's REFR 10D179 (listed in ONAM) and
// an own REFR 000901; with `list`, an FLST pointing at 000901.
Bytes OwnCellEsm(bool list) {
    Bytes tes4 = Rec("TES4", 1, 0, Join({Sub("HEDR", Hedr(1.71f, list ? 7 : 6, 0x903)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)),
                                         Sub("ONAM", Ids({0x0010D179})), Sub("INTV", U32Bytes(1))}));
    Bytes cell = Join({Sub("EDID", Str("OwnCell")), Sub("DATA", Bytes{1, 0})});
    Bytes kids = Group(0x01000900, 6, Group(0x01000900, 9, Join({Rec("REFR", 0, 0x0010D179, PlacedBody()), Rec("REFR", 0, 0x01000901, PlacedBody())})));
    Bytes lists = list ? Group(Label("FLST"), 0, Rec("FLST", 0, 0x01000902, Join({Sub("EDID", Str("L")), Sub("LNAM", U32Bytes(0x01000901))}))) : Bytes{};
    return Join({tes4, lists, Group(Label("CELL"), 0, Group(4, 2, Group(0, 3, Join({Rec("CELL", 0, 0x01000900, cell), kids}))))});
}

// H7: delete-record withChildren on an own cell: an own child something outside points at is refused (referenced,
// as remove-override); without it the cell goes with its children and ONAM no longer lists the override.
void TestDeleteOwnCellChildren() {
    Bytes in = OwnCellEsm(true);
    Fixture f(in, "Test.esm");
    OpResult r = f.ed->Apply(Op(R"({"op":"delete-record","form":"Test.esm:000900","withChildren":true})"));
    CHECK(!r.ok && r.code == "referenced");
    CHECK(r.referencedBy.size() == 1 && r.referencedBy[0] == "FLST Test.esm:000902 L -> REFR Test.esm:000901");
    CHECK(Same(f.Out(), in));
    Fixture g(OwnCellEsm(false), "Test.esm");
    r = g.ed->Apply(Op(R"({"op":"delete-record","form":"Test.esm:000900","withChildren":true})"));
    CHECK(r.ok);
    CHECK(Tes4SigsOf(g.Out()) == "HEDR MAST DATA INTV");
    bool children = false;
    for (const auto& c : r.changes) children = children || (c.what == "remove-children" && c.after == "2 record(s)");
    CHECK(children);
    CHECK(HedrCountTrue(g.Out()));
}

// M4: delete-record of an override CELL with a child group needs withChildren; with it the overrides of the
// children go (ONAM too) and the cell stays as a deleted record, with a warning.
void TestDeleteOverrideCellChildren() {
    Bytes in = EsmWithCell({}, Rec("REFR", 0, 0x00012300, PlacedBody()), Sub("ONAM", Ids({0x00012300})));
    Fixture f(in, "Test.esm");
    OpResult r = f.ed->Apply(Op(R"({"op":"delete-record","form":"Skyrim.esm:000900"})"));
    CHECK(!r.ok && r.code == "has_children");
    CHECK(Same(f.Out(), in));
    r = f.ed->Apply(Op(R"({"op":"delete-record","form":"Skyrim.esm:000900","withChildren":true})"));
    CHECK(r.ok && HasWarning(r, "deleted with its children"));
    CHECK(Tes4SigsOf(f.Out()) == "HEDR MAST DATA INTV");
    std::string err;
    Bytes out = f.Out();
    auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esm", g_catalog, &err);
    CHECK(p && p->Find(0x00012300) == nullptr && p->Find(0x00000900) != nullptr);
}

// A 1.71 plugin with a master: a WEAP at 005000 and an FLST at 005001 holding Test.esp:`dangling` (no record).
Bytes DanglingRefPlugin(uint32_t dangling) {
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 2, 0x5002)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    Bytes weap = Join({Sub("EDID", Str("W")), Sub("DATA", Bytes{25, 0, 0, 0, 0, 0, 0x40, 0x40, 7, 0})});
    Bytes flst = Join({Sub("EDID", Str("L")), Sub("LNAM", U32Bytes(0x01000000 | dangling))});
    return Join({Rec("TES4", 0, 0, tes4), Group(Label("FLST"), 0, Rec("FLST", 0, 0x01005001, flst)), Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x01005000, weap))});
}

// H1: renumbering never hands out an own ID that a reference here points at without a record (it would name the
// record that takes it); apply-map on the plugin itself refuses a map that gives such an ID to a record, as
// change-formid refuses moving a record there.
void TestRenumberKeepsDanglingIds() {
    {
        Fixture f(DanglingRefPlugin(0x800));  // compact-light's range starts at 0x800 for a plugin this small
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(r.ok && HasWarning(r, "not given out"));
        Bytes out = f.Out();
        std::string err;
        auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
        CHECK(p && p->Find(0x01000800) == nullptr && p->Find(0x01000801) != nullptr && p->Find(0x01000802) != nullptr);
        CHECK(NumOf(out, 0x01000802, "LNAM") == 0x01000800);
    }
    {
        Fixture f(DanglingRefPlugin(0x800));
        OpResult r = f.ed->Apply(Op(R"({"op":"renumber","start":"000800"})"));
        CHECK(r.ok && HasWarning(r, "not given out"));
        Bytes out = f.Out();
        std::string err;
        auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
        CHECK(p && p->Find(0x01000800) == nullptr && p->Find(0x01000801) != nullptr);
    }
    {
        auto temp = TestTemp() / L"skqeedit_i7_dangling";
        std::filesystem::create_directories(temp);
        WriteText(temp / L"map.csv", "# plugin: Test.esp\n# map source: test\nold_id,new_id,type,editor_id,how\n005000,000800,,,test\n005001,000801,,,test\n");
        Bytes in = DanglingRefPlugin(0x800);
        Fixture f(in);
        OpResult r = f.ed->Apply(Op((R"({"op":"apply-map","map":")" + JsonPath(temp / L"map.csv") + R"("})").c_str()));
        CHECK(!r.ok && r.code == "dangling_references" && r.possibleMisses.size() == 1);
        CHECK(Same(f.Out(), in));
        r = f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:005000","objectId":"000800"})"));
        CHECK(!r.ok && r.code == "dangling_references");
        CHECK(Same(f.Out(), in));
    }
}

// M5: renumbering sets HEDR's next object ID past every own record, kept ones above the new IDs included.
void TestRenumberNextPastKept() {
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 2, 0x5001)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    Bytes in = Join({Rec("TES4", 0, 0, tes4), Group(Label("KYWD"), 0, Join({Rec("KYWD", 0, 0x01000FF0, Join({Sub("EDID", Str("Kept"))})),
                                                                             Rec("KYWD", 0, 0x01005000, Join({Sub("EDID", Str("Moved"))}))}))});
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
    CHECK(r.ok);
    Bytes out = f.Out();
    std::string err;
    auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
    CHECK(p && p->info().nextObjectId == 0xFF1);
    CheckReport c = CheckOf(out);
    CHECK(CountCode(c, "NEXT_OBJECT_ID") == 0);
}

// L9: renumbering the plugin's own records leaves an unsorted ONAM as found (none of its entries changed).
void TestRenumberKeepsOnamOrder() {
    Bytes onam = Ids({0x00012345, 0x00012300});
    Bytes tes4 = Rec("TES4", 1, 0, Join({Sub("HEDR", Hedr(1.71f, 7, 0x5001)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("ONAM", onam),
                                         Sub("INTV", U32Bytes(1))}));
    Bytes cell = Join({Sub("EDID", Str("Cell")), Sub("DATA", Bytes{1, 0})});
    Bytes kids = Group(0x00000900, 6, Group(0x00000900, 9, Join({Rec("REFR", 0, 0x00012300, PlacedBody()), Rec("REFR", 0, 0x00012345, PlacedBody())})));
    Bytes in = Join({tes4, Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x01005000, Sub("EDID", Str("K")))),
                     Group(Label("CELL"), 0, Group(0, 2, Group(0, 3, Join({Rec("CELL", 0, 0x00000900, cell), kids}))))});
    Fixture f(in, "Test.esm");
    OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
    CHECK(r.ok);
    CHECK(Tes4Sub(f.Out(), "ONAM") == onam);
}

// Files under `dir` (recursively) whose name holds a temp or backup marker of a save.
size_t SaveLeftovers(const std::filesystem::path& dir) {
    size_t n = 0;
    std::error_code ec;
    for (const auto& e : std::filesystem::recursive_directory_iterator(dir, ec)) {
        std::wstring f = e.path().filename().wstring();
        if (f.find(L".skqe-w.tmp") != std::wstring::npos || f.find(L".skqe-w.bak") != std::wstring::npos || f.find(L".skqeedit-tmp") != std::wstring::npos) ++n;
    }
    return n;
}

// H5: a save moves the plugin, its string tables and the map document into place as one. A read-only output with
// overwrite: nothing replaced, nothing left behind. An output that can't be renamed over (held open) after the
// tables were moved aside: every file is put back.
void TestSaveIsAtomic() {
    LocDir d(L"skqeedit_tests_i7_atomic");
    WriteBytes(d.in / L"L.esp", LocPlugin());
    d.Tables("L", "english", Table(0, {{1, "Ring"}, {2, "Book"}}), Table(1, {{3, "Desc"}}), Table(2, {}));
    auto q = [](const std::filesystem::path& p) { return L"\"" + p.wstring() + L"\""; };
    auto writeOps = [&](const char* name, const char* text) {
        std::ofstream ops(d.in / name, std::ios::binary);
        ops << text;
    };
    writeOps("ops1.json", R"([{"op":"change-formid","form":"L.esp:000802","objectId":"000900"},{"op":"set","form":"L.esp:000800","field":"FULL","value":"First"}])");
    writeOps("ops2.json", R"([{"op":"change-formid","form":"L.esp:000802","objectId":"000900"},{"op":"set","form":"L.esp:000800","field":"FULL","value":"Second"}])");
    writeOps("ops3.json", R"([{"op":"set","form":"L.esp:000800","field":"FULL","value":"Third"}])");
    auto run = [&](const char* ops) {
        return RunTool(L"apply " + q(d.in / L"L.esp") + L" --ops " + q(d.in / ops) + L" --out " + q(d.out / L"L.esp") + L" --overwrite");
    };
    CHECK(run("ops1.json") == 0);
    const std::filesystem::path mapJson = d.out / L"skqe-ESLification" / L"L.esp.json", mapCsv = d.out / L"skqe-ESLification" / L"L.esp.csv";
    std::vector<std::filesystem::path> files = {d.out / L"L.esp", d.out / L"Strings" / L"L_english.STRINGS", d.out / L"Strings" / L"L_english.DLSTRINGS",
                                                d.out / L"Strings" / L"L_english.ILSTRINGS", mapJson, mapCsv};
    std::vector<Bytes> before;
    for (const auto& f : files) before.push_back(ReadBytes(f));
    CHECK(!before[0].empty() && !before[4].empty() && !before[5].empty());
    auto unchanged = [&] {
        for (size_t i = 0; i < files.size(); ++i)
            if (ReadBytes(files[i]) != before[i]) return false;
        return true;
    };
    // Read-only plugin: exit 1, every file as it was, no new or leftover file.
    skqe::platform::SetReadOnly((d.out / L"L.esp"), true);
    CHECK(run("ops2.json") == 1);
    CHECK(unchanged());
    CHECK(SaveLeftovers(d.out) == 0);
    skqe::platform::SetReadOnly((d.out / L"L.esp"), false);
    // The plugin held open (no delete sharing): the map document and tables are moved aside first, then the plugin
    // can't be: all put back.
    {
#ifdef _WIN32
        HANDLE h = CreateFileW((d.out / L"L.esp").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(h != INVALID_HANDLE_VALUE);
        CHECK(run("ops2.json") == 1);
        CHECK(run("ops3.json") == 1);  // the plain save (no map document) too
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
#else
        printf("  (skipped: the plugin held open without delete sharing is a Windows case)\n");
#endif
    }
    CHECK(unchanged());
    CHECK(SaveLeftovers(d.out) == 0);
    // Free again: the second edit is saved, the map document keeps its place.
    CHECK(run("ops2.json") == 0);
    CHECK(ReadBytes(files[1]) == Table(0, {{1, "Second"}, {2, "Book"}}));
    CHECK(SaveLeftovers(d.out) == 0);
}

// M10: list-dependents reads the game's whole load order: a Creation Club plugin listed only in Skyrim.ccc beside
// the Data folder is found.
void TestDependentsFromSkyrimCcc() {
    auto temp = TestTemp() / L"skqeedit_i7_ccc";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    auto data = temp / L"Data";
    std::filesystem::create_directories(data);
    WriteBytes(data / L"Test.esp", KywdTarget({{0x01005000, "K"}}));
    Bytes dtes4 = Join({Sub("HEDR", Hedr(1.71f, 2, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("MAST", Str("Test.esp")),
                        Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    Bytes kw = Join({Sub("EDID", Str("K")), Sub("CNAM", Bytes{1, 0, 0, 0})});
    WriteBytes(data / L"ccDep.esl", Join({Rec("TES4", 0x201, 0, dtes4), Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x01005000, kw))}));
    WriteBytes(data / L"Dep.esp", Join({Rec("TES4", 0, 0, dtes4), Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x01005000, kw))}));
    WriteText(temp / L"Skyrim.ccc", "ccDep.esl\r\nccNotInstalled.esm\r\n");
    WriteText(temp / L"plugins.txt", "*Test.esp\n*Dep.esp\n");
    Value v = RunJson(L"list-dependents " + Q(data / L"Test.esp") + L" --load-order " + Q(temp / L"plugins.txt"));
    CHECK(OkOf(v));
    const Value* d = v.Find("dependents");
    CHECK(d && d->kind() == Value::Kind::List && d->Items().size() == 2);
    if (d && d->Items().size() == 2) CHECK(StrAt(d->Items()[0], "plugin") == "ccDep.esl" && StrAt(d->Items()[1], "plugin") == "Dep.esp");
    std::filesystem::remove_all(temp, ec);
}

// A placed reference's patrol data is one item (XPRD XPPA INAM [SCHR ..] PDTO, as all 4,576 vanilla REFRs
// and 7 ACHRs with it): remove-sub XPRD takes all of it.
void TestRemovePatrolData() {
    Bytes cell = Join({Sub("EDID", Str("C")), Sub("DATA", Bytes{1, 0})});
    Bytes refr = Join({Sub("NAME", U32Bytes(0x00000F00)), Sub("XPRD", F32Bytes(5)), Sub("XPPA", Bytes{}), Sub("INAM", U32Bytes(0)),
                       Sub("SCHR", Bytes(20, 0)), Sub("PDTO", Join({U32Bytes(0), U32Bytes(0)})), Sub("XLKR", Join({U32Bytes(0), U32Bytes(0x00000F01)})),
                       Sub("DATA", Bytes(24, 0))});
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 4, 0x803)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    Bytes in = Join({Rec("TES4", 0, 0, tes4), Group(Label("CELL"), 0, Group(0, 2, Group(0, 3, Join({Rec("CELL", 0, 0x01000800, cell),
                     Group(0x01000800, 6, Group(0x01000800, 9, Rec("REFR", 0, 0x01000801, refr)))}))))});
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000801","sig":"XPRD"})"));
    CHECK(r.ok);
    CHECK(SigsOf(f.Out(), 0x01000801) == "NAME XLKR DATA");
}

// L4: clean-itm that removes nothing rewrites nothing, a wrong HEDR count included.
void TestCleanItmNothingKeepsBytes() {
    auto data = CleanMasters();
    Bytes kw = Join({Sub("EDID", Str("KwB")), Sub("CNAM", Bytes{9, 9, 9, 9})});
    Bytes in = Join({CleanTes4(0, {"Skyrim.esm"}, Sub("INTV", U32Bytes(1))), Group(Label("KYWD"), 0, Rec("KYWD", 0, 0xA02, kw))});
    in[34] = 7;  // a wrong HEDR count
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(CleanOp("clean-itm", data).c_str()));
    CHECK(r.ok && r.counts["itm_removed"] == 0);
    CHECK(Same(f.Out(), in));
}

// L7: clean-itm that removes an INFO says the topic's TIFC is left as it was.
void TestCleanItmWarnsTifc() {
    auto data = TestTemp() / L"skqeedit_i7_tifc";
    std::filesystem::create_directories(data);
    Bytes info = Join({Sub("ENAM", Bytes(4, 0)), Sub("CNAM", Bytes{0})});
    Bytes dial = Join({Sub("EDID", Str("Topic")), Sub("DATA", Bytes(4, 0)), Sub("TIFC", U32Bytes(2))});
    auto file = [&](const Bytes& tes4, const Bytes& dialBody) {
        return WithTrueCount(Join({tes4, Group(Label("DIAL"), 0, Join({Rec("DIAL", 0, 0xA10, dialBody),
                                                                     Group(0xA10, 7, Join({Rec("INFO", 0, 0xA11, info), Rec("INFO", 0, 0xA12, info)}))}))}));
    };
    WriteFileBytes(data / L"Skyrim.esm", file(CleanTes4(1, {}), dial));
    // The plugin: the topic changed (kept), INFO 000A11 identical (ITM).
    Bytes changed = Join({Sub("EDID", Str("Topic2")), Sub("DATA", Bytes(4, 0)), Sub("TIFC", U32Bytes(2))});
    Bytes in = WithTrueCount(Join({CleanTes4(0, {"Skyrim.esm"}, Sub("INTV", U32Bytes(1))),
                                   Group(Label("DIAL"), 0, Join({Rec("DIAL", 0, 0xA10, changed), Group(0xA10, 7, Rec("INFO", 0, 0xA11, info))}))}));
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(CleanOp("clean-itm", data).c_str()));
    CHECK(r.ok && r.counts["itm_removed"] == 1 && HasWarning(r, "TIFC"));
}

// L2: move-condition says when an OR flag is involved (which conditions are ORed together changes).
void TestMoveConditionOrWarning() {
    Bytes body = Join({Sub("EDID", Str("X")), Sub("CTDA", Ctda(1, kOne, 72, 7)), Sub("CTDA", Ctda(0, kOne, 72, 8)), Sub("CTDA", Ctda(0, kOne, 72, 9))});
    Fixture f(OneRecord("MESG", body));
    OpResult r = f.ed->Apply(Op(R"({"op":"move-condition","form":"Test.esp:000800","condition":0,"to":2})"));
    CHECK(r.ok && HasWarning(r, "OR flag"));
    Bytes plain = Join({Sub("EDID", Str("X")), Sub("CTDA", Ctda(0, kOne, 72, 7)), Sub("CTDA", Ctda(0, kOne, 72, 8))});
    Fixture g(OneRecord("MESG", plain));
    r = g.ed->Apply(Op(R"({"op":"move-condition","form":"Test.esp:000800","condition":0,"to":1})"));
    CHECK(r.ok && r.warnings.empty());
}

void RunIntegration7Tests() {
    TestRunOnIndexInParam3();
    TestPackageInputNamedByCondition();
    TestQuestAliasNamedElsewhere();
    TestAddConditionAfterKeepsFollowers();
    TestPerkFragmentByEpf3();
    TestQuestFragmentNeedsLogEntry();
    TestRemovePerkConditionTab();
    TestTableTextEncoding();
    TestNewStringIdAllLanguages();
    TestAddRecordLocalizedText();
    TestDelocalizedWritesNoTables();
    TestCleanMastersLowIdAndLe();
    TestRedirectNeedsData();
    TestDeleteOwnCellChildren();
    TestDeleteOverrideCellChildren();
    TestRenumberKeepsDanglingIds();
    TestRenumberNextPastKept();
    TestRenumberKeepsOnamOrder();
    TestSaveIsAtomic();
    TestDependentsFromSkyrimCcc();
    TestRemovePatrolData();
    TestCleanItmNothingKeepsBytes();
    TestCleanItmWarnsTifc();
    TestMoveConditionOrWarning();
}
