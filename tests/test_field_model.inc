// One field model: every value kind takes the same input forms on every field of that kind (a catalogue-typed field
// and an integer the dictionary links to an enumeration or a flag list alike); describe answers what a field takes;
// an exterior reference does not leave its cell by a set of its position.

std::string SetOp(const char* form, const char* field, const char* valueJson, bool force = false) {
    return std::string(R"({"op":"set","form":")") + form + R"(","field":")" + field + R"(","value":)" + valueJson +
           (force ? R"(,"force":true})" : "}");
}

// SPEL SPIT: base_cost int32, flags uint32, spell_type uint32, charge_time float, cast_type uint32 (the dictionary
// links it to spel_spit_cast_type: Constant Effect 0, Fire and Forget 1, Concentration 2), delivery, cast_duration,
// range, half_cost_perk.
Bytes SpitBytes(uint32_t castType) {
    return Join({U32Bytes(100), U32Bytes(0), U32Bytes(0), F32Bytes(0.5f), U32Bytes(castType), U32Bytes(0), F32Bytes(0), F32Bytes(0), U32Bytes(0)});
}

void TestUniformEnums() {
    // A catalogue enum (APPA QUAL: Novice 0 .. Master 4) and a dictionary-linked integer (SPEL SPIT.cast_type) take
    // the same forms: a label in any case, its number, the number as text; an unknown label lists the options.
    const Bytes appa = OneRecord("APPA", Join({Sub("EDID", Str("Tool")), Sub("QUAL", U32Bytes(1))}));
    const Bytes spel = OneRecord("SPEL", Join({Sub("EDID", Str("Spell")), Sub("SPIT", SpitBytes(0))}));
    struct Field {
        const Bytes* in;
        const char* field;
        const char* sig;
        size_t offset;
        const char* label;  // value 2's label
        const char* other;  // another option, to see in the list
    };
    const Field fields[] = {{&appa, "QUAL", "QUAL", 0, "Journeyman", "Expert"}, {&spel, "SPIT.cast_type", "SPIT", 16, "Concentration", "Fire and Forget"}};
    for (const Field& fd : fields) {
        Fixture f(*fd.in);
        std::string label = std::string("\"") + fd.label + "\"";
        OpResult r = f.ed->Apply(Op(SetOp("Test.esp:000800", fd.field, label.c_str()).c_str()));
        CHECK(r.ok);
        CHECK(U32At(BytesOf(f.Out(), 0x01000800, fd.sig), fd.offset) == 2);
        // Any case.
        std::string lower = label;
        for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        r = f.ed->Apply(Op(SetOp("Test.esp:000800", fd.field, lower.c_str()).c_str()));
        CHECK(r.ok && !r.changes.empty() && r.changes[0].what == "unchanged");
        // The number, and the number as text.
        CHECK(f.ed->Apply(Op(SetOp("Test.esp:000800", fd.field, "1").c_str())).ok);
        CHECK(U32At(BytesOf(f.Out(), 0x01000800, fd.sig), fd.offset) == 1);
        CHECK(f.ed->Apply(Op(SetOp("Test.esp:000800", fd.field, "\"0\"").c_str())).ok);
        CHECK(U32At(BytesOf(f.Out(), 0x01000800, fd.sig), fd.offset) == 0);
        // An unknown label: bad_value naming the options.
        Bytes before = f.Out();
        r = f.ed->Apply(Op(SetOp("Test.esp:000800", fd.field, "\"Grandmaster\"").c_str()));
        CHECK(!r.ok && r.code == "bad_value");
        CHECK(r.message.find("Grandmaster") != std::string::npos && r.message.find(fd.other) != std::string::npos);
        // Past the field's width: bad_value stating the range.
        r = f.ed->Apply(Op(SetOp("Test.esp:000800", fd.field, "4294967296").c_str()));
        CHECK(!r.ok && r.code == "bad_value" && r.message.find("0 to 4294967295") != std::string::npos);
        // Flag forms on an enumeration: refused.
        r = f.ed->Apply(Op(SetOp("Test.esp:000800", fd.field, R"({"add":["Expert"]})").c_str()));
        CHECK(!r.ok && r.code == "bad_value");
        CHECK(Same(f.Out(), before));
    }
    // A dictionary-linked packed member (RELA DATA.rank, bits 0-30: Lover 0 .. Archnemesis 8) takes labels too, and
    // its neighbour bit (secret, 31) stays.
    Bytes rela = OneRecord("RELA", Join({Sub("DATA", Join({U32Bytes(0), U32Bytes(0), U32Bytes(0x80000003u), U32Bytes(0)}))}));
    Fixture g(rela);
    CHECK(g.ed->Apply(Op(SetOp("Test.esp:000800", "DATA.rank", "\"enemy\"").c_str())).ok);
    CHECK(U32At(BytesOf(g.Out(), 0x01000800, "DATA"), 8) == 0x80000007u);
}

void TestUniformFlags() {
    // A catalogue bitfield (RACE VNAM: 0 Hand To Hand Melee .. 12 Torch) and a dictionary-linked integer (NPC_
    // ACBS.flags) take the same forms: names in any case, bit numbers, 0x masks, in add / remove or as a list that
    // replaces the named bits (unnamed bits stay), or the whole number. Unknown names list the names.
    const uint32_t vnam0 = 0x2 | 0x40000;  // One Hand Sword, unnamed bit 18
    const Bytes race = OneRecord("RACE", Join({Sub("EDID", Str("Race")), Sub("VNAM", U32Bytes(vnam0))}));
    {
        Fixture f(race);
        auto vnam = [&]() { return U32At(BytesOf(f.Out(), 0x01000800, "VNAM"), 0); };
        CHECK(f.ed->Apply(Op(SetOp("Test.esp:000800", "VNAM", R"({"add":["torch"]})").c_str())).ok);
        CHECK(vnam() == (vnam0 | 0x1000));
        CHECK(f.ed->Apply(Op(SetOp("Test.esp:000800", "VNAM", R"({"add":[3],"remove":["0x1000"]})").c_str())).ok);
        CHECK(vnam() == (vnam0 | 0x8));
        CHECK(f.ed->Apply(Op(SetOp("Test.esp:000800", "VNAM", R"(["bow","Spell",9])").c_str())).ok);
        CHECK(vnam() == (0x80u | 0x400u | 0x200u | 0x40000u));
        CHECK(f.ed->Apply(Op(SetOp("Test.esp:000800", "VNAM", R"({"remove":[18]})").c_str())).ok);
        CHECK(vnam() == (0x80u | 0x400u | 0x200u));
        Bytes before = f.Out();
        OpResult r = f.ed->Apply(Op(SetOp("Test.esp:000800", "VNAM", R"({"add":["Torches"]})").c_str()));
        CHECK(!r.ok && r.code == "bad_value" && r.message.find("Torch (12)") != std::string::npos);
        r = f.ed->Apply(Op(SetOp("Test.esp:000800", "VNAM", R"({"add":[32]})").c_str()));
        CHECK(!r.ok && r.code == "bad_value" && r.message.find("0 to 31") != std::string::npos);
        CHECK(Same(f.Out(), before));
        CHECK(f.ed->Apply(Op(SetOp("Test.esp:000800", "VNAM", "5").c_str())).ok);
        CHECK(vnam() == 5);
    }
    {
        Fixture f(FlagPlugin());
        CHECK(f.ed->Apply(Op(SetOp("Test.esp:000800", "ACBS.flags", R"({"add":["essential"]})").c_str())).ok);
        CHECK(FlagsOf(f, 0x01000800) == (kFlagNpcA | 0x2));
        CHECK(f.ed->Apply(Op(SetOp("Test.esp:000800", "ACBS.flags", R"({"add":[3],"remove":["0x2"]})").c_str())).ok);
        CHECK(FlagsOf(f, 0x01000800) == (kFlagNpcA | 0x8));
        // A list replaces the named bits; the unnamed ones (9, 30) stay; a bit number in the list is set.
        CHECK(f.ed->Apply(Op(SetOp("Test.esp:000800", "ACBS.flags", R"(["female","Unique",10])").c_str())).ok);
        CHECK(FlagsOf(f, 0x01000800) == (0x1 | 0x20 | 0x400 | 0x200 | 0x40000000));
        Bytes before = f.Out();
        OpResult r = f.ed->Apply(Op(SetOp("Test.esp:000800", "ACBS.flags", R"({"add":["Torches"]})").c_str()));
        CHECK(!r.ok && r.code == "bad_value" && r.message.find("Essential (1)") != std::string::npos);
        r = f.ed->Apply(Op(SetOp("Test.esp:000800", "ACBS.flags", R"({"add":[32]})").c_str()));
        CHECK(!r.ok && r.code == "bad_value" && r.message.find("0 to 31") != std::string::npos);
        CHECK(Same(f.Out(), before));
        CHECK(f.ed->Apply(Op(SetOp("Test.esp:000800", "ACBS.flags", "5").c_str())).ok);
        CHECK(FlagsOf(f, 0x01000800) == 5);
    }
}

void TestUniformNumbers() {
    // Integers of every width and sign: out of range is bad_value stating the range; the number as text works.
    Bytes npc = FlagPlugin();
    Fixture f(npc);
    struct Case {
        const char* field;
        const char* value;
        const char* range;
    };
    const Case cases[] = {{"ACBS.Level", "70000", "0 to 65535"},
                          {"ACBS.Level", "-1", "0 to 65535"},
                          {"ACBS.Magicka Offset", "-40000", "-32768 to 32767"},
                          {"ACBS.Magicka Offset", "32768", "-32768 to 32767"}};
    for (const Case& c : cases) {
        OpResult r = f.ed->Apply(Op(SetOp("Test.esp:000800", c.field, c.value).c_str()));
        CHECK(!r.ok && r.code == "bad_value" && r.message.find(c.range) != std::string::npos);
    }
    CHECK(Same(f.Out(), npc));
    CHECK(f.ed->Apply(Op(SetOp("Test.esp:000800", "ACBS.Level", "\"300\"").c_str())).ok);
    CHECK(f.ed->Apply(Op(SetOp("Test.esp:000800", "ACBS.Magicka Offset", "-32768").c_str())).ok);

    const Bytes spel = OneRecord("SPEL", Join({Sub("EDID", Str("Spell")), Sub("SPIT", SpitBytes(0))}));
    Fixture s(spel);
    OpResult r = s.ed->Apply(Op(SetOp("Test.esp:000800", "SPIT.base_cost", "3000000000").c_str()));
    CHECK(!r.ok && r.code == "bad_value" && r.message.find("-2147483648 to 2147483647") != std::string::npos);
    r = s.ed->Apply(Op(SetOp("Test.esp:000800", "SPIT.spell_type", "-1").c_str()));
    CHECK(!r.ok && r.code == "bad_value" && r.message.find("0 to 4294967295") != std::string::npos);
    // Floats: a number, or text parsed exactly; past float32: bad_value with the range.
    CHECK(s.ed->Apply(Op(SetOp("Test.esp:000800", "SPIT.charge_time", "\"1.5\"").c_str())).ok);
    CHECK(U32At(BytesOf(s.Out(), 0x01000800, "SPIT"), 12) == U32At(F32Bytes(1.5f), 0));
    CHECK(s.ed->Apply(Op(SetOp("Test.esp:000800", "SPIT.charge_time", "2.25").c_str())).ok);
    r = s.ed->Apply(Op(SetOp("Test.esp:000800", "SPIT.charge_time", "1e39").c_str()));
    CHECK(!r.ok && r.code == "bad_value" && r.message.find("out of range") != std::string::npos);

    // uint8 and int8: PERK DATA.level, NPC_ SNAM.Rank.
    Bytes perk = OneOf("PERK", {{"EDID", Str("P")}, {"DATA", Bytes{0, 1, 1, 1, 0}}});
    Fixture p(perk);
    r = p.ed->Apply(Op(SetOp("Test.esp:000800", "DATA.level", "256").c_str()));
    CHECK(!r.ok && r.code == "bad_value" && r.message.find("0 to 255") != std::string::npos);
    Bytes snam = OneOf("NPC_", {{"EDID", Str("N")}, {"SNAM", Join({U32Bytes(0), Bytes{0, 0, 0, 0}})}});
    Fixture n(snam);
    r = n.ed->Apply(Op(SetOp("Test.esp:000800", "SNAM.Rank", "128").c_str()));
    CHECK(!r.ok && r.code == "bad_value" && r.message.find("-128 to 127") != std::string::npos);
    CHECK(n.ed->Apply(Op(SetOp("Test.esp:000800", "SNAM.Rank", "-1").c_str())).ok);

    // A packed member: its bits' range.
    Bytes scen = OneOf("SCEN", {{"EDID", Str("S")}, {"INAM", Bytes{5, 0, 0, 0xC0}}});
    Fixture q(scen);
    r = q.ed->Apply(Op(SetOp("Test.esp:000800", "INAM.action_index", "1073741824").c_str()));
    CHECK(!r.ok && r.code == "bad_value" && r.message.find("0 to 1073741823") != std::string::npos);
    CHECK(q.ed->Apply(Op(SetOp("Test.esp:000800", "INAM.action_index", "\"7\"").c_str())).ok);
    CHECK(BytesOf(q.Out(), 0x01000800, "INAM") == (Bytes{7, 0, 0, 0xC0}));
}

void TestUniformBools() {
    // A one-byte bool (PERK DATA.playable) and a packed bool (RELA DATA.secret): true / false, "true" / "false" in
    // any case, 1 / 0.
    Bytes perk = OneOf("PERK", {{"EDID", Str("P")}, {"DATA", Bytes{0, 1, 1, 1, 0}}});
    Fixture p(perk);
    CHECK(p.ed->Apply(Op(SetOp("Test.esp:000800", "DATA.playable", "\"FALSE\"").c_str())).ok);
    CHECK(BytesOf(p.Out(), 0x01000800, "DATA") == (Bytes{0, 1, 1, 0, 0}));
    CHECK(p.ed->Apply(Op(SetOp("Test.esp:000800", "DATA.playable", "1").c_str())).ok);
    CHECK(p.ed->Apply(Op(SetOp("Test.esp:000800", "DATA.hidden", "\"true\"").c_str())).ok);
    CHECK(BytesOf(p.Out(), 0x01000800, "DATA") == (Bytes{0, 1, 1, 1, 1}));
    CHECK(p.ed->Apply(Op(SetOp("Test.esp:000800", "DATA.hidden", "false").c_str())).ok);
    CHECK(BytesOf(p.Out(), 0x01000800, "DATA") == (Bytes{0, 1, 1, 1, 0}));
    Bytes rela = OneRecord("RELA", Join({Sub("DATA", Join({U32Bytes(0), U32Bytes(0), U32Bytes(3), U32Bytes(0)}))}));
    Fixture g(rela);
    CHECK(g.ed->Apply(Op(SetOp("Test.esp:000800", "DATA.secret", "\"True\"").c_str())).ok);
    CHECK(U32At(BytesOf(g.Out(), 0x01000800, "DATA"), 8) == 0x80000003u);
    CHECK(g.ed->Apply(Op(SetOp("Test.esp:000800", "DATA.secret", "0").c_str())).ok);
    CHECK(U32At(BytesOf(g.Out(), 0x01000800, "DATA"), 8) == 3u);
    CHECK(g.ed->Apply(Op(SetOp("Test.esp:000800", "DATA.secret", "true").c_str())).ok);
    CHECK(U32At(BytesOf(g.Out(), 0x01000800, "DATA"), 8) == 0x80000003u);
}

// --- describe ---------------------------------------------------------------------------------------------------

const Value* LeafOf(const Value& v, const char* field) {
    const Value* leaves = v.Find("leaves");
    if (!leaves) return nullptr;
    for (const Value& l : leaves->Items())
        if (StrAt(l, "field") == field) return &l;
    return nullptr;
}

void TestDescribeCli() {
    auto temp = TestTemp() / L"skqeedit_describe";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    std::filesystem::create_directories(temp);
    WriteBytes(temp / L"Spell.esp", OneRecord("SPEL", Join({Sub("EDID", Str("Spell")), Sub("ETYP", U32Bytes(0)), Sub("SPIT", SpitBytes(1))})));
    // One field of a record: kind, current value with its label, the options with their source.
    Value v = RunJson(L"describe " + Q(temp / L"Spell.esp") + L" --form Spell.esp:000800 --field SPIT.cast_type --json");
    CHECK(OkOf(v));
    const Value* l = LeafOf(v, "SPIT.cast_type");
    CHECK(l != nullptr);
    if (l) {
        CHECK(StrAt(*l, "kind") == "enum" && StrAt(*l, "type") == "uint32");
        CHECK(StrAt(*l, "label") == "Fire and Forget");
        CHECK(StrAt(*l, "from") == "spel_spit_cast_type");
        std::string j = ListJson(*l);
        CHECK(j.find("Concentration") != std::string::npos);
    }
    // The whole record: every leaf, compact (no bytes); a range on an integer; a FormID's target types.
    v = RunJson(L"describe " + Q(temp / L"Spell.esp") + L" --form Spell.esp:000800 --json");
    CHECK(OkOf(v));
    const Value* leaves = v.Find("leaves");
    CHECK(leaves && leaves->Items().size() >= 10);
    l = LeafOf(v, "SPIT.base_cost");
    CHECK(l && StrAt(*l, "kind") == "int" && ListJson(*l).find("-2147483648") != std::string::npos);
    l = LeafOf(v, "ETYP");
    CHECK(l && StrAt(*l, "kind") == "formid" && ListJson(*l).find("EQUP") != std::string::npos);
    CHECK(ListJson(v).find("\"hex\"") == std::string::npos);
    // Text: one line a leaf.
    std::string text = RunSkqeedit(L"describe " + Q(temp / L"Spell.esp") + L" --form Spell.esp:000800 --field SPIT.cast_type");
    CHECK(text.find("SPIT.cast_type") != std::string::npos && text.find("Concentration") != std::string::npos);
    CHECK(std::count(text.begin(), text.end(), '\n') <= 6);
    // No plugin: the catalogue and the dictionary alone.
    v = RunJson(L"describe --type NPC_ --field ACBS.flags --json");
    CHECK(OkOf(v));
    l = LeafOf(v, "ACBS.flags");
    CHECK(l && StrAt(*l, "kind") == "flags" && StrAt(*l, "from") == "npc__acbs");
    CHECK(l && ListJson(*l).find("Is CharGen Face Preset") != std::string::npos);
    v = RunJson(L"describe --type APPA --field QUAL --json");
    l = LeafOf(v, "QUAL");
    CHECK(l && StrAt(*l, "kind") == "enum" && StrAt(*l, "from") == "catalogue" && ListJson(*l).find("Journeyman") != std::string::npos);
    v = RunJson(L"describe --type NPC_ --field ACBS.Level --json");
    l = LeafOf(v, "ACBS.Level");
    CHECK(l && StrAt(*l, "kind") == "int" && ListJson(*l).find("65535") != std::string::npos);
    // A list's count is read-only, with the reason.
    v = RunJson(L"describe --type ARMO --field KSIZ --json");
    l = LeafOf(v, "KSIZ");
    CHECK(l && l->Find("editable") && l->Find("editable")->kind() == Value::Kind::Bool && !l->Find("editable")->AsBool());
    CHECK(l && StrAt(*l, "why").find("KWDA") != std::string::npos);
    // Unknown field: not ok.
    v = RunJson(L"describe --type NPC_ --field ACBS.nope --json");
    CHECK(!OkOf(v));
    std::filesystem::remove_all(temp, ec);
}

// --- cell crossing ----------------------------------------------------------------------------------------------

// An own world 000810 "World": grid cells (0,0) 000811 with REFR 000812 at (100,100), (1,0) 000814 "East", (-1,0)
// 000818 (no editor ID), (-2,0) 00081A "FarWest" (2 cells from (0,0)); no cell has land; persistent cell 000816 with persistent REFR 000817; an interior cell 000801 with REFR 000802.
Bytes CrossingPlugin() {
    Bytes kidsA = Group(0x01000801, 6, Group(0x01000801, 9, Rec("REFR", 0, 0x01000802, RefAt(0x00000F00, 1, 1))));
    Bytes cellA = Rec("CELL", 0, 0x01000801, Join({Sub("EDID", Str("Inside")), Sub("DATA", Bytes{1, 0})}));
    Bytes interior = Group(Label("CELL"), 0, Group(1, 2, Group(0, 3, Join({cellA, kidsA}))));
    Bytes pc = Join({Rec("CELL", 0x400, 0x01000816, Sub("DATA", Bytes{0, 0})),
                     Group(0x01000816, 6, Group(0x01000816, 8, Rec("REFR", 0x400, 0x01000817, RefAt(0x00000F00, 10, 10))))});
    Bytes c0 = GridCell(0x01000811, 0, 0, Rec("REFR", 0, 0x01000812, RefAt(0x00000F00, 100, 100)));
    Bytes east = Group(Packed(1, 0, 5), 4, Group(Packed(1, 0, 3), 5, Rec("CELL", 0, 0x01000814, Join({Sub("EDID", Str("East")), Sub("DATA", Bytes{0, 0}), Sub("XCLC", Xclc(1, 0))}))));
    Bytes farWest = Group(Packed(-2, 0, 5), 4, Group(Packed(-2, 0, 3), 5, Rec("CELL", 0, 0x0100081A, Join({Sub("EDID", Str("FarWest")), Sub("DATA", Bytes{0, 0}), Sub("XCLC", Xclc(-2, 0))}))));
    Bytes world = World(0x01000810, "World", Join({pc, c0, east, GridCell(0x01000818, -1, 0), farWest}));
    return Join({Tes4WithSkyrim(), interior, Group(Label("WRLD"), 0, world)});
}

void TestCellCrossing() {
    // CrossingPlugin's cells have no land: every move into another cell asks unknown_area too.
    const Bytes in = CrossingPlugin();
    {
        Fixture f(in);
        // 2 cells away, (2, 0), where no cell exists: cell_crossing, saying so.
        OpResult r = f.ed->Apply(Op(SetOp("Test.esp:000812", "DATA.pos_x", "9000.0").c_str()));
        CHECK(!r.ok && r.code == "cell_crossing" && r.message.find("no cell exists at (2, 0)") != std::string::npos && r.message.find("World") != std::string::npos);
        CHECK(r.message.find("move-ref") != std::string::npos);
        // No cell at (0, 2).
        r = f.ed->Apply(Op(SetOp("Test.esp:000812", "DATA.pos_y", "9000").c_str()));
        CHECK(!r.ok && r.code == "cell_crossing" && r.message.find("no cell exists at (0, 2)") != std::string::npos);
        // The adjoining cells are not cell_crossing: exactly 4096.0 is cell 1 (East), -1.0 is cell -1 (floor, not
        // truncation); both lack land: unknown_area.
        r = f.ed->Apply(Op(SetOp("Test.esp:000812", "DATA.pos_x", "4096.0").c_str()));
        CHECK(!r.ok && r.code == "unknown_area" && r.message.find("(1, 0)") != std::string::npos);
        r = f.ed->Apply(Op(SetOp("Test.esp:000812", "DATA.pos_x", "-1.0").c_str()));
        CHECK(!r.ok && r.code == "unknown_area" && r.message.find("(-1, 0)") != std::string::npos);
        // Several values of DATA at once, and the whole subrecord as bytes: the same.
        r = f.ed->Apply(Op(SetOp("Test.esp:000812", "DATA", R"({"pos_x":9000.0,"pos_z":3.0})").c_str()));
        CHECK(!r.ok && r.code == "cell_crossing");
        const std::string raw = std::string(R"({"op":"set","form":"Test.esp:000812","field":"DATA","raw":"00A00C460000C842)") + std::string(32, '0') + "\"}";
        r = f.ed->Apply(Op(raw.c_str()));
        CHECK(!r.ok && r.code == "cell_crossing");
        CHECK(Same(f.Out(), in));
        // Inside the cell: fine, up to just below 4096; z is never checked.
        CHECK(f.ed->Apply(Op(SetOp("Test.esp:000812", "DATA.pos_x", "4095.5").c_str())).ok);
        CHECK(f.ed->Apply(Op(SetOp("Test.esp:000812", "DATA.pos_x", "0.0").c_str())).ok);
        CHECK(f.ed->Apply(Op(SetOp("Test.esp:000812", "DATA.pos_z", "-90000.0").c_str())).ok);
        CHECK(f.ed->Apply(Op(SetOp("Test.esp:000812", "DATA", R"({"pos_x":10.0,"pos_y":20.0})").c_str())).ok);
        // force: into East (adjoining, no land): written with a warning, and the reference is now in East.
        r = f.ed->Apply(Op(SetOp("Test.esp:000812", "DATA.pos_x", "5000.0", true).c_str()));
        CHECK(r.ok && HasWarning(r, "known area"));
        CHECK(BytesOf(f.Out(), 0x01000812, "DATA") == Floats({5000, 20, -90000, 0, 0, 0}));
        CHECK(!GroupsOf(f.Out(), 0x01000812).empty() && GroupsOf(f.Out(), 0x01000812)[0] == std::make_pair(9u, 0x01000814u));
    }
    {
        // The persistent cell's references: no cell_crossing, but a position with no land is unknown_area. Interior
        // references: any position.
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(SetOp("Test.esp:000817", "DATA.pos_x", "90000.0").c_str()));
        CHECK(!r.ok && r.code == "unknown_area");
        CHECK(f.ed->Apply(Op(SetOp("Test.esp:000802", "DATA.pos_x", "90000.0").c_str())).ok);
        CHECK(f.ed->Apply(Op(SetOp("Test.esp:000802", "DATA.pos_y", "-90000.0").c_str())).ok);
    }
    {
        // move-ref places by the same rule: -1.0 lies in (-1, 0), 4096.0 in (1, 0) (cells without land: confirmed).
        Fixture f(in);
        CHECK(f.ed->Apply(Op(R"({"op":"move-ref","form":"Test.esp:000812","position":[-1.0,100.0,0.0],"confirm":["unknown_area"]})")).ok);
        CHECK(!GroupsOf(f.Out(), 0x01000812).empty() && GroupsOf(f.Out(), 0x01000812)[0] == std::make_pair(9u, 0x01000818u));
        CHECK(f.ed->Apply(Op(R"({"op":"move-ref","form":"Test.esp:000812","position":[4096.0,100.0,0.0],"confirm":["unknown_area"]})")).ok);
        CHECK(!GroupsOf(f.Out(), 0x01000812).empty() && GroupsOf(f.Out(), 0x01000812)[0] == std::make_pair(9u, 0x01000814u));
        // After move-ref, a set inside the new cell is fine.
        CHECK(f.ed->Apply(Op(SetOp("Test.esp:000812", "DATA.pos_x", "8000.0").c_str())).ok);
    }
    {
        // A master's world: 2 cells away is named from the master's file with --data; without it, a warning.
        auto temp = TestTemp() / L"skqeedit_f_crossing";
        std::filesystem::create_directories(temp);
        WriteCellMaster(temp);
        Bytes ov = WorldPlugin(World(0x00000D3C, "Tamriel", GridCell(0x00000910, 0, 0, Rec("REFR", 0, 0x00000911, RefAt(0x00000A01, 100, 100)))));
        Fixture g(ov);
        OpResult r = g.ed->Apply(Op(SetOp("Skyrim.esm:000911", "DATA.pos_x", "8300.0").c_str()));
        CHECK(!r.ok && r.code == "cell_crossing" && r.message.find("(2, 0)") != std::string::npos);
        CHECK(!r.warnings.empty());
        g.ed->SetDataFolder(temp.wstring());
        r = g.ed->Apply(Op(SetOp("Skyrim.esm:000911", "DATA.pos_x", "8300.0").c_str()));
        CHECK(!r.ok && r.code == "cell_crossing" && r.message.find("no cell exists at (2, 0)") != std::string::npos && r.message.find("Tamriel") != std::string::npos);
        // The master's adjoining cell 000912 (1, 0), without land: unknown_area only; confirmed, the reference goes
        // into a copy of that cell.
        r = g.ed->Apply(Op(SetOp("Skyrim.esm:000911", "DATA.pos_x", "4200.0").c_str()));
        CHECK(!r.ok && r.code == "unknown_area");
        CHECK(Same(g.Out(), ov));
        r = g.ed->Apply(Op(R"({"op":"set","form":"Skyrim.esm:000911","field":"DATA.pos_x","value":4200.0,"confirm":["unknown_area"]})"));
        CHECK(r.ok && !GroupsOf(g.Out(), 0x00000911).empty() && GroupsOf(g.Out(), 0x00000911)[0] == std::make_pair(9u, 0x00000912u));
        std::filesystem::remove_all(temp);
    }
}

