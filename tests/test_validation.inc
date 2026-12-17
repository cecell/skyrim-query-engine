#include <chrono>
#include <cmath>

// The validation layer of skqe-w check: the expression language, rule placement on the catalog, one failing and
// one passing input per rule kind (with the shipped rules), the code rules, filters, and a light master's targets.

namespace validation_tests {

RuleSet& ShippedRules() {
    static RuleSet rules;
    static bool loaded = false;
    if (!loaded) {
        std::ifstream f(skqe::platform::FsPath(g_testDataDir + L"validation_rules.csv"), std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        std::string err;
        CHECK(rules.Load(text, &err));
        rules.Bind(g_catalog);
        loaded = true;
    }
    return rules;
}

// The plugin checked with only the rules in `only` (all severities).
CheckReport Validate(const Bytes& file, std::vector<std::string> only, const char* name = "Test.esp", const std::wstring& data = L"") {
    CheckOptions o;
    o.data = data;
    o.validation.rules = &ShippedRules();
    o.validation.lowest = 2;
    o.validation.only = std::move(only);
    return CheckBytes(file.data(), file.size(), name, g_data, o);
}

size_t Rule(const CheckReport& r, const char* id) { return CountCode(r, id); }

bool Eval(const char* expr, double v) {
    bool ok = false;
    std::string why = EvaluateForTest(expr, v, &ok);
    if (!why.empty()) printf("  eval %s: %s\n", expr, why.c_str());
    return why.empty() && ok;
}

void TestExpressions() {
    // Chained comparisons, sets, Python precedence of & against ==, ~, ternaries, None, floats, int(), // and %.
    CHECK(Eval("0 <= v <= 3", 3) && !Eval("0 <= v <= 3", 4) && !Eval("0 <= v <= 3", -1));
    CHECK(Eval("v in {0, 1, 2}", 2) && !Eval("v in {0, 1, 2}", 5) && Eval("v not in (7, 8)", 5));
    CHECK(Eval("v & ~0x3F == 0", 0x20) && !Eval("v & ~0x3F == 0", 0x40));
    CHECK(Eval("(v & 0x03) != 0x03", 1) && !Eval("(v & 0x03) != 0x03", 3));
    CHECK(Eval("v == 3.4028234663852886e+38 or -1 <= v <= 1", 3.4028234663852886e+38));
    CHECK(Eval("v is not None", 0) && !Eval("v is None", 0));
    CHECK(Eval("v == (2 if v > 1 else 0)", 2) && Eval("v == (2 if v > 1 else 0)", 0));
    CHECK(Eval("v % 1 == 0", 4) && !Eval("v % 1 == 0", 4.5) && Eval("v == int(v)", -7));
    CHECK(Eval("v // 2 == 2", 5) && Eval("-7 // 2 == -4", 0) && Eval("-7 % 2 == 1", 0));
    CHECK(Eval("v >> 8 == 0", 255) && !Eval("v >> 8 == 0", 256) && Eval("2 ** 3 == 8", 0));
    CHECK(Eval("isfinite(v)", 1.5) && Eval("abs(v) == 2", -2) && Eval("round(v) == 2", 2.4));
    CHECK(Eval("[31, 28, 31][1] == 28", 0) && Eval("'bAbc'[:1] != 'b' or v in (0, 1)", 1) && !Eval("'bAbc'[:1] != 'b' or v in (0, 1)", 2));
    CHECK(Eval("(v or 4) & 4", 0) && Eval("not (v & 1)", 2));
    // What the language does not have is refused when the file is read, not guessed.
    bool ok = false;
    CHECK(!EvaluateForTest("v is the id of an alias", 1, &ok).empty());
    CHECK(!EvaluateForTest("<prose>", 1, &ok).empty());
    CHECK(!EvaluateForTest("{1: 'a'}.get(v)", 1, &ok).empty());
    // A record's fields are not there for a bare expression: not judged rather than false.
    CHECK(EvaluateForTest("f('DATA') == 1", 1, &ok).find("unjudged") == 0);
}

void TestRuleFile() {
    RuleSet& rules = ShippedRules();
    CHECK(rules.rules().size() >= 1240);
    // Every rule is checked (an expression placed on the catalog, or in code) or says why not.
    size_t notPlaced = 0, code = 0, off = 0;
    for (const auto& c : rules.Coverage()) {
        notPlaced += c.status == "not placed";
        code += c.status == "code";
        off += c.status == "off";
    }
    CHECK(notPlaced == 0);
    CHECK(code > 0 && off > 0);
    for (const auto& r : rules.rules()) {
        if (r.status == "expr") CHECK(r.expr != nullptr);
        if (r.status == "off") CHECK(!r.skip.empty());
        CHECK(!r.expect.empty() || r.status == "off");
        CHECK(r.severity == "error" || r.severity == "warning" || r.severity == "info");
    }
    // Severities from the live Creation Kit tests are the file's.
    CHECK(rules.Find("A-ADDN-001") && rules.Find("A-ADDN-001")->severity == "warning");
    CHECK(rules.Find("G-MGEF-001") && rules.Find("G-MGEF-001")->severity == "info");
    CHECK(rules.Find("T-WEAP-001") && rules.Find("T-WEAP-001")->severity == "warning");
    // A rule file is refused when it is not one; a severity must be one of the three.
    RuleSet bad;
    std::string err;
    CHECK(!bad.Load("a,b,c\n1,2,3\n", &err));
#ifdef SKQE_VALIDATION_ISSUES
    // A bad severity skips that row only, and says so.
    CHECK(bad.Load("rule_id,severity,kind,status,keys,path,id,rule\nX-1,fatal,enum,expr,GLOB.FNAM,,,v == 1\n", &err) && bad.Find("X-1") == nullptr &&
          bad.issues().size() == 1 && bad.issues()[0].reason.find("severity") != std::string::npos);
#endif
    // A rule's severity is data: the same rule edited to info is reported as info.
    RuleSet edited;
    CHECK(edited.Load("rule_id,severity,kind,status,keys,path,id,rule,expect\nX-LVLD,info,ck_range,expr,LVLI.LVLD,,,0 <= v <= 100,it must be 0 to 100\n", &err));
    edited.Bind(g_catalog);
    CheckOptions o;
    o.validation.rules = &edited;
    o.validation.lowest = 2;
    Bytes file = PluginWith(0, 0x900, Group(Label("LVLI"), 0, Rec("LVLI", 0, 0x01000800, Join({Sub("EDID", Str("L")), Sub("LVLD", Bytes{150})}))));
    CheckReport r = CheckBytes(file.data(), file.size(), "Test.esp", g_data, o);
    CHECK(Rule(r, "X-LVLD") == 1 && FirstOf(r, "X-LVLD")->severity == "info" && FirstOf(r, "X-LVLD")->value == "150");
    o.validation.lowest = 1;  // the default: errors and warnings
    r = CheckBytes(file.data(), file.size(), "Test.esp", g_data, o);
    CHECK(Rule(r, "X-LVLD") == 0);
}

Bytes Lvli(uint32_t id, const Bytes& body) { return Rec("LVLI", 0, id, Join({Sub("EDID", Str("List")), body})); }

void TestKinds() {
    // ck_range: chance none 0..100.
    auto lvld = [](uint8_t v) { return PluginWith(0, 0x900, Group(Label("LVLI"), 0, Lvli(0x01000800, Sub("LVLD", Bytes{v})))); };
    CheckReport r = Validate(lvld(150), {"C-LVLI-002"});
    CHECK(Rule(r, "C-LVLI-002") == 1);
    if (const Finding* f = FirstOf(r, "C-LVLI-002")) {
        CHECK(f->severity == "warning" && f->form == "Test.esp:000800" && f->type == "LVLI" && f->field == "LVLD" && f->value == "150");
        CHECK(f->what.find("150") != std::string::npos && f->what.find("from 0 to 100") != std::string::npos);
        CHECK(f->game.find("Creation Kit") != std::string::npos && f->fix.empty());
    }
    CHECK(Rule(Validate(lvld(50), {"C-LVLI-002"}), "C-LVLI-002") == 0);

    // enum: a global's type is s, f or l.
    auto glob = [](uint8_t type, float value) {
        return PluginWith(0, 0x900, Group(Label("GLOB"), 0, Rec("GLOB", 0, 0x01000800, Join({Sub("EDID", Str("G")), Sub("FNAM", Bytes{type}), Sub("FLTV", F32Bytes(value))}))));
    };
    CHECK(Rule(Validate(glob('x', 1), {"B-GLOB-001"}), "B-GLOB-001") == 1);
    CHECK(Rule(Validate(glob('s', 1), {"B-GLOB-001"}), "B-GLOB-001") == 0);
    // cross_field: a short global holds a whole number (f() reads the type).
    CHECK(Rule(Validate(glob('s', 1.5f), {"B-GLOB-002"}), "B-GLOB-002") == 1);
    CHECK(Rule(Validate(glob('s', 3), {"B-GLOB-002"}), "B-GLOB-002") == 0);
    CHECK(Rule(Validate(glob('f', 1.5f), {"B-GLOB-002"}), "B-GLOB-002") == 0);

    // flags_known_bits (info): bits above 0x0F of a leveled list's flags.
    CHECK(Rule(Validate(PluginWith(0, 0x900, Group(Label("LVLI"), 0, Lvli(0x01000800, Sub("LVLF", Bytes{0x11})))), {"C-LVLI-005"}), "C-LVLI-005") == 1);
    CHECK(Rule(Validate(PluginWith(0, 0x900, Group(Label("LVLI"), 0, Lvli(0x01000800, Sub("LVLF", Bytes{0x01})))), {"C-LVLI-005"}), "C-LVLI-005") == 0);

    // flags on the record header: the Ignored flag (0x1000).
    auto kywd = [](uint32_t flags) {
        return PluginWith(0, 0x900, Group(Label("KYWD"), 0, Rec("KYWD", flags, 0x01000800, Sub("EDID", Str("K")))));
    };
    r = Validate(kywd(0x1000), {"S-SHARED-002"});
    CHECK(Rule(r, "S-SHARED-002") == 1 && FirstOf(r, "S-SHARED-002") && FirstOf(r, "S-SHARED-002")->severity == "error");
    CHECK(Rule(Validate(kywd(0), {"S-SHARED-002"}), "S-SHARED-002") == 0);
    // assert: the header's version-control byte (the test records carry 0x77; a valid one is at most 15).
    r = Validate(kywd(0), {"S-SHARED-004"});
    bool kywdVc2 = false, tes4Vc2 = false;  // the test records and their TES4 header both carry 0x77
    for (const auto& f : r.findings) {
        kywdVc2 = kywdVc2 || (f.code == "S-SHARED-004" && f.form == "Test.esp:000800" && f.value == "119");
        tes4Vc2 = tes4Vc2 || (f.code == "S-SHARED-004" && f.type == "TES4" && f.form.empty());
    }
    CHECK(kywdVc2 && tes4Vc2);

    // cross_record: a leveled list's global must be a GLOB (an own KYWD is not).
    Bytes glb = Rec("GLOB", 0, 0x01000801, Join({Sub("EDID", Str("G")), Sub("FNAM", Bytes{'f'}), Sub("FLTV", F32Bytes(1))}));
    Bytes kw = Rec("KYWD", 0, 0x01000802, Sub("EDID", Str("K")));
    auto withGlobal = [&](uint32_t target) {
        return PluginWith(0, 0x900, Join({Group(Label("GLOB"), 0, glb), Group(Label("KYWD"), 0, kw),
                                          Group(Label("LVLI"), 0, Lvli(0x01000800, Sub("LVLG", U32Bytes(target))))}));
    };
    r = Validate(withGlobal(0x01000802), {"F-LVLI-001"});
    CHECK(Rule(r, "F-LVLI-001") == 1 && FirstOf(r, "F-LVLI-001") && FirstOf(r, "F-LVLI-001")->value == "Test.esp:000802 (KYWD)");
    CHECK(Rule(Validate(withGlobal(0x01000801), {"F-LVLI-001"}), "F-LVLI-001") == 0);
    CHECK(Rule(Validate(withGlobal(0), {"F-LVLI-001"}), "F-LVLI-001") == 0);  // none is fine there

    // truncation: more than 255 entries in a list whose count is one byte.
    Bytes many = Sub("LLCT", Bytes{0});
    for (int i = 0; i < 256; ++i) many = Join({many, Lvlo(0x01000801)});
    CHECK(Rule(Validate(PluginWith(0, 0x900, Join({Group(Label("GLOB"), 0, glb), Group(Label("LVLI"), 0, Lvli(0x01000800, many))})), {"R-SHARED-002"}), "R-SHARED-002") == 1);
    CHECK(Rule(Validate(PluginWith(0, 0x900, Group(Label("LVLI"), 0, Lvli(0x01000800, Join({Sub("LLCT", Bytes{1}), Lvlo(0x01000800)})))), {"R-SHARED-002"}),
               "R-SHARED-002") == 0);

    // game_range: a weather chance read as a signed number by the CK, unsigned by the game.
    auto clmt = [](uint32_t chance) {
        return PluginWith(0, 0x900, Group(Label("CLMT"), 0, Rec("CLMT", 0, 0x01000800, Join({Sub("EDID", Str("C")), Sub("WLST", Ids({0, chance, 0}))}))));
    };
    CHECK(Rule(Validate(clmt(0xFFFFFFFB), {"G-SHARED-001"}), "G-SHARED-001") == 1);
    CHECK(Rule(Validate(clmt(100), {"G-SHARED-001"}), "G-SHARED-001") == 0);
    // ... and a code rule on the same list: the chances should add up to 100 (info).
    CHECK(Rule(Validate(clmt(85), {"G-SHARED-002"}), "G-SHARED-002") == 1);
    CHECK(Rule(Validate(clmt(100), {"G-SHARED-002"}), "G-SHARED-002") == 0);

    // sentinel (info): an add-on index is 0xFFFFFFFF (none) or at most 0x7FFFFFFF.
    auto addn = [](uint32_t index) {
        return PluginWith(0, 0x900, Group(Label("ADDN"), 0, Rec("ADDN", 0, 0x01000800, Join({Sub("EDID", Str("A")), Sub("DATA", U32Bytes(index))}))));
    };
    CHECK(Rule(Validate(addn(0x80000000), {"A-ADDN-002"}), "A-ADDN-002") == 1);
    CHECK(Rule(Validate(addn(0xFFFFFFFF), {"A-ADDN-002"}), "A-ADDN-002") == 0);
    CHECK(Rule(Validate(addn(5), {"A-ADDN-002"}), "A-ADDN-002") == 0);
}

void TestPairsAndArms() {
    // f() on the rule's own list pairs a member with the element judged: one element of two is wrong.
    Bytes lcpr = Join({Ids({0, 0}), Bytes{0xFF, 0x7F, 0xFF, 0x7F}, Ids({0, 0}), Bytes{0x05, 0x00, 0xFF, 0x7F}});
    Bytes file = PluginWith(0, 0x900, Group(Label("LCTN"), 0, Rec("LCTN", 0, 0x01000800, Join({Sub("EDID", Str("L")), Sub("LCPR", lcpr)}))));
    CHECK(Rule(Validate(file, {"C-LCTN-003b"}), "C-LCTN-003b") == 1);
    // A union arm the data selects: the 16-byte critical data's effect (T-WEAP-001, from a live CK test); the
    // 24-byte form is not judged by it.
    auto crdt = [](const Bytes& c) {
        return PluginWith(0, 0x900, Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x01000800, Join({Sub("EDID", Str("W")), Sub("CRDT", c)}))));
    };
    Bytes c16 = Join({Bytes{5, 0, 0, 0}, F32Bytes(1), Bytes{0, 0, 0, 0}, U32Bytes(0x00012345)});
    Bytes c16none = Join({Bytes{5, 0, 0, 0}, F32Bytes(1), Bytes{0, 0, 0, 0}, U32Bytes(0)});
    Bytes c24 = Join({Bytes{5, 0, 0, 0}, F32Bytes(1), Bytes{0, 0, 0, 0}, U32Bytes(0), U32Bytes(0x00012345), U32Bytes(0)});
    CheckReport r = Validate(crdt(c16), {"T-WEAP-001"});
    CHECK(Rule(r, "T-WEAP-001") == 1 && FirstOf(r, "T-WEAP-001") && FirstOf(r, "T-WEAP-001")->severity == "warning");
    if (const Finding* f = FirstOf(r, "T-WEAP-001")) CHECK(f->game.find("resave") != std::string::npos);
    CHECK(Rule(Validate(crdt(c16none), {"T-WEAP-001"}), "T-WEAP-001") == 0);
    CHECK(Rule(Validate(crdt(c24), {"T-WEAP-001"}), "T-WEAP-001") == 0);
}

