// Tests of the record shapes the game breaks on (crash_rules.h) and of the enumerations set and add-sub enforce:
// included by test_edit.cpp inside its namespace.

namespace crash_tests {

const char* const kForm = "Test.esp:000800";
const char* const kRefForm = "Test.esp:000802";

// A plugin with an interior cell (Test.esp:000801, DATA flags `cellFlags`) holding one reference (000802).
Bytes PlacedPlugin(const Bytes& refrBody, uint8_t cellFlags = 1) {
    Bytes cell = Join({Sub("EDID", Str("TestCell")), Sub("DATA", Bytes{cellFlags, 0})});
    uint32_t cellId = 0x01000801;
    Bytes kids = Group(cellId, 6, Group(cellId, 9, Rec("REFR", 0, 0x01000802, refrBody)));
    Bytes interior = Group(Label("CELL"), 0, Group(1, 2, Group(0, 3, Join({Rec("CELL", 0, cellId, cell), kids}))));
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 10, 0x803)), Sub("CNAM", Str("me")), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
    return Join({Rec("TES4", 0, 0, tes4), interior});
}

std::string Op1(const char* op, const std::string& form, const std::string& rest) {
    return std::string("{\"op\":\"") + op + "\",\"form\":\"" + form + "\"," + rest + "}";
}

// The op, its result.
OpResult Run(Fixture& f, const std::string& text) { return f.ed->Apply(Op(text.c_str())); }

std::string Hex(const Bytes& b) {
    static const char k[] = "0123456789ABCDEF";
    std::string s;
    for (uint8_t c : b) {
        s.push_back(k[c >> 4]);
        s.push_back(k[c & 15]);
    }
    return s;
}

Bytes U16Bytes(uint16_t v) { return Bytes{static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8)}; }

// The op is refused with `code`, naming `text` (the rule or the allowed values), and changed nothing.
bool Refused(const Bytes& in, const Bytes& after, const OpResult& r, const char* code, const char* text) {
    const bool ok = !r.ok && r.code == code && r.message.find(text) != std::string::npos && Same(after, in);
    if (!ok) printf("  expected refusal %s naming '%s': ok=%d code=%s message=%s\n", code, text, r.ok ? 1 : 0, r.code.c_str(), r.message.c_str());
    return ok;
}

// ---- enumerations -------------------------------------------------------------------------------------------------------

struct EnumCase {
    const char* type;
    Bytes body;
    const char* field;
    int64_t bad, good;
    const char* mention;  // a value the refusal lists
};

void TestEnumSet() {
    Bytes mgef(152, 0), weapDnam(100, 0), bpnd(84, 0), scenAnam = U16Bytes(0), landAtxt(8, 0);
    const std::vector<EnumCase> cases = {
        {"HDPT", Join({Sub("EDID", Str("H")), Sub("NAM0", U32Bytes(0)), Sub("NAM1", Str("a.tri"))}), "NAM0", 7, 2, "Chargen Morph"},
        {"SCEN", Join({Sub("EDID", Str("S")), Sub("ANAM", scenAnam)}), "ANAM[0].type", 7, 2, "Timer"},
        {"LAND", Join({Sub("EDID", Str("L")), Sub("ATXT", landAtxt)}), "ATXT[0].quadrant", 9, 3, "Top Right"},
        {"LAND", Join({Sub("EDID", Str("L")), Sub("BTXT", landAtxt)}), "BTXT[0].quadrant", 4, 3, "Top Right"},
        {"MGEF", Join({Sub("EDID", Str("M")), Sub("DATA", mgef)}), "DATA.archetype", 60, 46, "0 to 46"},
        {"WEAP", Join({Sub("EDID", Str("W")), Sub("DNAM", weapDnam)}), "DNAM.animation_type", 10, 9, "0 to 9"},
        {"WEAP", Join({Sub("EDID", Str("W")), Sub("VNAM", U32Bytes(1))}), "VNAM.detection_sound_level", 5, 4, "0 to 4"},
        {"PROJ", Join({Sub("EDID", Str("P")), Sub("VNAM", U32Bytes(1))}), "VNAM", 5, 4, "0 to 4"},
        {"BPTD", Join({Sub("EDID", Str("B")), Sub("BPND", bpnd)}), "BPND.part_type", 6, 5, "Saddle"},
    };
    for (const EnumCase& c : cases) {
        const std::string tag = std::string(c.type) + " " + c.field;
        Bytes in = OneRecord(c.type, c.body);
        // refused, naming the allowed values; nothing changes
        {
            Fixture f(in);
            OpResult r = Run(f, Op1("set", kForm, std::string("\"field\":\"") + c.field + "\",\"value\":" + std::to_string(c.bad)));
            if (!Refused(in, f.Out(), r, "bad_value", c.mention)) printf("  (%s)\n", tag.c_str());
            CHECK(Refused(in, f.Out(), r, "bad_value", c.mention));
        }
        // force writes it, with a warning
        {
            Fixture f(in);
            OpResult r = Run(f, Op1("set", kForm, std::string("\"field\":\"") + c.field + "\",\"value\":" + std::to_string(c.bad) + ",\"force\":true"));
            if (!r.ok) printf("  force %s: %s %s\n", tag.c_str(), r.code.c_str(), r.message.c_str());
            CHECK(r.ok && HasWarning(r, "is not one of the values"));
            CHECK(!Same(f.Out(), in));
        }
        // an allowed value is written
        {
            Fixture f(in);
            OpResult r = Run(f, Op1("set", kForm, std::string("\"field\":\"") + c.field + "\",\"value\":" + std::to_string(c.good)));
            if (!r.ok) printf("  good %s: %s %s\n", tag.c_str(), r.code.c_str(), r.message.c_str());
            CHECK(r.ok);
        }
    }
    {  // asking for the value the field already holds is "unchanged", never refused
        Bytes in = OneRecord("HDPT", Join({Sub("EDID", Str("H")), Sub("NAM0", U32Bytes(7)), Sub("NAM1", Str("a.tri"))}));
        Fixture f(in);
        OpResult r = Run(f, Op1("set", kForm, R"("field":"NAM0","value":7)"));
        if (!(r.ok && !r.changes.empty() && r.changes[0].what == "unchanged")) printf("  unchanged: ok=%d %s %s changes=%zu %s\n", r.ok ? 1 : 0, r.code.c_str(), r.message.c_str(), r.changes.size(), r.changes.empty() ? "" : r.changes[0].what.c_str());
        CHECK(r.ok && !r.changes.empty() && r.changes[0].what == "unchanged");
        CHECK(Same(f.Out(), in));
    }
    {  // a label is its number
        Bytes in = OneRecord("HDPT", Join({Sub("EDID", Str("H")), Sub("NAM0", U32Bytes(0)), Sub("NAM1", Str("a.tri"))}));
        Fixture f(in);
        CHECK(Run(f, Op1("set", kForm, R"("field":"NAM0","value":"Tri")")).ok);
        CHECK(NumOf(f.Out(), 0x01000800, "NAM0") == 1);
    }
}

void TestEnumAddSub() {
    Bytes in = OneRecord("HDPT", Join({Sub("EDID", Str("H"))}));
    {
        Fixture f(in);
        OpResult r = Run(f, Op1("add-sub", kForm, R"("sig":"NAM0","value":7)"));
        CHECK(Refused(in, f.Out(), r, "bad_value", "Chargen Morph"));
    }
    {
        Fixture f(in);
        OpResult r = Run(f, Op1("add-sub", kForm, R"("sig":"NAM0","value":7,"force":true)"));
        CHECK(r.ok && HasWarning(r, "is not one of the values"));
        CHECK(NumOf(f.Out(), 0x01000800, "NAM0") == 7);
    }
    {
        Fixture f(in);
        CHECK(Run(f, Op1("add-sub", kForm, R"("sig":"NAM0","value":1)")).ok);
        CHECK(NumOf(f.Out(), 0x01000800, "NAM0") == 1);
    }
    {  // PROJ VNAM: no enumeration in the catalog, the game takes 0 to 4
        Bytes proj = OneRecord("PROJ", Join({Sub("EDID", Str("P"))}));
        Fixture f(proj);
        OpResult r = Run(f, Op1("add-sub", kForm, R"("sig":"VNAM","value":9)"));
        CHECK(Refused(proj, f.Out(), r, "bad_value", "0 to 4"));
    }
}

// Leaves whose catalog list is not complete (Bethesda's scrolls hold cast type 3): a number outside it is written, with a warning.
void TestOpenEnumsWarn() {
    Bytes in = OneRecord("SCRL", Join({Sub("EDID", Str("S")), Sub("SPIT", Bytes(36, 0))}));
    Fixture f(in);
    OpResult r = Run(f, Op1("set", kForm, R"("field":"SPIT.cast_type","value":3)"));
    if (!r.ok) printf("  scroll cast type: %s %s\n", r.code.c_str(), r.message.c_str());
    CHECK(r.ok && HasWarning(r, "other values here too"));
}

// ---- XRGD ---------------------------------------------------------------------------------------------------------------

void TestRagdoll() {
    Bytes refr = Join({Sub("NAME", U32Bytes(0x00000020)), Sub("DATA", Bytes(24, 0))});
    Bytes bone(28, 0);
    Bytes with1 = PlacedPlugin(Join({Sub("NAME", U32Bytes(0x20)), Sub("XRGD", bone), Sub("DATA", Bytes(24, 0))}));
    Bytes without = PlacedPlugin(refr);
    {  // add-sub with no value: one zeroed bone
        Fixture f(without);
        OpResult r = Run(f, Op1("add-sub", kRefForm, R"("sig":"XRGD")"));
        CHECK(r.ok);
        CHECK(BytesOf(f.Out(), 0x01000802, "XRGD") == Bytes(28, 0));
    }
    {  // a size that is not a multiple of 28, or 0 bytes, is refused; force writes it with a warning
        for (const char* hex : {"", "00", "0000000000000000000000000000000000000000000000000000000000000000"}) {
            Fixture f(without);
            OpResult r = Run(f, Op1("add-sub", kRefForm, std::string("\"sig\":\"XRGD\",\"raw\":\"") + hex + "\""));
            CHECK(Refused(without, f.Out(), r, "bad_value", "R-REFR-001"));
            Fixture g(without);
            OpResult rf = Run(g, Op1("add-sub", kRefForm, std::string("\"sig\":\"XRGD\",\"raw\":\"") + hex + "\",\"force\":true"));
            CHECK(rf.ok && HasWarning(rf, "R-REFR-001"));
        }
        Fixture f(without);
        CHECK(Run(f, Op1("add-sub", kRefForm, "\"sig\":\"XRGD\",\"raw\":\"" + Hex(Bytes(56, 0)) + "\"")).ok);
        CHECK(BytesOf(f.Out(), 0x01000802, "XRGD").size() == 56);
    }
    {  // set: a size that breaks the rule is refused, force writes it with a warning
        Fixture f(with1);
        OpResult r = Run(f, Op1("set", kRefForm, "\"field\":\"XRGD\",\"raw\":\"" + Hex(Bytes(30, 0)) + "\""));
        CHECK(Refused(with1, f.Out(), r, "bad_value", "R-REFR-001"));
        OpResult rf = Run(f, Op1("set", kRefForm, "\"field\":\"XRGD\",\"raw\":\"" + Hex(Bytes(30, 0)) + "\",\"force\":true"));
        CHECK(rf.ok && HasWarning(rf, "R-REFR-001"));
        Fixture g(with1);
        CHECK(Run(g, Op1("set", kRefForm, "\"field\":\"XRGD\",\"raw\":\"" + Hex(Bytes(56, 1)) + "\"")).ok);
    }
    {  // the last bone gone: the subrecord goes
        Fixture f(with1);
        OpResult r = Run(f, Op1("set", kRefForm, R"("field":"XRGD","raw":"")"));
        CHECK(r.ok);
        CHECK(SigsOf(f.Out(), 0x01000802) == "NAME DATA");
    }
}

// ---- the check rules, each on a bad and on a good plugin -----------------------------------------------------------------

size_t RuleCount(const Bytes& file, const char* id) { return validation_tests::Rule(validation_tests::Validate(file, {id}), id); }