void TestDescribeCellRule() {
    // describe shows the rule on an exterior reference's x / y, with the cell's range.
    auto temp = TestTemp() / L"skqeedit_describe_cell";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    std::filesystem::create_directories(temp);
    WriteBytes(temp / L"World.esp", CrossingPlugin());
    Value v = RunJson(L"describe " + Q(temp / L"World.esp") + L" --form World.esp:000812 --field DATA --json");
    CHECK(OkOf(v));
    const Value* l = LeafOf(v, "DATA.pos_x");
    CHECK(l && ListJson(*l).find("cell_crossing") != std::string::npos && ListJson(*l).find("4095.9998") != std::string::npos);
    l = LeafOf(v, "DATA.pos_z");
    CHECK(l && ListJson(*l).find("cell_crossing") == std::string::npos);
    v = RunJson(L"describe " + Q(temp / L"World.esp") + L" --form World.esp:000817 --field DATA.pos_x --json");
    l = LeafOf(v, "DATA.pos_x");
    CHECK(l && ListJson(*l).find("cell_crossing") == std::string::npos);
    std::filesystem::remove_all(temp, ec);
}

// --- review 322 --------------------------------------------------------------------------------------------------

void TestAmbiguousEnumLabel() {
    // DIAL DATA.subtype (dial_data_subtype): "Custom" is 0, 3 and 14. The label names none of them: refused with the
    // values, exact case or not; asking for a value's own label changes nothing.
    const Bytes dial = OneRecord("DIAL", Join({Sub("EDID", Str("Topic")), Sub("DATA", Bytes{0, 0, 14, 0})}));
    Fixture f(dial);
    OpResult r = f.ed->Apply(Op(SetOp("Test.esp:000800", "DATA.subtype", "\"Custom\"").c_str()));
    CHECK(r.ok && !r.changes.empty() && r.changes[0].what == "unchanged");
    CHECK(f.ed->Apply(Op(SetOp("Test.esp:000800", "DATA.subtype", "\"custom\"").c_str())).ok);
    CHECK(BytesOf(f.Out(), 0x01000800, "DATA") == (Bytes{0, 0, 14, 0}));
    CHECK(f.ed->Apply(Op(SetOp("Test.esp:000800", "DATA.subtype", "\"Rumors\"").c_str())).ok);
    const Bytes before = f.Out();
    for (const char* v : {"\"Custom\"", "\"custom\""}) {
        r = f.ed->Apply(Op(SetOp("Test.esp:000800", "DATA.subtype", v).c_str()));
        CHECK(!r.ok && r.code == "bad_value");
        CHECK(r.message.find("0, 3 and 14") != std::string::npos && r.message.find("give the number") != std::string::npos);
        CHECK(r.message.find("exact case") == std::string::npos);
    }
    CHECK(Same(f.Out(), before));
    CHECK(f.ed->Apply(Op(SetOp("Test.esp:000800", "DATA.subtype", "14").c_str())).ok);
    CHECK(BytesOf(f.Out(), 0x01000800, "DATA") == (Bytes{0, 0, 14, 0}));

    // describe marks the label.
    auto temp = TestTemp() / L"skqeedit_ambiguous";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    std::filesystem::create_directories(temp);
    WriteBytes(temp / L"Dial.esp", dial);
    Value v = RunJson(L"describe " + Q(temp / L"Dial.esp") + L" --form Dial.esp:000800 --field DATA.subtype --json");
    const Value* l = LeafOf(v, "DATA.subtype");
    CHECK(l && ListJson(*l).find("\"ambiguous\":[\"Custom\"]") != std::string::npos);
    std::string text = RunSkqeedit(L"describe --type DIAL --field DATA.subtype");
    CHECK(text.find("ambiguous (give the number): Custom (0, 3 and 14)") != std::string::npos);
    std::filesystem::remove_all(temp, ec);
}