// A-ARMO-002: DNAM bytes 3 and 4 not zero; and set of a rating past what the game reads.
void TestArmoRatingWidth() {
    auto armo = [](const Bytes& dnam) {
        return PluginWith(0, 0x900, Group(Label("ARMO"), 0, Rec("ARMO", 0, 0x01000800, Join({Sub("EDID", Str("A")), Sub("DNAM", dnam)}))));
    };
    // Byte 4 zero: byte 3 may be a condition level, so the wording is neutral. The message holds the op that clears it.
    const std::string set = R"({"op":"set","form":"Test.esp:000800","field":"DNAM.)";
    const std::string level = set + R"(condition_level","value":0})", unused = set + R"(unused","value":"00"})";
    auto message = [&](const std::string& start, const std::string& ops, const std::string& used, const std::string& written) {
        return start + ". To clear the extra bytes, run skqe-w apply with the ops [" + ops + "]; the rating stays " + used + ". If " + written +
               " is the rating wanted, set DNAM.armor_rating again too, to at most 655.35, the most the game holds";
    };
    CheckReport r = Validate(armo({0xA0, 0x86, 0x01, 0x00}), {"A-ARMO-002"});
    const Finding* f = FirstOf(r, "A-ARMO-002");
    CHECK(Rule(r, "A-ARMO-002") == 1 && f && f->severity == "warning" && f->form == "Test.esp:000800" && f->value == "1000 (game: 344.64)");
    CHECK(f && f->what == message("DNAM is A0 86 01 00: byte 3 is not zero (a 32-bit rating of 1000, or a condition level); the game uses 344.64",
                                  level, "344.64", "1000"));
    // Byte 4 not zero: a 32-bit rating. With byte 3, both ops; alone, only the one for byte 4.
    r = Validate(armo({0x00, 0xA3, 0xE1, 0x11}), {"A-ARMO-002"});
    f = FirstOf(r, "A-ARMO-002");
    CHECK(f && f->value == "3000000 (game: 417.28)");
    CHECK(f && f->what == message("DNAM is 00 A3 E1 11: the file seems to mean an armor rating of 3000000 (all 4 bytes as one 32-bit number, "
                                  "/100), but the game uses 417.28 (the low 2 bytes, /100)",
                                  level + "," + unused, "417.28", "3000000"));
    r = Validate(armo({0x05, 0x00, 0x00, 0x01}), {"A-ARMO-002"});
    f = FirstOf(r, "A-ARMO-002");
    CHECK(f && f->value == "167772.21 (game: 0.05)" && f->what.find("with the ops [" + unused + "];") != std::string::npos);
    CHECK(Rule(Validate(armo({0x10, 0x27, 0x07, 0x00}), {"A-ARMO-002"}), "A-ARMO-002") == 1);
    // The ops of the message, taken from it as written, silence the check and keep the rating's two bytes.
    for (const Bytes& dnam : {Bytes{0xA0, 0x86, 0x01, 0x00}, Bytes{0x00, 0xA3, 0xE1, 0x11}, Bytes{0x05, 0x00, 0x00, 0x01}}) {
        const CheckReport before = Validate(armo(dnam), {"A-ARMO-002"});
        const Finding* found = FirstOf(before, "A-ARMO-002");
        CHECK(found != nullptr);
        if (!found) continue;
        const size_t open = found->what.find('['), close = found->what.find(']', open);
        Fixture fix(armo(dnam));
        const std::string ops = found->what.substr(open + 1, close - open - 1);
        for (size_t at = 0; at < ops.size();) {
            const size_t end = ops.find('}', at) + 1;
            CHECK(fix.ed->Apply(Op(ops.substr(at, end - at).c_str())).ok);
            at = end + 1;
        }
        CHECK(Same(fix.Out(), armo({dnam[0], dnam[1], 0x00, 0x00})));
        CHECK(Rule(Validate(fix.Out(), {"A-ARMO-002"}), "A-ARMO-002") == 0);
    }
    // Setting the rating alone leaves them.
    {
        Fixture fix(armo({0xA0, 0x86, 0x01, 0x00}));
        CHECK(fix.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DNAM.armor_rating","value":500})")).ok);
        CHECK(Same(fix.Out(), armo({0x50, 0xC3, 0x01, 0x00})));
        CHECK(Rule(Validate(fix.Out(), {"A-ARMO-002"}), "A-ARMO-002") == 1);
    }
    // Both high bytes zero: nothing, at the largest rating too.
    CHECK(Rule(Validate(armo({0xFF, 0xFF, 0x00, 0x00}), {"A-ARMO-002"}), "A-ARMO-002") == 0);
    CHECK(Rule(Validate(armo({0x00, 0x00, 0x00, 0x00}), {"A-ARMO-002"}), "A-ARMO-002") == 0);

    Bytes in = armo({0xE8, 0x03, 0x00, 0x00});
    Fixture fx(in);
    OpResult o = fx.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DNAM.armor_rating","value":1000})"));
    const bool said = !o.ok && o.code == "bad_value" && o.message.find("1000") != std::string::npos &&
                      o.message.find("the highest armor rating the game holds is 655.35, because it reads only the low 2 bytes") != std::string::npos;
    if (!said) printf("  set over 655.35: ok=%d code=%s message=%s\n", o.ok ? 1 : 0, o.code.c_str(), o.message.c_str());
    CHECK(said);
    CHECK(Same(fx.Out(), in));
    // force does not write it either.
    o = fx.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DNAM.armor_rating","value":655.36,"force":true})"));
    CHECK(!o.ok && o.message.find("655.35") != std::string::npos && Same(fx.Out(), in));
    // Below the range the note about the highest value is not said.
    o = fx.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DNAM.armor_rating","value":-1})"));
    CHECK(!o.ok && o.message.find("highest armor rating") == std::string::npos);
    CHECK(fx.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DNAM.armor_rating","value":655.35})")).ok);
    CHECK(Same(fx.Out(), armo({0xFF, 0xFF, 0x00, 0x00})));
}

