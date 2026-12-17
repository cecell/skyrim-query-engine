// An op never reads a value of the wrong type as 0, off or the default and reports itself done: it is refused with
// bad_op / bad_value and nothing changes. Numbers and true / false where they belong are taken as before.

// "" when the op was applied; else the code and message.
std::string Refusal(const Bytes& in, const std::string& op, bool* untouched = nullptr) {
    Fixture f(in);
    const OpResult r = f.ed->Apply(Op(op.c_str()));
    if (untouched) *untouched = f.Out() == in;
    return r.ok ? std::string() : r.code + ": " + r.message;
}

void TestWrongTypeRefused(const Bytes& in, const std::string& op, const std::string& wants) {
    bool untouched = false;
    const std::string got = Refusal(in, op, &untouched);
    const bool ok = got.find(wants) != std::string::npos && untouched;
    if (!ok) printf("  wrong type: %s -> \"%s\" (wants \"%s\")\n", op.c_str(), got.c_str(), wants.c_str());
    CHECK(ok);
}

void TestSetFlagsValues() {
    const Bytes in = FlagPlugin();
    const std::string head = R"({"op":"set-flags","form":"Test.esp:000802",)";
    const std::string tail = " is not a number of flag bits: ";
    for (const char* bad : {R"("Persistent")", R"("ESL")", R"("")", R"("0x400 Persistent")", R"("0x")", R"("12abc")", "true", "false",
                            "1.5", "null", "[1024]", R"("0x100000000")", "4294967296"}) {
        TestWrongTypeRefused(in, head + R"("set":)" + bad + "}", std::string("bad_op: set-flags: \"set\"") + tail);
        TestWrongTypeRefused(in, head + R"("clear":)" + bad + "}", std::string("bad_op: set-flags: \"clear\"") + tail);
    }
    CHECK(Refusal(in, head + R"("set":"Persistent"})") ==
          "bad_op: set-flags: \"set\" is not a number of flag bits: \"Persistent\" (give the bits as a number up to 32 bits, "
          "such as \"0x400\"; flag names are not taken)");
    TestWrongTypeRefused(in, head + R"("add":"0x400"})", "bad_op: set-flags needs \"set\" or \"clear\"");
    // As before: numbers, text that is a number (hex, decimal, trailing blank).
    for (const char* good : {"1024", "1024.0", R"("1024")", R"("0x400")", R"(" 0x400 ")", R"("0X400")"}) {
        Fixture f(in);
        const OpResult r = f.ed->Apply(Op((head + R"("set":)" + good + "}").c_str()));
        CHECK(r.ok && f.Out() != in);
    }
}