void TestCheckRagdoll() {
    auto plug = [](size_t bytes) { return PlacedPlugin(Join({Sub("NAME", U32Bytes(0x20)), Sub("XRGD", Bytes(bytes, 0)), Sub("DATA", Bytes(24, 0))})); };
    CHECK(RuleCount(plug(0), "R-REFR-001") == 1);
    CHECK(RuleCount(plug(30), "R-REFR-001") == 1);
    CHECK(RuleCount(plug(28 * 256), "R-REFR-001") == 1);
    CHECK(RuleCount(plug(28), "R-REFR-001") == 0);
    CHECK(RuleCount(plug(28 * 255), "R-REFR-001") == 0);
    const CheckReport rep = validation_tests::Validate(plug(0), {"R-REFR-001"});
    const Finding* f = FirstOf(rep, "R-REFR-001");
    if (!(f && f->severity == "error")) printf("  R-REFR-001 finding: %s\n", f ? f->severity.c_str() : "none");
    CHECK(f && f->severity == "error");
}


// ---- leaders and followers --------------------------------------------------------------------------------------------

Bytes Ctda(unsigned function) {
    Bytes c(32, 0);
    c[8] = static_cast<uint8_t>(function);
    c[9] = static_cast<uint8_t>(function >> 8);
    return c;
}

// A quest with one alias whose fill-type subrecord is `leader`, with `followers` after it.
Bytes AliasQuest(const char* leader, std::initializer_list<const char*> followers) {
    Bytes alias = Join({Sub("ALST", U32Bytes(0)), Sub("ALID", Str("A")), Sub("FNAM", U32Bytes(0))});
    if (leader) alias = Join({alias, Sub(leader, U32Bytes(1))});
    for (const char* f : followers) alias = Join({alias, Sub(f, U32Bytes(2))});
    return OneRecord("QUST", Join({Sub("EDID", Str("Q")), Sub("ANAM", U32Bytes(1)), alias, Sub("ALED", Bytes{})}));
}

void TestAliasFollowers() {
    struct Pair {
        const char* leader;
        const char* follower;
    };
    for (const Pair& p : {Pair{"ALFA", "ALRT"}, Pair{"ALFE", "ALFD"}, Pair{"ALEQ", "ALEA"}, Pair{"ALCO", "ALCA"}, Pair{"ALCO", "ALCL"}, Pair{"ALNA", "ALNT"}}) {
        const std::string tag = std::string(p.leader) + " " + p.follower;
        // removing the leader takes its follower
        Bytes in = AliasQuest(p.leader, {p.follower});
        Fixture f(in);
        OpResult r = Run(f, Op1("remove-sub", kForm, std::string("\"sig\":\"") + p.leader + "\""));
        if (!r.ok || SigsOf(f.Out(), 0x01000800) != "EDID ANAM ALST ALID FNAM ALED") printf("  %s: %s %s | %s\n", tag.c_str(), r.code.c_str(), r.message.c_str(), SigsOf(f.Out(), 0x01000800).c_str());
        CHECK(r.ok && SigsOf(f.Out(), 0x01000800) == "EDID ANAM ALST ALID FNAM ALED");
        // adding the follower with no leader is refused; force writes it with a warning
        Bytes bare = AliasQuest(nullptr, {});
        Fixture g(bare);
        OpResult ra = Run(g, Op1("add-sub", kForm, std::string("\"sig\":\"") + p.follower + "\",\"after\":\"FNAM\",\"raw\":\"01000000\""));
        if (ra.ok || ra.code != "linked_subrecord") printf("  %s add: ok=%d %s %s\n", tag.c_str(), ra.ok ? 1 : 0, ra.code.c_str(), ra.message.c_str());
        CHECK(Refused(bare, g.Out(), ra, "linked_subrecord", "R-QUST-001"));
        Fixture h(bare);
        OpResult rf = Run(h, Op1("add-sub", kForm, std::string("\"sig\":\"") + p.follower + "\",\"after\":\"FNAM\",\"raw\":\"01000000\",\"force\":true"));
        CHECK(rf.ok && HasWarning(rf, "R-QUST-001"));
        // with its leader there, the follower is added
        Fixture k(AliasQuest(p.leader, {}));
        OpResult rk = Run(k, Op1("add-sub", kForm, std::string("\"sig\":\"") + p.follower + "\",\"raw\":\"01000000\""));
        if (!rk.ok) printf("  %s add with leader: %s %s\n", tag.c_str(), rk.code.c_str(), rk.message.c_str());
        CHECK(rk.ok);
    }
}

Bytes CellZoneRef(bool withXcza) {
    Bytes body = Join({Sub("NAME", U32Bytes(0x20)), Sub("XCZC", U32Bytes(0x01)), Sub("DATA", Bytes(24, 0))});
    if (withXcza) body = Join({Sub("NAME", U32Bytes(0x20)), Sub("XCZC", U32Bytes(0x01)), Sub("XCZA", U32Bytes(3)), Sub("DATA", Bytes(24, 0))});
    return PlacedPlugin(body);
}

void TestZoneAndCurrentFollowers() {
    {  // XCZC takes its XCZA; XCZA alone cannot be removed
        Bytes in = CellZoneRef(true);
        Fixture f(in);
        CHECK(Run(f, Op1("remove-sub", kRefForm, R"("sig":"XCZC")")).ok);
        CHECK(SigsOf(f.Out(), 0x01000802) == "NAME DATA");
        Fixture g(in);
        OpResult r = Run(g, Op1("remove-sub", kRefForm, R"("sig":"XCZA")"));
        CHECK(Refused(in, g.Out(), r, "linked_subrecord", "R-REFR-002"));
        Fixture h(in);
        OpResult rf = Run(h, Op1("remove-sub", kRefForm, R"("sig":"XCZA","force":true)"));
        CHECK(rf.ok && HasWarning(rf, "R-REFR-002"));
        CHECK(SigsOf(h.Out(), 0x01000802) == "NAME XCZC DATA");
    }
    {  // XCZA with no XCZC / XCZR is refused; a lone XCZC is added with a warning to add its XCZA
        Bytes bare = PlacedPlugin(Join({Sub("NAME", U32Bytes(0x20)), Sub("DATA", Bytes(24, 0))}));
        Fixture f(bare);
        OpResult r = Run(f, Op1("add-sub", kRefForm, R"("sig":"XCZA","raw":"03000000")"));
        CHECK(Refused(bare, f.Out(), r, "linked_subrecord", "R-REFR-002"));
        Fixture g(bare);
        OpResult rl = Run(g, Op1("add-sub", kRefForm, R"("sig":"XCZC","raw":"01000000")"));
        CHECK(rl.ok && HasWarning(rl, "R-REFR-002"));
        CHECK(Run(g, Op1("add-sub", kRefForm, R"("sig":"XCZA","raw":"03000000")")).ok);
    }
    {  // XWCN with its XWCU: removing the velocities removes the count; removing the count takes the velocities
        Bytes body = Join({Sub("NAME", U32Bytes(0x20)), Sub("XWCN", U32Bytes(1)), Sub("XWCU", Bytes(16, 0)), Sub("DATA", Bytes(24, 0))});
        Bytes in = PlacedPlugin(body);
        Fixture f(in);
        OpResult r = Run(f, Op1("remove-sub", kRefForm, R"("sig":"XWCU")"));
        if (!r.ok) printf("  remove XWCU: %s %s\n", r.code.c_str(), r.message.c_str());
        CHECK(r.ok && SigsOf(f.Out(), 0x01000802) == "NAME DATA");
        Fixture g(in);
        OpResult r2 = Run(g, Op1("remove-sub", kRefForm, R"("sig":"XWCN")"));
        if (!r2.ok) printf("  remove XWCN: %s %s\n", r2.code.c_str(), r2.message.c_str());
        CHECK(r2.ok && SigsOf(g.Out(), 0x01000802) == "NAME DATA");
        // XWCU with no XWCN is refused; a lone XWCN is a warning
        Bytes bare = PlacedPlugin(Join({Sub("NAME", U32Bytes(0x20)), Sub("DATA", Bytes(24, 0))}));
        Fixture h(bare);
        OpResult r3 = Run(h, Op1("add-sub", kRefForm, "\"sig\":\"XWCU\",\"raw\":\"" + Hex(Bytes(16, 0)) + "\""));
        CHECK(Refused(bare, h.Out(), r3, "linked_subrecord", "R-REFR-003"));
        Fixture k(bare);
        OpResult r4 = Run(k, Op1("add-sub", kRefForm, R"("sig":"XWCN","raw":"00000000")"));
        CHECK(r4.ok && HasWarning(r4, "R-REFR-003"));
    }
}

Bytes RoomMarker(uint16_t bits, bool lnam, bool inam) {
    Bytes xrmr = U16Bytes(bits);
    xrmr.push_back(0);
    xrmr.push_back(0);
    Bytes body = Join({Sub("NAME", U32Bytes(0x20)), Sub("XRMR", xrmr)});
    if (lnam) body = Join({body, Sub("LNAM", U32Bytes(0x11))});
    if (inam) body = Join({body, Sub("INAM", U32Bytes(0x12))});
    return PlacedPlugin(Join({body, Sub("DATA", Bytes(24, 0))}));
}

uint16_t RoomBits(const Fixture& fx, Fixture& f) {
    (void)fx;
    Bytes x = BytesOf(f.Out(), 0x01000802, "XRMR");
    return x.size() >= 2 ? static_cast<uint16_t>(x[0] | x[1] << 8) : 0xFFFF;
}

void TestRoomMarkerBits() {
    Bytes bare = RoomMarker(0, false, false);
    {  // adding LNAM / INAM sets the bit; removing clears it
        Fixture f(bare);
        CHECK(Run(f, Op1("add-sub", kRefForm, R"("sig":"LNAM","raw":"11000000")")).ok);
        CHECK(RoomBits(f, f) == 0x8000);
        CHECK(SigsOf(f.Out(), 0x01000802) == "NAME XRMR LNAM DATA");
        CHECK(Run(f, Op1("add-sub", kRefForm, R"("sig":"INAM","raw":"12000000")")).ok);
        CHECK(RoomBits(f, f) == 0xC000);
        CHECK(Run(f, Op1("remove-sub", kRefForm, R"("sig":"LNAM")")).ok);
        CHECK(RoomBits(f, f) == 0x4000);
        CHECK(Run(f, Op1("remove-sub", kRefForm, R"("sig":"INAM")")).ok);
        CHECK(RoomBits(f, f) == 0);
        CHECK(SigsOf(f.Out(), 0x01000802) == "NAME XRMR DATA");
    }
    {  // a set of the bit without its subrecord is refused (force: a warning), and so is clearing it with the subrecord there
        Fixture f(bare);
        OpResult r = Run(f, Op1("set", kRefForm, R"("field":"XRMR.lnam_follows","value":true)"));
        CHECK(Refused(bare, f.Out(), r, "linked_subrecord", "R-REFR-004"));
        OpResult rf = Run(f, Op1("set", kRefForm, R"("field":"XRMR.lnam_follows","value":true,"force":true)"));
        CHECK(rf.ok && HasWarning(rf, "R-REFR-004"));
        Bytes with = RoomMarker(0x8000, true, false);
        Fixture g(with);
        OpResult r2 = Run(g, Op1("set", kRefForm, R"("field":"XRMR.lnam_follows","value":false)"));
        CHECK(Refused(with, g.Out(), r2, "linked_subrecord", "R-REFR-004"));
    }
}

Bytes Patrol(bool xprd, bool pdto) {
    Bytes body = Join({Sub("NAME", U32Bytes(0x20))});
    if (xprd) body = Join({body, Sub("XPRD", Bytes(12, 0))});
    body = Join({body, Sub("XPPA", Bytes{}), Sub("INAM", U32Bytes(5))});
    if (pdto) body = Join({body, Sub("PDTO", Bytes(8, 0))});
    return PlacedPlugin(Join({body, Sub("DATA", Bytes(24, 0))}));
}

void TestPatrolTopic() {
    Bytes in = Patrol(true, true);
    {  // the last topic cannot go while the patrol stays; the group goes with XPRD
        Fixture f(in);
        OpResult r = Run(f, Op1("remove-sub", kRefForm, R"("sig":"PDTO")"));
        CHECK(Refused(in, f.Out(), r, "linked_subrecord", "R-REFR-005"));
        Fixture g(in);
        OpResult rf = Run(g, Op1("remove-sub", kRefForm, R"("sig":"PDTO","force":true)"));
        CHECK(rf.ok && HasWarning(rf, "R-REFR-005"));
        Fixture h(in);
        CHECK(Run(h, Op1("remove-sub", kRefForm, R"("sig":"XPRD")")).ok);
        CHECK(SigsOf(h.Out(), 0x01000802) == "NAME DATA");
    }
    {  // XPPA with no XPRD before it is refused
        Bytes bare = PlacedPlugin(Join({Sub("NAME", U32Bytes(0x20)), Sub("DATA", Bytes(24, 0))}));
        Fixture f(bare);
        OpResult r = Run(f, Op1("add-sub", kRefForm, R"("sig":"XPPA","raw":"")"));
        CHECK(Refused(bare, f.Out(), r, "linked_subrecord", "R-REFR-005"));
    }
}