void TestCodeRules() {
    // Two aliases of one quest with the same ID (D-QUST-005), and a stage's alias that is none of them (D-QUST-006).
    Bytes qust = Join({Sub("EDID", Str("Q")), Sub("ALST", U32Bytes(1)), Sub("ALED", {}), Sub("ALST", U32Bytes(1)), Sub("ALED", {}),
                       Sub("QSTA", Join({U32Bytes(7), Bytes{0, 0, 0, 0}}))});
    Bytes good = Join({Sub("EDID", Str("Q")), Sub("ALST", U32Bytes(1)), Sub("ALED", {}), Sub("ALST", U32Bytes(2)), Sub("ALED", {}),
                       Sub("QSTA", Join({U32Bytes(2), Bytes{0, 0, 0, 0}}))});
    auto quest = [](const Bytes& b) { return PluginWith(0, 0x900, Group(Label("QUST"), 0, Rec("QUST", 0, 0x01000800, b))); };
    CheckReport r = Validate(quest(qust), {"D-QUST-005", "D-QUST-006"});
    CHECK(Rule(r, "D-QUST-005") == 1 && Rule(r, "D-QUST-006") == 1);
    r = Validate(quest(good), {"D-QUST-005", "D-QUST-006"});
    CHECK(Rule(r, "D-QUST-005") == 0 && Rule(r, "D-QUST-006") == 0);

    // Editor IDs used twice in the plugin (S-SHARED-011, case ignored); add-on indexes used twice (A-ADDN-001).
    Bytes twice = PluginWith(0, 0x900, Group(Label("KYWD"), 0, Join({Rec("KYWD", 0, 0x01000800, Sub("EDID", Str("Same"))),
                                                                    Rec("KYWD", 0, 0x01000801, Sub("EDID", Str("SAME")))})));
    r = Validate(twice, {"S-SHARED-011"});
    CHECK(Rule(r, "S-SHARED-011") == 1 && FirstOf(r, "S-SHARED-011") && FirstOf(r, "S-SHARED-011")->form == "Test.esp:000801");
    Bytes once = PluginWith(0, 0x900, Group(Label("KYWD"), 0, Join({Rec("KYWD", 0, 0x01000800, Sub("EDID", Str("One"))),
                                                                   Rec("KYWD", 0, 0x01000801, Sub("EDID", Str("Two")))})));
    CHECK(Rule(Validate(once, {"S-SHARED-011"}), "S-SHARED-011") == 0);
    auto addns = [](uint32_t a, uint32_t b) {
        return PluginWith(0, 0x900, Group(Label("ADDN"), 0, Join({Rec("ADDN", 0, 0x01000800, Join({Sub("EDID", Str("A")), Sub("DATA", U32Bytes(a))})),
                                                                 Rec("ADDN", 0, 0x01000801, Join({Sub("EDID", Str("B")), Sub("DATA", U32Bytes(b))}))})));
    };
    r = Validate(addns(88, 88), {"A-ADDN-001"});
    CHECK(Rule(r, "A-ADDN-001") == 1 && FirstOf(r, "A-ADDN-001") && FirstOf(r, "A-ADDN-001")->severity == "warning");
    CHECK(Rule(Validate(addns(88, 89), {"A-ADDN-001"}), "A-ADDN-001") == 0);
    CHECK(Rule(Validate(addns(0xFFFFFFFF, 0xFFFFFFFF), {"A-ADDN-001"}), "A-ADDN-001") == 0);

    // A light plugin's own records above FFF (S-TES4-002).
    Bytes heavy = PluginWith(0x200, 0x2000, Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x01001800, Sub("EDID", Str("K")))));
    CHECK(Rule(Validate(heavy, {"S-TES4-002"}), "S-TES4-002") == 1);
    Bytes fits = PluginWith(0x200, 0x900, Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x01000800, Sub("EDID", Str("K")))));
    CHECK(Rule(Validate(fits, {"S-TES4-002"}), "S-TES4-002") == 0);
    CHECK(Rule(Validate(heavy, {"S-TES4-002"}, "Test.esm"), "S-TES4-002") == 1);  // the flag, not the name

    // A navmesh triangle naming a vertex past the vertex count (C-NAVM-002) and a neighbour past the triangle
    // count (C-NAVM-003).
    auto navm = [](uint16_t v2, uint16_t n01) {
        Bytes nvnm = Join({U32Bytes(12), U32Bytes(0), U32Bytes(0), Bytes{0, 0, 0, 0}, U32Bytes(3), Bytes(36, 0), U32Bytes(1),
                           Bytes{0, 0, 1, 0, static_cast<uint8_t>(v2), static_cast<uint8_t>(v2 >> 8), static_cast<uint8_t>(n01), static_cast<uint8_t>(n01 >> 8),
                                 0xFF, 0xFF, 0xFF, 0xFF, 0, 0, 0, 0},
                           U32Bytes(0), U32Bytes(0), U32Bytes(0), U32Bytes(0), Bytes(32, 0)});
        return PluginWith(0, 0x900, Group(Label("NAVM"), 0, Rec("NAVM", 0, 0x01000800, Sub("NVNM", nvnm))));
    };
    r = Validate(navm(5, 0xFFFF), {"C-NAVM-002", "C-NAVM-003"});
    CHECK(Rule(r, "C-NAVM-002") == 1 && Rule(r, "C-NAVM-003") == 0);
    r = Validate(navm(2, 4), {"C-NAVM-002", "C-NAVM-003"});
    CHECK(Rule(r, "C-NAVM-002") == 0 && Rule(r, "C-NAVM-003") == 1);
    r = Validate(navm(2, 0xFFFF), {"C-NAVM-002", "C-NAVM-003"});
    CHECK(Rule(r, "C-NAVM-002") == 0 && Rule(r, "C-NAVM-003") == 0);
}

