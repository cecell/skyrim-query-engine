// Tests of the catalog-engine branch: the pattern language's packed integers, record-context selectors, case
// ranges, bool32, uint64 and display transforms. Included by test_edit.cpp inside its namespace.

std::shared_ptr<const Pattern> PatternOf(const char* json) {
    Value v;
    std::string err;
    if (!ParseJson(json, &v, &err)) return nullptr;
    return CompilePattern(v);
}

// Whether a pattern is refused when compiled.
bool Refused(const char* json) {
    try {
        PatternOf(json);
    } catch (const PatternError&) {
        return true;
    }
    return false;
}

std::string DecodeJson(const Pattern& p, const Bytes& in, const DecodeContext& ctx = DecodeContext()) {
    try {
        return ListJson(DecodeSubrecord(p, in.data(), in.size(), ctx));
    } catch (const PatternError& e) {
        return std::string("error: ") + e.what();
    }
}

// Capture, then encode back: the same bytes.
bool RoundTrips(const Pattern& p, const Bytes& in, const DecodeContext& ctx = DecodeContext()) {
    const FormIdCanon canon = [](uint32_t) { return true; };
    const std::function<bool(int64_t, uint32_t*)> formKey = [](int64_t k, uint32_t* s) {
        *s = static_cast<uint32_t>(k);
        return true;
    };
    FieldCapture cap;
    Value v = CaptureSubrecord(p, in.data(), in.size(), ctx, canon, &cap);
    Bytes out;
    std::string err;
    std::optional<uint32_t> size;
    if (cap.hasSize) size = cap.size;
    if (!EncodeSubrecord(p, v, ctx, cap.events, formKey, size, &out, &err)) return false;
    out.insert(out.end(), cap.tail.begin(), cap.tail.end());
    return out == in;
}