void TestFloatEdges() {
    // float32: text that rounds to FLT_MAX is in range (its shortest spelling, the 9-digit one, negatives); the
    // printed bound reads back in range; NaN / infinity are refused on every float-based kind.
    const Bytes spel = OneRecord("SPEL", Join({Sub("EDID", Str("Spell")), Sub("SPIT", SpitBytes(0))}));
    Fixture s(spel);
    const uint32_t fmaxBits = 0x7F7FFFFFu;
    for (const char* v : {"\"3.4028235e38\"", "\"3.40282347e+38\"", "3.4028235e38"}) {
        CHECK(s.ed->Apply(Op(SetOp("Test.esp:000800", "SPIT.charge_time", v).c_str())).ok);
        CHECK(U32At(BytesOf(s.Out(), 0x01000800, "SPIT"), 12) == fmaxBits);
    }
    CHECK(s.ed->Apply(Op(SetOp("Test.esp:000800", "SPIT.charge_time", "\"-3.4028235e38\"").c_str())).ok);
    CHECK(U32At(BytesOf(s.Out(), 0x01000800, "SPIT"), 12) == (fmaxBits | 0x80000000u));
    OpResult r = s.ed->Apply(Op(SetOp("Test.esp:000800", "SPIT.charge_time", "\"3.4028236e38\"").c_str()));
    CHECK(!r.ok && r.code == "bad_value" && r.message.find("takes -3.4028235e+38 to 3.4028235e+38") != std::string::npos);
    CHECK(s.ed->Apply(Op(SetOp("Test.esp:000800", "SPIT.charge_time", "\"3.4028235e+38\"").c_str())).ok);
    for (const char* v : {"\"nan\"", "\"inf\"", "\"-Infinity\""}) {
        r = s.ed->Apply(Op(SetOp("Test.esp:000800", "SPIT.charge_time", v).c_str()));
        CHECK(!r.ok && r.code == "bad_value" && r.message.find("not a finite number") != std::string::npos);
    }
    // float_color255 (NPC_ QNAM): no range, same refusal.
    const Bytes npc = OneOf("NPC_", {{"EDID", Str("N")}, {"QNAM", Join({F32Bytes(0.5f), F32Bytes(0.5f), F32Bytes(0.5f)})}});
    Fixture n(npc);
    for (const char* v : {"\"inf\"", "\"nan\""}) {
        r = n.ed->Apply(Op(SetOp("Test.esp:000800", "QNAM.Red", v).c_str()));
        CHECK(!r.ok && r.code == "bad_value" && r.message.find("not a finite number") != std::string::npos);
    }
    CHECK(Same(n.Out(), npc));
    // float_color255 takes 0 to 255 (a float channel stores value / 255): past it is refused, the range stated.
    for (const char* v : {"256", "-1", "1000", "\"255.5\""}) {
        r = n.ed->Apply(Op(SetOp("Test.esp:000800", "QNAM.Red", v).c_str()));
        CHECK(!r.ok && r.code == "bad_value" && r.message.find("0 to 255") != std::string::npos);
    }
    CHECK(Same(n.Out(), npc));
    CHECK(n.ed->Apply(Op(SetOp("Test.esp:000800", "QNAM.Red", "255").c_str())).ok);
    CHECK(U32At(BytesOf(n.Out(), 0x01000800, "QNAM"), 0) == 0x3F800000u);
    CHECK(n.ed->Apply(Op(SetOp("Test.esp:000800", "QNAM.Red", "0").c_str())).ok);
    CHECK(U32At(BytesOf(n.Out(), 0x01000800, "QNAM"), 0) == 0u);
}