void TestFilters() {
    Bytes file = PluginWith(0, 0x900, Join({Group(Label("KYWD"), 0, Rec("KYWD", 0x1000, 0x01000801, Sub("EDID", Str("K")))),
                                            Group(Label("LVLI"), 0, Lvli(0x01000800, Join({Sub("LVLD", Bytes{150}), Sub("LVLF", Bytes{0x30})})))}));
    CheckOptions o;
    o.validation.rules = &ShippedRules();
    // The default: errors and warnings.
    CheckReport r = CheckBytes(file.data(), file.size(), "Test.esp", g_data, o);
    CHECK(Rule(r, "S-SHARED-002") == 1 && Rule(r, "C-LVLI-002") == 1 && Rule(r, "C-LVLI-005") == 0);
    // Errors only.
    o.validation.lowest = 0;
    r = CheckBytes(file.data(), file.size(), "Test.esp", g_data, o);
    CHECK(Rule(r, "S-SHARED-002") == 1 && Rule(r, "C-LVLI-002") == 0);
    // Info too.
    o.validation.lowest = 2;
    r = CheckBytes(file.data(), file.size(), "Test.esp", g_data, o);
    CHECK(Rule(r, "C-LVLI-005") == 1);
    // Rules by prefix.
    o.validation.only = {"C-LVLI-*"};
    r = CheckBytes(file.data(), file.size(), "Test.esp", g_data, o);
    CHECK(Rule(r, "S-SHARED-002") == 0 && Rule(r, "C-LVLI-002") == 1 && Rule(r, "C-LVLI-005") == 1);
    // Off: no rule findings at all; the other checks are unchanged.
    CheckReport off = CheckBytes(file.data(), file.size(), "Test.esp", g_data, CheckOptions{});
    for (const auto& f : off.findings) CHECK(f.value.empty() && f.code.find('-') == std::string::npos);
    // The findings carry their value into JSON; the log names the rule.
    std::string json = CheckJson(r);
    Value parsed;
    std::string err;
    CHECK(ParseJson(json, &parsed, &err) && json.find("\"value\":\"150\"") != std::string::npos);
    CHECK(CheckLog(r).find("C-LVLI-002") != std::string::npos && CheckLog(r).find("info") != std::string::npos);
    // Plain text: what a finding says is ASCII.
    for (const auto& f : r.findings) {
        for (char c : f.what + f.game) CHECK(static_cast<unsigned char>(c) < 0x80);
    }
}

