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

void RunVmadCtdaTests() {
    TestConditionAppends();
    TestConditionCounts();
}
