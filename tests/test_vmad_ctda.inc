// Tests of conditions (CTDA, CITC, CIS1/CIS2) and scripts (VMAD): included by test_edit.cpp inside its namespace.

// A CTDA: type byte, comparison (float bits or a FormID), function, parameters, run on, reference, parameter 3.
Bytes Ctda(uint8_t type, uint32_t comp, uint16_t func, uint32_t p1, uint32_t p2 = 0, uint32_t runOn = 0, uint32_t ref = 0,
           uint32_t p3 = 0xFFFFFFFF) {
    Bytes b{type, 0, 0, 0};
    U32(&b, comp);
    U16(&b, func);
    U16(&b, 0);
    U32(&b, p1);
    U32(&b, p2);
    U32(&b, runOn);
    U32(&b, ref);
    U32(&b, p3);
    return b;
}
const uint32_t kOne = 0x3F800000;  // 1.0f

// S-I1: add-sub CTDA with no position appends after the last condition of its list, past its CIS1 / CIS2.
void TestConditionAppends() {
    const uint32_t id = 0x01000800;
    Bytes info = Join({Sub("ENAM", Bytes(4, 0)), Sub("CTDA", Ctda(0, kOne, 72, 7)), Sub("CTDA", Ctda(0, kOne, 630, 0x14)),
                       Sub("CIS2", Str("var")), Sub("RNAM", Str("x"))});
    Fixture f(OneRecord("INFO", info));
    OpResult r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"CTDA","raw":"100000000000803F4800000007000000000000000000000000000000FFFFFFFF"})"));
    CHECK(r.ok);
    CHECK(SigsOf(f.Out(), id) == "ENAM CTDA CTDA CIS2 CTDA RNAM");
    CHECK(BytesOf(f.Out(), id, "CTDA", 2)[0] == 0x10);
    CHECK(BytesOf(f.Out(), id, "CTDA", 0) == Ctda(0, kOne, 72, 7));
    // One list on 13 types: the same, with the first condition left first.
    for (const char* t : {"IDLE", "COBJ", "CPTH", "LSCR", "SNDR", "MGEF", "SPEL", "ENCH", "SCRL"}) {
        Bytes body = Join({Sub("EDID", Str("X")), Sub("CTDA", Ctda(0, kOne, 72, 7)), Sub("CTDA", Ctda(1, kOne, 72, 8))});
        Fixture g(OneRecord(t, body));
        r = g.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"CTDA","raw":"100000000000803F4800000009000000000000000000000000000000FFFFFFFF"})"));
        CHECK(r.ok);
        CHECK(NumOf(g.Out(), id, "CTDA", 2) == 0x10);
        CHECK(BytesOf(g.Out(), id, "CTDA", 0) == Ctda(0, kOne, 72, 7));
    }
}

// S-I2 / S-I3: CITC as Bethesda's records hold it (the five base masters): FACT and MUST have one only while they have
// conditions; SMBN, SMEN and SMQN always have one, 0 when empty; PACK's count the conditions of their branch only.
void TestConditionCounts() {
    const uint32_t id = 0x01000800;
    const char* add = R"({"op":"add-sub","form":"Test.esp:000800","sig":"CTDA","raw":"000000000000803F4800000007000000000000000000000000000000FFFFFFFF"})";
    // FACT without conditions: the first one brings CITC = 1, before it.
    Fixture f(OneRecord("FACT", Join({Sub("EDID", Str("Fac")), Sub("DATA", Bytes(4, 0))})));
    OpResult r = f.ed->Apply(Op(add));
    CHECK(r.ok);
    CHECK(SigsOf(f.Out(), id) == "EDID DATA CITC CTDA");
    CHECK(NumOf(f.Out(), id, "CITC") == 1);
    r = f.ed->Apply(Op(add));
    CHECK(r.ok && NumOf(f.Out(), id, "CITC") == 2);
    // ... and the last one removed takes it along.
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"CTDA","occurrence":1})"));
    CHECK(r.ok && NumOf(f.Out(), id, "CITC") == 1);
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"CTDA"})"));
    CHECK(r.ok);
    CHECK(SigsOf(f.Out(), id) == "EDID DATA");
    // MUST: the same.
    Fixture m(OneRecord("MUST", Join({Sub("EDID", Str("Mus")), Sub("CNAM", U32Bytes(0)), Sub("FLTV", Bytes(4, 0)), Sub("CITC", U32Bytes(1)),
                                      Sub("CTDA", Ctda(0, kOne, 72, 7)), Sub("SNAM", U32Bytes(0))})));
    r = m.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"CTDA"})"));
    CHECK(r.ok);
    CHECK(SigsOf(m.Out(), id) == "EDID CNAM FLTV SNAM");
    // SMBN, SMEN, SMQN keep CITC = 0.
    for (const char* t : {"SMBN", "SMEN", "SMQN"}) {
        Bytes body = Join({Sub("EDID", Str("Node")), Sub("PNAM", U32Bytes(0)), Sub("SNAM", U32Bytes(0)), Sub("CITC", U32Bytes(1)),
                           Sub("CTDA", Ctda(0, kOne, 72, 7)), Sub("DNAM", U32Bytes(0)), Sub("XNAM", U32Bytes(0))});
        Fixture g(OneRecord(t, body));
        r = g.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"CTDA"})"));
        CHECK(r.ok);
        CHECK(SigsOf(g.Out(), id) == "EDID PNAM SNAM CITC DNAM XNAM");
        CHECK(BytesOf(g.Out(), id, "CITC") == U32Bytes(0));
        r = g.ed->Apply(Op(add));
        CHECK(r.ok);
        CHECK(SigsOf(g.Out(), id) == "EDID PNAM SNAM CITC CTDA DNAM XNAM");
        CHECK(NumOf(g.Out(), id, "CITC") == 1);
    }
    // PACK: a top-level condition is no branch's: the branch's CITC = 0 stays 0, never removed, never rewritten.
    Bytes pack = Join({Sub("EDID", Str("Pack")), Sub("PKDT", Bytes(12, 0)), Sub("CTDA", Ctda(0, kOne, 72, 7)), Sub("PKCU", Bytes(12, 0)),
                       Sub("ANAM", Str("Procedure")), Sub("CITC", U32Bytes(0)), Sub("PRCB", Bytes(8, 0))});
    Fixture p(OneRecord("PACK", pack));
    r = p.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"CTDA","after":"CTDA","raw":"000000000000803F4800000007000000000000000000000000000000FFFFFFFF"})"));
    CHECK(r.ok);
    CHECK(SigsOf(p.Out(), id) == "EDID PKDT CTDA CTDA PKCU ANAM CITC PRCB");
    CHECK(BytesOf(p.Out(), id, "CITC") == U32Bytes(0));
    r = p.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"CTDA","occurrence":0})"));
    r = p.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"CTDA"})"));
    CHECK(r.ok);
    CHECK(SigsOf(p.Out(), id) == "EDID PKDT PKCU ANAM CITC PRCB");
    CHECK(BytesOf(p.Out(), id, "CITC") == U32Bytes(0));
}

// ---- condition values: FormID types (S-I5), Use Global (S-I6), run on (S-I7) ---------------------------------

// A plugin with Skyrim.esm as master and its own QUST 000800, CELL 000801 (interior), GLOB 000802, NPC_ 000803 and a
// record of type `rt` 000804 holding `body` (conditions).
Bytes ConditionPlugin(const char* rt, const Bytes& body) {
    Bytes qust = Join({Sub("EDID", Str("Q")), Sub("INDX", Bytes{10, 0, 0, 0}), Sub("QSDT", Bytes{0}), Sub("ANAM", U32Bytes(1)),
                       Sub("ALST", U32Bytes(0)), Sub("ALID", Str("Al0")), Sub("ALED", Bytes{})});
    Bytes cell = Join({Sub("EDID", Str("C")), Sub("DATA", Bytes{1, 0})});
    Bytes glob = Join({Sub("EDID", Str("G")), Sub("FNAM", Bytes{'f'}), Sub("FLTV", F32Bytes(1))});
    Bytes npc = Join({Sub("EDID", Str("N"))});
    Bytes groups = Join({Group(Label("GLOB"), 0, Rec("GLOB", 0, 0x01000802, glob)), Group(Label("NPC_"), 0, Rec("NPC_", 0, 0x01000803, npc)),
                         Group(Label("QUST"), 0, Rec("QUST", 0, 0x01000800, qust)),
                         Group(Label("CELL"), 0, Group(1, 2, Group(1, 3, Rec("CELL", 0, 0x01000801, cell)))),
                         Group(Label(rt), 0, Rec(rt, 0, 0x01000804, body))});
    return Join({Rec("TES4", 0, 0, Join({Sub("HEDR", Hedr(1.71f, 9, 0x805)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))})), groups});
}