// Named bit ranges of one integer.
void TestPackedMembers() {
    auto p = PatternOf(R"([{"t":"uint8","id":"a"},{"t":"packed","size":"uint8","do":[{"id":"phase_length","bits":"0-5"},
        {"id":"secunda","bits":6,"t":"bool"},{"id":"masser","bits":"7","t":"bool"}]}])");
    CHECK(p != nullptr);
    if (!p) return;
    CHECK(DecodeJson(*p, {5, 0x8A}) == R"({"a":5,"phase_length":10,"secunda":false,"masser":true})");
    CHECK(DecodeJson(*p, {5, 0x7F}) == R"({"a":5,"phase_length":63,"secunda":true,"masser":false})");
    CHECK(RoundTrips(*p, {5, 0x8A}));
    // Its own id: the members sit under it.
    auto q = PatternOf(R"([{"t":"packed","size":"uint32","id":"rank_word","do":[{"id":"rank","bits":"0-30"},{"id":"secret","bits":31,"t":"bool"}]},
        {"t":"uint8","id":"after"}])");
    CHECK(DecodeJson(*q, {3, 0, 0, 0x80, 9}) == R"({"rank_word":{"rank":3,"secret":true},"after":9})");
    // A signed member, and bits no member names (kept on a rebuild).
    auto r = PatternOf(R"({"t":"packed","size":"uint16","do":[{"id":"lo","bits":"0-3","t":"int"},{"id":"hi","bits":"12-15"}]})");
    CHECK(DecodeJson(*r, {0x0F, 0x30}) == R"({"lo":-1,"hi":3})");
    CHECK(RoundTrips(*r, {0x0F, 0x30}));
    CHECK(RoundTrips(*r, {0xFF, 0x3A}));  // bits 4-11 named by no member
    // Trace: one leaf per member, each covering the whole integer.
    std::vector<TraceLeaf> leaves;
    Bytes in{5, 0x8A};
    TraceSubrecord(*p, in.data(), in.size(), DecodeContext(), &leaves);
    CHECK(leaves.size() == 4);
    if (leaves.size() == 4) {
        CHECK(leaves[1].path == "phase_length" && leaves[1].offset == 1 && leaves[1].size == 1);
        CHECK(leaves[3].path == "masser" && leaves[3].offset == 1 && LeafTypeName(*leaves[3].pattern) == "packed_bool");
        // An edit of one member keeps the others' bits.
        Bytes enc;
        std::string err;
        CHECK(EncodeLeaf(*leaves[2].pattern, Value::Bool(true), in.data() + 1, 1, false, &enc, &err) && enc == Bytes{0xCA});
        CHECK(EncodeLeaf(*leaves[1].pattern, Value::Int(3), in.data() + 1, 1, false, &enc, &err) && enc == Bytes{0x83});
        CHECK(!EncodeLeaf(*leaves[1].pattern, Value::Int(64), in.data() + 1, 1, false, &enc, &err));  // 6 bits
        CHECK(!EncodeLeaf(*leaves[1].pattern, Value::Int(-1), in.data() + 1, 1, false, &enc, &err));
    }
    std::vector<TraceLeaf> rl;
    Bytes rin{0x0F, 0x30};
    TraceSubrecord(*r, rin.data(), rin.size(), DecodeContext(), &rl);
    if (rl.size() == 2) {
        Bytes enc;
        std::string err;
        CHECK(EncodeLeaf(*rl[0].pattern, Value::Int(-8), rin.data(), 2, false, &enc, &err) && enc == (Bytes{0x08, 0x30}));
        CHECK(!EncodeLeaf(*rl[0].pattern, Value::Int(8), rin.data(), 2, false, &enc, &err));
    }
    // Shapes: spliced members are the structure's own fields.
    Shape s = ShapeOf(*p);
    CHECK(s.kind == Shape::Kind::Map && s.fields.size() == 4 && s.fields[3].first == "masser" &&
          s.fields[3].second.kind == Shape::Kind::Bool);
    Shape sq = ShapeOf(*q);
    CHECK(sq.fields.size() == 2 && sq.fields[0].second.kind == Shape::Kind::Map && sq.fields[0].second.fields.size() == 2);
    // Members can be bound and read by later nodes.
    auto b = PatternOf(R"([{"t":"packed","size":"uint16","do":[{"id":"count","bits":"0-13","as":"n"},{"id":"more","bits":14,"t":"bool"}]},
        {"t":"repeat","n":"$n","id":"items","do":"uint8"}])");
    CHECK(DecodeJson(*b, {2, 0x40, 7, 8}) == R"({"count":2,"more":true,"items":[7,8]})");
    CHECK(RoundTrips(*b, {2, 0x40, 7, 8}));
    // Shapes the compiler refuses.
    CHECK(Refused(R"({"t":"packed","size":"uint8","do":[{"id":"a","bits":"0-3"},{"id":"b","bits":"3-4"}]})"));  // overlap
    CHECK(Refused(R"({"t":"packed","size":"uint8","do":[{"id":"a","bits":"4-8"}]})"));                       // outside
    CHECK(Refused(R"({"t":"packed","size":"uint8","do":[{"id":"a","bits":"0-1","t":"bool"}]})"));            // 2-bit bool
    CHECK(Refused(R"({"t":"packed","size":"uint8","do":[{"bits":"0-1"}]})"));                                // no id
    CHECK(Refused(R"({"t":"packed","size":"uint8","do":[{"id":"a","bits":"x"}]})"));
}