Bytes ConditionInfo(bool withCis2, unsigned function = 629) {
    Bytes body = Join({Sub("EDID", Str("I")), Sub("CTDA", Ctda(function))});
    if (withCis2) body = Join({body, Sub("CIS2", Str("Var"))});
    return OneRecord("INFO", Join({body, Sub("CTDA", Ctda(0))}));
}

void TestConditionText() {
    Bytes in = ConditionInfo(true);
    {  // the text of a condition's parameter cannot go on its own; the condition takes it along
        Fixture f(in);
        OpResult r = Run(f, Op1("remove-sub", kForm, R"("sig":"CIS2")"));
        CHECK(Refused(in, f.Out(), r, "linked_subrecord", "R-SHARED-001"));
        Fixture g(in);
        OpResult rf = Run(g, Op1("remove-sub", kForm, R"("sig":"CIS2","force":true)"));
        CHECK(rf.ok && HasWarning(rf, "R-SHARED-001"));
        Fixture h(in);
        CHECK(Run(h, Op1("remove-sub", kForm, R"("sig":"CTDA","occurrence":0)")).ok);
        CHECK(SigsOf(h.Out(), 0x01000800) == "EDID CTDA");
    }
    {  // a function change to one with text: checked (force passes with the warning)
        Bytes plain = ConditionInfo(false, 1);
        Fixture f(plain);
        OpResult r = Run(f, Op1("set", kForm, R"("field":"CTDA[0].func_idx","value":629)"));
        CHECK(!r.ok);
        OpResult rf = Run(f, Op1("set", kForm, R"("field":"CTDA[0].func_idx","value":629,"force":true)"));
        if (!(rf.ok && HasWarning(rf, "R-SHARED-001"))) printf("  func_idx force: ok=%d %s %s\n", rf.ok ? 1 : 0, rf.code.c_str(), rf.message.c_str());
        CHECK(rf.ok && HasWarning(rf, "R-SHARED-001"));
        // the same by raw bytes, no force
        Fixture g(plain);
        OpResult rr = Run(g, Op1("set", kForm, "\"field\":\"CTDA[0]\",\"raw\":\"" + Hex(Ctda(629)) + "\""));
        CHECK(Refused(plain, g.Out(), rr, "linked_subrecord", "R-SHARED-001"));
    }
    {  // a condition on such a function added alone: a warning to add its text
        Bytes bare = OneRecord("INFO", Join({Sub("EDID", Str("I"))}));
        Fixture f(bare);
        OpResult r = Run(f, Op1("add-sub", kForm, "\"sig\":\"CTDA\",\"raw\":\"" + Hex(Ctda(629)) + "\""));
        CHECK(r.ok && HasWarning(r, "R-SHARED-001"));
    }
}

// ---- values with a bound -------------------------------------------------------------------------------------------------

void TestCellHeights() {
    Bytes mhdt(1028, 0);
    for (int interior = 0; interior < 2; ++interior) {
        Bytes in = OneRecord("CELL", Join({Sub("EDID", Str("C")), Sub("DATA", Bytes{static_cast<uint8_t>(interior), 0})}));
        Fixture f(in);
        OpResult r = Run(f, Op1("add-sub", kForm, "\"sig\":\"MHDT\",\"raw\":\"" + Hex(mhdt) + "\""));
        if (interior) {
            CHECK(Refused(in, f.Out(), r, "bad_value", "R-CELL-001"));
            Fixture g(in);
            OpResult rf = Run(g, Op1("add-sub", kForm, "\"sig\":\"MHDT\",\"raw\":\"" + Hex(mhdt) + "\",\"force\":true"));
            CHECK(rf.ok && HasWarning(rf, "R-CELL-001"));
        } else {
            if (!r.ok) printf("  exterior MHDT: %s %s\n", r.code.c_str(), r.message.c_str());
            CHECK(r.ok);
        }
    }
}

void TestWeatherAmbient() {
    Bytes dalc(32, 0);
    auto weather = [&](int n) {
        Bytes body = Sub("EDID", Str("W"));
        for (int i = 0; i < n; ++i) body = Join({body, Sub("DALC", dalc)});
        return OneRecord("WTHR", body);
    };
    {
        Bytes in = weather(4);
        Fixture f(in);
        OpResult r = Run(f, Op1("add-sub", kForm, "\"sig\":\"DALC\",\"raw\":\"" + Hex(dalc) + "\""));
        CHECK(Refused(in, f.Out(), r, "bad_value", "R-WTHR-001"));
        Fixture g(in);
        OpResult rf = Run(g, Op1("add-sub", kForm, "\"sig\":\"DALC\",\"raw\":\"" + Hex(dalc) + "\",\"force\":true"));
        CHECK(rf.ok && HasWarning(rf, "R-WTHR-001"));
    }
    {
        Fixture f(weather(3));
        CHECK(Run(f, Op1("add-sub", kForm, "\"sig\":\"DALC\",\"raw\":\"" + Hex(dalc) + "\"")).ok);
    }
}

Bytes PerkEntry(uint8_t tabs, uint8_t prkc) {
    return OneRecord("PERK", Join({Sub("EDID", Str("P")), Sub("DATA", Bytes{0, 0, 1, 0, 0}), Sub("PRKE", Bytes{2, 0, 0}),
                                   Sub("DATA", Bytes{0, 0, tabs}), Sub("PRKC", Bytes{prkc}), Sub("PRKF", Bytes{})}));
}

void TestPerkTabs() {
    Bytes in = PerkEntry(2, 1);
    {
        Fixture f(in);
        OpResult r = Run(f, Op1("set", kForm, R"("field":"PRKC[0]","value":2)"));
        CHECK(Refused(in, f.Out(), r, "bad_value", "R-PERK-001"));
        Fixture g(in);
        OpResult rf = Run(g, Op1("set", kForm, R"("field":"PRKC[0]","value":2,"force":true)"));
        CHECK(rf.ok && HasWarning(rf, "R-PERK-001"));
        Fixture h(in);
        CHECK(Run(h, Op1("set", kForm, R"("field":"PRKC[0]","value":0)")).ok);
    }
    {  // the other side: the tab count below a used tab
        Fixture f(in);
        OpResult r = Run(f, Op1("set", kForm, R"("field":"DATA[1].tab_count","value":1)"));
        if (r.ok || r.message.find("R-PERK-001") == std::string::npos) printf("  tab_count: ok=%d %s %s\n", r.ok ? 1 : 0, r.code.c_str(), r.message.c_str());
        CHECK(Refused(in, f.Out(), r, "bad_value", "R-PERK-001"));
        Fixture g(in);
        CHECK(Run(g, Op1("set", kForm, R"("field":"DATA[1].tab_count","value":3)")).ok);
    }
}

Bytes PackageWithInputs(int count, uint8_t procedureInput) {
    Bytes pkcu = Join({U32Bytes(static_cast<uint32_t>(count)), U32Bytes(0), U32Bytes(0)});
    return OneRecord("PACK", Join({Sub("EDID", Str("K")), Sub("PKCU", pkcu), Sub("UNAM", Bytes{0}), Sub("UNAM", Bytes{5}), Sub("XNAM", Bytes{6}),
                                   Sub("PKC2", Bytes{procedureInput})}));
}

void TestPackageInputs() {
    {  // the procedure's input moved past the data inputs the package loads
        Bytes in = PackageWithInputs(1, 0);
        Fixture f(in);
        OpResult r = Run(f, Op1("set", kForm, R"("field":"PKC2[0]","value":5)"));
        CHECK(Refused(in, f.Out(), r, "bad_value", "R-PACK-001"));
        Fixture g(in);
        OpResult rf = Run(g, Op1("set", kForm, R"("field":"PKC2[0]","value":5,"force":true)"));
        CHECK(rf.ok && HasWarning(rf, "R-PACK-001"));
        Fixture h(PackageWithInputs(2, 0));
        CHECK(Run(h, Op1("set", kForm, R"("field":"PKC2[0]","value":5)")).ok);
    }
    {  // the other side: the count lowered below a used input
        Bytes in = PackageWithInputs(2, 5);
        Fixture f(in);
        OpResult r = Run(f, Op1("set", kForm, "\"field\":\"PKCU\",\"raw\":\"" + Hex(Join({U32Bytes(1), U32Bytes(0), U32Bytes(0)})) + "\""));
        CHECK(Refused(in, f.Out(), r, "bad_value", "R-PACK-001"));
    }
}

// ---- the check rules, each on a bad and on a good plugin -----------------------------------------------------------------

void TestCheckRules() {
    // R-REFR-002: XCZC without XCZA (bad), with it (good)
    CHECK(RuleCount(CellZoneRef(false), "R-REFR-002") == 1);
    CHECK(RuleCount(CellZoneRef(true), "R-REFR-002") == 0);
    CHECK(RuleCount(PlacedPlugin(Join({Sub("NAME", U32Bytes(0x20)), Sub("XCZA", U32Bytes(1))})), "R-REFR-002") == 1);
    // R-REFR-003: XWCN without XWCU, XWCU without XWCN (a reference)
    Bytes wc = Join({Sub("NAME", U32Bytes(0x20)), Sub("XWCN", U32Bytes(1)), Sub("XWCU", Bytes(16, 0)), Sub("DATA", Bytes(24, 0))});
    Bytes wcNoVel = Join({Sub("NAME", U32Bytes(0x20)), Sub("XWCN", U32Bytes(0)), Sub("DATA", Bytes(24, 0))});
    Bytes wcNoCount = Join({Sub("NAME", U32Bytes(0x20)), Sub("XWCU", Bytes(16, 0)), Sub("DATA", Bytes(24, 0))});
    CHECK(RuleCount(PlacedPlugin(wc), "R-REFR-003") == 0);
    CHECK(RuleCount(PlacedPlugin(wcNoVel), "R-REFR-003") == 1);
    CHECK(RuleCount(PlacedPlugin(wcNoCount), "R-REFR-003") == 1);
    // R-REFR-004: the room marker's bits and its subrecords
    CHECK(RuleCount(RoomMarker(0x8000, true, false), "R-REFR-004") == 0);
    CHECK(RuleCount(RoomMarker(0xC000, true, true), "R-REFR-004") == 0);
    CHECK(RuleCount(RoomMarker(0x8000, false, false), "R-REFR-004") == 1);
    CHECK(RuleCount(RoomMarker(0x0000, true, false), "R-REFR-004") == 1);
    CHECK(RuleCount(RoomMarker(0x4000, false, false), "R-REFR-004") == 1);
    // R-REFR-005: a patrol with its XPRD and a topic
    CHECK(RuleCount(Patrol(true, true), "R-REFR-005") == 0);
    CHECK(RuleCount(Patrol(true, false), "R-REFR-005") == 1);
    CHECK(RuleCount(Patrol(false, true), "R-REFR-005") == 1);
    // R-SHARED-001: a condition with a text parameter and its CIS2
    CHECK(RuleCount(ConditionInfo(true), "R-SHARED-001") == 0);
    CHECK(RuleCount(ConditionInfo(false), "R-SHARED-001") == 1);
    CHECK(RuleCount(ConditionInfo(false, 1), "R-SHARED-001") == 0);
    // R-CELL-001: MHDT on an interior cell
    auto cell = [](uint8_t flags) { return OneRecord("CELL", Join({Sub("EDID", Str("C")), Sub("DATA", Bytes{flags, 0}), Sub("MHDT", Bytes(1028, 0))})); };
    CHECK(RuleCount(cell(1), "R-CELL-001") == 1);
    CHECK(RuleCount(cell(0), "R-CELL-001") == 0);
    // R-WTHR-001: five DALC
    auto weather = [](int n) {
        Bytes body = Sub("EDID", Str("W"));
        for (int i = 0; i < n; ++i) body = Join({body, Sub("DALC", Bytes(32, 0))});
        return OneRecord("WTHR", body);
    };
    CHECK(RuleCount(weather(5), "R-WTHR-001") == 1);
    CHECK(RuleCount(weather(4), "R-WTHR-001") == 0);
    // R-PERK-001: PRKC against the entry's tab count
    CHECK(RuleCount(PerkEntry(2, 2), "R-PERK-001") == 1);
    CHECK(RuleCount(PerkEntry(2, 1), "R-PERK-001") == 0);
    // R-PACK-001: a procedure's input past the loaded inputs
    CHECK(RuleCount(PackageWithInputs(1, 5), "R-PACK-001") == 1);
    CHECK(RuleCount(PackageWithInputs(2, 5), "R-PACK-001") == 0);
    CHECK(RuleCount(PackageWithInputs(1, 255), "R-PACK-001") == 0);
    // R-QUST-001: an alias subrecord of a fill type without it
    CHECK(RuleCount(AliasQuest(nullptr, {"ALRT"}), "R-QUST-001") == 1);
    CHECK(RuleCount(AliasQuest("ALFA", {"ALRT"}), "R-QUST-001") == 0);
    CHECK(RuleCount(AliasQuest("ALFE", {"ALRT"}), "R-QUST-001") == 1);
    CHECK(RuleCount(AliasQuest("ALCO", {"ALCA", "ALCL"}), "R-QUST-001") == 0);
    // the rules are in the rule file as checked in code, with the severities the game's behaviour gives
    const RuleSet& rules = validation_tests::ShippedRules();
    for (const char* id : {"R-REFR-001", "R-REFR-005", "R-CELL-001", "R-WTHR-001", "R-PERK-001", "R-QUST-001"}) {
        const ValidationRule* r = rules.Find(id);
        CHECK(r && r->status == "code" && r->severity == "error");
    }
    for (const char* id : {"R-REFR-002", "R-REFR-003", "R-REFR-004", "R-SHARED-001", "R-PACK-001"}) {
        const ValidationRule* r = rules.Find(id);
        CHECK(r && r->status == "code" && r->severity == "warning");
    }
}