void TestLightMasterTargets() {
    // A light master: the game finds its forms by the low 12 bits of the object ID, so a stored 0A0802 reaches 802.
    auto temp = TestTemp() / L"skqeedit_validation_light";
    std::filesystem::create_directories(temp);
    WriteStub(temp / L"Skyrim.esm", 1, {}, {});
    WriteStub(temp / L"Light.esp", 0x201, {"Skyrim.esm"},
              Join({Group(Label("GLOB"), 0, Rec("GLOB", 0, 0x01000801, Join({Sub("EDID", Str("G")), Sub("FNAM", Bytes{'f'}), Sub("FLTV", F32Bytes(1))}))),
                    Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x01000802, Sub("EDID", Str("K"))))}));
    auto plugin = [](uint32_t target) {
        return PluginWith(0, 0x900, Group(Label("LVLI"), 0, Lvli(0x02000800, Sub("LVLG", U32Bytes(target)))), {"Skyrim.esm", "Light.esp"});
    };
    CheckReport r = Validate(plugin(0x010A0802), {"F-LVLI-001"}, "Test.esp", temp.wstring());
    CHECK(Rule(r, "F-LVLI-001") == 1 && FirstOf(r, "F-LVLI-001") && FirstOf(r, "F-LVLI-001")->value.find("(KYWD") != std::string::npos);
    // The message says which object ID the light master's form was found as.
    CHECK(FirstOf(r, "F-LVLI-001") && FirstOf(r, "F-LVLI-001")->value.find("as 000802") != std::string::npos);
    CHECK(Rule(Validate(plugin(0x010A0801), {"F-LVLI-001"}, "Test.esp", temp.wstring()), "F-LVLI-001") == 0);
    // Without the masters' files a target in them is not judged, and the report says so.
    r = Validate(plugin(0x010A0802), {"F-LVLI-001"});
    CHECK(Rule(r, "F-LVLI-001") == 0);
    bool said = false;
    for (const auto& k : r.skipped) said = said || k.find("validation") != std::string::npos;
    CHECK(said);
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
}

}  // namespace validation_tests