void TestFloatZeroSign() {
    // -0.0 and +0.0 are different bit patterns: set of one over the other is a write, not "unchanged".
    const Bytes spel = OneRecord("SPEL", Join({Sub("EDID", Str("Spell")), Sub("SPIT", SpitBytes(0))}));
    Fixture s(spel);
    CHECK(U32At(BytesOf(s.Out(), 0x01000800, "SPIT"), 24) == 0u);
    OpResult r = s.ed->Apply(Op(SetOp("Test.esp:000800", "SPIT.cast_duration", "-0.0").c_str()));
    CHECK(r.ok && !r.changes.empty() && r.changes[0].what == "set");
    CHECK(U32At(BytesOf(s.Out(), 0x01000800, "SPIT"), 24) == 0x80000000u);
    r = s.ed->Apply(Op(SetOp("Test.esp:000800", "SPIT.cast_duration", "-0.0").c_str()));
    CHECK(r.ok && !r.changes.empty() && r.changes[0].what == "unchanged");
    r = s.ed->Apply(Op(SetOp("Test.esp:000800", "SPIT.cast_duration", "0.0").c_str()));
    CHECK(r.ok && !r.changes.empty() && r.changes[0].what == "set");
    CHECK(U32At(BytesOf(s.Out(), 0x01000800, "SPIT"), 24) == 0u);
    r = s.ed->Apply(Op(SetOp("Test.esp:000800", "SPIT.cast_duration", "\"-0.0\"").c_str()));
    CHECK(r.ok && !r.changes.empty() && r.changes[0].what == "set");
    CHECK(U32At(BytesOf(s.Out(), 0x01000800, "SPIT"), 24) == 0x80000000u);
}

