// Tests of the fixes for review 313 (catalog-engine). Included by test_edit.cpp inside its namespace, after
// test_catalog_engine.inc.

// H1: every byte is in the decoded value: a packed integer's bits no member names, a bool32 other than 0 / 1.
void TestReviewHiddenBits() {
    auto inam = PatternOf(R"({"t":"packed","size":"uint32","do":[{"id":"action_index","bits":"0-29"}]})");
    CHECK(DecodeJson(*inam, {5, 0, 0, 0}) == R"({"action_index":5})");  // nothing hidden: as before
    CHECK(DecodeJson(*inam, {5, 0, 0, 0xC0}) == R"({"action_index":5,"_unnamed_bits":3221225472})");
    CHECK(DecodeJson(*inam, {5, 0, 0, 0xC0}) != DecodeJson(*inam, {5, 0, 0, 0}));
    CHECK(RoundTrips(*inam, {5, 0, 0, 0xC0}) && RoundTrips(*inam, {5, 0, 0, 0}));
    // The value alone gives the bytes back (a rebuild from database cells), and a member edit keeps the bits.
    Bytes enc;
    std::string err;
    Value v;
    ParseJson(R"({"action_index":5,"_unnamed_bits":3221225472})", &v, &err);
    CHECK(EncodeLeaf(*inam, v, nullptr, 0, false, &enc, &err) && enc == (Bytes{5, 0, 0, 0xC0}));
    ParseJson(R"({"action_index":5,"_unnamed_bits":1})", &v, &err);
    CHECK(!EncodeLeaf(*inam, v, nullptr, 0, false, &enc, &err));  // bit 0 is a member's
    ParseJson(R"({"action_index":5,"_unnamed_bits":null})", &v, &err);
    CHECK(EncodeLeaf(*inam, v, nullptr, 0, false, &enc, &err) && enc == (Bytes{5, 0, 0, 0}));
    Shape s = ShapeOf(*inam);
    CHECK(s.fields.size() == 2 && s.fields[1].first == "_unnamed_bits" && s.fields[1].second.kind == Shape::Kind::Int);
    // Spliced into a structure: the bits sit beside the members; a later unnamed item keeps its "_n" name.
    auto sp = PatternOf(R"([{"t":"packed","size":"uint8","do":[{"id":"a","bits":"0-3"}]},"uint8"])");
    CHECK(DecodeJson(*sp, {0x31, 9}) == R"({"a":1,"_unnamed_bits":48,"_1":9})");
    CHECK(DecodeJson(*sp, {0x01, 9}) == R"({"a":1,"_1":9})");
    CHECK(RoundTrips(*sp, {0x31, 9}));
    Shape ss = ShapeOf(*sp);
    CHECK(ss.fields.size() == 3 && ss.fields[1].first == "_unnamed_bits" && ss.fields[2].first == "_1");
    CHECK(Refused(R"([{"t":"packed","size":"uint8","do":[{"id":"a","bits":"0-3"}]},{"t":"packed","size":"uint8","do":[{"id":"b","bits":"0"}]}])"));
    // bool32: 2 is no longer "true", so it differs from 1.
    auto b = PatternOf(R"({"t":"bool32"})");
    CHECK(DecodeJson(*b, {2, 0, 0, 0}) == "2" && DecodeJson(*b, {2, 0, 0, 0}) != DecodeJson(*b, {1, 0, 0, 0}));
    CHECK(EncodeLeaf(*b, Value::Int(2), nullptr, 0, false, &enc, &err) && enc == (Bytes{2, 0, 0, 0}));
    CHECK(RoundTrips(*b, {0xFF, 0xFF, 0xFF, 0xFF}));
}

// H3 / M5: uint64 as decimal text (one type, every bit), and strict input.
void TestReviewUint64() {
    auto u = PatternOf(R"({"t":"uint64"})");
    CHECK(DecodeJson(*u, {0, 0, 0, 0, 0, 0, 0, 0x80}) == R"("9223372036854775808")");
    CHECK(DecodeJson(*u, {0, 0, 0, 0, 0, 0, 0, 0}) == R"("0")");
    Bytes enc;
    std::string err;
    auto put = [&](const Value& in) { return EncodeLeaf(*u, in, nullptr, 0, false, &enc, &err); };
    CHECK(put(Value::Str("9223372036854775808")) && enc == (Bytes{0, 0, 0, 0, 0, 0, 0, 0x80}));
    CHECK(put(Value::Str("010")) && enc == (Bytes{10, 0, 0, 0, 0, 0, 0, 0}));  // decimal, not octal
    CHECK(put(Value::Str("0x10")) && enc == (Bytes{16, 0, 0, 0, 0, 0, 0, 0}));
    CHECK(!put(Value::Str(" -1")) && !put(Value::Str("-1")) && !put(Value::Str("+1")) && !put(Value::Str("")));
    CHECK(!put(Value::Str("18446744073709551616")));  // 2^64
    CHECK(put(Value::Float(5.0)) && enc == (Bytes{5, 0, 0, 0, 0, 0, 0, 0}));
    CHECK(!put(Value::Float(1.8446744073709552e19)) && err.find("as text") != std::string::npos);
    CHECK(!put(Value::Float(1.5)));
}