void TestOpValueTypes() {
    const Bytes in = FlagPlugin();
    const auto o = [](const char* body) { return std::string("{") + body + "}"; };
    const char* set = R"("op":"set","form":"Test.esp:000802","field":"DATA.value","value":30)";
    // yes/no keys.
    for (const char* bad : {"1", "0", R"("true")", R"("yes")"}) {
        TestWrongTypeRefused(in, o((std::string(set) + ",\"force\":" + bad).c_str()), "bad_op: set: \"force\" is true or false");
    }
    struct Case { const char* body; const char* wants; };
    const Case cases[] = {
        {R"("op":"rebuild-onam","deleted":1)", "\"deleted\" is true or false"},
        {R"("op":"refresh-header","onam":"false")", "\"onam\" is true or false"},
        {R"("op":"refresh-header","count":0)", "\"count\" is true or false"},
        {R"("op":"clean-masters","winners":"false")", "\"winners\" is true or false"},
        {R"("op":"delete-record","form":"Test.esp:000802","withChildren":"yes")", "\"withChildren\" is true or false"},
        {R"("op":"compact-light","esl":"yes")", "\"esl\" is true or false"},
        {R"("op":"add-master","name":"Skyrim.esm","at":true)", "\"at\" is text"},
        {R"("op":"add-master","name":"Skyrim.esm","fileSize":1)", "\"fileSize\" is true or false"},
        {R"("op":"finalize-navmesh","cell":"Test.esp:000802","split-tjunctions":true)", "\"split-tjunctions\" is text"},
        {R"("op":"drop-navmesh","navmesh":"Test.esp:000802","esl":1)", "\"esl\" is auto, yes or no"},
        {R"("op":"flip-triangle","form":"Test.esp:000802","triangle":0,"mode":true)", "\"mode\" is text"},
        // numbers
        {R"("op":"set","form":"Test.esp:000802","field":"DATA.value","value":30,"nth":true)", "\"nth\" is a whole number"},
        {R"("op":"remove-sub","form":"Test.esp:000802","sig":"DATA","occurrence":"0")", "\"occurrence\" is a whole number"},
        {R"("op":"set-form-version","form":"Test.esp:000802","version":true)", "\"version\" is a whole number"},
        {R"("op":"add-record","type":"WEAP","edid":"X","flags":true)", "\"flags\" is a whole number"},
        {R"("op":"add-record","type":"WEAP","edid":"X","grid":["a","b"])", "\"grid\" is [x, y], two whole numbers"},
        {R"("op":"add-record","type":"WEAP","edid":"X","objectId":"9zz")", "objectId is not a hex object ID"},
        {R"("op":"add-record","type":"WEAP","edid":"X","objectId":true)", "objectId is a number or hex text"},
        {R"("op":"add-record","type":"WEAP","edid":"X","subs":[{"sig":"DESC","value":"d","force":1}])", "a sub's \"force\" is true or false"},
        {R"("op":"add-condition","form":"Test.esp:000802","index":true)", "\"index\" is a whole number"},
        {R"("op":"move-condition","form":"Test.esp:000802","condition":true,"to":0)", "\"condition\" is a whole number"},
        {R"("op":"move-sub","form":"Test.esp:000802","sig":"DATA","occurrence":0,"to":true)", "\"to\" is a whole number"},
        {R"("op":"convert-text-utf8","codepage":true)", "\"codepage\" is a whole number"},
        {R"("op":"vmad-add-fragment","form":"Test.esp:000802","stage":true)", "\"stage\" is a whole number"},
    };
    for (const Case& c : cases) TestWrongTypeRefused(in, o(c.body), c.wants);
    // raw hex that is only partly hex.
    TestWrongTypeRefused(in, o(R"("op":"set","form":"Test.esp:000802","field":"DATA","raw":"-1")"), "raw needs hex digits");
    // As before: true / false and numbers where they belong, and null as not given.
    CHECK(Refusal(in, o(R"("op":"set","form":"Test.esp:000802","field":"DATA.value","value":30,"force":false,"nth":null)")).empty());
    CHECK(Refusal(in, o(R"("op":"set","form":"Test.esp:000802","field":"DATA.value","value":30,"force":true,"nth":0)")).empty());
    CHECK(Refusal(in, o(R"("op":"refresh-header","onam":false,"count":true)")).empty());
    CHECK(Refusal(in, o(R"("op":"set-form-version","form":"Test.esp:000802","version":44)")).empty());
    CHECK(Refusal(in, o(R"("op":"add-record","type":"WEAP","edid":"X","objectId":"000900","flags":1024)")).empty());
}

// A field's own value: set refuses what is no number of the field (as it did before this change).
void TestSetNumberValues() {
    const Bytes in = FlagPlugin();
    for (const char* bad : {"true", R"("abc")", R"("12abc")", R"("")", "null", "1.5"}) {
        const std::string op = std::string(R"({"op":"set","form":"Test.esp:000802","field":"DATA.value","value":)") + bad + "}";
        TestWrongTypeRefused(in, op, "bad_value");
    }
}

void RunWrongTypeTests() {
    TestSetFlagsValues();
    TestOpValueTypes();
    TestSetNumberValues();
}