void TestConditionFormTypes() {
    const uint32_t id = 0x01000804;
    Bytes info = Join({Sub("ENAM", Bytes(4, 0)), Sub("CTDA", Ctda(0, 0x428C0000, 58, 0x01000800))});  // GetStage Q >= 70
    Bytes in = ConditionPlugin("INFO", info);
    Fixture f(in);
    // GetStage takes a quest: a CELL is refused, force or not; the quest is written.
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000804","field":"CTDA[0].param1","value":"Test.esp:000801"})"));
    CHECK(!r.ok && r.code == "wrong_type");
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000804","field":"CTDA[0].param1","value":"Test.esp:000801","force":true})"));
    CHECK(!r.ok && r.code == "wrong_type");
    CHECK(Same(f.Out(), in));
    // A master's form without the master's file: written, with the "not checked" warning naming the kind.
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000804","field":"CTDA[0].param1","value":"Skyrim.esm:03372B"})"));
    CHECK(r.ok && HasWarning(r, "not checked that it exists and is a QUST"));
    // NULL is written (Bethesda's records hold NULL in 33 functions' parameters) with a warning.
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000804","field":"CTDA[0].param1","value":""})"));
    CHECK(r.ok && HasWarning(r, "NULL"));
    // A function without a parameter type (GetIsID takes any form): only existence.
    Fixture g(ConditionPlugin("INFO", Join({Sub("ENAM", Bytes(4, 0)), Sub("CTDA", Ctda(0, kOne, 72, 0x01000803))})));
    r = g.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000804","field":"CTDA[0].param1","value":"Test.esp:000801"})"));
    CHECK(r.ok);
    r = g.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000804","field":"CTDA[0].param1","value":"Test.esp:000999"})"));
    CHECK(!r.ok && r.code == "form_missing");
    // GetInFaction (71) takes a faction: an NPC_ is refused.
    Fixture h(ConditionPlugin("INFO", Join({Sub("ENAM", Bytes(4, 0)), Sub("CTDA", Ctda(0, kOne, 71, 0))})));
    r = h.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000804","field":"CTDA[0].param1","value":"Test.esp:000803"})"));
    CHECK(!r.ok && r.code == "wrong_type");
    // A global comparison value is a GLOB.
    Fixture k(ConditionPlugin("INFO", Join({Sub("ENAM", Bytes(4, 0)), Sub("CTDA", Ctda(0x04, 0x01000802, 72, 0x01000803))})));
    r = k.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000804","field":"CTDA[0].comp_value","value":"Test.esp:000803"})"));
    CHECK(!r.ok && r.code == "wrong_type");
}

// The check judges a condition's FormIDs by the same table set does: param1 / param2 by the function, a run-on
// reference a placed reference, a global comparison value a GLOB.
void TestCheckConditionTypes() {
    auto wrong = [](const Bytes& ctda) {
        CheckReport r = CheckOf(ConditionPlugin("INFO", Join({Sub("ENAM", Bytes(4, 0)), Sub("CTDA", ctda)})));
        std::string what;
        for (const auto& f : r.findings)
            if (f.code == "WRONG_TYPE") what += (what.empty() ? "" : "|") + f.form + " " + f.field + " " + f.what;
        return what;
    };
    // GetStage (58) of a CELL: the quest parameter holds another type.
    std::string w = wrong(Ctda(0, 0x428C0000, 58, 0x01000801));
    CHECK(w.find("Test.esp:000804 CTDA") == 0 && w.find("is a CELL") != std::string::npos && w.find("QUST") != std::string::npos);
    CHECK(w.find('|') == std::string::npos);
    // GetStage of the quest, GetIsID (72, any form) of a CELL: nothing.
    CHECK(wrong(Ctda(0, 0x428C0000, 58, 0x01000800)).empty());
    CHECK(wrong(Ctda(0, kOne, 72, 0x01000801)).empty());
    // GetInFaction (71) of an NPC_: wrong.
    CHECK(wrong(Ctda(0, kOne, 71, 0x01000803)).find("FACT") != std::string::npos);
    // A global comparison value that is an NPC_, a run-on reference that is a base form: wrong.
    CHECK(wrong(Ctda(0x04, 0x01000803, 72, 0x01000800)).find("GLOB") != std::string::npos);
    CHECK(wrong(Ctda(0x04, 0x01000802, 72, 0x01000800)).empty());
    CHECK(wrong(Ctda(0, kOne, 72, 0x01000800, 0, 2, 0x01000803)).find("REFR") != std::string::npos);
}

void TestConditionUseGlobal() {
    const uint32_t id = 0x01000804;
    Bytes in = ConditionPlugin("INFO", Join({Sub("ENAM", Bytes(4, 0)), Sub("CTDA", Ctda(0, kOne, 72, 0x01000803))}));
    Fixture f(in);
    // Use Global on, no global given: the float 1.0 can't become a GLOB.
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000804","field":"CTDA[0].type_flags","value":4})"));
    CHECK(!r.ok && r.code == "needs_value");
    CHECK(Same(f.Out(), in));
    // With the global in the same op: both written; nothing else.
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000804","field":"CTDA[0].type_flags","value":4,"comp_value":"Test.esp:000802"})"));
    CHECK(r.ok);
    CHECK(BytesOf(f.Out(), id, "CTDA") == Ctda(0x04, 0x01000802, 72, 0x01000803));
    // A global of another type is refused.
    Fixture g(in);
    r = g.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000804","field":"CTDA[0].type_flags","value":4,"comp_value":"Test.esp:000803"})"));
    CHECK(!r.ok && r.code == "wrong_type");
    // Off again: the GLOB can't become a number unless one is given.
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000804","field":"CTDA[0].type_flags","value":0})"));
    CHECK(!r.ok && r.code == "needs_value");
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000804","field":"CTDA[0].type_flags","value":0,"comp_value":2.5})"));
    CHECK(r.ok);
    CHECK(BytesOf(f.Out(), id, "CTDA") == Ctda(0, 0x40200000, 72, 0x01000803));
    // force does not zero it on the side: the zero is written knowingly, as the comp_value of the same op.
    Fixture h(in);
    r = h.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000804","field":"CTDA[0].type_flags","value":4,"force":true})"));
    CHECK(!r.ok && r.code == "needs_value");
    CHECK(Same(h.Out(), in));
    r = h.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000804","field":"CTDA[0].type_flags","value":4,"comp_value":"","force":true})"));
    CHECK(r.ok);
    CHECK(BytesOf(h.Out(), id, "CTDA") == Ctda(0x04, 0, 72, 0x01000803));
    r = h.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000804","field":"CTDA[0].type_flags","value":0,"comp_value":0})"));
    CHECK(r.ok);
    CHECK(BytesOf(h.Out(), id, "CTDA") == Ctda(0, 0, 72, 0x01000803));
    // A zero value stays zero (0.0 and NULL are the same bytes) when the bit goes off.
    Fixture k(ConditionPlugin("INFO", Join({Sub("ENAM", Bytes(4, 0)), Sub("CTDA", Ctda(0x04, 0, 72, 0x01000803))})));
    r = k.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000804","field":"CTDA[0].type_flags","value":0})"));
    CHECK(r.ok);
    CHECK(BytesOf(k.Out(), id, "CTDA") == Ctda(0, 0, 72, 0x01000803));
    // Other type bits that keep the layout: as before (OR).
    r = k.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000804","field":"CTDA[0].type_flags","value":1})"));
    CHECK(r.ok && BytesOf(k.Out(), id, "CTDA")[0] == 1);
    // comp_value without a Use Global change belongs to its own set.
    r = k.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000804","field":"CTDA[0].type_flags","value":0,"comp_value":3})"));
    CHECK(!r.ok && r.code == "bad_op");
}

void TestConditionRunOn() {
    const uint32_t id = 0x01000804;
    Bytes in = ConditionPlugin("INFO", Join({Sub("ENAM", Bytes(4, 0)), Sub("CTDA", Ctda(0, kOne, 72, 0x01000803, 0, 2, 0x00000014))}));
    Fixture f(in);
    // Away from Reference: the reference is cleared, with a warning.
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000804","field":"CTDA[0].run_on","value":0})"));
    CHECK(r.ok && HasWarning(r, "cleared"));
    CHECK(BytesOf(f.Out(), id, "CTDA") == Ctda(0, kOne, 72, 0x01000803, 0, 0, 0));
    // To Reference: needs the reference, a placed one.
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000804","field":"CTDA[0].run_on","value":2})"));
    CHECK(!r.ok && r.code == "needs_value");
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000804","field":"CTDA[0].run_on","value":2,"reference":"Test.esp:000803"})"));
    CHECK(!r.ok && r.code == "wrong_type");
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000804","field":"CTDA[0].run_on","value":2,"reference":"Skyrim.esm:000014"})"));
    CHECK(r.ok);
    CHECK(BytesOf(f.Out(), id, "CTDA") == Ctda(0, kOne, 72, 0x01000803, 0, 2, 0x14));
    // Quest alias: its alias ID goes in parameter 3, the reference is cleared (integration-7: this test used to pin
    // the ID at the reference's offset, which no Bethesda condition has).
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000804","field":"CTDA[0].run_on","value":5,"param3":3})"));
    CHECK(r.ok && HasWarning(r, "cleared"));
    CHECK(BytesOf(f.Out(), id, "CTDA") == Ctda(0, kOne, 72, 0x01000803, 0, 5, 0, 3));
    // Run on 8 is none of the eight.
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000804","field":"CTDA[0].run_on","value":8})"));
    CHECK(!r.ok && r.code == "bad_value");
}