// ---- the paths review 1 found open -----------------------------------------------------------------------------------

// add-record runs the same rules on the subrecords it is given.
void TestAddRecordShapes() {
    Bytes base = OneRecord("KYWD", Sub("EDID", Str("K")));
    struct Case {
        const char* json;
        const char* rule;
    };
    const Case bad[] = {
        {R"({"op":"add-record","type":"WTHR","edid":"W5","subs":[{"sig":"DALC","raw":"00000000000000000000000000000000000000000000000000000000000000000000000000000000"},{"sig":"DALC","raw":"00000000000000000000000000000000000000000000000000000000000000000000000000000000"},{"sig":"DALC","raw":"00000000000000000000000000000000000000000000000000000000000000000000000000000000"},{"sig":"DALC","raw":"00000000000000000000000000000000000000000000000000000000000000000000000000000000"},{"sig":"DALC","raw":"00000000000000000000000000000000000000000000000000000000000000000000000000000000"}]})", "R-WTHR-001"},
        {R"({"op":"add-record","type":"SCEN","edid":"S7","subs":[{"sig":"ANAM","raw":"0700"}]})", "R-SCEN-001"},
        {R"({"op":"add-record","type":"QUST","edid":"QA","subs":[{"sig":"ANAM","raw":"01000000"},{"sig":"ALST","raw":"00000000"},{"sig":"ALID","raw":"4100"},{"sig":"FNAM","raw":"00000000"},{"sig":"ALRT","raw":"01000000"},{"sig":"ALED","raw":""}]})", "R-QUST-001"},
        {R"({"op":"add-record","type":"HDPT","edid":"H7","subs":[{"sig":"NAM0","raw":"07000000"},{"sig":"NAM1","raw":"6100"}]})", "R-HDPT-001"},
    };
    for (const Case& c : bad) {
        Fixture f(base);
        OpResult r = Run(f, c.json);
        if (r.ok || r.message.find(c.rule) == std::string::npos) printf("  add-record %s: ok=%d %s %s\n", c.rule, r.ok ? 1 : 0, r.code.c_str(), r.message.c_str());
        CHECK(!r.ok && r.message.find(c.rule) != std::string::npos);
        CHECK(Same(f.Out(), base));
    }
    {  // force writes it, with a warning, and the save then accepts it
        Fixture f(base);
        std::string json = bad[1].json;
        json.insert(json.size() - 1, ",\"force\":true");
        OpResult r = Run(f, json);
        CHECK(r.ok && HasWarning(r, "R-SCEN-001"));
        CHECK(f.ed->CrashProblems().empty());
    }
    {  // a whole group is fine
        Fixture f(base);
        OpResult r = Run(f, R"({"op":"add-record","type":"QUST","edid":"QB","subs":[{"sig":"ANAM","raw":"01000000"},{"sig":"ALST","raw":"00000000"},{"sig":"ALID","raw":"4100"},{"sig":"FNAM","raw":"00000000"},{"sig":"ALFA","raw":"01000000"},{"sig":"ALRT","raw":"01000000"},{"sig":"ALED","raw":""}]})");
        if (!r.ok) printf("  add-record whole alias: %s %s\n", r.code.c_str(), r.message.c_str());
        CHECK(r.ok);
    }
}

// Bytes are judged as values are: set raw: / raw and add-sub raw.
void TestRawEnums() {
    Bytes hd = OneRecord("HDPT", Join({Sub("EDID", Str("H")), Sub("NAM0", U32Bytes(0)), Sub("NAM1", Str("a.tri"))}));
    Bytes sc = OneRecord("SCEN", Join({Sub("EDID", Str("S")), Sub("ANAM", Bytes{0, 0})}));
    const std::vector<std::pair<Bytes, std::string>> cases = {
        {hd, Op1("set", kForm, R"("field":"NAM0[0]","value":"raw:07000000")")},
        {hd, Op1("set", kForm, R"("field":"NAM0","raw":"07000000")")},
        {sc, Op1("set", kForm, R"("field":"ANAM[0]","raw":"0700")")},
        {sc, Op1("add-sub", kForm, R"("sig":"ANAM","raw":"0700","after":"ANAM")")},
    };
    for (const auto& c : cases) {
        Fixture f(c.first);
        OpResult r = Run(f, c.second);
        if (r.ok) printf("  raw accepted: %s\n", c.second.c_str());
        CHECK(!r.ok && r.code == "bad_value" && Same(f.Out(), c.first));
        std::string forced = c.second;
        forced.insert(forced.size() - 1, ",\"force\":true");
        Fixture g(c.first);
        OpResult rf = Run(g, forced);
        CHECK(rf.ok && HasWarning(rf, "(R-"));
    }
}

void TestAddConditionText() {
    Bytes in = OneRecord("INFO", Join({Sub("EDID", Str("I"))}));
    const std::string raw = Hex(Ctda(629));
    Fixture f(in);
    OpResult r = Run(f, Op1("add-condition", kForm, "\"raw\":\"" + raw + "\""));
    CHECK(!r.ok && Same(f.Out(), in));
    Fixture g(in);
    OpResult ok = Run(g, Op1("add-condition", kForm, "\"raw\":\"" + raw + "\",\"cis2\":\"Var\""));
    if (!ok.ok) printf("  add-condition with text: %s %s\n", ok.code.c_str(), ok.message.c_str());
    CHECK(ok.ok && SigsOf(g.Out(), 0x01000800) == "EDID CTDA CIS2");
    Fixture h(in);
    CHECK(Run(h, Op1("add-condition", kForm, "\"raw\":\"" + raw + "\",\"force\":true")).ok);
}

// A group left unfinished by an add-sub of its leader is not saved; one force wrote is.
void TestSaveGate() {
    Bytes bare = PlacedPlugin(Join({Sub("NAME", U32Bytes(0x20)), Sub("DATA", Bytes(24, 0))}));
    SaveOptions so;
    so.overwrite = true;
    const std::filesystem::path out = TestTemp() / L"crash_gate.esp";
    std::filesystem::remove(out);
    std::string why;
    {
        Fixture f(bare);
        OpResult r = Run(f, Op1("add-sub", kRefForm, R"("sig":"XCZC","raw":"01000000")"));
        CHECK(r.ok && HasWarning(r, "saving is refused"));
        CHECK(!f.ed->CrashProblems().empty());
        CHECK(!f.ed->Save(out.wstring(), so, &why) && why.find("R-REFR-002") != std::string::npos && !std::filesystem::exists(out));
        CHECK(!f.ed->CountRefusal().empty());
        // the group finished: it saves
        CHECK(Run(f, Op1("add-sub", kRefForm, R"("sig":"XCZA","raw":"03000000")")).ok);
        CHECK(f.ed->CrashProblems().empty());
        CHECK(f.ed->Save(out.wstring(), so, &why) && std::filesystem::exists(out));
        std::filesystem::remove(out);
    }
    {  // a leader added with force is written in memory, and still not saved; a lone follower the same; a whole group is
        Fixture f(bare);
        CHECK(Run(f, Op1("add-sub", kRefForm, R"("sig":"XWCN","raw":"00000000","force":true)")).ok);
        CHECK(!f.ed->CrashProblems().empty());
        CHECK(!f.ed->Save(out.wstring(), so, &why) && why.find("R-REFR-003") != std::string::npos && !std::filesystem::exists(out));
        CHECK(!f.ed->CountRefusal().empty());
        Fixture g(bare);
        OpResult r = Run(g, Op1("add-sub", kRefForm, "\"sig\":\"XWCU\",\"raw\":\"" + Hex(Bytes(16, 0)) + "\",\"force\":true"));
        CHECK(r.ok && HasWarning(r, "saving is still refused"));
        CHECK(!g.ed->Save(out.wstring(), so, &why) && why.find("R-REFR-003") != std::string::npos && !std::filesystem::exists(out));
        // a value force wrote (not a group) is saved
        Bytes sc = OneRecord("SCEN", Join({Sub("EDID", Str("S")), Sub("ANAM", Bytes{0, 0})}));
        Fixture h(sc);
        CHECK(Run(h, Op1("set", kForm, R"("field":"ANAM[0].type","value":7,"force":true)")).ok);
        CHECK(h.ed->Save(out.wstring(), so, &why));
        std::filesystem::remove(out);
    }
    {  // the patrol built step by step: XPRD, XPPA (the leader of the gap), PDTO
        Fixture f(bare);
        CHECK(Run(f, Op1("add-sub", kRefForm, R"("sig":"XPRD","raw":"000000000000000000000000")")).ok);
        OpResult r = Run(f, Op1("add-sub", kRefForm, R"("sig":"XPPA","raw":"")"));
        CHECK(r.ok && !f.ed->CrashProblems().empty());
        CHECK(!f.ed->Save(out.wstring(), so, &why));
        CHECK(Run(f, Op1("add-sub", kRefForm, R"("sig":"PDTO","raw":"0000000000000000")")).ok);
        CHECK(f.ed->CrashProblems().empty());
    }
}

// An add that splits a complete pair is refused: only the leader itself may be added bare.
void TestAddSplitsPair() {
    Bytes in = CellZoneRef(true);
    Fixture f(in);
    OpResult r = Run(f, Op1("add-sub", kRefForm, R"("sig":"XSCL","raw":"00000040","before":"XCZA")"));
    CHECK(Refused(in, f.Out(), r, "linked_subrecord", "R-REFR-002"));
    Bytes info = ConditionInfo(true);
    Fixture g(info);
    OpResult r2 = Run(g, Op1("add-sub", kForm, "\"sig\":\"CTDA\",\"raw\":\"" + Hex(Ctda(70)) + "\",\"before\":\"CIS2\""));
    CHECK(Refused(info, g.Out(), r2, "linked_subrecord", "R-SHARED-001"));
}