// Union arms chosen by where the subrecord sits in its record ($@PREV, $@LAST:A,B), and case ranges.
void TestRecordContextSelectors() {
    auto snam = PatternOf(R"({"t":"union","on":"$@LAST:ANAM,ENAM","cases":{"ENAM":"float32"},"default":"uint32"})");
    auto prev = PatternOf(R"({"t":"union","on":"$@PREV","cases":{"BNAM":"bool32"},"default":"zstring"})");
    CHECK(snam && prev);
    if (!snam || !prev) return;
    RecordContext rc("SCEN", 44, false);
    Bytes phase = U32Bytes(70);  // a start phase >= 62: a peek of the value would call it a float
    Bytes secs = F32Bytes(2.5f);
    std::vector<std::pair<const char*, Bytes>> subs = {{"EDID", Str("S")}, {"ANAM", {2, 0}}, {"INAM", U32Bytes(1)},
                                                       {"SNAM", phase}, {"ENAM", U32Bytes(71)}, {"SNAM", secs},
                                                       {"ANAM", {}}, {"ANAM", {0, 0}}, {"SNAM", U32Bytes(0)}};
    std::vector<std::string> got;
    for (const auto& s : subs) {
        const DecodeContext& ctx = rc.Next(s.first, s.second.data(), s.second.size());
        if (std::string(s.first) == "SNAM") got.push_back(DecodeJson(*snam, s.second, ctx));
    }
    CHECK(got == (std::vector<std::string>{"70", "2.5", "0"}));
    CHECK(rc.ctx().prior == "EDIDANAMINAMSNAMENAMSNAMANAMANAM");
    // $@PREV: the signature right before.
    RecordContext pc("PACK", 44, false);
    pc.Next("EDID", nullptr, 0);
    pc.Next("BNAM", nullptr, 0);
    CHECK(DecodeJson(*prev, {1, 0, 0, 0}, pc.Next("PNAM", nullptr, 0)) == "true");
    CHECK(DecodeJson(*prev, Str("Travel"), pc.Next("PNAM", nullptr, 0)) == R"("Travel")");
    CHECK(RoundTrips(*snam, phase, DecodeContext()));
    // An encoder learns a subrecord's bytes only after encoding it: Begin / Seen give the same context as Next.
    RecordContext a("PERK", 44, false), b("PERK", 44, false);
    Bytes epft{4};
    a.Next("PRKE", nullptr, 0);
    b.Begin("PRKE");
    b.Seen(nullptr, 0);
    a.Next("EPFT", epft.data(), 1);
    b.Begin("EPFT");
    b.Seen(epft.data(), 1);
    const DecodeContext& ca = a.Next("EPFD", nullptr, 0);
    const DecodeContext& cb = b.Begin("EPFD");
    CHECK(ca.epft == cb.epft && ca.epft == 4 && ca.prior == cb.prior && ca.prior == "PRKEEPFT");
    // Case ranges: "lo..hi", after the exact keys and before the default.
    auto fv = PatternOf(R"({"t":"union","on":"$@FormVersion","cases":{"0..37":"bytes","38":"uint8","39..39":"uint16"},"default":"uint32"})");
    DecodeContext ctx;
    ctx.formVersion = 20;
    CHECK(DecodeJson(*fv, {1, 2, 3, 4}, ctx) == R"("01020304")");
    ctx.formVersion = 38;
    CHECK(DecodeJson(*fv, {1, 2, 3, 4}, ctx) == "1");
    ctx.formVersion = 39;
    CHECK(DecodeJson(*fv, {1, 2, 3, 4}, ctx) == "513");
    ctx.formVersion = 44;
    CHECK(DecodeJson(*fv, {1, 2, 3, 4}, ctx) == "67305985");
    CHECK(RoundTrips(*fv, {1, 2, 3, 4}, ctx));
    // A read-ahead union with a range: the encoder still finds the arm its bytes pick.
    auto pk = PatternOf(R"({"t":"union","on":"$_peek_u8","cases":{"0..9":["uint8","uint8"]},"default":"uint16"})");
    CHECK(DecodeJson(*pk, {3, 4}) == "[3,4]" && DecodeJson(*pk, {30, 4}) == "1054");
    CHECK(RoundTrips(*pk, {3, 4}) && RoundTrips(*pk, {30, 4}));
    CHECK(Refused(R"({"t":"union","on":"$x","cases":{"5..1":"uint8"}})"));
    CHECK(Refused(R"({"t":"union","on":"$x","cases":{"a..b":"uint8"}})"));
}