// ---- add-condition, move-condition ---------------------------------------------------------------------------

void TestAddConditionNested() {
    const uint32_t id = 0x01000804;
    // A quest with dialogue conditions, the story manager's after NEXT, a stage log entry, an objective target.
    Bytes qust = Join({Sub("EDID", Str("Q2")), Sub("DNAM", Bytes(12, 0)), Sub("CTDA", Ctda(0, kOne, 72, 7)), Sub("NEXT", Bytes{}),
                       Sub("INDX", Bytes{10, 0, 0, 0}), Sub("QSDT", Bytes{0}), Sub("CNAM", Str("log")), Sub("INDX", Bytes{20, 0, 0, 0}),
                       Sub("QSDT", Bytes{0}), Sub("CTDA", Ctda(0, kOne, 72, 8)), Sub("QOBJ", Bytes{1, 0}), Sub("FNAM", U32Bytes(0)),
                       Sub("NNAM", Str("Obj")), Sub("QSTA", Bytes(8, 0)), Sub("ANAM", U32Bytes(0))});
    Fixture f(ConditionPlugin("QUST", qust));
    const char* cond = R"("condition":{"type_flags":0,"comp_value":1,"func_idx":72,"param1":"Test.esp:000803"})";
    // Several lists: no list given is ambiguous.
    OpResult r = f.ed->Apply(Op((std::string(R"({"op":"add-condition","form":"Test.esp:000804",)") + cond + "}").c_str()));
    CHECK(!r.ok && r.code == "ambiguous_position");
    // Story manager conditions: right after NEXT.
    r = f.ed->Apply(Op((std::string(R"({"op":"add-condition","form":"Test.esp:000804","list":{"after":"NEXT"},)") + cond + "}").c_str()));
    CHECK(r.ok);
    // The first stage's log entry: after QSDT[0].
    r = f.ed->Apply(Op((std::string(R"({"op":"add-condition","form":"Test.esp:000804","list":{"after":"QSDT","occurrence":0},)") + cond + "}").c_str()));
    CHECK(r.ok);
    // The second log entry's list, at its start.
    r = f.ed->Apply(Op((std::string(R"({"op":"add-condition","form":"Test.esp:000804","list":{"after":"QSDT","occurrence":1},"index":0,)") + cond + "}").c_str()));
    CHECK(r.ok);
    // The objective target, and the dialogue conditions (before NEXT), appended.
    r = f.ed->Apply(Op((std::string(R"({"op":"add-condition","form":"Test.esp:000804","list":{"after":"QSTA"},)") + cond + "}").c_str()));
    CHECK(r.ok);
    r = f.ed->Apply(Op((std::string(R"({"op":"add-condition","form":"Test.esp:000804","list":{"before":"NEXT"},)") + cond + "}").c_str()));
    CHECK(r.ok);
    CHECK(SigsOf(f.Out(), id) == "EDID DNAM CTDA CTDA NEXT CTDA INDX QSDT CTDA CNAM INDX QSDT CTDA CTDA QOBJ FNAM NNAM QSTA CTDA ANAM");
    Bytes added = Ctda(0, kOne, 72, 0x01000803);
    CHECK(BytesOf(f.Out(), id, "CTDA", 1) == added);
    CHECK(BytesOf(f.Out(), id, "CTDA", 4) == added);
    CHECK(BytesOf(f.Out(), id, "CTDA", 5) == Ctda(0, kOne, 72, 8));
    // An index past the list is refused; an anchor that isn't there too.
    r = f.ed->Apply(Op((std::string(R"({"op":"add-condition","form":"Test.esp:000804","list":{"after":"QSTA"},"index":5,)") + cond + "}").c_str()));
    CHECK(!r.ok && r.code == "not_found");
    r = f.ed->Apply(Op((std::string(R"({"op":"add-condition","form":"Test.esp:000804","list":{"after":"QSDT","occurrence":7},)") + cond + "}").c_str()));
    CHECK(!r.ok && r.code == "not_found");

    // PERK: an entry point's conditions follow its PRKC (tab).
    Bytes perk = Join({Sub("EDID", Str("P")), Sub("DATA", Bytes(5, 0)), Sub("PRKE", Bytes{2, 0, 0}), Sub("DATA", Bytes{0, 0, 0}),
                       Sub("PRKC", Bytes{0}), Sub("CTDA", Ctda(0, kOne, 72, 7)), Sub("PRKC", Bytes{1}), Sub("EPFT", Bytes{1}), Sub("PRKF", Bytes{})});
    Fixture p(ConditionPlugin("PERK", perk));
    r = p.ed->Apply(Op((std::string(R"({"op":"add-condition","form":"Test.esp:000804","list":{"after":"PRKC","occurrence":1},)") + cond + "}").c_str()));
    CHECK(r.ok);
    CHECK(SigsOf(p.Out(), id) == "EDID DATA PRKE DATA PRKC CTDA PRKC CTDA EPFT PRKF");

    // PACK: a branch's conditions follow its CITC, which counts them; the top-level list has none.
    Bytes pack = Join({Sub("EDID", Str("Pk")), Sub("PKDT", Bytes(12, 0)), Sub("PKCU", Bytes(12, 0)), Sub("ANAM", Str("Procedure")),
                       Sub("CITC", U32Bytes(0)), Sub("PRCB", Bytes(8, 0)), Sub("ANAM", Str("Procedure")), Sub("CITC", U32Bytes(1)),
                       Sub("CTDA", Ctda(0, kOne, 72, 7)), Sub("PRCB", Bytes(8, 0))});
    Fixture k(ConditionPlugin("PACK", pack));
    r = k.ed->Apply(Op((std::string(R"({"op":"add-condition","form":"Test.esp:000804","list":{"after":"CITC","occurrence":0},)") + cond + "}").c_str()));
    CHECK(r.ok);
    r = k.ed->Apply(Op((std::string(R"({"op":"add-condition","form":"Test.esp:000804","list":{"after":"CITC","occurrence":1},)") + cond + "}").c_str()));
    CHECK(r.ok);
    CHECK(SigsOf(k.Out(), id) == "EDID PKDT PKCU ANAM CITC CTDA PRCB ANAM CITC CTDA CTDA PRCB");
    CHECK(NumOf(k.Out(), id, "CITC", 0) == 1 && NumOf(k.Out(), id, "CITC", 1) == 2);

    // SCEN: a phase's completion conditions sit between its two NEXT markers.
    Bytes scen = Join({Sub("EDID", Str("S")), Sub("FNAM", U32Bytes(0)), Sub("HNAM", Bytes{}), Sub("NAM0", Str("")), Sub("NEXT", Bytes{}),
                       Sub("NEXT", Bytes{}), Sub("WNAM", U32Bytes(0)), Sub("HNAM", Bytes{}), Sub("PNAM", U32Bytes(0))});
    Fixture s(ConditionPlugin("SCEN", scen));
    r = s.ed->Apply(Op((std::string(R"({"op":"add-condition","form":"Test.esp:000804","list":{"after":"NEXT","occurrence":0},)") + cond + "}").c_str()));
    CHECK(r.ok);
    CHECK(SigsOf(s.Out(), id) == "EDID FNAM HNAM NAM0 NEXT CTDA NEXT WNAM HNAM PNAM");
}