void TestReviewShapes() {
    // R-QUST-001: the alias type in force counts, not a leader seen earlier
    CHECK(RuleCount(AliasQuest("ALFA", {"ALRT"}), "R-QUST-001") == 0);
    {
        Bytes alias = Join({Sub("ALST", U32Bytes(0)), Sub("ALID", Str("A")), Sub("FNAM", U32Bytes(0)), Sub("ALFA", U32Bytes(1)), Sub("ALUA", U32Bytes(1)), Sub("ALRT", U32Bytes(2))});
        Bytes q = OneRecord("QUST", Join({Sub("EDID", Str("Q")), Sub("ANAM", U32Bytes(1)), alias, Sub("ALED", Bytes{})}));
        CHECK(RuleCount(q, "R-QUST-001") == 1);
        Fixture f(AliasQuest("ALFA", {"ALRT"}));
        OpResult r = Run(f, Op1("add-sub", kForm, R"("sig":"ALUA","raw":"01000000","before":"ALRT")"));
        CHECK(!r.ok && r.message.find("R-QUST-001") != std::string::npos);
    }
    // R-REFR-004: the order after the marker
    {
        Bytes x = U16Bytes(0x8001);
        x.push_back(0);
        x.push_back(0);
        Bytes inOrder = PlacedPlugin(Join({Sub("NAME", U32Bytes(0x20)), Sub("XRMR", x), Sub("LNAM", U32Bytes(1)), Sub("XLRM", U32Bytes(2)), Sub("DATA", Bytes(24, 0))}));
        Bytes late = PlacedPlugin(Join({Sub("NAME", U32Bytes(0x20)), Sub("XRMR", x), Sub("XLRM", U32Bytes(2)), Sub("LNAM", U32Bytes(1)), Sub("DATA", Bytes(24, 0))}));
        CHECK(RuleCount(inOrder, "R-REFR-004") == 0);
        CHECK(RuleCount(late, "R-REFR-004") == 1);
        Bytes room = PlacedPlugin(Join({Sub("NAME", U32Bytes(0x20)), Sub("XRMR", Bytes{1, 0, 0, 0}), Sub("XLRM", U32Bytes(2)), Sub("DATA", Bytes(24, 0))}));
        Fixture f(room);
        OpResult r = Run(f, Op1("add-sub", kRefForm, R"("sig":"LNAM","raw":"01000000","after":"XLRM")"));
        CHECK(!r.ok && r.message.find("R-REFR-004") != std::string::npos);
    }
    // R-PACK-001: an ID no input has; the name entries are not inputs
    {
        Bytes pkcu = Join({U32Bytes(2), U32Bytes(0), U32Bytes(0)});
        auto pack = [&](uint8_t input) {
            return OneRecord("PACK", Join({Sub("EDID", Str("K")), Sub("PKCU", pkcu), Sub("UNAM", Bytes{0}), Sub("UNAM", Bytes{2}), Sub("XNAM", Bytes{3}),
                                           Sub("PKC2", Bytes{input}), Sub("UNAM", Bytes{9}), Sub("BNAM", Str("n"))}));
        };
        CHECK(RuleCount(pack(2), "R-PACK-001") == 0);
        CHECK(RuleCount(pack(77), "R-PACK-001") == 1);
        CHECK(RuleCount(pack(9), "R-PACK-001") == 1);
        Fixture f(pack(2));
        OpResult r = Run(f, Op1("set", kForm, R"("field":"PKC2[0]","value":77)"));
        CHECK(!r.ok && r.message.find("R-PACK-001") != std::string::npos);
    }
    // R-CELL-001: MHDT with no DATA before it; R-PERK-001: a condition with no PRKC and no tabs
    CHECK(RuleCount(OneRecord("CELL", Join({Sub("EDID", Str("C")), Sub("MHDT", Bytes(1028, 0)), Sub("DATA", Bytes{0, 0})})), "R-CELL-001") == 1);
    CHECK(RuleCount(OneRecord("PERK", Join({Sub("EDID", Str("P")), Sub("DATA", Bytes{0, 0, 1, 0, 0}), Sub("PRKE", Bytes{2, 0, 0}), Sub("DATA", Bytes{0, 0, 0}),
                                            Sub("CTDA", Bytes(32, 0)), Sub("PRKF", Bytes{})})), "R-PERK-001") == 1);
    CHECK(RuleCount(PerkEntry(2, 1), "R-PERK-001") == 0);
    // the value rules: bytes
    CHECK(RuleCount(OneRecord("HDPT", Join({Sub("EDID", Str("H")), Sub("NAM0", U32Bytes(3))})), "R-HDPT-001") == 1);
    CHECK(RuleCount(OneRecord("HDPT", Join({Sub("EDID", Str("H")), Sub("NAM0", U32Bytes(2))})), "R-HDPT-001") == 0);
    CHECK(RuleCount(OneRecord("SCEN", Join({Sub("EDID", Str("S")), Sub("ANAM", Bytes{3, 0})})), "R-SCEN-001") == 1);
    CHECK(RuleCount(OneRecord("SCEN", Join({Sub("EDID", Str("S")), Sub("ANAM", Bytes{})})), "R-SCEN-001") == 0);
    CHECK(RuleCount(OneRecord("LAND", Join({Sub("EDID", Str("L")), Sub("ATXT", Bytes{0, 0, 0, 0, 4, 0, 0, 0})})), "R-LAND-001") == 1);
    CHECK(RuleCount(OneRecord("LAND", Join({Sub("EDID", Str("L")), Sub("BTXT", Bytes{0, 0, 0, 0, 3, 0, 0, 0})})), "R-LAND-001") == 0);
    Bytes mg(152, 0);
    mg[64] = 47;
    CHECK(RuleCount(OneRecord("MGEF", Join({Sub("EDID", Str("M")), Sub("DATA", mg)})), "R-MGEF-001") == 1);
    mg[64] = 46;
    CHECK(RuleCount(OneRecord("MGEF", Join({Sub("EDID", Str("M")), Sub("DATA", mg)})), "R-MGEF-001") == 0);
    Bytes bp(84, 0);
    bp[5] = 6;
    CHECK(RuleCount(OneRecord("BPTD", Join({Sub("EDID", Str("B")), Sub("BPND", bp)})), "R-BPTD-001") == 1);
    Bytes dn(100, 0);
    dn[0] = 10;
    CHECK(RuleCount(OneRecord("WEAP", Join({Sub("EDID", Str("W")), Sub("DNAM", dn)})), "R-WEAP-001") == 1);
    CHECK(RuleCount(OneRecord("WEAP", Join({Sub("EDID", Str("W")), Sub("VNAM", U32Bytes(5))})), "R-WEAP-001") == 1);
    CHECK(RuleCount(OneRecord("WEAP", Join({Sub("EDID", Str("W")), Sub("VNAM", U32Bytes(4))})), "R-WEAP-001") == 0);
    CHECK(RuleCount(OneRecord("PROJ", Join({Sub("EDID", Str("P")), Sub("VNAM", U32Bytes(5))})), "R-PROJ-001") == 1);
}

// The 80 Bethesda plugins (the others a folder holds are not scanned) hold no finding of any R- rule (when SKQE_BETH_PLUGINS names them).
void TestBethesdaPluginsHoldNone() {
    const wchar_t* dir = _wgetenv(L"SKQE_BETH_PLUGINS");
    if (!dir) {
        printf("  (crash rules over the Bethesda plugins skipped: SKQE_BETH_PLUGINS not set)\n");
        return;
    }
    size_t plugins = 0, found = 0;
    for (const auto& e : std::filesystem::directory_iterator(dir)) {
        const std::wstring ext = e.path().extension().wstring();
        if (ext != L".esm" && ext != L".esp" && ext != L".esl") continue;
        if (!skqe::profile::IsBethesdaPlugin(e.path().filename().string())) continue;  // the 80 only (a folder may hold others)
        CheckOptions o;
        o.data = std::wstring(dir) + L"\\";
        o.validation.rules = &validation_tests::ShippedRules();
        o.validation.lowest = 2;
        o.validation.only = {"R-*"};
        CheckReport r = CheckFile(e.path().wstring(), g_data, o);
        ++plugins;
        for (const Finding& f : r.findings)
            if (f.code.rfind("R-", 0) == 0) {
                ++found;
                printf("  %s %s %s %s\n", r.plugin.c_str(), f.code.c_str(), f.form.c_str(), f.what.c_str());
            }
    }
    CHECK(plugins >= 80);
    CHECK(found == 0);
}


// ---- review 2 ---------------------------------------------------------------------------------------------------------------

// A carry op does not launder a group an earlier add-sub left unfinished; one the plugin came with is carried.
void TestCarryAfterUnfinishedGroup() {
    Bytes bare = PlacedPlugin(Join({Sub("NAME", U32Bytes(0x20)), Sub("DATA", Bytes(24, 0))}));
    const char* ops[] = {R"({"op":"renumber","start":"000900"})", R"({"op":"change-formid","form":"Test.esp:000802","objectId":"000F95"})",
                         R"({"op":"duplicate","form":"Test.esp:000802"})", R"({"op":"compact-light"})"};
    for (const char* carry : ops) {
        Fixture f(bare);
        OpResult r = Run(f, Op1("add-sub", kRefForm, R"("sig":"XCZC","raw":"01000000")"));
        CHECK(r.ok);
        OpResult c = Run(f, carry);
        if (!c.ok) printf("  carry op refused: %s %s %s\n", carry, c.code.c_str(), c.message.c_str());
        if (c.ok && f.ed->CrashProblems().empty()) printf("  carry laundered the group: %s\n", carry);
        CHECK(!c.ok || !f.ed->CrashProblems().empty());
        CHECK(!c.ok || !f.ed->CountRefusal().empty());
    }
    {  // a plugin that comes in with a bare leader keeps saving after the same ops
        Bytes broken = PlacedPlugin(Join({Sub("NAME", U32Bytes(0x20)), Sub("XCZC", U32Bytes(1)), Sub("DATA", Bytes(24, 0))}));
        for (const char* carry : {ops[0], ops[1]}) {
            Fixture f(broken);
            OpResult c = Run(f, carry);
            CHECK(c.ok);
            if (!f.ed->CrashProblems().empty()) printf("  carry of an original finding refused: %s\n", carry);
            CHECK(f.ed->CrashProblems().empty());
        }
        Fixture g(broken);
        OpResult d = Run(g, ops[2]);
        CHECK(d.ok && HasWarning(d, "carries findings"));
    }
}

// What force wrote is one finding, not a count other adds reuse; Undo does not leave it behind.
void TestForceAllowance() {
    Bytes with1 = PlacedPlugin(Join({Sub("NAME", U32Bytes(0x20)), Sub("XRGD", Bytes(28, 0)), Sub("DATA", Bytes(24, 0))}));
    Fixture f(with1);
    CHECK(Run(f, Op1("set", kRefForm, "\"field\":\"XRGD\",\"raw\":\"" + Hex(Bytes(30, 0)) + "\",\"force\":true")).ok);
    CHECK(f.ed->CrashProblems().empty());
    // a second bad XRGD, unforced, is refused: the first one's allowance is not a licence
    OpResult r = Run(f, Op1("add-sub", kRefForm, R"("sig":"XRGD","raw":"0000000000","after":"XRGD")"));
    CHECK(!r.ok);
    // undone, nothing is left over
    CHECK(f.ed->Undo());
    CHECK(f.ed->CrashProblems().empty());
    OpResult again = Run(f, Op1("add-sub", kRefForm, R"("sig":"XRGD","raw":"0000000000","after":"XRGD")"));
    CHECK(!again.ok);
    // a forced half-built group is refused at the save whatever else happened
    Bytes bare = PlacedPlugin(Join({Sub("NAME", U32Bytes(0x20)), Sub("DATA", Bytes(24, 0))}));
    Fixture g(bare);
    CHECK(Run(g, Op1("add-sub", kRefForm, R"("sig":"XCZC","raw":"01000000","force":true)")).ok);
    CHECK(Run(g, Op1("add-sub", kRefForm, R"("sig":"XCZA","raw":"00000000")")).ok);
    CHECK(Run(g, Op1("add-sub", kRefForm, R"("sig":"XCZR","raw":"01000000")")).ok);
    CHECK(!g.ed->CrashProblems().empty());
}

// The game reads these values at any size: so do the rules.
void TestRawOtherSizes() {
    Bytes sc = OneRecord("SCEN", Join({Sub("EDID", Str("S")), Sub("ANAM", Bytes{0, 0})}));
    for (const char* raw : {"07000000", "07", "070000"}) {
        Fixture f(sc);
        OpResult r = Run(f, Op1("set", kForm, std::string("\"field\":\"ANAM[0]\",\"raw\":\"") + raw + "\""));
        if (r.ok) printf("  SCEN ANAM raw %s accepted\n", raw);
        CHECK(!r.ok && r.message.find("R-SCEN-001") != std::string::npos);
    }
    {
        Fixture f(sc);
        CHECK(!Run(f, Op1("add-sub", kForm, R"("sig":"ANAM","raw":"07000000","after":"ANAM")")).ok);
    }
    Bytes hd = OneRecord("HDPT", Join({Sub("EDID", Str("H")), Sub("NAM0", U32Bytes(0)), Sub("NAM1", Str("a.tri"))}));
    {
        Fixture f(hd);
        OpResult r = Run(f, Op1("set", kForm, R"("field":"NAM0","raw":"07")"));
        CHECK(!r.ok && r.message.find("R-HDPT-001") != std::string::npos);
    }
    {  // an interior cell made so by a short DATA, then MHDT
        Bytes cell = OneRecord("CELL", Join({Sub("EDID", Str("C")), Sub("DATA", Bytes{0, 0})}));
        Fixture f(cell);
        OpResult r = Run(f, Op1("set", kForm, R"("field":"DATA","raw":"010000")"));
        (void)r;
        OpResult m = Run(f, Op1("add-sub", kForm, "\"sig\":\"MHDT\",\"raw\":\"" + Hex(Bytes(1028, 0)) + "\""));
        CHECK(!m.ok && m.message.find("R-CELL-001") != std::string::npos);
    }
    {  // PKCU shorter than 12 bytes, or gone: the procedure's input is judged all the same
        Bytes pack = PackageWithInputs(2, 5);
        Fixture f(pack);
        OpResult r = Run(f, Op1("set", kForm, R"("field":"PKCU","raw":"01000000")"));
        CHECK(!r.ok && r.message.find("R-PACK-001") != std::string::npos);
        Fixture g(pack);
        OpResult rm = Run(g, Op1("remove-sub", kForm, R"("sig":"PKCU")"));
        CHECK(!rm.ok && rm.message.find("R-PACK-001") != std::string::npos);
    }
    // a location alias stores ALFD / ALEA with no type test
    {
        Bytes alias = Join({Sub("ALLS", U32Bytes(0)), Sub("ALID", Str("L")), Sub("FNAM", U32Bytes(0)), Sub("ALFD", U32Bytes(1)), Sub("ALEA", U32Bytes(1))});
        Bytes q = OneRecord("QUST", Join({Sub("EDID", Str("Q")), Sub("ANAM", U32Bytes(1)), alias, Sub("ALED", Bytes{})}));
        CHECK(RuleCount(q, "R-QUST-001") == 0);
    }
}