void TestFormIdClearAndNull() {
    // A FormID is cleared by "" or 0; JSON null is refused (no value).
    const Bytes npc = OneOf("NPC_", {{"EDID", Str("N")}, {"SNAM", Join({U32Bytes(0x01000900), Bytes{1, 0, 0, 0}})}});
    Fixture n(npc);
    OpResult r = n.ed->Apply(Op(SetOp("Test.esp:000800", "SNAM.Faction", "null").c_str()));
    CHECK(!r.ok && r.code == "bad_value");
    CHECK(Same(n.Out(), npc));
    for (const char* v : {"\"\"", "0"}) {
        Fixture c(npc);
        CHECK(c.ed->Apply(Op(SetOp("Test.esp:000800", "SNAM.Faction", v).c_str())).ok);
        CHECK(U32At(BytesOf(c.Out(), 0x01000800, "SNAM"), 0) == 0u);
    }
}

void TestRadiansShownAsDegrees() {
    // float_rad2deg (MOVT SPED): -360..360 as given, stored as the radians of those degrees (not normalised), each
    // rounded once from the exact double value; past it is refused.
    Bytes sped;
    for (int i = 0; i < 11; ++i) {
        const Bytes f = F32Bytes(1.0f);
        sped.insert(sped.end(), f.begin(), f.end());
    }
    const Bytes movt = OneOf("MOVT", {{"EDID", Str("M")}, {"SPED", sped}});
    Fixture m(movt);
    const auto at = [&](int i) { return U32At(BytesOf(m.Out(), 0x01000800, "SPED"), i * 4); };
    const auto rad = [](double deg) {
        const float f = static_cast<float>(deg * 3.14159265358979323846 / 180.0);
        uint32_t u;
        std::memcpy(&u, &f, 4);
        return u;
    };
    for (const char* v : {"-45", "-360", "360", "12.5", "-12.5", "0.1", "359.99", "180"}) {
        OpResult r = m.ed->Apply(Op(SetOp("Test.esp:000800", "SPED.default_data.rotate_in_place_walk", v).c_str()));
        CHECK(r.ok);
        CHECK(at(8) == rad(std::strtod(v, nullptr)));
    }
    const Bytes keep = m.Out();
    for (const char* v : {"361", "-360.5", "720"}) {
        OpResult r = m.ed->Apply(Op(SetOp("Test.esp:000800", "SPED.default_data.rotate_in_place_walk", v).c_str()));
        CHECK(!r.ok && r.code == "bad_value" && r.message.find("-360.0 to 360.0") != std::string::npos);
    }
    CHECK(Same(m.Out(), keep));
}