// ---- second round: rule placement, NaN, long lists, bad rows, integer corners, last master ----

namespace round2 {

using validation_tests::Validate;
using validation_tests::Rule;

// A rule set from text, placed on the catalog.
struct Custom {
    RuleSet rules;
    bool ok = false;
    explicit Custom(const std::string& rows) {
        std::string err;
        ok = rules.Load("rule_id,severity,kind,status,keys,path,id,rule,expect\n" + rows, &err);
        rules.Bind(g_catalog);
    }
    std::string Status(const char* id) const {
        for (const auto& c : rules.Coverage())
            if (c.rule == id) return c.status;
        return "";
    }
    CheckReport Check(const Bytes& file, const std::wstring& data = L"") const {
        CheckOptions o;
        o.data = data;
        o.validation.rules = &rules;
        o.validation.lowest = 2;
        return CheckBytes(file.data(), file.size(), "Test.esp", g_data, o);
    }
};

Bytes Pldt(uint8_t type, uint32_t value) { return Join({Bytes{type, 0, 0, 0}, U32Bytes(value), U32Bytes(0)}); }

// H1: rules on union arms they can never take.
void TestDeadArms() {
    // The paths the first generator wrote are refused when the rules are placed, with the reason.
    Custom old("F-OLD-004,error,cross_record,expr,PACK.PLDT,[2]/case(10|11|5|8|9),location_value,\"f('PLDT.type') != 0 or v is None or target_type(v) in {'REFR'}\",x\n"
               "S-OLD-089,info,enum,expr,PERK.VMAD,[4]/default/opt/case(QUST)/seq[3]/repeat[1],,\"v in {0, 1}\",x\n");
    CHECK(old.Status("F-OLD-004") == "not placed" && old.Status("S-OLD-089") == "not placed");
    // The shipped rules fire: PLDT / PLVD type 0 or 1 naming a KYWD.
    Bytes kw = Rec("KYWD", 0, 0x01000801, Sub("EDID", Str("K")));
    auto pack = [&](uint8_t type) {
        return PluginWith(0, 0x900, Join({Group(Label("KYWD"), 0, kw),
                                          Group(Label("PACK"), 0, Rec("PACK", 0, 0x01000800, Join({Sub("EDID", Str("P")), Sub("PLDT", Pldt(type, 0x01000801))})))}));
    };
    CHECK(Rule(Validate(pack(0), {"F-PACK-004"}), "F-PACK-004") == 1);
    CHECK(Rule(Validate(pack(1), {"F-PACK-005"}), "F-PACK-005") == 1);
    CHECK(Rule(Validate(pack(1), {"F-PACK-004"}), "F-PACK-004") == 0);  // the guard: type 1 is not judged by -004
    auto fact = [&](uint8_t type) {
        return PluginWith(0, 0x900, Join({Group(Label("KYWD"), 0, kw),
                                          Group(Label("FACT"), 0, Rec("FACT", 0, 0x01000800, Join({Sub("EDID", Str("F")), Sub("PLVD", Pldt(type, 0x01000801))})))}));
    };
    CHECK(Rule(Validate(fact(0), {"F-PACK-006"}), "F-PACK-006") == 1);
    CHECK(Rule(Validate(fact(1), {"F-PACK-007"}), "F-PACK-007") == 1);
    // S-SHARED-088 on an INFO's fragment, S-SHARED-089 on a PERK's: a bool of 2.
    auto str16 = [](const char* t) { Bytes b{static_cast<uint8_t>(strlen(t)), 0}; b.insert(b.end(), t, t + strlen(t)); return b; };
    auto info = [&](uint8_t flag) {
        Bytes vmad = Join({Bytes{5, 0, 2, 0, 0, 0}, Bytes{2, 0x01}, str16("F"), Bytes{flag}, str16("S"), str16("Fn")});
        return PluginWith(0, 0x900, Group(Label("DIAL"), 0, Join({Rec("DIAL", 0, 0x01000800, Sub("EDID", Str("D"))),
                                                                  Group(0x01000800, 7, Rec("INFO", 0, 0x01000801, Sub("VMAD", vmad)))})));
    };
    CHECK(Rule(Validate(info(2), {"S-SHARED-088"}), "S-SHARED-088") == 1);
    CHECK(Rule(Validate(info(1), {"S-SHARED-088"}), "S-SHARED-088") == 0);
    auto perk = [&](uint8_t flag) {
        Bytes vmad = Join({Bytes{5, 0, 2, 0, 0, 0}, Bytes{2}, str16("F"), Bytes{1, 0}, U32Bytes(0), Bytes{flag}, str16("S"), str16("Fn")});
        return PluginWith(0, 0x900, Group(Label("PERK"), 0, Rec("PERK", 0, 0x01000800, Join({Sub("EDID", Str("P")), Sub("VMAD", vmad)}))));
    };
    CHECK(Rule(Validate(perk(2), {"S-SHARED-089"}), "S-SHARED-089") == 1);
    CHECK(Rule(Validate(perk(1), {"S-SHARED-089"}), "S-SHARED-089") == 0);
}

// M1: NaN is outside every range.
void TestNan() {
    bool ok = true;
    CHECK(EvaluateForTest("0 <= v <= 1", std::nan(""), &ok).empty() && !ok);
    CHECK(EvaluateForTest("v >= 0", std::nan(""), &ok).empty() && !ok);
    Custom c("X-NAN,warning,ck_range,expr,GLOB.FLTV,,,0 <= v <= 1,it must be from 0 to 1\n");
    Bytes file = PluginWith(0, 0x900, Group(Label("GLOB"), 0, Rec("GLOB", 0, 0x01000800, Join({Sub("EDID", Str("G")), Sub("FNAM", Bytes{'f'}),
                                                                                               Sub("FLTV", Bytes{0, 0, 0xC0, 0x7F})}))));
    CheckReport r = c.Check(file);
    CHECK(Rule(r, "X-NAN") == 1 && FirstOf(r, "X-NAN") && FirstOf(r, "X-NAN")->value == "NaN");
}

// M2: a list rule reading its own field is linear.
void TestPairingLinear() {
    Bytes lcpr;
    for (int i = 0; i < 40000; ++i) lcpr = Join({lcpr, Ids({0, 0}), Bytes{0xFF, 0x7F, 0xFF, 0x7F}});
    Bytes body = Join({Sub("EDID", Str("L")), Sub("XXXX", U32Bytes(static_cast<uint32_t>(lcpr.size()))), Bytes{'L', 'C', 'P', 'R', 0, 0}, lcpr});
    Bytes file = PluginWith(0, 0x900, Group(Label("LCTN"), 0, Rec("LCTN", 0, 0x01000800, body)));
    auto t0 = std::chrono::steady_clock::now();
    CheckReport r = Validate(file, {"C-LCTN-003b"});
    double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    CHECK(Rule(r, "C-LCTN-003b") == 0);
    CHECK(secs < 10.0);  // a quadratic pairing took about 110 s
    if (secs >= 10.0) printf("  40,000-entry LCPR took %.1f s\n", secs);
}

// L2: a spec read whole by one rule is still paired for the next.
void TestPairingAfterCache() {
    Custom c("X-TEST-001,info,cross_field,expr,LCTN.LCPR,#count,,f('LCPR.grid_y') is not None,x\n"
             "C-LCTN-003b,info,cross_field,expr,LCTN.LCPR,/repeat[3],grid_x,(v == 32767) == (f('LCPR.grid_y') == 32767),x\n");
    Bytes lcpr = Join({Ids({0, 0}), Bytes{0xFF, 0x7F, 0xFF, 0x7F}, Ids({0, 0}), Bytes{1, 0, 1, 0}});
    Bytes file = PluginWith(0, 0x900, Group(Label("LCTN"), 0, Rec("LCTN", 0, 0x01000800, Join({Sub("EDID", Str("L")), Sub("LCPR", lcpr)}))));
    CHECK(Rule(c.Check(file), "C-LCTN-003b") == 0);
}

// M3: one bad row never turns the layer off; nothing in a row can crash the evaluator.
void TestBadRows() {
    std::string deep(400, '(');
    deep += "v" + std::string(400, ')') + " == 1";
    std::string longSum = "v";
    for (int i = 0; i < 20000; ++i) longSum += " + 1";
    longSum += " > 0";
    std::string file = "\xEF\xBB\xBF# a comment\nrule_id,severity,kind,status,keys,path,id,rule,expect\n"
                       "X-BAD,warn,ck_range,expr,LVLI.LVLD,,,0 <= v <= 100,x\n"
                       "X-DEEP,warning,ck_range,expr,LVLI.LVLD,,,\"" + deep + "\",x\n"
                       "X-LONG,warning,ck_range,expr,LVLI.LVLD,,,\"" + longSum + "\",x\n"
                       "X-GOOD,warning,ck_range,expr,LVLI.LVLD,,,0 <= v <= 100,it must be 0 to 100\n";
    RuleSet rs;
    std::string err;
    CHECK(rs.Load(file, &err));
    rs.Bind(g_catalog);
    CHECK(rs.Find("X-GOOD") != nullptr && rs.Find("X-BAD") == nullptr);
    bool deepRefused = false;
    for (const auto& c : rs.Coverage()) deepRefused = deepRefused || (c.rule == "X-DEEP" && c.status == "not placed");
    CHECK(deepRefused);
#ifdef SKQE_VALIDATION_ISSUES
    CHECK(rs.issues().size() == 3);
    bool named = false;
    for (const auto& i : rs.issues()) named = named || (i.rule == "X-BAD" && i.line == 3 && i.reason.find("warn") != std::string::npos);
    CHECK(named);
#endif
    CheckOptions o;
    o.validation.rules = &rs;
    Bytes plugin = PluginWith(0, 0x900, Group(Label("LVLI"), 0, Rec("LVLI", 0, 0x01000800, Join({Sub("EDID", Str("L")), Sub("LVLD", Bytes{150})}))));
    CheckReport r = CheckBytes(plugin.data(), plugin.size(), "Test.esp", g_data, o);
    CHECK(Rule(r, "X-GOOD") == 1);
    bool said = false;
    for (const auto& k : r.skipped) said = said || k.find("X-BAD") != std::string::npos;
    CHECK(said);
    // INT64_MIN // -1 and % -1: a value, not a trap.
    bool ok = false;
    CHECK(EvaluateForTest("(-9223372036854775807 - 1) // -1 > 0", 0, &ok).empty() && ok);
    CHECK(EvaluateForTest("(-9223372036854775807 - 1) % -1 == 0", 0, &ok).empty() && ok);
}

// L4: integers past 64 bits and a strict lexer.
void TestIntegerCorners() {
    bool ok = false;
    CHECK(EvaluateForTest("0xFFFFFFFFFFFFFFFF == -1", 0, &ok).empty() && !ok);
    CHECK(EvaluateForTest("2 ** 64 > 0", 0, &ok).empty() && ok);
    CHECK(EvaluateForTest("2 ** 100 > 2 ** 64", 0, &ok).empty() && ok);
    CHECK(EvaluateForTest("9223372036854775807 + 1 > 0", 0, &ok).empty() && ok);
    CHECK(EvaluateForTest("-(-9223372036854775807 - 1) > 0", 0, &ok).empty() && ok);
    CHECK(EvaluateForTest("int('010') == 10", 0, &ok).empty() && ok);
    CHECK(EvaluateForTest("5 is 5.0", 0, &ok).empty() && !ok);
    CHECK(!EvaluateForTest("v == 1.2.3", 0, &ok).empty());
    CHECK(!EvaluateForTest("v == 0x", 0, &ok).empty());
    CHECK(!EvaluateForTest("v == 1e", 0, &ok).empty());
    CHECK(!EvaluateForTest("'\\x4' == 'a'", 0, &ok).empty());
}

// M4: a FormID's type is the last master's that defines it; both layers agree.
void TestLastMasterWins() {
    auto temp = TestTemp() / L"skqeedit_validation_lastmaster";
    std::filesystem::create_directories(temp);
    WriteStub(temp / L"Skyrim.esm", 1, {}, Group(Label("ACTI"), 0, Rec("ACTI", 0, 0x00000F55, Sub("EDID", Str("Act")))));
    WriteStub(temp / L"A.esp", 0, {"Skyrim.esm"}, Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x00000F55, Sub("EDID", Str("Kw")))));
    Bytes misc = Join({Sub("EDID", Str("M")), Sub("KSIZ", U32Bytes(1)), Sub("KWDA", U32Bytes(0x00000F55))});
    Bytes file = PluginWith(0, 0x900, Group(Label("MISC"), 0, Rec("MISC", 0, 0x02000800, misc)), {"Skyrim.esm", "A.esp"});
    CheckOptions o;
    o.data = temp.wstring();
    o.validation.rules = &validation_tests::ShippedRules();
    o.validation.only = {"F-SHARED-001"};
    CheckReport r = CheckBytes(file.data(), file.size(), "Test.esp", g_data, o);
    CHECK(Rule(r, "F-SHARED-001") == 0);
    CHECK(CountCode(r, "WRONG_TYPE") == 0);
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
}