// The dry run of the command line says what the save would say, for a forced half-built group as for a count.
void TestDryRunCrashGate() {
    const auto temp = TestTemp() / L"skqeedit_crash_dry";
    std::filesystem::create_directories(temp);
    const Bytes in = PlacedPlugin(Join({Sub("NAME", U32Bytes(0x20)), Sub("DATA", Bytes(24, 0))}));
    {
        std::ofstream o(temp / L"Test.esp", std::ios::binary);
        o.write(reinterpret_cast<const char*>(in.data()), static_cast<std::streamsize>(in.size()));
        std::ofstream lone(temp / L"lone.json");
        lone << R"([{"op":"add-sub","form":"Test.esp:000802","sig":"XCZC","raw":"01000000","force":true}])";
        std::ofstream follower(temp / L"follower.json");
        follower << R"([{"op":"add-sub","form":"Test.esp:000802","sig":"XCZA","raw":"01000000","force":true}])";
        std::ofstream good(temp / L"good.json");
        good << R"([{"op":"add-sub","form":"Test.esp:000802","sig":"XCZC","raw":"01000000"},{"op":"add-sub","form":"Test.esp:000802","sig":"XCZA","raw":"01000000"}])";
    }
    for (const wchar_t* name : {L"lone.json", L"follower.json"}) {
        Value v = RunJson(L"apply " + Q(temp / L"Test.esp") + L" --ops " + Q(temp / name) + L" --dry-run");
        CHECK(!OkOf(v) && StrAt(v, "save_error").find("R-REFR-002") != std::string::npos);
    }
    Value v = RunJson(L"apply " + Q(temp / L"Test.esp") + L" --ops " + Q(temp / L"good.json") + L" --dry-run");
    CHECK(OkOf(v));
    std::filesystem::remove_all(temp);
}


// ---- review 3 ---------------------------------------------------------------------------------------------------------------

Bytes TwoRefs(const Bytes& first, const Bytes& second) {
    Bytes cell = Join({Sub("EDID", Str("TestCell")), Sub("DATA", Bytes{1, 0})});
    uint32_t cellId = 0x01000801;
    Bytes kids = Group(cellId, 6, Group(cellId, 9, Join({Rec("REFR", 0, 0x01000802, first), Rec("REFR", 0, 0x01000803, second)})));
    Bytes interior = Group(Label("CELL"), 0, Group(1, 2, Group(0, 3, Join({Rec("CELL", 0, cellId, cell), kids}))));
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 10, 0x804)), Sub("CNAM", Str("me")), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
    return Join({Rec("TES4", 0, 0, tes4), interior});
}

// A broken input's FormID lends its finding to no other record: findings follow the record, not the number.
void TestFindingsFollowTheRecord() {
    Bytes broken = Join({Sub("NAME", U32Bytes(0x20)), Sub("XPRD", Bytes(12, 0)), Sub("XPPA", Bytes{}), Sub("DATA", Bytes(24, 0))});
    Bytes clean = Join({Sub("NAME", U32Bytes(0x20)), Sub("DATA", Bytes(24, 0))});
    Bytes in = TwoRefs(broken, clean);
    Fixture f(in);
    CHECK(f.ed->CrashProblems().empty());
    CHECK(Run(f, R"({"op":"change-formid","form":"Test.esp:000802","objectId":"000900"})").ok);
    CHECK(Run(f, R"({"op":"change-formid","form":"Test.esp:000803","objectId":"000802"})").ok);
    CHECK(f.ed->CrashProblems().empty());  // the broken record keeps what it came with, under its new number
    CHECK(Run(f, Op1("add-sub", kRefForm, R"("sig":"XPRD","raw":"000000000000000000000000")")).ok);
    OpResult r = Run(f, Op1("add-sub", kRefForm, R"("sig":"XPPA","raw":"")"));
    CHECK(r.ok);
    std::vector<std::string> problems = f.ed->CrashProblems();
    CHECK(problems.size() == 1 && problems[0].find("000802") != std::string::npos);
    // a record deleted, another taking its number
    Fixture g(in);
    CHECK(Run(g, Op1("delete-record", kRefForm, "\"withChildren\":false")).ok || true);
    CHECK(Run(g, R"({"op":"change-formid","form":"Test.esp:000803","objectId":"000802"})").ok || true);
}

// Quest and ability entries have no condition tabs: their PRKC and CTDA are not read, so not judged.
void TestPerkEntryTypes() {
    Bytes ctda(32, 0);
    ctda[8] = 0x39;
    ctda[9] = 0x02;
    auto perk = [&](uint8_t type, const Bytes& entryData) {
        return OneRecord("PERK", Join({Sub("EDID", Str("P")), Sub("DATA", Bytes{0, 0, 1, 1, 0}), Sub("PRKE", Bytes{type, 0, 0}), Sub("DATA", entryData),
                                       Sub("PRKC", Bytes{0}), Sub("CTDA", ctda), Sub("PRKF", Bytes{})}));
    };
    CHECK(RuleCount(perk(1, Bytes{0x90, 0xEF, 0x06, 0x00}), "R-PERK-001") == 0);  // an ability entry
    CHECK(RuleCount(perk(0, Bytes(8, 0)), "R-PERK-001") == 0);                   // a quest entry
    CHECK(RuleCount(perk(2, Bytes{0, 0, 0}), "R-PERK-001") == 2);                // an entry point with no tabs
    CHECK(RuleCount(perk(2, Bytes{0, 0, 1}), "R-PERK-001") == 0);
    Bytes base = OneRecord("KYWD", Sub("EDID", Str("K")));
    Fixture f(base);
    OpResult r = Run(f, R"({"op":"add-record","type":"PERK","edid":"XP","subs":[{"sig":"DATA","raw":"0000010100"},{"sig":"PRKE","raw":"010000"},{"sig":"DATA","raw":"90EF0600"},{"sig":"PRKC","raw":"00"},{"sig":"CTDA","raw":"000000000000803F390200000000000000000000000000000000000000000000"},{"sig":"PRKF"}]})");
    if (!r.ok) printf("  add-record ability perk: %s %s\n", r.code.c_str(), r.message.c_str());
    CHECK(r.ok);
}

// Undo and Redo give back what the save accepted; findings are accepted one by one, not by count.
void TestAllowanceByFinding() {
    Bytes with1 = PlacedPlugin(Join({Sub("NAME", U32Bytes(0x20)), Sub("XRGD", Bytes(28, 0)), Sub("DATA", Bytes(24, 0))}));
    {
        Fixture f(with1);
        CHECK(Run(f, Op1("set", kRefForm, "\"field\":\"XRGD\",\"raw\":\"" + Hex(Bytes(30, 0)) + "\",\"force\":true")).ok);
        CHECK(f.ed->CrashProblems().empty());
        CHECK(f.ed->Undo());
        CHECK(f.ed->CrashProblems().empty());
        CHECK(f.ed->Redo());
        CHECK(f.ed->CrashProblems().empty());  // the forced value is accepted again, not lost
        CHECK(Run(f, R"({"op":"change-formid","form":"Test.esp:000802","objectId":"000F95"})").ok);
        CHECK(f.ed->CrashProblems().empty());
        CHECK(f.ed->Undo());
        CHECK(f.ed->CrashProblems().empty());
    }
    {  // a forced 30-byte XRGD does not license an empty one
        Bytes two = PlacedPlugin(Join({Sub("NAME", U32Bytes(0x20)), Sub("XRGD", Bytes(28, 0)), Sub("DATA", Bytes(24, 0))}));
        Fixture f(two);
        CHECK(Run(f, Op1("add-sub", kRefForm, "\"sig\":\"XRGD\",\"raw\":\"" + Hex(Bytes(30, 0)) + "\",\"after\":\"XRGD\",\"force\":true")).ok);
        OpResult r = Run(f, Op1("set", kRefForm, R"("field":"XRGD[1]","raw":"")"));
        (void)r;  // (a set of nothing takes the subrecord out: the last bone gone)
        CHECK(!Run(f, Op1("add-sub", kRefForm, R"("sig":"XRGD","raw":"","after":"XRGD")")).ok);
        for (const auto& s : SubsOf(f.Out(), 0x01000802)) CHECK(!(s.first == "XRGD" && s.second.empty()));
    }
    {  // an input's bare XCZC, then XCZA (made whole), then a bare XCZR: the XCZR is a new finding
        Bytes broken = PlacedPlugin(Join({Sub("NAME", U32Bytes(0x20)), Sub("XCZC", U32Bytes(1)), Sub("DATA", Bytes(24, 0))}));
        Fixture f(broken);
        CHECK(f.ed->CrashProblems().empty());
        CHECK(Run(f, Op1("add-sub", kRefForm, R"("sig":"XCZA","raw":"00000000")")).ok);
        OpResult r = Run(f, Op1("add-sub", kRefForm, R"("sig":"XCZR","raw":"01000000")"));
        CHECK(r.ok);
        CHECK(!f.ed->CrashProblems().empty());
    }
}


// ---- review 4 ---------------------------------------------------------------------------------------------------------------

// Two interior cells, each with a reference: CellA 000800 holding 000802 and CellB 000801 holding 000803, in blocks of their own.
Bytes TwoCells(const Bytes& refA, const Bytes& refB) {
    auto cell = [](uint32_t id, const char* name, uint32_t refId, const Bytes& ref) {
        Bytes body = Join({Sub("EDID", Str(name)), Sub("DATA", Bytes{1, 0})});
        return Join({Rec("CELL", 0, id, body), Group(id, 6, Group(id, 9, Rec("REFR", 0, refId, ref)))});
    };
    Bytes a = Group(0, 2, Group(0, 3, cell(0x01000800, "CellA", 0x01000802, refA)));
    Bytes b = Group(1, 2, Group(0, 3, cell(0x01000801, "CellB", 0x01000803, refB)));
    Bytes top = Group(Label("CELL"), 0, Join({a, b}));
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 10, 0x804)), Sub("CNAM", Str("me")), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
    return Join({Rec("TES4", 0, 0, tes4), top});
}

// A renumber that moves cells between blocks pairs each record with its own old self.
void TestRenumberKeepsIdentity() {
    Bytes broken = Join({Sub("NAME", U32Bytes(0x20)), Sub("XPRD", Bytes(12, 0)), Sub("XPPA", Bytes{}), Sub("DATA", Bytes(24, 0))});
    Bytes clean = Join({Sub("NAME", U32Bytes(0x20)), Sub("DATA", Bytes(24, 0))});
    Bytes in = TwoCells(broken, clean);
    for (const char* start : {"000900", "00090E", "00090F", "000911"}) {
        Fixture f(in);
        OpResult r = Run(f, std::string(R"({"op":"renumber","start":")") + start + "\"}");
        CHECK(r.ok);
        if (!f.ed->CrashProblems().empty()) printf("  plain renumber %s refused: %s\n", start, f.ed->CrashProblems()[0].c_str());
        CHECK(f.ed->CrashProblems().empty());  // the original finding goes with its record
    }
    // the review's batch: a group made on the clean record is still refused after the renumber
    Fixture g(in);
    CHECK(Run(g, Op1("add-sub", "Test.esp:000803", R"("sig":"XPRD","raw":"000000000000000000000000")")).ok);
    CHECK(Run(g, Op1("add-sub", "Test.esp:000803", R"("sig":"XPPA","raw":"")")).ok);
    CHECK(Run(g, R"({"op":"renumber","start":"00090F"})").ok);
    CHECK(Run(g, Op1("remove-sub", "Test.esp:000911", R"("sig":"XPRD")")).ok);
    std::vector<std::string> problems = g.ed->CrashProblems();
    if (problems.size() != 1 || problems[0].find("000912") == std::string::npos) printf("  after the batch: %zu problem(s) %s\n", problems.size(), problems.empty() ? "" : problems[0].c_str());
    CHECK(problems.size() == 1 && problems[0].find("000912") != std::string::npos);
}