// M4 and the lows of the engine: conditions test stored values, rounding, ranges, $@LAST lists.
void TestReviewDisplayAndShapes() {
    auto p = PatternOf(R"([{"t":"uint8","id":"type","disp":"x10"},{"t":"float32","id":"x","disp":"x2 if:type=1"}])");
    DecodeContext shown;
    shown.display = true;
    CHECK(DecodeJson(*p, Join({Bytes{1}, F32Bytes(1.5f)}), shown) == R"({"type":10.0,"x":3.0})");
    CHECK(DecodeJson(*p, Join({Bytes{2}, F32Bytes(1.5f)}), shown) == R"({"type":20.0,"x":1.5})");
    // 1/x of a large number is not 0.
    auto f = PatternOf(R"({"t":"float32","disp":"1/x"})");
    CHECK(DecodeJson(*f, F32Bytes(1e7f), shown) == "1e-07" || DecodeJson(*f, F32Bytes(1e7f), shown) == "1e-7" ||
          DecodeJson(*f, F32Bytes(1e7f), shown).find("e-") != std::string::npos);
    CHECK(Refused(R"({"t":"union","on":"$x","cases":{"0..10":"uint8","5..20":"uint16"}})"));
    CHECK(Refused(R"({"t":"union","on":"$@LAST:ANAM, ENAM","cases":{"ANAM":"uint8"}})"));
    CHECK(!Refused(R"({"t":"union","on":"$@LAST:ANAM,ENAM","cases":{"ANAM":"uint8"},"default":"uint8"})"));
    // An enum's aliases: earlier names taken as input, never shown.
    auto e = PatternOf(R"({"t":"enum_uint8","enum":{"0":"Added locally","1":"Inherited and edited locally"},"aliases":{"Local":0,"Inherited":1}})");
    Bytes enc;
    std::string err;
    CHECK(EncodeLeaf(*e, Value::Str("inherited"), nullptr, 0, false, &enc, &err) && enc == Bytes{1});
    CHECK(DecodeJson(*e, {0}) == R"("Added locally")");
}

// The 1-byte bool, like bool32: a byte other than 0 / 1 shows its number, so ITM, conflicts and diff see it.
// A master PERK with DATA playable = 1 and an override with playable = 2 are not identical.
void TestReviewBool8() {
    auto b = PatternOf(R"({"t":"bool"})");
    CHECK(DecodeJson(*b, {0}) == "false" && DecodeJson(*b, {1}) == "true" && DecodeJson(*b, {2}) == "2");
    CHECK(RoundTrips(*b, {2}) && RoundTrips(*b, {0xFF}));
    Bytes enc;
    std::string err;
    CHECK(EncodeLeaf(*b, Value::Int(2), nullptr, 0, false, &enc, &err) && enc == Bytes{2});
    CHECK(EncodeLeaf(*b, Value::Bool(true), nullptr, 0, false, &enc, &err) && enc == Bytes{1});
    CHECK(!EncodeLeaf(*b, Value::Int(256), nullptr, 0, false, &enc, &err));
    auto dir = TestTemp() / L"bool8_data";
    std::filesystem::create_directories(dir);
    auto perk = [](uint8_t playable) { return Rec("PERK", 0, 0x800, Join({Sub("EDID", Str("P1")), Sub("DATA", Bytes{0, 0, 1, playable, 0})})); };
    Bytes master = Join({CleanTes4(1, {}), Group(Label("PERK"), 0, perk(1))});
    WriteFileBytes(dir / L"Skyrim.esm", WithTrueCount(master));
    Bytes over = Join({CleanTes4(0, {"Skyrim.esm"}), Group(Label("PERK"), 0, perk(2))});
    CHECK(DetectedItms(over, dir).empty());
    Bytes same = Join({CleanTes4(0, {"Skyrim.esm"}), Group(Label("PERK"), 0, perk(1))});
    CHECK(DetectedItms(same, dir) == std::set<uint32_t>({0x800}));  // the identical copy still is one
    Fixture f(over);
    OpResult r = f.ed->Apply(Op(CleanOp("clean-itm", dir).c_str()));
    CHECK(r.ok && r.counts["itm_removed"] == 0 && Same(f.Out(), over));
    // Two copies' values (what conflicts and diff compare) differ.
    CHECK(DecodedJson(over, 0x800, "DATA") != DecodedJson(same, 0x800, "DATA"));
}

void RunReview313Tests() {
    TestReviewBool8();
    TestReviewHiddenBits();
    TestReviewUint64();
    TestReviewDisplayAndShapes();
}