void TestAddConditionChecks() {
    const uint32_t id = 0x01000804;
    Bytes info = Join({Sub("ENAM", Bytes(4, 0)), Sub("CTDA", Ctda(0, kOne, 72, 0x01000803)), Sub("RNAM", Str("x"))});
    Bytes in = ConditionPlugin("INFO", info);
    Fixture f(in);
    // GetStage of a CELL: refused like set.
    OpResult r = f.ed->Apply(Op(R"({"op":"add-condition","form":"Test.esp:000804","condition":{"type_flags":96,"comp_value":10,"func_idx":58,"param1":"Test.esp:000801"}})"));
    CHECK(!r.ok && r.code == "wrong_type");
    // Missing values are not guessed.
    r = f.ed->Apply(Op(R"({"op":"add-condition","form":"Test.esp:000804","condition":{"comp_value":10,"func_idx":58}})"));
    CHECK(!r.ok && r.code == "bad_op");
    // A text parameter only where the function takes one.
    r = f.ed->Apply(Op(R"({"op":"add-condition","form":"Test.esp:000804","condition":{"type_flags":0,"comp_value":1,"func_idx":72,"param1":"Test.esp:000803"},"cis2":"x"})"));
    CHECK(!r.ok && r.code == "bad_op");
    CHECK(Same(f.Out(), in));
    // GetVMQuestVariable (629): the quest and the variable's name (CIS2) in one op, appended with its CIS2.
    r = f.ed->Apply(Op(R"({"op":"add-condition","form":"Test.esp:000804","condition":{"type_flags":0,"comp_value":1,"func_idx":629,"param1":"Test.esp:000800"},"cis2":"::Done_var"})"));
    CHECK(r.ok);
    CHECK(SigsOf(f.Out(), id) == "ENAM CTDA CTDA CIS2 RNAM");
    CHECK(BytesOf(f.Out(), id, "CTDA", 1) == Ctda(0, kOne, 629, 0x01000800));
    CHECK(BytesOf(f.Out(), id, "CIS2") == Str("::Done_var"));
    // A run on Reference with a placed reference; raw bytes.
    r = f.ed->Apply(Op(R"({"op":"add-condition","form":"Test.esp:000804","index":0,"raw":"000000000000803F48000000030800010000000002000000140000000FFFFFFFF"})"));
    CHECK(!r.ok);
    r = f.ed->Apply(Op(R"({"op":"add-condition","form":"Test.esp:000804","index":0,"raw":"000000000000803F480000000308000100000000020000001400000000FFFFFF"})"));
    CHECK(r.ok);
    CHECK(SigsOf(f.Out(), id) == "ENAM CTDA CTDA CTDA CIS2 RNAM");
    // move-condition: the one with its CIS2 goes first, and back down.
    r = f.ed->Apply(Op(R"({"op":"move-condition","form":"Test.esp:000804","condition":2,"to":0})"));
    CHECK(r.ok);
    CHECK(SigsOf(f.Out(), id) == "ENAM CTDA CIS2 CTDA CTDA RNAM");
    CHECK(BytesOf(f.Out(), id, "CTDA", 0) == Ctda(0, kOne, 629, 0x01000800));
    r = f.ed->Apply(Op(R"({"op":"move-condition","form":"Test.esp:000804","condition":0,"to":"down"})"));
    CHECK(r.ok);
    CHECK(SigsOf(f.Out(), id) == "ENAM CTDA CTDA CIS2 CTDA RNAM");
    r = f.ed->Apply(Op(R"({"op":"move-condition","form":"Test.esp:000804","condition":0,"to":"up"})"));
    CHECK(!r.ok && r.code == "not_found");
    // FACT without conditions: the first gets its CITC.
    Fixture g(ConditionPlugin("FACT", Join({Sub("EDID", Str("F")), Sub("DATA", Bytes(4, 0))})));
    r = g.ed->Apply(Op(R"({"op":"add-condition","form":"Test.esp:000804","condition":{"type_flags":0,"comp_value":1,"func_idx":72,"param1":"Test.esp:000803"}})"));
    CHECK(r.ok);
    CHECK(SigsOf(g.Out(), id) == "EDID DATA CITC CTDA");
    CHECK(NumOf(g.Out(), id, "CITC") == 1);
}

// ---- VMAD -------------------------------------------------------------------------------------------------------

Bytes W16(const std::string& s) {
    Bytes b;
    U16(&b, static_cast<uint16_t>(s.size()));
    b.insert(b.end(), s.begin(), s.end());
    return b;
}
// A v5 / format 2 VMAD header with n scripts.
Bytes VmadHead(uint16_t n, uint16_t version = 5, uint16_t format = 2) {
    Bytes b;
    U16(&b, version);
    U16(&b, format);
    U16(&b, n);
    return b;
}
Bytes ScriptBytes(const char* name, uint8_t flags, uint16_t props, const Bytes& propBytes = {}) {
    Bytes b = W16(name);
    b.push_back(flags);
    U16(&b, props);
    return Join({b, propBytes});
}
Bytes PropBytes(const char* name, uint8_t type, const Bytes& value, uint8_t status = 1) {
    return Join({W16(name), Bytes{type, status}, value});
}

void TestVmadScripts() {
    const uint32_t id = 0x01000800;
    Bytes int5 = U32Bytes(5);
    Bytes vm = Join({VmadHead(2), ScriptBytes("A", 0, 1, PropBytes("P", 3, int5)), ScriptBytes("B", 1, 0)});
    Bytes in = OneRecord("ACTI", Join({Sub("EDID", Str("Act")), Sub("VMAD", vm), Sub("FULL", Str("x"))}));
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"vmad-add-script","form":"Test.esp:000800","script":"zz_Test"})"));
    CHECK(r.ok);
    CHECK(BytesOf(f.Out(), id, "VMAD") == Join({VmadHead(3), ScriptBytes("A", 0, 1, PropBytes("P", 3, int5)), ScriptBytes("B", 1, 0), ScriptBytes("zz_Test", 0, 0)}));
    CHECK(SigsOf(f.Out(), id) == "EDID VMAD FULL");
    // A name that sorts first is still appended; at:0 puts it first.
    r = f.ed->Apply(Op(R"({"op":"vmad-add-script","form":"Test.esp:000800","script":"AAA","at":0,"flags":"Inherited"})"));
    CHECK(r.ok);
    CHECK(BytesOf(f.Out(), id, "VMAD") ==
          Join({VmadHead(4), ScriptBytes("AAA", 1, 0), ScriptBytes("A", 0, 1, PropBytes("P", 3, int5)), ScriptBytes("B", 1, 0), ScriptBytes("zz_Test", 0, 0)}));
    // Refused: duplicate (case does not count), empty, not a Papyrus name, not Windows-1252; nothing changes.
    Bytes now = f.Out();
    for (const char* bad : {R"("b")", R"("")", R"("Blade Trap")", R"("Na:me")", "\"\xD0\x96\""}) {
        r = f.ed->Apply(Op((std::string(R"({"op":"vmad-add-script","form":"Test.esp:000800","script":)") + bad + "}").c_str()));
        CHECK(!r.ok && (r.code == "duplicate_name" || r.code == "bad_value"));
    }
    r = f.ed->Apply(Op(R"({"op":"vmad-add-script","form":"Test.esp:000800","script":"Q","flags":7})"));
    CHECK(!r.ok && r.code == "bad_value");
    CHECK(Same(f.Out(), now));
    // Rename and flags: the same name rules.
    r = f.ed->Apply(Op(R"({"op":"vmad-set-script","form":"Test.esp:000800","script":"B","name":""})"));
    CHECK(!r.ok && r.code == "bad_value");
    r = f.ed->Apply(Op(R"({"op":"vmad-set-script","form":"Test.esp:000800","script":"B","name":"AAA"})"));
    CHECK(!r.ok && r.code == "duplicate_name");
    r = f.ed->Apply(Op(R"({"op":"vmad-set-script","form":"Test.esp:000800","script":"B","name":"Blade-Trap"})"));
    CHECK(!r.ok && r.code == "bad_value");
    r = f.ed->Apply(Op(R"({"op":"vmad-set-script","form":"Test.esp:000800","script":"B","flags":4})"));
    CHECK(!r.ok && r.code == "bad_value");
    CHECK(Same(f.Out(), now));
    r = f.ed->Apply(Op(R"({"op":"vmad-set-script","form":"Test.esp:000800","script":"B","name":"BB","flags":"Local"})"));
    CHECK(r.ok);
    r = f.ed->Apply(Op(R"({"op":"vmad-set-script","form":"Test.esp:000800","script":"BB","name":"B","flags":"Inherited"})"));
    CHECK(r.ok);
    CHECK(Same(f.Out(), now));
    // Move, remove: the other scripts' bytes stay.
    r = f.ed->Apply(Op(R"({"op":"vmad-move-script","form":"Test.esp:000800","script":"AAA","to":"down"})"));
    CHECK(r.ok);
    r = f.ed->Apply(Op(R"({"op":"vmad-remove-script","form":"Test.esp:000800","script":"zz_Test"})"));
    CHECK(r.ok);
    r = f.ed->Apply(Op(R"({"op":"vmad-remove-script","form":"Test.esp:000800","script":2})"));
    CHECK(r.ok);
    CHECK(BytesOf(f.Out(), id, "VMAD") == Join({VmadHead(2), ScriptBytes("A", 0, 1, PropBytes("P", 3, int5)), ScriptBytes("AAA", 1, 0)}));
    // The last script removed: the VMAD stays, with none (remove-sub removes it).
    r = f.ed->Apply(Op(R"({"op":"vmad-remove-script","form":"Test.esp:000800","script":"A"})"));
    r = f.ed->Apply(Op(R"({"op":"vmad-remove-script","form":"Test.esp:000800","script":"AAA"})"));
    CHECK(r.ok);
    CHECK(BytesOf(f.Out(), id, "VMAD") == VmadHead(0));
    // No VMAD yet: a new one, version 5 / format 2, where the Creation Kit writes it (after EDID).
    Fixture g(OneRecord("ACTI", Join({Sub("EDID", Str("Act")), Sub("FULL", Str("x"))})));
    r = g.ed->Apply(Op(R"({"op":"vmad-add-script","form":"Test.esp:000800","script":"cx_TestScript"})"));
    CHECK(r.ok);
    CHECK(SigsOf(g.Out(), id) == "EDID VMAD FULL");
    CHECK(BytesOf(g.Out(), id, "VMAD") == Join({VmadHead(1), ScriptBytes("cx_TestScript", 0, 0)}));
    // INFO, PACK, PERK, QUST, SCEN: scripts only, no fragment section (as the Bethesda records whose VMAD holds no
    // fragments: 311 INFO, 14 PACK, 144 QUST, 25 SCEN in the five base masters).
    for (const char* t : {"INFO", "PACK", "PERK", "QUST", "SCEN"}) {
        Fixture h(OneRecord(t, Join({Sub("EDID", Str("X"))})));
        r = h.ed->Apply(Op(R"({"op":"vmad-add-script","form":"Test.esp:000800","script":"cx_TestScript"})"));
        CHECK(r.ok);
        CHECK(BytesOf(h.Out(), id, "VMAD") == Join({VmadHead(1), ScriptBytes("cx_TestScript", 0, 0)}));
    }
    // A VMAD the structure can't read, or of another version, is refused and left alone.
    for (const Bytes& odd : {Join({VmadHead(3), ScriptBytes("A", 0, 0)}), Join({VmadHead(1, 6), ScriptBytes("A", 0, 0)}),
                             Join({VmadHead(1, 5, 3), ScriptBytes("A", 0, 0)})}) {
        Bytes oddIn = OneRecord("ACTI", Join({Sub("EDID", Str("Act")), Sub("VMAD", odd)}));
        Fixture k(oddIn);
        r = k.ed->Apply(Op(R"({"op":"vmad-add-script","form":"Test.esp:000800","script":"B"})"));
        CHECK(!r.ok && (r.code == "vmad_opaque" || r.code == "vmad_version" || r.code == "vmad_format"));
        CHECK(Same(k.Out(), oddIn));
    }
}