// A 4-byte bool (0 false, 1 true, any other value the number it is) and a uint64 (decimal text).
void TestBool32AndUint64() {
    auto b = PatternOf(R"({"t":"bool32"})");
    CHECK(DecodeJson(*b, {0, 0, 0, 0}) == "false" && DecodeJson(*b, {1, 0, 0, 0}) == "true" && DecodeJson(*b, {0, 0, 0, 2}) == "33554432");
    CHECK(RoundTrips(*b, {1, 0, 0, 0}) && RoundTrips(*b, {0, 0, 0, 2}));  // 2: kept as stored
    Bytes enc;
    std::string err;
    CHECK(EncodeLeaf(*b, Value::Bool(true), nullptr, 0, false, &enc, &err) && enc == (Bytes{1, 0, 0, 0}));
    CHECK(ShapeOf(*b).kind == Shape::Kind::Bool && LeafTypeName(*b) == "bool32");
    auto u = PatternOf(R"({"t":"uint64","id":"master_size"})");
    CHECK(DecodeJson(*u, {0x00, 0x10, 0, 0, 1, 0, 0, 0}) == R"("4294971392")");
    CHECK(DecodeJson(*u, Bytes(8, 0xFF)) == R"("18446744073709551615")");  // beyond int64: decimal text
    CHECK(RoundTrips(*u, Bytes(8, 0xFF)) && RoundTrips(*u, {1, 2, 3, 4, 5, 6, 7, 8}));
    CHECK(EncodeLeaf(*u, Value::Str("18446744073709551615"), nullptr, 0, false, &enc, &err) && enc == Bytes(8, 0xFF));
    CHECK(!EncodeLeaf(*u, Value::Int(-1), nullptr, 0, false, &enc, &err));
    CHECK(ShapeOf(*u).kind == Shape::Kind::Uint64);
}

// Display transforms: the value as stored unless display is asked for.
void TestDisplayTransforms() {
    auto p = PatternOf(R"([{"t":"float32","id":"r","disp":"x255"},{"t":"float32","id":"period","disp":"1/x"},
        {"t":"uint8","id":"dir","disp":"x360 /255"},{"t":"float32","id":"x","disp":"x2 if:type=1,3"},{"t":"uint32","id":"type"}])");
    CHECK(p != nullptr);
    if (!p) return;
    Bytes in = Join({F32Bytes(0.5f), F32Bytes(4.0f), Bytes{51}, F32Bytes(1.5f), U32Bytes(3)});
    CHECK(DecodeJson(*p, in) == R"({"r":0.5,"period":4.0,"dir":51,"x":1.5,"type":3})");
    DecodeContext shown;
    shown.display = true;
    CHECK(DecodeJson(*p, in, shown) == R"({"r":127.5,"period":0.25,"dir":72.0,"x":3.0,"type":3})");
    Bytes other = Join({F32Bytes(0.0f), F32Bytes(0.0f), Bytes{0}, F32Bytes(1.5f), U32Bytes(2)});
    CHECK(DecodeJson(*p, other, shown) == R"({"r":0.0,"period":0.0,"dir":0.0,"x":1.5,"type":2})");  // 1/0 stays 0; type 2: as stored
    // The transform is in the shape (build-db's st_columns.disp_transform) and does not change a rebuild.
    Shape s = ShapeOf(*p);
    CHECK(s.fields.size() == 5 && s.fields[0].second.disp == "x255" && s.fields[3].second.disp == "x2 if:type=1,3" &&
          s.fields[4].second.disp.empty());
    CHECK(RoundTrips(*p, in));
    Value out;
    CHECK(ApplyDisplay("+46", Value::Int(4), nullptr, &out) && ListJson(out) == "50.0");
    CHECK(!ApplyDisplay("x2 if:type=1", Value::Int(4), [](const std::string&) { return nullptr; }, &out) && ListJson(out) == "4");
    std::string why;
    CHECK(ValidDisplay("x0.999 /255 +0.001", &why) && !ValidDisplay("y2", &why) && !ValidDisplay("/0", &why) &&
          !ValidDisplay("if:type=1 x2", &why) && !ValidDisplay("", &why));
    CHECK(Refused(R"({"t":"uint8","disp":"*2"})"));
    // A packed member's transform.
    auto m = PatternOf(R"({"t":"packed","size":"uint8","do":[{"id":"radius","bits":"3-5","disp":"x2"}]})");
    CHECK(DecodeJson(*m, {0x18}, shown) == R"({"radius":6.0})" && DecodeJson(*m, {0x18}) == R"({"radius":3})");
}

void RunCatalogEngineTests() {
    TestPackedMembers();
    TestRecordContextSelectors();
    TestBool32AndUint64();
    TestDisplayTransforms();
}