// L1: one finding per bad keyword; L3: the two rules written for the other signedness; L9: a 1-byte CELL.DATA.
void TestRuleFixes() {
    Bytes ac = Rec("ACTI", 0, 0x01000801, Sub("EDID", Str("A")));
    Bytes misc = Join({Sub("EDID", Str("M")), Sub("KSIZ", U32Bytes(1)), Sub("KWDA", U32Bytes(0x01000801))});
    CheckOptions o;
    o.validation.rules = &validation_tests::ShippedRules();
    Bytes file = PluginWith(0, 0x900, Join({Group(Label("ACTI"), 0, ac), Group(Label("MISC"), 0, Rec("MISC", 0, 0x01000800, misc))}));
    CheckReport r = CheckBytes(file.data(), file.size(), "Test.esp", g_data, o);
    CHECK(Rule(r, "F-SHARED-001") + Rule(r, "S-SHARED-102") == 1);
    CHECK(validation_tests::ShippedRules().Find("S-SHARED-112") && validation_tests::ShippedRules().Find("S-SHARED-112")->status == "off");
    auto npc = [](uint16_t tias) {
        return PluginWith(0, 0x900, Group(Label("NPC_"), 0, Rec("NPC_", 0, 0x01000800, Join({Sub("EDID", Str("N")), Sub("TIAS", Bytes{static_cast<uint8_t>(tias), static_cast<uint8_t>(tias >> 8)})}))));
    };
    CHECK(Rule(Validate(npc(0x9000), {"C-NPC_-041"}), "C-NPC_-041") == 1);
    CHECK(Rule(Validate(npc(0xFFFF), {"C-NPC_-041"}), "C-NPC_-041") == 0);
    auto rgdl = [](int16_t bone) {
        Bytes raps = Join({Bytes{static_cast<uint8_t>(bone), static_cast<uint8_t>(static_cast<uint16_t>(bone) >> 8), 0, 0, 0, 0}, Bytes{0, 0}, Bytes(16, 0)});
        return PluginWith(0, 0x900, Group(Label("RGDL"), 0, Rec("RGDL", 0, 0x01000800, Join({Sub("EDID", Str("R")), Sub("RAPS", raps)}))));
    };
    CHECK(Rule(Validate(rgdl(-5), {"D-RGDL-003"}), "D-RGDL-003") == 1);
    CHECK(Rule(Validate(rgdl(-1), {"D-RGDL-003"}), "D-RGDL-003") == 0);
    auto cell = [](uint8_t flags) {
        return PluginWith(0, 0x900, Group(Label("CELL"), 0, Group(0, 2, Group(0, 3, Rec("CELL", 0, 0x01000800, Join({Sub("EDID", Str("C")), Sub("DATA", Bytes{flags})}))))));
    };
    CHECK(Rule(Validate(cell(0), {"A-CELL-002"}), "A-CELL-002") == 1);
    CHECK(Rule(Validate(cell(1), {"A-CELL-002"}), "A-CELL-002") == 0);
}