void TestVmadProperties() {
    const uint32_t id = 0x01000800;
    Bytes vm = Join({VmadHead(1), ScriptBytes("A", 0, 1, PropBytes("P", 3, U32Bytes(5)))});
    Fixture f(OneRecord("ACTI", Join({Sub("EDID", Str("Act")), Sub("VMAD", vm)})));
    struct Case {
        const char* op;
        Bytes prop;
    };
    Bytes obj = Join({Bytes{0, 0, 0xFF, 0xFF}, U32Bytes(0x00012EB7)});
    Bytes floatBits = U32Bytes(0x3DCCCCCD);
    Bytes strE = Join({Bytes{1, 0}, Bytes{0xE9}});
    std::vector<Case> cases = {
        {R"({"op":"vmad-add-property","form":"Test.esp:000800","script":"A","property":"O","type":"Object","value":"Skyrim.esm:012EB7"})", PropBytes("O", 1, obj)},
        {R"({"op":"vmad-add-property","form":"Test.esp:000800","script":"A","property":"S","type":"String","value":"\u00e9"})", PropBytes("S", 2, strE)},
        {R"({"op":"vmad-add-property","form":"Test.esp:000800","script":"A","property":"I","type":"Int32","value":-2147483648})", PropBytes("I", 3, U32Bytes(0x80000000))},
        {R"({"op":"vmad-add-property","form":"Test.esp:000800","script":"A","property":"F","type":"Float","value":"raw:3DCCCCCD"})", PropBytes("F", 4, floatBits)},
        {R"({"op":"vmad-add-property","form":"Test.esp:000800","script":"A","property":"B","type":"Bool","value":true})", PropBytes("B", 5, Bytes{1})},
        {R"({"op":"vmad-add-property","form":"Test.esp:000800","script":"A","property":"AI","type":"Array of Int32","value":[1,2]})",
         PropBytes("AI", 13, Join({U32Bytes(2), U32Bytes(1), U32Bytes(2)}))},
        {R"({"op":"vmad-add-property","form":"Test.esp:000800","script":"A","property":"AS","type":"Array of String","value":["a",""]})",
         PropBytes("AS", 12, Join({U32Bytes(2), W16("a"), W16("")}))},
        {R"({"op":"vmad-add-property","form":"Test.esp:000800","script":"A","property":"AO","type":"Array of Object","value":[{"form":"Test.esp:000800","alias":3}],"status":"Removed"})",
         Bytes{}},  // refused: an alias needs a quest
    };
    Bytes props = PropBytes("P", 3, U32Bytes(5));
    uint16_t n = 1;
    for (const Case& c : cases) {
        OpResult r = f.ed->Apply(Op(c.op));
        if (c.prop.empty()) {
            CHECK(!r.ok && r.code == "wrong_type");
            continue;
        }
        CHECK(r.ok);
        props = Join({props, c.prop});
        ++n;
        CHECK(BytesOf(f.Out(), id, "VMAD") == Join({VmadHead(1), ScriptBytes("A", 0, n, props)}));
    }
    // Refused values and names.
    for (const char* bad : {
             R"({"op":"vmad-add-property","form":"Test.esp:000800","script":"A","property":"X","type":"Int32","value":2147483648})",
             R"({"op":"vmad-add-property","form":"Test.esp:000800","script":"A","property":"X","type":"Int32","value":1.5})",
             R"({"op":"vmad-add-property","form":"Test.esp:000800","script":"A","property":"X","type":"Bool","value":1})",
             R"({"op":"vmad-add-property","form":"Test.esp:000800","script":"A","property":"X","type":"String","value":"\u0416"})",
             R"({"op":"vmad-add-property","form":"Test.esp:000800","script":"A","property":"X","type":"Struct","value":1})",
             R"({"op":"vmad-add-property","form":"Test.esp:000800","script":"A","property":"X","type":"Int32"})",
             R"({"op":"vmad-add-property","form":"Test.esp:000800","script":"A","property":"p","type":"Int32","value":1})",
             R"({"op":"vmad-add-property","form":"Test.esp:000800","script":"A","property":"","type":"Int32","value":1})",
             R"({"op":"vmad-add-property","form":"Test.esp:000800","script":"A","property":"O2","type":"Object","value":"Test.esp:000999"})",
             R"({"op":"vmad-set-property","form":"Test.esp:000800","script":"A","property":"P","type":"Float"})",
             R"({"op":"vmad-set-property","form":"Test.esp:000800","script":"A","property":"P","name":"I"})",
             R"({"op":"vmad-set-property","form":"Test.esp:000800","script":"A","property":"P","status":2})"}) {
        Bytes before = f.Out();
        OpResult r = f.ed->Apply(Op(bad));
        CHECK(!r.ok);
        CHECK(Same(f.Out(), before));
    }
    // Retype with its value, rename, status, remove, move.
    OpResult r = f.ed->Apply(Op(R"({"op":"vmad-set-property","form":"Test.esp:000800","script":"A","property":"P","type":"Float","value":1.5,"name":"PF","status":"Removed"})"));
    CHECK(r.ok);
    r = f.ed->Apply(Op(R"({"op":"vmad-remove-property","form":"Test.esp:000800","script":"A","property":"O"})"));
    CHECK(r.ok);
    r = f.ed->Apply(Op(R"({"op":"vmad-move-property","form":"Test.esp:000800","script":"A","property":"PF","to":1})"));
    CHECK(r.ok);
    Bytes vmOut = BytesOf(f.Out(), id, "VMAD");
    Bytes expect = Join({VmadHead(1), ScriptBytes("A", 0, 7,
                                                  Join({PropBytes("S", 2, strE), PropBytes("PF", 4, U32Bytes(0x3FC00000), 3), PropBytes("I", 3, U32Bytes(0x80000000)),
                                                        PropBytes("F", 4, floatBits), PropBytes("B", 5, Bytes{1}),
                                                        PropBytes("AI", 13, Join({U32Bytes(2), U32Bytes(1), U32Bytes(2)})),
                                                        PropBytes("AS", 12, Join({U32Bytes(2), W16("a"), W16("")}))}))});
    CHECK(vmOut == expect);
    // Array elements: append, insert at 0, move, set, remove, remove all (the property stays, count 0).
    const char* arr = R"("form":"Test.esp:000800","script":"A","property":"AI")";
    auto op = [&](const char* name, const char* rest) {
        return f.ed->Apply(Op((std::string("{\"op\":\"") + name + "\"," + arr + rest + "}").c_str()));
    };
    CHECK(op("vmad-array-add", R"(,"value":3)").ok);
    CHECK(op("vmad-array-add", R"(,"value":0,"at":0)").ok);
    CHECK(op("vmad-array-move", R"(,"index":0,"to":3)").ok);
    CHECK(op("vmad-array-set", R"(,"index":1,"value":20)").ok);
    CHECK(op("vmad-array-remove", R"(,"index":2)").ok);
    CHECK(!op("vmad-array-remove", R"(,"index":3)").ok);
    CHECK(!op("vmad-array-add", R"(,"value":1.5)").ok);
    CHECK(op("vmad-array-remove", R"(,"index":0)").ok);  // 1 20 0 -> 20 0 after remove of 1 ... see below
    Bytes ai = BytesOf(f.Out(), id, "VMAD");
    // 1 2 -> 1 2 3 -> 0 1 2 3 -> 1 2 3 0 -> 1 20 3 0 -> 1 20 0 -> 20 0
    Bytes want = PropBytes("AI", 13, Join({U32Bytes(2), U32Bytes(20), U32Bytes(0)}));
    CHECK(std::search(ai.begin(), ai.end(), want.begin(), want.end()) != ai.end());
    CHECK(op("vmad-array-remove", R"(,"index":0)").ok);
    CHECK(op("vmad-array-remove", R"(,"index":0)").ok);
    ai = BytesOf(f.Out(), id, "VMAD");
    want = PropBytes("AI", 13, U32Bytes(0));
    CHECK(std::search(ai.begin(), ai.end(), want.begin(), want.end()) != ai.end());
    // Version 4 has no arrays; format 1 writes the FormID first.
    Bytes v4 = Join({VmadHead(1, 4, 1), ScriptBytes("A", 0, 0)});
    Fixture g(OneRecord("ACTI", Join({Sub("EDID", Str("Act")), Sub("VMAD", v4)})));
    r = g.ed->Apply(Op(R"({"op":"vmad-add-property","form":"Test.esp:000800","script":"A","property":"X","type":"Array of Int32","value":[1]})"));
    CHECK(!r.ok && r.code == "vmad_version");
    r = g.ed->Apply(Op(R"({"op":"vmad-add-property","form":"Test.esp:000800","script":"A","property":"O","type":"Object","value":"Skyrim.esm:012EB7"})"));
    CHECK(r.ok);
    CHECK(BytesOf(g.Out(), id, "VMAD") == Join({VmadHead(1, 4, 1), ScriptBytes("A", 0, 1, PropBytes("O", 1, Join({U32Bytes(0x00012EB7), Bytes{0xFF, 0xFF, 0, 0}})))}));
}