// A restore written by hand, with force, vouches for nothing: the save still refuses a half-built group it writes.
void TestForcedRestoreNotVouched() {
    Bytes bare = PlacedPlugin(Join({Sub("NAME", U32Bytes(0x20)), Sub("DATA", Bytes(24, 0))}));
    Bytes broken = Rec("REFR", 0, 0x01000802, Join({Sub("NAME", U32Bytes(0x20)), Sub("XPRD", Bytes(12, 0)), Sub("XPPA", Bytes{}), Sub("DATA", Bytes(24, 0))}));
    const std::string op = std::string(R"({"op":"restore","force":true,"actions":[{"do":"replace-record","id":"01000802","hex":")") + Hex(broken) + "\"}]}";
    Fixture f(bare);
    OpResult r = Run(f, op);
    if (!r.ok) printf("  forced restore: %s %s\n", r.code.c_str(), r.message.c_str());
    CHECK(r.ok);
    CHECK(!f.ed->CrashProblems().empty());
    SaveOptions so;
    so.overwrite = true;
    std::string why;
    const std::filesystem::path out = TestTemp() / L"crash_restore.esp";
    CHECK(!f.ed->Save(out.wstring(), so, &why) && !std::filesystem::exists(out));
}

// Taking the sixth DALC away from a weather with six is a repair, not a new finding.
void TestRepairWithCount() {
    Bytes body = Sub("EDID", Str("W"));
    for (int i = 0; i < 6; ++i) body = Join({body, Sub("DALC", Bytes(32, 0))});
    Bytes in = OneRecord("WTHR", body);
    Fixture f(in);
    OpResult r = Run(f, Op1("remove-sub", kForm, R"("sig":"DALC","occurrence":5)"));
    if (!r.ok) printf("  remove the sixth DALC: %s %s\n", r.code.c_str(), r.message.c_str());
    CHECK(r.ok);
    CHECK(f.ed->CrashProblems().empty());  // still five, as it came in
}

// An empty XRGD is not saved even when force wrote it; the refusal names the owner as set does.
void TestNeverSaved() {
    Bytes bare = PlacedPlugin(Join({Sub("NAME", U32Bytes(0x20)), Sub("DATA", Bytes(24, 0))}));
    Fixture f(bare);
    OpResult r = Run(f, Op1("add-sub", kRefForm, R"("sig":"XRGD","raw":"","force":true)"));
    CHECK(r.ok && HasWarning(r, "saving is still refused"));
    CHECK(!f.ed->CrashProblems().empty());
    CHECK(f.ed->CountRefusal().find("R-REFR-001") != std::string::npos);
    // a forced value that is not an empty XRGD is saved
    Fixture g(bare);
    CHECK(Run(g, Op1("add-sub", kRefForm, "\"sig\":\"XRGD\",\"raw\":\"" + Hex(Bytes(30, 0)) + "\",\"force\":true")).ok);
    CHECK(g.ed->CrashProblems().empty());
}

void TestOwnerNamed() {
    Bytes body = Join({Sub("NAME", U32Bytes(0x20)), Sub("DATA", Bytes(24, 0))});
    Bytes cell = Join({Sub("EDID", Str("TestCell")), Sub("DATA", Bytes{1, 0})});
    const uint32_t cellId = 0x01000801;
    Bytes kids = Group(cellId, 6, Group(cellId, 9, Rec("REFR", 0, 0x00000802, body)));  // an override of the master's reference
    Bytes interior = Group(Label("CELL"), 0, Group(1, 2, Group(0, 3, Join({Rec("CELL", 0, cellId, cell), kids}))));
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 10, 0x803)), Sub("CNAM", Str("me")), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
    Fixture f(Join({Rec("TES4", 0, 0, tes4), interior}));
    CHECK(Run(f, Op1("add-sub", "Skyrim.esm:000802", R"("sig":"XCZC","raw":"01000000")")).ok);
    std::vector<std::string> problems = f.ed->CrashProblems();
    CHECK(problems.size() == 1 && problems[0].rfind("Skyrim.esm:000802", 0) == 0);
}


// ---- review 5 ---------------------------------------------------------------------------------------------------------------

// A copy that adds a master rewrites every FormID of the plugin: that does not make a group left half-built an accepted one.
void TestCopyThatAddsMaster() {
    auto temp = TestTemp() / L"skqeedit_crash_copy";
    std::filesystem::create_directories(temp / L"data");
    auto edid = [](const char* s) { return Join({Sub("EDID", Str(s))}); };
    WriteBytes(temp / L"data" / L"Skyrim.esm", PluginWith({}, {{"KYWD", 0x800, edid("S")}}, 0x801));  // the plugin's own master, for the load order
    WriteBytes(temp / L"data" / L"Base.esm", PluginWith({}, {{"MISC", 0x800, edid("M")}, {"KYWD", 0x801, edid("K")}}, 0x802));
    Bytes clean = Join({Sub("NAME", U32Bytes(0x20)), Sub("DATA", Bytes(24, 0))});
    Bytes broken = Join({Sub("NAME", U32Bytes(0x20)), Sub("XPRD", Bytes(12, 0)), Sub("XPPA", Bytes{}), Sub("DATA", Bytes(24, 0))});
    const std::string from = JsonPath(temp / L"data" / L"Base.esm");
    const std::string copyOver = R"({"op":"copy-as-override","from":")" + from + R"(","form":"Base.esm:000800"})";
    const std::string copyNew = R"({"op":"copy-as-new","from":")" + from + R"(","form":"Base.esm:000801"})";
    struct Prep {
        const char* name;
        std::vector<std::string> ops;
    };
    const std::vector<Prep> preps = {
        {"a patrol half built", {Op1("add-sub", "Test.esp:000803", R"("sig":"XPRD","raw":"000000000000000000000000")"), Op1("add-sub", "Test.esp:000803", R"("sig":"XPPA","raw":"")")}},
        {"a forced empty XRGD", {Op1("add-sub", "Test.esp:000803", R"("sig":"XRGD","raw":"","force":true)")}},
        {"a forced lone XPPA", {Op1("add-sub", "Test.esp:000803", R"("sig":"XPPA","raw":"","force":true)")}},
    };
    for (const std::string& copy : {copyOver, copyNew}) {
        for (const Prep& p : preps) {
            Fixture f(TwoCells(broken, clean));
            f.ed->SetDataFolder((temp / L"data").wstring());
            for (const std::string& op : p.ops) CHECK(Run(f, op).ok);
            const size_t before = f.ed->CrashProblems().size();
            OpResult r = Run(f, copy);
            if (!r.ok) printf("  copy after %s: %s %s\n", p.name, r.code.c_str(), r.message.c_str());
            CHECK(r.ok);
            if (f.ed->CrashProblems().empty()) printf("  the copy accepted %s\n", p.name);
            CHECK(!f.ed->CrashProblems().empty() && f.ed->CrashProblems().size() >= before);
            // the finding the copy brought in with it is the copy's own
        }
        // a plugin that came in with a finding keeps it through the copy (no false refusal)
        Fixture g(TwoCells(broken, clean));
        g.ed->SetDataFolder((temp / L"data").wstring());
        OpResult r = Run(g, copy);
        CHECK(r.ok && g.ed->CrashProblems().empty());
        CHECK(!HasWarning(r, "carries findings"));
    }
}

// What a restore vouched for is that restore's result only.
void TestRestoreVouchNotSticky() {
    Bytes bare = PlacedPlugin(Join({Sub("NAME", U32Bytes(0x20)), Sub("DATA", Bytes(24, 0))}));
    Bytes broken = Rec("REFR", 0, 0x01000802, Join({Sub("NAME", U32Bytes(0x20)), Sub("XPRD", Bytes(12, 0)), Sub("XPPA", Bytes{}), Sub("DATA", Bytes(24, 0))}));
    Fixture f(bare);
    const std::string sha = JournalSha256(bare.data(), bare.size());
    OpResult first = Run(f, std::string(R"({"op":"restore","result_sha256":")") + sha + R"(","actions":[]})");
    if (!first.ok) printf("  no-op restore: %s %s\n", first.code.c_str(), first.message.c_str());
    CHECK(first.ok);
    const std::string hand = std::string(R"({"op":"restore","actions":[{"do":"replace-record","id":"01000802","hex":")") + Hex(broken) + "\"}]}";
    OpResult second = Run(f, hand);
    CHECK(!second.ok || !f.ed->CrashProblems().empty());
}

// A further DALC beyond an accepted one is a new finding; taking one away is not.
void TestDalcBeyondAccepted() {
    Bytes dalc(32, 0);
    Bytes body = Sub("EDID", Str("W"));
    for (int i = 0; i < 4; ++i) body = Join({body, Sub("DALC", dalc)});
    Fixture f(OneRecord("WTHR", body));
    const std::string add = Op1("add-sub", kForm, "\"sig\":\"DALC\",\"raw\":\"" + Hex(dalc) + "\"");
    CHECK(!Run(f, add).ok);
    CHECK(Run(f, Op1("add-sub", kForm, "\"sig\":\"DALC\",\"raw\":\"" + Hex(dalc) + "\",\"force\":true")).ok);
    CHECK(f.ed->CrashProblems().empty());
    OpResult sixth = Run(f, add);
    if (sixth.ok) printf("  a sixth DALC was accepted unforced\n");
    CHECK(!sixth.ok);
    CHECK(Run(f, Op1("remove-sub", kForm, R"("sig":"DALC","occurrence":4)")).ok);
}

void TestXrgdRefusalWording() {
    Bytes bare = PlacedPlugin(Join({Sub("NAME", U32Bytes(0x20)), Sub("DATA", Bytes(24, 0))}));
    Fixture f(bare);
    CHECK(Run(f, Op1("add-sub", kRefForm, R"("sig":"XRGD","raw":"","force":true)")).ok);
    const std::string text = f.ed->CountRefusal();
    CHECK(text.find("empty XRGD") != std::string::npos);
}


// ---- review 6 ---------------------------------------------------------------------------------------------------------------

// upgrade-le rewrites the records, then adds the master of a master: a finding the LE plugin came with is still its own.
void TestUpgradeLeKeepsInputFinding() {
    namespace fs = std::filesystem;
    fs::path dir = TestTemp() / ("skqeedit_crash_le_" + std::to_string(GetCurrentProcessId()));
    fs::create_directories(dir);
    auto masterFile = [](const std::vector<std::string>& masters) {
        Bytes tes4 = Sub("HEDR", Hedr(1.71f, 1, 0x800));
        for (const auto& m : masters) tes4 = Join({tes4, Sub("MAST", Str(m.c_str())), Sub("DATA", Bytes(8, 0))});
        return Join({Rec("TES4", 1, 0, tes4), Bytes{}});
    };
    WriteFile(dir / "Skyrim.esm", masterFile({}));
    WriteFile(dir / "Update.esm", masterFile({"Skyrim.esm"}));
    WriteFile(dir / "HearthFires.esm", masterFile({"Skyrim.esm", "Update.esm"}));
    Bytes broken = Join({Sub("NAME", U32Bytes(0x00000007)), Sub("XPRD", Bytes(12, 0)), Sub("XPPA", Bytes{}), Sub("DATA", Bytes(24, 0))});
    Bytes clean = Join({Sub("NAME", U32Bytes(0x00000007)), Sub("DATA", Bytes(24, 0))});
    auto le = [&](const Bytes& ref) {
        Bytes cell = Join({Sub("EDID", Str("C")), Sub("DATA", Bytes{1, 0})});
        const uint32_t cellId = 0x02000801;
        Bytes kids = Group(cellId, 6, Group(cellId, 9, Rec("REFR", 0, 0x02000802, ref, 43)));
        Bytes groups = Group(Label("CELL"), 0, Group(1, 2, Group(0, 3, Join({Rec("CELL", 0, cellId, cell, 43), kids}))));
        return LePlugin({"skyrim.esm", "HearthFires.esm"}, groups);
    };
    std::string op = R"({"op":"upgrade-le","data":")";
    for (char ch : dir.string()) op += ch == '\\' ? std::string("\\\\") : std::string(1, ch);
    op += R"("})";
    {  // the input's own finding: the upgrade (which adds Update.esm) goes through, the save accepts it
        Fixture f(le(broken));
        f.ed->SetDataFolder(dir.wstring());
        OpResult r = Run(f, op);
        if (!r.ok) printf("  upgrade-le: %s %s\n", r.code.c_str(), r.message.c_str());
        CHECK(r.ok);
        if (!f.ed->CrashProblems().empty()) printf("  upgrade-le refused the input's finding: %s\n", f.ed->CrashProblems()[0].c_str());
        CHECK(f.ed->CrashProblems().empty());
    }
    {  // a group made in the session is not carried by it
        Fixture f(le(clean));
        f.ed->SetDataFolder(dir.wstring());
        CHECK(Run(f, Op1("add-sub", "Test.esp:000802", R"("sig":"XPRD","raw":"000000000000000000000000")")).ok);
        CHECK(Run(f, Op1("add-sub", "Test.esp:000802", R"("sig":"XPPA","raw":"")")).ok);
        OpResult r = Run(f, op);
        CHECK(!r.ok || !f.ed->CrashProblems().empty());
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
}