void TestSharedFlagName() {
    // PACK PKDT.general_flags (pack_pkdt_general) names 16 bits "Unused": add / remove by that name is refused
    // (give bit numbers); a list replacing the named bits leaves them as they are.
    const Bytes pkdt = Join({U32Bytes(0x2 | 0x4), Bytes{18, 0, 2, 0x41}, Bytes{0, 0}, Bytes{0, 0}});
    const Bytes pack = OneOf("PACK", {{"EDID", Str("P")}, {"PKDT", pkdt}});
    Fixture f(pack);
    auto flags = [&]() { return U32At(BytesOf(f.Out(), 0x01000800, "PKDT"), 0); };
    for (const char* v : {R"({"remove":["Unused"]})", R"({"add":["unused"]})"}) {
        OpResult r = f.ed->Apply(Op(SetOp("Test.esp:000800", "PKDT.general_flags", v).c_str()));
        CHECK(!r.ok && r.code == "bad_value" && r.message.find("several bits") != std::string::npos &&
              r.message.find("give bit numbers") != std::string::npos);
    }
    CHECK(Same(f.Out(), pack));
    CHECK(f.ed->Apply(Op(SetOp("Test.esp:000800", "PKDT.general_flags", R"(["Offers Services"])").c_str())).ok);
    CHECK(flags() == (0x1u | 0x2u));  // Must Complete (2) cleared, Unused bit 1 kept
    CHECK(f.ed->Apply(Op(SetOp("Test.esp:000800", "PKDT.general_flags", R"({"remove":[1]})").c_str())).ok);
    CHECK(flags() == 0x1u);
}