void TestVmadFragments() {
    const uint32_t id = 0x01000800;
    // INFO with an OnEnd fragment.
    Bytes sec = Join({Bytes{2, 2}, W16("TIF__0800"), Bytes{1}, W16("TIF__0800"), W16("Fragment_0")});
    Bytes vm = Join({VmadHead(1), ScriptBytes("TIF__0800", 0, 0), sec});
    Fixture f(OneRecord("INFO", Join({Sub("VMAD", vm), Sub("ENAM", Bytes(4, 0))})));
    OpResult r = f.ed->Apply(Op(R"({"op":"vmad-add-fragment","form":"Test.esp:000800","event":"OnBegin","fragment":"Fragment_1"})"));
    CHECK(r.ok);
    Bytes both = Join({VmadHead(1), ScriptBytes("TIF__0800", 0, 0), Bytes{2, 3}, W16("TIF__0800"), Bytes{1}, W16("TIF__0800"), W16("Fragment_1"),
                       Bytes{1}, W16("TIF__0800"), W16("Fragment_0")});
    CHECK(BytesOf(f.Out(), id, "VMAD") == both);
    for (const char* bad : {R"("event":"OnBegin","fragment":"F")", R"("event":"OnChange","fragment":"F")",
                            R"("event":"OnBegin","fragment":"F","file":"Other")"}) {
        r = f.ed->Apply(Op((std::string(R"({"op":"vmad-add-fragment","form":"Test.esp:000800",)") + bad + "}").c_str()));
        CHECK(!r.ok);
    }
    r = f.ed->Apply(Op(R"({"op":"vmad-remove-fragment","form":"Test.esp:000800","event":"OnEnd"})"));
    CHECK(r.ok);
    r = f.ed->Apply(Op(R"({"op":"vmad-remove-fragment","form":"Test.esp:000800","event":"OnBegin"})"));
    CHECK(r.ok && HasWarning(r, "kept"));
    CHECK(BytesOf(f.Out(), id, "VMAD") == Join({VmadHead(1), ScriptBytes("TIF__0800", 0, 0), Bytes{2, 0}, W16("TIF__0800")}));
    r = f.ed->Apply(Op(R"({"op":"vmad-add-fragment","form":"Test.esp:000800","event":"OnEnd","fragment":"Fragment_0"})"));
    r = f.ed->Apply(Op(R"({"op":"vmad-remove-fragment","form":"Test.esp:000800","event":"OnEnd","dropEmpty":true})"));
    CHECK(r.ok);
    CHECK(BytesOf(f.Out(), id, "VMAD") == Join({VmadHead(1), ScriptBytes("TIF__0800", 0, 0)}));
    // An INFO without VMAD: the fragment needs its file name; then VMAD v5 / 2 with no script and the section.
    Fixture g(OneRecord("INFO", Join({Sub("ENAM", Bytes(4, 0))})));
    r = g.ed->Apply(Op(R"({"op":"vmad-add-fragment","form":"Test.esp:000800","event":"OnEnd","fragment":"Fragment_0"})"));
    CHECK(!r.ok && r.code == "needs_value");
    r = g.ed->Apply(Op(R"({"op":"vmad-add-fragment","form":"Test.esp:000800","event":"OnEnd","fragment":"Fragment_0","file":"TIF__0800"})"));
    CHECK(r.ok);
    CHECK(SigsOf(g.Out(), id) == "VMAD ENAM");
    CHECK(BytesOf(g.Out(), id, "VMAD") == Join({VmadHead(0), sec}));
    // PACK: OnChange, in bit order.
    Fixture p(OneRecord("PACK", Join({Sub("EDID", Str("P")), Sub("VMAD", Join({VmadHead(0), sec})), Sub("PKDT", Bytes(12, 0))})));
    r = p.ed->Apply(Op(R"({"op":"vmad-add-fragment","form":"Test.esp:000800","event":"OnChange","fragment":"Fragment_2"})"));
    CHECK(r.ok);
    CHECK(BytesOf(p.Out(), id, "VMAD") == Join({VmadHead(0), Bytes{2, 6}, W16("TIF__0800"), Bytes{1}, W16("TIF__0800"), W16("Fragment_0"), Bytes{1},
                                                 W16("TIF__0800"), W16("Fragment_2")}));
    // PERK: by the fragment index an entry's EPF3 names (integration-7: this test used to add fragment 1 to a perk
    // whose entries had no EPF3, checked against the entry count; the index is EPF3's, not the entry's place).
    Bytes perkSec = Join({Bytes{2}, W16("PRKF_X"), Bytes{1, 0}, U32Bytes(0), Bytes{1}, W16("PRKF_X"), W16("Fragment_0")});
    Fixture k(OneRecord("PERK", Join({Sub("EDID", Str("P")), Sub("VMAD", Join({VmadHead(0), perkSec})), Sub("PRKE", Bytes{2, 0, 0}),
                                      Sub("EPF3", Bytes{0, 0, 0, 0}), Sub("PRKF", Bytes{}), Sub("PRKE", Bytes{2, 0, 0}),
                                      Sub("EPF3", Bytes{0, 0, 1, 0}), Sub("PRKF", Bytes{})})));
    r = k.ed->Apply(Op(R"({"op":"vmad-add-fragment","form":"Test.esp:000800","index":5,"fragment":"Fragment_5"})"));
    CHECK(!r.ok && r.code == "not_found");
    r = k.ed->Apply(Op(R"({"op":"vmad-add-fragment","form":"Test.esp:000800","index":0,"fragment":"Fragment_5"})"));
    CHECK(!r.ok && r.code == "duplicate");
    r = k.ed->Apply(Op(R"({"op":"vmad-add-fragment","form":"Test.esp:000800","index":1,"fragment":"Fragment_1"})"));
    CHECK(r.ok);
    CHECK(BytesOf(k.Out(), id, "VMAD") == Join({VmadHead(0), Bytes{2}, W16("PRKF_X"), Bytes{2, 0}, U32Bytes(0), Bytes{1}, W16("PRKF_X"), W16("Fragment_0"),
                                                 U32Bytes(1), Bytes{1}, W16("PRKF_X"), W16("Fragment_1")}));
    r = k.ed->Apply(Op(R"({"op":"vmad-remove-fragment","form":"Test.esp:000800","index":0})"));
    CHECK(r.ok && HasWarning(r, "EPF3 still names"));
    // The file name alone: entries keep theirs.
    r = k.ed->Apply(Op(R"({"op":"vmad-set-fragment-file","form":"Test.esp:000800","file":"PRKF_Other"})"));
    CHECK(r.ok);
    CHECK(BytesOf(k.Out(), id, "VMAD") == Join({VmadHead(0), Bytes{2}, W16("PRKF_Other"), Bytes{1, 0}, U32Bytes(1), Bytes{1}, W16("PRKF_X"), W16("Fragment_1")}));
    // QUST: stage fragments by stage and log entry, alias entries and their scripts.
    Bytes qsec = Join({Bytes{2}, Bytes{0, 0}, W16("QF_Q"), Bytes{0, 0}});
    Bytes qust = Join({Sub("EDID", Str("Q")), Sub("VMAD", Join({VmadHead(1), ScriptBytes("QF_Q", 0, 0), qsec})), Sub("INDX", Bytes{10, 0, 0, 0}),
                       Sub("QSDT", Bytes{0}), Sub("INDX", Bytes{20, 0, 0, 0}), Sub("ANAM", U32Bytes(1)), Sub("ALST", U32Bytes(0)), Sub("ALID", Str("A0"))});
    Fixture q(OneRecord("QUST", qust));
    r = q.ed->Apply(Op(R"({"op":"vmad-add-fragment","form":"Test.esp:000800","stage":99,"fragment":"Fragment_9"})"));
    CHECK(!r.ok && r.code == "not_found");
    r = q.ed->Apply(Op(R"({"op":"vmad-add-fragment","form":"Test.esp:000800","stage":20,"log":1,"fragment":"Fragment_9"})"));
    CHECK(!r.ok && r.code == "not_found");
    r = q.ed->Apply(Op(R"({"op":"vmad-add-fragment","form":"Test.esp:000800","stage":10,"fragment":"Fragment_1"})"));
    CHECK(r.ok);
    r = q.ed->Apply(Op(R"({"op":"vmad-add-alias","form":"Test.esp:000800","alias":4})"));
    CHECK(!r.ok && r.code == "not_found");
    r = q.ed->Apply(Op(R"({"op":"vmad-add-alias","form":"Test.esp:000800","alias":0})"));
    CHECK(r.ok);
    r = q.ed->Apply(Op(R"({"op":"vmad-add-script","form":"Test.esp:000800","alias":0,"script":"AliasScript"})"));
    CHECK(r.ok);
    r = q.ed->Apply(Op(R"({"op":"vmad-add-property","form":"Test.esp:000800","alias":0,"script":"AliasScript","property":"Q","type":"Object","value":{"form":"Test.esp:000800","alias":0}})"));
    CHECK(r.ok);
    Bytes aliasObj = Join({Bytes{0, 0, 0, 0}, U32Bytes(0x01000800)});
    CHECK(BytesOf(q.Out(), id, "VMAD") ==
          Join({VmadHead(1), ScriptBytes("QF_Q", 0, 0), Bytes{2}, Bytes{1, 0}, W16("QF_Q"), U32Bytes(10), U32Bytes(0), Bytes{1}, W16("QF_Q"), W16("Fragment_1"),
                Bytes{1, 0}, aliasObj, Bytes{5, 0, 2, 0}, Bytes{1, 0}, ScriptBytes("AliasScript", 0, 1, PropBytes("Q", 1, aliasObj))}));
    r = q.ed->Apply(Op(R"({"op":"vmad-add-property","form":"Test.esp:000800","alias":0,"script":"AliasScript","property":"Q2","type":"Object","value":{"form":"Test.esp:000800","alias":9}})"));
    CHECK(!r.ok && r.code == "not_found");
    r = q.ed->Apply(Op(R"({"op":"vmad-remove-alias","form":"Test.esp:000800","alias":0})"));
    CHECK(r.ok);
    // SCEN: a phase fragment, checked against the phases (HNAM pairs).
    Bytes ssec = Join({Bytes{2, 0}, W16("SF_S"), Bytes{0, 0}});
    Fixture s(OneRecord("SCEN", Join({Sub("EDID", Str("S")), Sub("VMAD", Join({VmadHead(0), ssec})), Sub("FNAM", U32Bytes(0)), Sub("HNAM", Bytes{}),
                                      Sub("HNAM", Bytes{})})));
    r = s.ed->Apply(Op(R"({"op":"vmad-add-fragment","form":"Test.esp:000800","phase":1,"event":"OnStart","fragment":"Fragment_1"})"));
    CHECK(!r.ok && r.code == "not_found");
    r = s.ed->Apply(Op(R"({"op":"vmad-add-fragment","form":"Test.esp:000800","phase":0,"event":"OnCompletion","fragment":"Fragment_1"})"));
    CHECK(r.ok);
    CHECK(BytesOf(s.Out(), id, "VMAD") == Join({VmadHead(0), Bytes{2, 0}, W16("SF_S"), Bytes{1, 0}, Bytes{2}, U32Bytes(0), Bytes{1}, W16("SF_S"), W16("Fragment_1")}));
}

