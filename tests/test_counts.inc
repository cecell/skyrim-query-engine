// Tests of the count fields: included by test_edit.cpp inside its namespace.

// A union that picks its arm by the value it holds (SCEN SNAM: a start phase that fits 16 bits, else a float): a write the
// catalogue then reads as the other arm is refused, whether the number comes as a number or as text.
void TestSelfSelectingUnionWrite() {
    const uint32_t id = 0x01000800;
    Bytes body = Join({Sub("EDID", Str("S")), Sub("ANAM", Bytes{0, 0}), Sub("SNAM", U32Bytes(7))});
    Bytes in = OneRecord("SCEN", body);
    for (const char* v : {"1431655765", "\"0x55555555\"", "\"1431655765\"", "70000", "\"0x10000\"", "4294967295", "\"0xFFFFFFFF\""}) {
        Fixture f(in);
        std::string text = std::string(R"({"op":"set","form":"Test.esp:000800","field":"SNAM[0]","value":)") + v + "}";
        OpResult r = f.ed->Apply(Op(text.c_str()));
        if (r.ok || r.code != "readback") printf("  SNAM %s: ok=%d %s %s\n", v, r.ok ? 1 : 0, r.code.c_str(), r.message.c_str());
        CHECK(!r.ok && r.code == "readback");
        CHECK(Same(f.Out(), in));
    }
    for (const char* v : {"65535", "\"0xFFFF\"", "\"12\""}) {
        Fixture f(in);
        std::string text = std::string(R"({"op":"set","form":"Test.esp:000800","field":"SNAM[0]","value":)") + v + "}";
        OpResult r = f.ed->Apply(Op(text.c_str()));
        CHECK(r.ok);
        CHECK(NumOf(f.Out(), id, "SNAM") == (std::string(v) == "\"12\"" ? 12 : 65535));
    }
}

void RunCountTests() {
    TestSelfSelectingUnionWrite();
}