// A negative base's power by parity; a guard on another member is no arm guard; one XSCL finding.
void TestRelookLows() {
    bool ok = false;
    CHECK(EvaluateForTest("(-1) ** 3 == -1", 0, &ok).empty() && ok);
    CHECK(EvaluateForTest("(-1) ** 4 == 1", 0, &ok).empty() && ok);
    CHECK(EvaluateForTest("(-1) ** v == -1", 4294967295.0, &ok).empty() && ok);
    CHECK(EvaluateForTest("0 ** 0 == 1 and 0 ** 5 == 0 and 1 ** 9 == 1 and (-2) ** 3 == -8", 0, &ok).empty() && ok);
    Custom c("X-GUARD-001,error,cross_record,expr,PACK.PTDA,/case(0|1|3)[2],target,\"f('PTDA.count_distance') != 5 or v is None or target_type(v) in {'REFR','ACHR'}\",x\n");
    CHECK(c.Status("X-GUARD-001") == "placed");
    Bytes xscl = PluginWith(0, 0x900, Group(Label("CELL"), 0, Group(0, 2, Group(0, 3, Join({Rec("CELL", 0, 0x01000800, Join({Sub("EDID", Str("C")), Sub("DATA", Bytes{1, 0})})),
        Group(0x01000800, 6, Group(0x01000800, 9, Rec("ACHR", 0, 0x01000801, Join({Sub("NAME", U32Bytes(0x00000007)), Sub("XSCL", F32Bytes(20.0f)), Sub("DATA", Bytes(24, 0))}))))})))));
    CheckReport r = Validate(xscl, {"A-ACHR-007", "S-SHARED-171", "D-SHARED-002"});
    CHECK(Rule(r, "A-ACHR-007") + Rule(r, "S-SHARED-171") + Rule(r, "D-SHARED-002") == 1);
}

}  // namespace round2

void RunValidationTests() {
    validation_tests::TestExpressions();
    validation_tests::TestRuleFile();
    validation_tests::TestKinds();
    validation_tests::TestPairsAndArms();
    validation_tests::TestArmoRatingWidth();
    validation_tests::TestCodeRules();
    validation_tests::TestFilters();
    validation_tests::TestLightMasterTargets();
    round2::TestDeadArms();
    round2::TestNan();
    round2::TestPairingLinear();
    round2::TestPairingAfterCache();
    round2::TestBadRows();
    round2::TestIntegerCorners();
    round2::TestLastMasterWins();
    round2::TestRuleFixes();
    round2::TestRelookLows();
}
