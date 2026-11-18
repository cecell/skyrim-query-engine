// Tests of the integration-7 fixes (review of integration-6): included by test_edit.cpp inside its namespace.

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

// H8: table text is compared as text, and new entries follow the encoding of the table's entries.
void TestTableTextEncoding() {
    {
        // A Windows-1252 table (E9 = e acute): the same text is "unchanged" and no table is written; new text is
        // written as Windows-1252; text it can't hold is refused.
        LocDir d(L"skqeedit_tests_i7_cp1252");
        WriteBytes(d.in / L"L.esp", LocPlugin());
        d.Tables("L", "english", Table(0, {{1, "caf\xE9"}, {2, "Book"}}), Table(1, {{3, "Desc"}}), Table(2, {}));
        FileFixture f(d.in / L"L.esp");
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000800","field":"FULL","value":"café"})"));
        CHECK(r.ok && r.changes.size() == 1 && r.changes[0].what == "unchanged");
        CHECK(f.ed->TableOutputs((d.out / L"L.esp").wstring()).empty());
        r = f.ed->Apply(Op(R"({"op":"add-sub","form":"L.esp:000802","sig":"FULL","value":"naïve ’"})"));
        CHECK(r.ok);
        r = f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000801","field":"FULL","value":"Ж"})"));
        CHECK(!r.ok && r.code == "text_encoding");
        SaveOptions so;
        std::string why;
        CHECK(f.ed->Save((d.out / L"L.esp").wstring(), so, &why));
        CHECK(d.OutTable("L_english.STRINGS") == Table(0, {{1, "caf\xE9"}, {2, "Book"}, {4, "na\xEFve \x92"}}));
    }
    {
        // A UTF-8 table (as Skyrim.esm's english tables): new text stays UTF-8; the same text is unchanged.
        LocDir d(L"skqeedit_tests_i7_utf8");
        WriteBytes(d.in / L"L.esp", LocPlugin());
        d.Tables("L", "english", Table(0, {{1, "caf\xC3\xA9"}, {2, "Book"}}), Table(1, {{3, "Desc"}}), Table(2, {}));
        FileFixture f(d.in / L"L.esp");
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000800","field":"FULL","value":"café"})"));
        CHECK(r.ok && r.changes[0].what == "unchanged");
        r = f.ed->Apply(Op(R"({"op":"add-sub","form":"L.esp:000802","sig":"FULL","value":"Ж"})"));
        CHECK(r.ok);
        SaveOptions so;
        std::string why;
        CHECK(f.ed->Save((d.out / L"L.esp").wstring(), so, &why));
        CHECK(d.OutTable("L_english.STRINGS") == Table(0, {{1, "caf\xC3\xA9"}, {2, "Book"}, {4, "\xD0\x96"}}));
    }
    {
        // ASCII-only STRINGS, a Windows-1252 DLSTRINGS: the language's other tables decide; a table holding both
        // encodings refuses text that is not ASCII (ASCII is fine).
        LocDir d(L"skqeedit_tests_i7_sibling");
        WriteBytes(d.in / L"L.esp", LocPlugin());
        d.Tables("L", "english", Table(0, {{1, "Ring"}, {2, "Book"}}), Table(1, {{3, "D\xE9sc"}}), Table(2, {}));
        FileFixture f(d.in / L"L.esp");
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000800","field":"FULL","value":"Rïng"})"));
        CHECK(r.ok);
        LocDir m(L"skqeedit_tests_i7_mixed");
        WriteBytes(m.in / L"L.esp", LocPlugin());
        m.Tables("L", "english", Table(0, {{1, "caf\xE9"}, {2, "caf\xC3\xA9"}}), Table(1, {{3, "Desc"}}), Table(2, {}));
        FileFixture g(m.in / L"L.esp");
        r = g.ed->Apply(Op(R"({"op":"set","form":"L.esp:000800","field":"FULL","value":"Rïng"})"));
        CHECK(!r.ok && r.code == "text_encoding");
        r = g.ed->Apply(Op(R"({"op":"set","form":"L.esp:000800","field":"FULL","value":"Ring"})"));
        CHECK(r.ok);
        SaveOptions so;
        std::string why;
        CHECK(f.ed->Save((d.out / L"L.esp").wstring(), so, &why));
        CHECK(d.OutTable("L_english.STRINGS") == Table(0, {{1, "R\xEFng"}, {2, "Book"}}));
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
}