void TestDecimalText() {
    // Numeric text is decimal, or hex after 0x, for a whole value and a flag item alike: "010" is ten.
    Fixture f(FlagPlugin());
    CHECK(f.ed->Apply(Op(SetOp("Test.esp:000800", "ACBS.Level", "\"010\"").c_str())).ok);
    CHECK(f.ed->Apply(Op(SetOp("Test.esp:000800", "ACBS.Level", "\"0x10\"").c_str())).ok);
    OpResult r = f.ed->Apply(Op(SetOp("Test.esp:000800", "ACBS.Level", "\"010\"").c_str()));
    CHECK(r.ok && !r.changes.empty() && r.changes[0].after == "10");
    CHECK(f.ed->Apply(Op(SetOp("Test.esp:000800", "ACBS.flags", "\"010\"").c_str())).ok);
    CHECK(FlagsOf(f, 0x01000800) == 10u);
    CHECK(f.ed->Apply(Op(SetOp("Test.esp:000800", "ACBS.flags", R"({"add":["010"]})").c_str())).ok);
    CHECK(FlagsOf(f, 0x01000800) == (10u | 0x400u));
}

void TestBulkTypeChecks() {
    // set --type: a type the catalogue does not know is refused (npc_ for NPC_); a known type with no record (ARMO)
    // warns.
    Fixture f(FlagPlugin());
    const Bytes before = f.Out();
    OpResult r = f.ed->Apply(Op(R"({"op":"set","type":"npc_","field":"ACBS.flags","value":{"add":[3]}})"));
    CHECK(!r.ok && r.code == "bad_type" && r.message.find("NPC_") != std::string::npos);
    r = f.ed->Apply(Op(R"({"op":"set","type":"ARMO","field":"DNAM","value":9})"));
    CHECK(r.ok);
    bool warned = false;
    for (const auto& w : r.warnings) warned = warned || w.find("no ARMO record") != std::string::npos;
    CHECK(warned);
    CHECK(Same(f.Out(), before));
}