// Every VMAD of the plugins in SKQE_VMAD_PLUGINS (separated by ;, or @file with one per line) reads into the structure and writes back to its
// bytes. Off unless the variable is set.
void TestVmadCorpus() {
    char buf[4096];
    DWORD n = GetEnvironmentVariableA("SKQE_VMAD_PLUGINS", buf, sizeof(buf));
    if (!n || n >= sizeof(buf)) return;
    std::string list(buf, n);
    if (!list.empty() && list[0] == '@') {  // @file: one plugin path per line
        std::ifstream in(list.substr(1));
        list.clear();
        for (std::string line; std::getline(in, line);) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (!line.empty()) list += line + ";";
        }
    }
    size_t total = 0, same = 0, parseFail = 0, differ = 0;
    std::map<std::string, size_t> citcRule;  // per type: CITC agrees / disagrees with the conditions after it
    std::map<std::string, size_t> why;
    for (size_t start = 0; start < list.size();) {
        size_t end = list.find(';', start);
        if (end == std::string::npos) end = list.size();
        std::string p = list.substr(start, end - start);
        start = end + 1;
        std::string err;
        auto d = Document::Open(std::filesystem::path(p).wstring(), &err);
        if (!d) {
            printf("cannot open %s: %s\n", p.c_str(), err.c_str());
            continue;
        }
        std::function<void(const Node&)> walk = [&](const Node& node) {
            for (const NodePtr& c : node.children) {
                if (c->isGroup) {
                    walk(*c);
                    continue;
                }
                Bytes scratch;
                const uint8_t* body;
                size_t size;
                if (!Document::PlainBody(*c, &scratch, &body, &size)) continue;
                ParsedBody pb = ParseBody(body, size);
                {
                    // CITC against the conditions that follow it, and records with conditions but no CITC.
                    std::string rt = SigText(c->sig());
                    bool anyCitc = false, anyCtda = false;
                    for (size_t i = 0; i < pb.subs.size(); ++i) {
                        std::string sg = SigText(pb.subs[i].sig);
                        anyCtda = anyCtda || sg == "CTDA";
                        if (sg != "CITC" || pb.subs[i].size < 4) continue;
                        anyCitc = true;
                        const uint8_t* q = pb.subs[i].data;
                        uint32_t n = 0, v = static_cast<uint32_t>(q[0] | q[1] << 8 | q[2] << 16) | static_cast<uint32_t>(q[3]) << 24;
                        for (size_t j = i + 1; j < pb.subs.size(); ++j) {
                            std::string t = SigText(pb.subs[j].sig);
                            if (t != "CTDA" && t != "CIS1" && t != "CIS2") break;
                            n += t == "CTDA";
                        }
                        ++citcRule[rt + (n == v ? " agrees" : " disagrees") + (v == 0 ? " (0)" : "")];
                    }
                    if (anyCtda && !anyCitc && (rt == "FACT" || rt == "MUST" || rt == "SMBN" || rt == "SMEN" || rt == "SMQN")) {
                        ++citcRule[rt + " conditions without CITC"];
                    }
                }
                for (const SubView& s : pb.subs) {
                    if (SigText(s.sig) != "VMAD") continue;
                    ++total;
                    vmad::Vmad v;
                    std::string w;
                    std::string rt = SigText(c->sig());
                    if (!vmad::Parse(rt, s.data, s.size, &v, &w)) {
                        ++parseFail;
                        ++why[rt + ": " + w];
                    } else if (vmad::Write(v) != Bytes(s.data, s.data + s.size)) {
                        ++differ;
                    } else {
                        ++same;
                    }
                }
            }
        };
        walk(d->root());
    }
    printf("VMAD corpus: %zu VMADs, %zu write back the same, %zu not read, %zu differ\n", total, same, parseFail, differ);
    for (const auto& w : why) printf("  %zu %s\n", w.second, w.first.c_str());
    for (const auto& w : citcRule) printf("  CITC %s: %zu\n", w.first.c_str(), w.second);
    CHECK(differ == 0);
}