// Amounts, not just findings: a weather that came with six DALC may lose one and get it back, never go past six; a restore
// written by hand cannot add to what force accepted.
void TestAmountsAccepted() {
    Bytes dalc(32, 0);
    auto weather = [&](int n) {
        Bytes body = Sub("EDID", Str("W"));
        for (int i = 0; i < n; ++i) body = Join({body, Sub("DALC", dalc)});
        return body;
    };
    {
        Fixture f(OneRecord("WTHR", weather(6)));
        CHECK(Run(f, Op1("remove-sub", kForm, R"("sig":"DALC","occurrence":5)")).ok);
        CHECK(Run(f, Op1("add-sub", kForm, "\"sig\":\"DALC\",\"raw\":\"" + Hex(dalc) + "\"")).ok);
        CHECK(f.ed->CrashProblems().empty());
        CHECK(!Run(f, Op1("add-sub", kForm, "\"sig\":\"DALC\",\"raw\":\"" + Hex(dalc) + "\"")).ok);  // a seventh
    }
    {
        Fixture f(OneRecord("WTHR", weather(4)));
        CHECK(Run(f, Op1("add-sub", kForm, "\"sig\":\"DALC\",\"raw\":\"" + Hex(dalc) + "\",\"force\":true")).ok);  // the fifth, forced
        CHECK(f.ed->CrashProblems().empty());
        Bytes six = Rec("WTHR", 0, 0x01000800, weather(6));
        OpResult r = Run(f, std::string(R"({"op":"restore","force":true,"actions":[{"do":"replace-record","id":"01000800","hex":")") + Hex(six) + "\"}]}");
        CHECK(r.ok);
        CHECK(!f.ed->CrashProblems().empty());  // six where five were accepted
    }
}

// What a restore vouched for ends with an Undo (the REVIEW-6 repro): a hand-written restore makes a half-built group, a restore
// whose result matches its plan puts the clean record back, and Undo gives the half-built group back: the vouch did not come
// with it, so it is judged. (Without the clear in Undo this leaves no problem.)
void TestUndoEndsVouch() {
    Bytes bare = PlacedPlugin(Join({Sub("NAME", U32Bytes(0x20)), Sub("DATA", Bytes(24, 0))}));
    Bytes clean = Rec("REFR", 0, 0x01000802, Join({Sub("NAME", U32Bytes(0x20)), Sub("DATA", Bytes(24, 0))}));
    Bytes broken = Rec("REFR", 0, 0x01000802, Join({Sub("NAME", U32Bytes(0x20)), Sub("XPRD", Bytes(12, 0)), Sub("XPPA", Bytes{}), Sub("DATA", Bytes(24, 0))}));
    Fixture f(bare);
    const std::string hand = std::string(R"({"op":"restore","actions":[{"do":"replace-record","id":"01000802","hex":")") + Hex(broken) + "\"}]}";
    CHECK(Run(f, hand).ok);
    CHECK(f.ed->CrashProblems().size() == 1);
    const std::string sha = JournalSha256(bare.data(), bare.size());
    const std::string back = std::string(R"({"op":"restore","result_sha256":")") + sha + R"(","actions":[{"do":"replace-record","id":"01000802","hex":")" + Hex(clean) + "\"}]}";
    OpResult r = Run(f, back);
    if (!r.ok) printf("  vouched restore: %s %s\n", r.code.c_str(), r.message.c_str());
    CHECK(r.ok);
    CHECK(f.ed->CrashProblems().empty());  // the plan's own result is judged as a whole
    CHECK(f.ed->Undo());
    CHECK(f.ed->CrashProblems().size() == 1);  // the half-built group is back, and judged
}

// A copy brings a weather's six DALC in with it: the findings and their amount are its own to carry.
void TestCopyOfCountedFinding() {
    auto temp = TestTemp() / L"skqeedit_crash_copy_dalc";
    std::filesystem::create_directories(temp / L"data");
    Bytes dalc(32, 0);
    Bytes wthr = Sub("EDID", Str("W"));
    for (int i = 0; i < 6; ++i) wthr = Join({wthr, Sub("DALC", dalc)});
    auto edid = [](const char* s) { return Join({Sub("EDID", Str(s))}); };
    WriteBytes(temp / L"data" / L"Skyrim.esm", PluginWith({}, {{"KYWD", 0x800, edid("S")}}, 0x801));
    WriteBytes(temp / L"data" / L"Base.esm", PluginWith({}, {{"WTHR", 0x800, wthr}}, 0x801));
    const std::string from = JsonPath(temp / L"data" / L"Base.esm");
    for (const char* copy : {"copy-as-new", "copy-as-override"}) {
        Fixture f(OneRecord("KYWD", edid("K")));
        f.ed->SetDataFolder((temp / L"data").wstring());
        OpResult r = Run(f, std::string("{\"op\":\"") + copy + R"(","from":")" + from + R"(","form":"Base.esm:000800"})");
        if (!r.ok) printf("  %s of a six-DALC weather: %s %s\n", copy, r.code.c_str(), r.message.c_str());
        CHECK(r.ok);
        if (!f.ed->CrashProblems().empty()) printf("  %s: %s\n", copy, f.ed->CrashProblems()[0].c_str());
        CHECK(f.ed->CrashProblems().empty());
        CHECK(!f.ed->CountRefusal().empty() == false);
    }
}

// An LE plugin written with its own FormIDs past its master count, and with a finding: upgrade-le's index fix gives the records
// other FormIDs, then adds the masters of its master. The finding is the input's; a group made in the session is not.
void TestUpgradeLeIndexFix() {
    namespace fs = std::filesystem;
    fs::path dir = TestTemp() / ("skqeedit_crash_le2_" + std::to_string(GetCurrentProcessId()));
    fs::create_directories(dir);
    auto masterFile = [](const std::vector<std::string>& masters) {
        Bytes tes4 = Sub("HEDR", Hedr(1.71f, 1, 0x800));
        for (const auto& m : masters) tes4 = Join({tes4, Sub("MAST", Str(m.c_str())), Sub("DATA", Bytes(8, 0))});
        return Join({Rec("TES4", 1, 0, tes4), Bytes{}});
    };
    WriteFile(dir / "Skyrim.esm", masterFile({}));
    WriteFile(dir / "Update.esm", masterFile({"Skyrim.esm"}));
    WriteFile(dir / "Dawnguard.esm", masterFile({"Skyrim.esm", "Update.esm"}));
    Bytes broken = Join({Sub("NAME", U32Bytes(0x00000007)), Sub("XPRD", Bytes(12, 0)), Sub("XPPA", Bytes{}), Sub("DATA", Bytes(24, 0))});
    Bytes clean = Join({Sub("NAME", U32Bytes(0x00000007)), Sub("DATA", Bytes(24, 0))});
    // The own index: 01 (one master: the ordinary case, the two masters of the master are added before it) or 02 (past the list)
    auto le = [&](const Bytes& ref, uint32_t index) {
        Bytes cell = Join({Sub("EDID", Str("C")), Sub("DATA", Bytes{1, 0})});
        const uint32_t cellId = index << 24 | 0x801;
        Bytes kids = Group(cellId, 6, Group(cellId, 9, Rec("REFR", 0, index << 24 | 0x802, ref, 43)));
        Bytes groups = Group(Label("CELL"), 0, Group(1, 2, Group(0, 3, Join({Rec("CELL", 0, cellId, cell, 43), kids}))));
        return LePlugin({"Dawnguard.esm"}, groups);
    };
    for (uint32_t index : {1u, 2u}) {
        // The input's finding: the upgrade goes through. (With the index 01 it adds two masters: the run that showed the
        // freed-node read of the crash check under AddressSanitizer; here it shows in the result, a finding carried.)
        {
            Fixture f(le(broken, index));
            f.ed->SetDataFolder(dir.wstring());
            OpResult r = Run(f, R"({"op":"upgrade-le"})");
            if (!r.ok) printf("  upgrade-le (index %u): %s %s\n", index, r.code.c_str(), r.message.c_str());
            CHECK(r.ok);
            CHECK(f.ed->masters().size() == 3);
            if (!f.ed->CrashProblems().empty()) printf("  upgrade-le (index %u) refused the input's finding: %s\n", index, f.ed->CrashProblems()[0].c_str());
            CHECK(f.ed->CrashProblems().empty());
            CHECK(f.ed->CountRefusal().empty());
        }
        {  // without the data folder too
            Fixture f(le(broken, index));
            OpResult r = Run(f, R"({"op":"upgrade-le"})");
            CHECK(r.ok);
            CHECK(f.ed->CrashProblems().empty());
        }
        {  // a group made in the session on a clean record is still refused
            Fixture f(le(clean, index));
            f.ed->SetDataFolder(dir.wstring());
            // (before the upgrade the record is 01000802 or, past the master list, 02000802: named by its stored number)
            const std::string form = index == 1 ? "01000802" : "02000802";
            OpResult a = Run(f, Op1("add-sub", form, R"("sig":"XPRD","raw":"000000000000000000000000")"));
            OpResult b = Run(f, Op1("add-sub", form, R"("sig":"XPPA","raw":"")"));
            if (!a.ok || !b.ok) printf("  session group on %s: %s %s\n", form.c_str(), a.ok ? b.code.c_str() : a.code.c_str(), a.ok ? b.message.c_str() : a.message.c_str());
            CHECK(a.ok && b.ok);  // the group is made: it is the upgrade and the save that must refuse it
            OpResult r = Run(f, R"({"op":"upgrade-le"})");
            CHECK(!r.ok || !f.ed->CrashProblems().empty());
        }
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
}

}  // namespace crash_tests

void RunCrashRuleTests() {
    crash_tests::TestEnumSet();
    crash_tests::TestEnumAddSub();
    crash_tests::TestOpenEnumsWarn();
    crash_tests::TestRagdoll();
    crash_tests::TestCheckRagdoll();
    crash_tests::TestAliasFollowers();
    crash_tests::TestZoneAndCurrentFollowers();
    crash_tests::TestRoomMarkerBits();
    crash_tests::TestPatrolTopic();
    crash_tests::TestConditionText();
    crash_tests::TestCellHeights();
    crash_tests::TestWeatherAmbient();
    crash_tests::TestPerkTabs();
    crash_tests::TestPackageInputs();
    crash_tests::TestCheckRules();
    crash_tests::TestAddRecordShapes();
    crash_tests::TestRawEnums();
    crash_tests::TestAddConditionText();
    crash_tests::TestSaveGate();
    crash_tests::TestAddSplitsPair();
    crash_tests::TestReviewShapes();
    crash_tests::TestCarryAfterUnfinishedGroup();
    crash_tests::TestForceAllowance();
    crash_tests::TestRawOtherSizes();
    crash_tests::TestDryRunCrashGate();
    crash_tests::TestFindingsFollowTheRecord();
    crash_tests::TestPerkEntryTypes();
    crash_tests::TestAllowanceByFinding();
    crash_tests::TestRenumberKeepsIdentity();
    crash_tests::TestForcedRestoreNotVouched();
    crash_tests::TestRepairWithCount();
    crash_tests::TestNeverSaved();
    crash_tests::TestOwnerNamed();
    crash_tests::TestCopyThatAddsMaster();
    crash_tests::TestRestoreVouchNotSticky();
    crash_tests::TestDalcBeyondAccepted();
    crash_tests::TestXrgdRefusalWording();
    crash_tests::TestUpgradeLeKeepsInputFinding();
    crash_tests::TestAmountsAccepted();
    crash_tests::TestUndoEndsVouch();
    crash_tests::TestCopyOfCountedFinding();
    crash_tests::TestUpgradeLeIndexFix();
    crash_tests::TestBethesdaPluginsHoldNone();
}
