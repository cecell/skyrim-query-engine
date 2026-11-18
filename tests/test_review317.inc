// combined-1 review: where the COED +4 rule meets the other branches' code.

// M1: add-record's kept list of broken own references knows a COED +4 Global (owner an NPC_): a new record never
// takes the ID such a COED names, whether the adds share one editor or not.
void TestAddRecordSkipsCoedGlobal() {
    auto weapAfter = [](bool coedOwnerIsNpc) {
        Fixture f(PluginWith({"Skyrim.esm"}, {}, 0x800));
        const char* ops[] = {R"({"op":"add-record","type":"MISC","edid":"R317Misc"})",
                             coedOwnerIsNpc ? R"({"op":"add-record","type":"NPC_","edid":"R317Npc"})"
                                            : R"({"op":"add-record","type":"FACT","edid":"R317Fact"})",
                             R"({"op":"add-record","type":"CONT","edid":"R317First"})",
                             // CNTO item 000800, COED owner 000801, +4 = own 000804 (no record yet)
                             R"({"op":"add-record","type":"CONT","edid":"R317Cont","subs":[{"sig":"CNTO","raw":"0008000101000000"},)"
                             R"({"sig":"COED","raw":"01080001040800010000803F"}]})"};
        for (const char* o : ops) CHECK(f.ed->Apply(Op(o)).ok);
        OpResult r = f.ed->Apply(Op(R"({"op":"add-record","type":"WEAP","edid":"R317Weap"})"));
        CHECK(r.ok);
        return r.newForm;
    };
    CHECK(weapAfter(true) == "Test.esp:000805");   // the COED's Global (000804) is skipped
    CHECK(weapAfter(false) == "Test.esp:000804");  // a FACT owner: +4 is a rank, 000804 is free
    // A new NPC_ that turns an earlier COED's +4 into a Global: the owner made after the COED, at the ID it names (an
    // ID a broken reference names is given only when asked for), into an NPC_ group that already exists.
    Fixture g(PluginWith({"Skyrim.esm"}, {}, 0x800));
    CHECK(g.ed->Apply(Op(R"({"op":"add-record","type":"NPC_","edid":"R317NpcA"})")).newForm == "Test.esp:000800");
    CHECK(g.ed->Apply(Op(R"({"op":"add-record","type":"CONT","edid":"R317First"})")).newForm == "Test.esp:000801");
    // 000802: COED owner 000803 (no record yet), +4 000806
    CHECK(g.ed->Apply(Op(R"({"op":"add-record","type":"CONT","edid":"R317Cont","subs":[{"sig":"CNTO","raw":"0008000101000000"},)"
                         R"({"sig":"COED","raw":"03080001060800010000803F"}]})"))
              .newForm == "Test.esp:000802");
    CHECK(g.ed->Apply(Op(R"({"op":"add-record","type":"NPC_","edid":"R317NpcB","objectId":"000803"})")).newForm == "Test.esp:000803");
    CHECK(g.ed->Apply(Op(R"({"op":"add-record","type":"MISC","edid":"R317M4"})")).newForm == "Test.esp:000804");
    CHECK(g.ed->Apply(Op(R"({"op":"add-record","type":"MISC","edid":"R317M5"})")).newForm == "Test.esp:000805");
    CHECK(g.ed->Apply(Op(R"({"op":"add-record","type":"MISC","edid":"R317M7"})")).newForm == "Test.esp:000807");
}

// L1: check judges a COED +4 Global like the ops do: an own Global no record holds is an INVALID_REF, and HEDR's next
// object ID must pass it (refresh-header moves it there).
void TestCheckCoedGlobal() {
    auto plugin = [](const char* ownerType) {
        return PluginWith({"Skyrim.esm"}, {{"MISC", 0x01000800, Join({Sub("EDID", Str("M"))})},
                                           {ownerType, 0x01000801, Join({Sub("EDID", Str("O"))})},
                                           {"CONT", 0x01000802, ContWith("C", {{0x01000801, 0x01000804}}, 0x01000800)}},
                          0x803);
    };
    CheckReport npc = CheckOf(plugin("NPC_"));
    CHECK(CountCode(npc, "INVALID_REF") == 1);
    if (const Finding* x = FirstOf(npc, "INVALID_REF")) CHECK(x->form == "Test.esp:000802" && x->field == "COED");
    CHECK(CountCode(npc, "NEXT_OBJECT_ID") == 1);
    Fixture f(plugin("NPC_"));
    CHECK(f.ed->Apply(Op(R"({"op":"refresh-header"})")).ok && NextOf(f.Out()) == 0x805);
    // A FACT owner: +4 is a rank, nothing to report, and refresh-header leaves the next object ID.
    CheckReport fact = CheckOf(plugin("FACT"));
    CHECK(CountCode(fact, "INVALID_REF") == 0 && CountCode(fact, "NEXT_OBJECT_ID") == 0);
    Fixture g(plugin("FACT"));
    CHECK(g.ed->Apply(Op(R"({"op":"refresh-header"})")).ok && NextOf(g.Out()) == 0x803);
}

// L2: the load-only refusal can't be skipped by a key in the op; force (with its warning) is the only way.
void TestLoadOnlyNotSkippedByOpKey() {
    Bytes in = PluginWith({"Skyrim.esm"}, {{"NPC_", 0x01000800, Join({Sub("EDID", Str("N"))})}}, 0x801);
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"ENAM","after":"EDID","raw":"00000000","_load_only_checked":true})"));
    CHECK(!r.ok && r.code == "load_only");
    r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"ENAM","after":"EDID","raw":"00000000","force":true})"));
    CHECK(r.ok && r.warnings.size() == 1);
}

void RunReview317Tests() {
    TestAddRecordSkipsCoedGlobal();
    TestCheckCoedGlobal();
    TestLoadOnlyNotSkippedByOpKey();
}
