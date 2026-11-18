// Tests of the catalog-engine branch's catalogue changes (data/patterns.json): fields read with the new pattern
// features. Included by test_edit.cpp inside its namespace, after test_catalog_engine.inc.

// A plugin with one record of `type` and these subrecords, Test.esp:000800.
Bytes OneOf(const char* type, std::initializer_list<std::pair<const char*, Bytes>> subs, uint16_t formVersion = 44) {
    Bytes body;
    for (const auto& s : subs) body = Join({body, Sub(s.first, s.second)});
    return Join({Tes4WithSkyrim(), Group(Label(type), 0, Rec(type, 0, 0x01000800, body, formVersion))});
}

// The decoded fields of Test.esp:000800 as JSON, one string per occurrence of `sig`.
std::vector<std::string> FieldsJson(const Bytes& file, const char* sig) {
    std::vector<std::string> out;
    std::string err;
    auto p = Plugin::FromMemory(file.data(), file.size(), "Test.esp", g_catalog, &err);
    const Record* r = p ? p->Find(0x01000800) : nullptr;
    if (!r) return out;
    for (const auto& f : p->Fields(*r))
        if (f.sig == sig) out.push_back((f.decoded ? "" : "undecoded ") + ListJson(f.value));
    return out;
}

std::string FieldJson(const Bytes& file, const char* sig) {
    auto v = FieldsJson(file, sig);
    return v.empty() ? "" : v[0];
}

// Packed integers: CLMT moons, QUST.ALCA, RELA rank word, REFR.XRMR, IMAD dof flags, SNDR rumble nibbles.
void TestPackedFields() {
    Bytes clmt = OneOf("CLMT", {{"EDID", Str("C")}, {"TNAM", Bytes{33, 60, 96, 123, 50, 0x43}}});
    CHECK(FieldJson(clmt, "TNAM") ==
          R"({"sunrise_begin":33,"sunrise_end":60,"sunset_begin":96,"sunset_end":123,"volatility":50,"phase_len":3,"secunda":true,"masser":false})");
    {
        // An edit of one member changes only its bit (Masser is 0x80).
        Fixture f(clmt);
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"TNAM.masser","value":true})"));
        CHECK(r.ok);
        CHECK(BytesOf(f.Out(), 0x01000800, "TNAM") == (Bytes{33, 60, 96, 123, 50, 0xC3}));
        r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"TNAM.phase_len","value":64})"));
        CHECK(!r.ok);  // 6 bits
    }
    CHECK(FieldJson(OneOf("QUST", {{"EDID", Str("Q")}, {"ALCA", Bytes{5, 0, 0, 0x80}}}), "ALCA") == R"({"alias":5,"create":1})");
    CHECK(FieldJson(OneOf("QUST", {{"EDID", Str("Q")}, {"ALCA", Bytes{0xFF, 0xFF, 0xFF, 0xFF}}}), "ALCA") == R"({"alias":2147483647,"create":1})");
    Bytes rela = Join({U32Bytes(0), U32Bytes(0), Bytes{3, 0, 0, 0x80}, U32Bytes(0)});
    CHECK(FieldJson(OneOf("RELA", {{"DATA", rela}}), "DATA") == R"({"parent":null,"child":null,"rank":3,"secret":true,"association_type":null})");
    CHECK(FieldJson(OneOf("REFR", {{"NAME", U32Bytes(0)}, {"XRMR", Bytes{2, 0x40, 1, 0}}}), "XRMR") ==
          R"({"linked_rooms_count":2,"inam_follows":true,"lnam_follows":false,"unknown":1,"unused":"00"})");
    Bytes imad(244, 0);
    imad[225] = 0x1D;  // dof_flags: mode 1, No Sky, radius 3
    std::string j = FieldJson(OneOf("IMAD", {{"DNAM", imad}}), "DNAM");
    CHECK(j.find(R"("dof_flags":{"mode":1,"no_sky":true,"blur_radius":3})") != std::string::npos);
    CHECK(FieldJson(OneOf("SNDR", {{"LNAM", Bytes{0, 8, 0, 0x5A}}}), "LNAM") ==
          R"({"unknown1":"00","looping":"Loop","unknown2":"00","rumble_send_small":10,"rumble_send_big":5})");
}

void RunCatalogEngineDataTests() {
    TestPackedFields();
}