void TestDescribeEdges() {
    // The crossing rule's upper end is the last float32 below the next cell; describe --type keeps an occurrence.
    auto temp = TestTemp() / L"skqeedit_describe_edges";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    std::filesystem::create_directories(temp);
    WriteBytes(temp / L"World.esp", CrossingPlugin());
    std::string text = RunSkqeedit(L"describe " + Q(temp / L"World.esp") + L" --form World.esp:000812 --field DATA.pos_x");
    CHECK(text.find("0.0 <= x <= 4095.9998") != std::string::npos);
    text = RunSkqeedit(L"describe --type QUST --field CTDA[2].run_on");
    CHECK(text.find("CTDA[2].run_on") != std::string::npos);
    std::filesystem::remove_all(temp, ec);
}

// REFR XLOC is values known by their position: the flags are XLOC[3] alone, the lock level (XLOC[0]) is a number
// with names to show, and the other integers hold neither.
void TestXlocBinding() {
    // `describe --type` takes "[n]" as an occurrence, so each value's lines are cut from the whole subrecord's text.
    Value listed;
    std::string all, err;
    CHECK(Editor::DescribeTypeField(*g_data.catalog, "REFR", "XLOC", true, &listed, &all, &err));
    auto spec = [&](int n) {
        const size_t at = all.find("XLOC[" + std::to_string(n) + "]");
        CHECK(at != std::string::npos);
        return at == std::string::npos ? std::string() : all.substr(at, all.find("XLOC[" + std::to_string(n + 1) + "]") - at);
    };
    CHECK(spec(0).find("int uint8") != std::string::npos);
    CHECK(spec(0).find("value names (refr_xloc_level)") != std::string::npos);
    CHECK(spec(0).find("Leveled Lock") == std::string::npos);
    CHECK(spec(3).find("flags (refr_xloc): Leveled Lock (2)") != std::string::npos);
    CHECK(spec(5).find("refr_xloc") == std::string::npos);
    CHECK(spec(6).find("refr_xloc") == std::string::npos);

    const Bytes xloc = Join({Bytes{255, 0, 0, 0}, U32Bytes(0), Bytes{0, 0, 0, 0}, U32Bytes(0), U32Bytes(0)});
    Fixture f(OneRecord("REFR", Join({Sub("NAME", U32Bytes(0x00000007)), Sub("XLOC", xloc), Sub("DATA", Bytes(24, 0))})));
    auto set = [&](const char* field, const char* value) {
        return f.ed->Apply(Op((std::string(R"({"op":"set","form":"Test.esp:000800","field":")") + field + R"(","value":)" + value + "}").c_str()));
    };
    for (const char* field : {"XLOC[0]", "XLOC[5]", "XLOC[6]"})
        for (const char* value : {R"(["Leveled Lock"])", R"({"add":["Leveled Lock"]})", R"("Leveled Lock")"}) {
            const OpResult r = set(field, value);
            CHECK(!r.ok && r.code == "bad_value");
        }
    CHECK(!set("XLOC[0]", R"("Requires Key")").ok);  // a level's name is shown, not taken
    for (const char* value : {"25", "50", "255"}) CHECK(set("XLOC[0]", value).ok);
    CHECK(set("XLOC[5]", "4").ok);
    CHECK(set("XLOC[6]", "4").ok);
    CHECK(set("XLOC[3]", R"(["Leveled Lock"])").ok);
    Bytes out;
    for (const auto& s : SubsOf(f.Out(), 0x01000800))
        if (s.first == "XLOC") out = s.second;
    CHECK(out.size() == 20 && out[0] == 255 && out[8] == 4 && out[12] == 4 && out[16] == 4);
}

// Value names (ut_value_links and the dictionary's flag lists): describe shows them; set reads none of them.
void TestValueNames() {
    TestXlocBinding();
    auto spec = [](const char* type, const char* field) {
        Value out;
        std::string text, err;
        CHECK(Editor::DescribeTypeField(*g_data.catalog, type, field, true, &out, &text, &err));
        return text;
    };
    CHECK(spec("ARTO", "DNAM").find("value names (art_object_type): Magic Casting (0), Magic Hit Effect (1), Enchantment Effect (2)") != std::string::npos);
    CHECK(spec("WEAP", "DNAM.animation_type").find("OneHandSword (1)") != std::string::npos);
    CHECK(spec("EFSH", "DATA.membrane_src_blend_mode").find("Source Alpha (5)") != std::string::npos);
    CHECK(spec("EFSH", "DATA.data.flags").find("bit names (efsh_data)") != std::string::npos);
    CHECK(spec("NAVM", "NVNM.edge_links[n].type").find("Ledge Up (1)") != std::string::npos);
    const std::string xloc = spec("REFR", "XLOC");  // the lock level only: one list of level names in the subrecord
    CHECK(xloc.find("Requires Key (255)") != std::string::npos && xloc.find("Requires Key") == xloc.rfind("Requires Key"));
    CHECK(xloc.find("Leveled Lock") != std::string::npos && xloc.find("Leveled Lock") == xloc.rfind("Leveled Lock"));
    // set takes and refuses what it did before: any number of the type, no name
    Fixture f(OneRecord("ARTO", Join({Sub("EDID", Str("A")), Sub("DNAM", U32Bytes(0))})));
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DNAM","value":"Magic Hit Effect"})"));
    CHECK(!r.ok && r.code == "bad_value");
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DNAM","value":9})"));
    CHECK(r.ok);
    CHECK(BytesOf(f.Out(), 0x01000800, "DNAM") == U32Bytes(9));
}

void RunFieldModelTests() {
    TestValueNames();
    TestUniformEnums();
    TestUniformFlags();
    TestUniformNumbers();
    TestUniformBools();
    TestDescribeCli();
    TestCellCrossing();
    TestDescribeCellRule();
    TestAmbiguousEnumLabel();
    TestFloatEdges();
    TestFloatZeroSign();
    TestRadiansShownAsDegrees();
    TestFormIdClearAndNull();
    TestSharedFlagName();
    TestDecimalText();
    TestBulkTypeChecks();
    TestDescribeEdges();
}