// A condition's enum and integer members read their input as every other value does: labels in any case, numbers as
// text, hex text; true / false is for a bool only.
void TestConditionKeyKinds() {
    const uint32_t id = 0x01000804;
    Bytes in = ConditionPlugin("INFO", Join({Sub("ENAM", Bytes(4, 0)), Sub("CTDA", Ctda(0, kOne, 72, 0x01000803, 0, 2, 0x00000014))}));
    const char* head = R"({"op":"set","form":"Test.esp:000804","field":"CTDA[0].)";
    auto op = [&](const std::string& tail) { return Op((std::string(head) + tail).c_str()); };
    Fixture f(in);
    OpResult r = f.ed->Apply(op(R"(run_on","value":"Subject"})"));
    CHECK(r.ok);
    CHECK(BytesOf(f.Out(), id, "CTDA") == Ctda(0, kOne, 72, 0x01000803, 0, 0, 0));
    r = f.ed->Apply(op(R"(run_on","value":"quest alias","param3":3})"));
    CHECK(r.ok);
    CHECK(BytesOf(f.Out(), id, "CTDA") == Ctda(0, kOne, 72, 0x01000803, 0, 5, 0, 3));
    r = f.ed->Apply(op(R"(run_on","value":"Reference","reference":"Skyrim.esm:000014"})"));
    CHECK(r.ok);
    CHECK(BytesOf(f.Out(), id, "CTDA") == Ctda(0, kOne, 72, 0x01000803, 0, 2, 0x14));
    // The number as text; a label that is none; true / false; a fraction.
    r = f.ed->Apply(op(R"(run_on","value":"0"})"));
    CHECK(r.ok && BytesOf(f.Out(), id, "CTDA") == Ctda(0, kOne, 72, 0x01000803, 0, 0, 0));
    Bytes before = f.Out();
    r = f.ed->Apply(op(R"(run_on","value":"Nobody"})"));
    CHECK(!r.ok && r.code == "bad_value" && r.message.find("Subject") != std::string::npos);
    r = f.ed->Apply(op(R"(run_on","value":true})"));
    CHECK(!r.ok && r.code == "bad_value");
    r = f.ed->Apply(op(R"(run_on","value":1.5})"));
    CHECK(!r.ok && r.code == "bad_value");
    r = f.ed->Apply(op(R"(type_flags","value":true})"));
    CHECK(!r.ok && r.code == "bad_value");
    r = f.ed->Apply(op(R"(type_flags","value":false})"));
    CHECK(!r.ok && r.code == "bad_value");
    CHECK(Same(f.Out(), before));
    // type_flags as text, decimal and hex.
    r = f.ed->Apply(op(R"(type_flags","value":"0x41"})"));
    CHECK(r.ok && BytesOf(f.Out(), id, "CTDA")[0] == 0x41);
    r = f.ed->Apply(op(R"(type_flags","value":"32"})"));
    CHECK(r.ok && BytesOf(f.Out(), id, "CTDA")[0] == 0x20);
}

// ---- the flag form reaches every op the editor knows ---------------------------------------------------------

// skqeedit.exe (next to this test exe) with `args`: its exit code and what it printed (stdout and stderr), -1 if it did not start.
int RunToolCapture(const std::wstring& args, std::string* text) {
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    const std::filesystem::path capture = TestTemp() / L"flagform_out.txt";
    std::wstring cmd = L"\"" + (std::filesystem::path(self).parent_path() / L"skqeedit.exe").wstring() + L"\" " + args;
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE out = CreateFileW(capture.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS, 0, nullptr);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = out;
    PROCESS_INFORMATION pi{};
    DWORD code = static_cast<DWORD>(-1);
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, INFINITE);
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    CloseHandle(out);
    std::ifstream in(capture, std::ios::binary);
    text->assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return static_cast<int>(code);
}

Bytes ReadAll(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void TestFlagFormEveryOp() {
    auto temp = TestTemp() / L"flagform";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    std::filesystem::create_directories(temp);
    auto q = [](const std::filesystem::path& p) { return L"\"" + p.wstring() + L"\""; };
    std::filesystem::create_directories(temp / L"acti");
    std::filesystem::create_directories(temp / L"quest");
    auto write = [&](const wchar_t* name, const Bytes& b) {
        std::ofstream o(temp / name, std::ios::binary);
        o.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
    };
    Bytes vm = Join({VmadHead(1), ScriptBytes("A", 0, 0)});
    write(L"acti/Test.esp", ConditionPlugin("ACTI", Join({Sub("EDID", Str("Act")), Sub("VMAD", vm)})));
    Bytes qust = Join({Sub("EDID", Str("Q2")), Sub("DNAM", Bytes(12, 0)), Sub("CTDA", Ctda(0, kOne, 72, 7)), Sub("NEXT", Bytes{})});
    write(L"quest/Test.esp", ConditionPlugin("QUST", qust));
    // Every name of the editor's list reaches the op (whatever the op then says about the arguments).
    CHECK(EditOpNames().size() > 60);
    for (const std::string& name : EditOpNames()) {
        std::string text;
        const int code = RunToolCapture(std::wstring(name.begin(), name.end()) + L" " + q(temp / L"acti/Test.esp") + L" --dry-run", &text);
        CHECK(code != -1);
        CHECK(text.find("unknown command") == std::string::npos);
        CHECK(text.find("unknown_op") == std::string::npos);
        if (text.find("unknown command") != std::string::npos || text.find("unknown_op") != std::string::npos)
            printf("  flag form of %s: %s\n", name.c_str(), text.c_str());
    }
    {  // a name that is not an op is still refused
        std::string text;
        CHECK(RunToolCapture(L"no-such-op " + q(temp / L"acti/Test.esp") + L" --dry-run", &text) == 2);
        CHECK(text.find("unknown command") != std::string::npos);
    }
    // vmad-add-script: flags against apply.
    {
        std::ofstream o(temp / L"ops1.json", std::ios::binary);
        o << R"([{"op":"vmad-add-script","form":"Test.esp:000804","script":"zz_Test","flags":"Inherited and edited locally"}])";
    }
    std::string text;
    int a = RunToolCapture(L"vmad-add-script " + q(temp / L"acti/Test.esp") + L" --form Test.esp:000804 --script zz_Test --flags \"Inherited and edited locally\" --out " + q(temp / L"F1.esp"), &text);
    int b = RunToolCapture(L"apply " + q(temp / L"acti/Test.esp") + L" --ops " + q(temp / L"ops1.json") + L" --out " + q(temp / L"A1.esp"), &text);
    CHECK(a == 0 && b == 0);
    if (a != 0 || b != 0) printf("  flags %d, apply %d: %s\n", a, b, text.c_str());
    CHECK(!ReadAll(temp / L"F1.esp").empty() && ReadAll(temp / L"F1.esp") == ReadAll(temp / L"A1.esp"));
    CHECK(ReadAll(temp / L"F1.esp") != ReadAll(temp / L"acti/Test.esp"));
    // add-condition: a nested object and a list given as JSON text after the flag.
    {
        std::ofstream o(temp / L"ops2.json", std::ios::binary);
        o << R"([{"op":"add-condition","form":"Test.esp:000804","list":{"after":"NEXT"},"condition":{"type_flags":0,"comp_value":1,"func_idx":72,"param1":"Test.esp:000803"}}])";
    }
    a = RunToolCapture(L"add-condition " + q(temp / L"quest/Test.esp") + L" --form Test.esp:000804 --list \"{\\\"after\\\":\\\"NEXT\\\"}\" --condition \"{\\\"type_flags\\\":0,\\\"comp_value\\\":1,\\\"func_idx\\\":72,\\\"param1\\\":\\\"Test.esp:000803\\\"}\" --out " + q(temp / L"F2.esp"), &text);
    b = RunToolCapture(L"apply " + q(temp / L"quest/Test.esp") + L" --ops " + q(temp / L"ops2.json") + L" --out " + q(temp / L"A2.esp"), &text);
    CHECK(a == 0 && b == 0);
    if (a != 0 || b != 0) printf("  flags %d, apply %d: %s\n", a, b, text.c_str());
    CHECK(!ReadAll(temp / L"F2.esp").empty() && ReadAll(temp / L"F2.esp") == ReadAll(temp / L"A2.esp"));
    CHECK(ReadAll(temp / L"F2.esp") != ReadAll(temp / L"quest/Test.esp"));
    std::filesystem::remove_all(temp, ec);
}

void RunVmadCtdaTests() {
    TestConditionKeyKinds();
    TestConditionAppends();
    TestConditionCounts();
    TestConditionFormTypes();
    TestCheckConditionTypes();
    TestConditionUseGlobal();
    TestConditionRunOn();
    TestAddConditionNested();
    TestAddConditionChecks();
    TestFlagFormEveryOp();
    TestVmadScripts();
    TestVmadProperties();
    TestVmadFragments();
    TestVmadCorpus();
}
