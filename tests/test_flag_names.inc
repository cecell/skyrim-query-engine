// set {"add":[..],"remove":[..]} on an integer field: bits by the dictionary's flag names (a field linked to a flag
// list), by number, or as a 0x.. mask; and set on every record of a type ("type" in place of "form").

Bytes FlagNpc(const char* edid, uint32_t flags) {
    Bytes acbs(24, 0);
    for (int i = 0; i < 4; ++i) acbs[i] = static_cast<uint8_t>(flags >> (8 * i));
    acbs[8] = 1;  // level
    return Join({Sub("EDID", Str(edid)), Sub("ACBS", acbs)});
}

// Own NPC_ 000800: chargen preset (bit 2) and Unique (bit 5), with unnamed bits 9 and 30 set. Own NPC_ 000801: Female
// only. An override of Skyrim.esm:000900 with the chargen bit. A WEAP whose DATA.value (25) is an integer with no link.
const uint32_t kFlagNpcA = 0x4 | 0x20 | 0x200 | 0x40000000u;
Bytes FlagPlugin() {
    Bytes npcs = Group(Label("NPC_"), 0, Join({Rec("NPC_", 0, 0x00000900, FlagNpc("FlagOverride", 0x4 | 0x1)),
                                                Rec("NPC_", 0, 0x01000800, FlagNpc("FlagPreset", kFlagNpcA)),
                                                Rec("NPC_", 0, 0x01000801, FlagNpc("FlagPlain", 0x1))}));
    Bytes weap = Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x01000802, Join({Sub("EDID", Str("FlagSword")),
                                                                            Sub("DATA", Bytes{25, 0, 0, 0, 0, 0, 0x40, 0x40, 7, 0})})));
    return PluginWith(0, 0x803, Join({npcs, weap}));
}

int64_t FlagsOf(Fixture& f, uint32_t id) {
    for (const auto& fd : f.FieldsOf(f.Out(), id)) {
        if (fd.sig != "ACBS") continue;
        const Value* v = fd.value.Find("flags");
        int64_t n = -1;
        if (v && v->ToInt(&n)) return n;
    }
    return -1;
}

int64_t WeapValueOf(Fixture& f) {
    for (const auto& fd : f.FieldsOf(f.Out(), 0x01000802)) {
        if (fd.sig != "DATA") continue;
        const Value* v = fd.value.Find("value");
        int64_t n = -1;
        if (v && v->ToInt(&n)) return n;
    }
    return -1;
}

void TestFlagNamesOneRecord() {
    const Bytes in = FlagPlugin();
    // By name, as the dictionary labels it: only bit 2 goes; Unique and the unnamed bits 9 and 30 stay.
    {
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"ACBS.flags","value":{"remove":["Is CharGen Face Preset"]}})"));
        CHECK(r.ok);
        CHECK(FlagsOf(f, 0x01000800) == (kFlagNpcA & ~0x4u));
        CHECK(r.changes.size() == 1 && r.changes[0].what == "set");
        CHECK(CountDiffs(in, f.Out()) == 1);
    }
    // In any case.
    {
        Fixture f(in);
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"ACBS.flags","value":{"remove":["is chargen face PRESET"]}})")).ok);
        CHECK(FlagsOf(f, 0x01000800) == (kFlagNpcA & ~0x4u));
    }
    // add and remove together, names with punctuation.
    {
        Fixture f(in);
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000801","field":"ACBS.flags","value":{"add":["Essential","Doesn't bleed"],"remove":["Female"]}})")).ok);
        CHECK(FlagsOf(f, 0x01000801) == (0x2 | 0x10000));
    }
    // By bit number.
    {
        Fixture f(in);
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"ACBS.flags","value":{"remove":[2],"add":[1]}})")).ok);
        CHECK(FlagsOf(f, 0x01000800) == ((kFlagNpcA & ~0x4u) | 0x2));
    }
    // As a mask: bits 2 and 5 go, the unnamed ones stay.
    {
        Fixture f(in);
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"ACBS.flags","value":{"remove":["0x24"]}})")).ok);
        CHECK(FlagsOf(f, 0x01000800) == (0x200 | 0x40000000));
    }
    // An unnamed bit can be added and removed by number or mask; the named ones stay.
    {
        Fixture f(in);
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"ACBS.flags","value":{"remove":[30],"add":["0x400"]}})")).ok);
        CHECK(FlagsOf(f, 0x01000800) == (0x4 | 0x20 | 0x200 | 0x400));
    }
    // An unknown name: bad_value naming the valid ones; nothing changes.
    {
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"ACBS.flags","value":{"remove":["Is Chargen Preset"]}})"));
        CHECK(!r.ok && r.code == "bad_value");
        CHECK(r.message.find("Is CharGen Face Preset") != std::string::npos && r.message.find("Essential") != std::string::npos);
        CHECK(Same(f.Out(), in) && !f.ed->Dirty());
    }
    // A bit number past the field's width, a mask past it, a key other than add / remove, items that are not a list.
    {
        Fixture f(in);
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"ACBS.flags","value":{"add":[32]}})")).code == "bad_value");
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"ACBS.template_flags","value":{"add":[16]}})")).code == "bad_value");
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"ACBS.template_flags","value":{"add":["0x10000"]}})")).code == "bad_value");
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"ACBS.flags","value":{"toggle":[2]}})")).code == "bad_value");
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"ACBS.flags","value":{"add":"Female"}})")).code == "bad_value");
        CHECK(Same(f.Out(), in) && !f.ed->Dirty());
    }
    // Already clear: nothing changes, reported as unchanged.
    {
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000801","field":"ACBS.flags","value":{"remove":["Is CharGen Face Preset"]}})"));
        CHECK(r.ok);
        CHECK(r.changes.size() == 1 && r.changes[0].what == "unchanged");
        CHECK(Same(f.Out(), in) && !f.ed->Dirty());
    }
    // An override of a master's form is changed in the plugin as it is.
    {
        Fixture f(in);
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Skyrim.esm:000900","field":"ACBS.flags","value":{"remove":["Is CharGen Face Preset"]}})")).ok);
        CHECK(FlagsOf(f, 0x00000900) == 0x1);
    }
}

// An integer with no flag list: bit numbers and masks only.
void TestFlagBitsUnlinked() {
    const Bytes in = FlagPlugin();
    Fixture f(in);
    CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000802","field":"DATA.value","value":{"add":[2],"remove":["0x1"]}})")).ok);
    CHECK(WeapValueOf(f) == ((25 | 4) & ~1));
    Fixture g(in);
    OpResult r = g.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000802","field":"DATA.value","value":{"add":["Female"]}})"));
    CHECK(!r.ok && r.code == "bad_value");
    CHECK(r.message.find("no flag names") != std::string::npos);
    CHECK(Same(g.Out(), in));
}

// "type" in place of "form": every record of the type in the plugin; only the ones whose value changes are touched.
void TestSetEveryRecordOfType() {
    const Bytes in = FlagPlugin();
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"set","type":"NPC_","field":"ACBS.flags","value":{"remove":["Is CharGen Face Preset"]}})"));
    CHECK(r.ok);
    std::set<std::string> forms;
    for (const auto& c : r.changes) {
        CHECK(c.what == "set" && c.field == "ACBS.flags");
        forms.insert(c.form);
    }
    CHECK(r.changes.size() == 2 && forms.count("Test.esp:000800") && forms.count("Skyrim.esm:000900"));
    CHECK(r.counts["records"] == 3 && r.counts["changed"] == 2 && r.counts["unchanged"] == 1);
    CHECK(FlagsOf(f, 0x01000800) == (kFlagNpcA & ~0x4u));
    CHECK(FlagsOf(f, 0x00000900) == 0x1);
    CHECK(FlagsOf(f, 0x01000801) == 0x1);
    CHECK(f.ed->Undo() && Same(f.Out(), in));
    // Nothing to change: ok, nothing touched.
    Fixture g(in);
    CHECK(g.ed->Apply(Op(R"({"op":"set","type":"NPC_","field":"ACBS.flags","value":{"remove":["Is Ghost"]}})")).ok);
    CHECK(Same(g.Out(), in) && !g.ed->Dirty());
    // One bad value stops it all.
    Fixture h(in);
    CHECK(h.ed->Apply(Op(R"({"op":"set","type":"NPC_","field":"ACBS.flags","value":{"remove":["Nope"]}})")).code == "bad_value");
    CHECK(Same(h.Out(), in));
    // form and type together; a type that is not four characters.
    CHECK(h.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","type":"NPC_","field":"ACBS.flags","value":1})")).code == "bad_op");
    CHECK(h.ed->Apply(Op(R"({"op":"set","type":"NPC","field":"ACBS.flags","value":1})")).code == "bad_op");
}

void TestSetEveryRecordOfTypeCli() {
    auto temp = TestTemp() / L"skqeedit_flag_names_cli";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    std::filesystem::create_directories(temp);
    WriteBytes(temp / L"In.esp", FlagPlugin());
    const auto out = temp / L"Out.esp";
    Value v = RunJson(L"set " + Q(temp / L"In.esp") + L" --type NPC_ --field ACBS.flags --value \"{\\\"remove\\\":[\\\"Is CharGen Face Preset\\\"]}\" --out " + Q(out));
    CHECK(OkOf(v));
    const Value* results = v.Find("results");
    size_t changes = 0;
    if (results && !results->Items().empty())
        if (const Value* c = results->Items()[0].Find("changes")) changes = c->Items().size();
    CHECK(changes == 2);
    CHECK(std::filesystem::exists(out));
    std::ifstream fin(out, std::ios::binary);
    Bytes outBytes((std::istreambuf_iterator<char>(fin)), std::istreambuf_iterator<char>());
    Fixture f(outBytes);
    CHECK(f.doc && FlagsOf(f, 0x01000800) == (kFlagNpcA & ~0x4u) && FlagsOf(f, 0x00000900) == 0x1 && FlagsOf(f, 0x01000801) == 0x1);
}

// The record header flag names (data/ut_reference.sql, {rt}_head), and what skqe-w does with the header flags and the
// ARMA weight-model counts: numbers, as before (no name was given to a weight-model bit: the byte is a count).
std::string HeadNames(sqlite3* db, const char* kind) {
    std::string out;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT v.bit, v.label FROM ut_flag_values v JOIN ut_flag_kinds k ON k.id = v.fk_kind "
                               "WHERE k.kind_name = ?1 ORDER BY v.bit", -1, &st, nullptr) != SQLITE_OK) return "?";
    sqlite3_bind_text(st, 1, kind, -1, SQLITE_STATIC);
    while (sqlite3_step(st) == SQLITE_ROW)
        out += std::to_string(sqlite3_column_int(st, 0)) + "=" + reinterpret_cast<const char*>(sqlite3_column_text(st, 1)) + ";";
    sqlite3_finalize(st);
    return out;
}

void TestHeaderFlagNames() {
    std::string sql;
    CHECK(ReadDataFile(L"ut_reference.sql", &sql));
    sqlite3* db = nullptr;
    CHECK(sqlite3_open(":memory:", &db) == SQLITE_OK);
    CHECK(sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK);
    CHECK(HeadNames(db, "tes4_head") == "0=ESM;4=Optimized;7=Localized;9=ESL;");
    const std::string refr = HeadNames(db, "refr_head");
    for (const char* name : {";15=Visible When Distant;", ";25=No AI Acquire;", ";29=Don't Havok Settle;",
                             ";30=No Respawn (inverse of Respawns);", ";10=Persistent;", ";28=Reflected By Auto Water;"})
        CHECK(refr.find(name) != std::string::npos);
    CHECK(HeadNames(db, "arma_dnam").empty());
    sqlite3_close(db);
}

void TestHeaderFlagsByNumber() {
    const Bytes arma = PluginWith(0, 0x801, Group(Label("ARMA"), 0, Rec("ARMA", 0, 0x01000800, Join({
        Sub("EDID", Str("FlagArma")), Sub("DNAM", Bytes{0, 0, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0})}))));
    // The count byte: a whole number, and bits by number, as before.
    for (const char* value : {"3", R"({"add":[0]})", R"({"add":["0x1"]})", R"({"remove":[1],"add":[0]})"}) {
        Fixture f(arma);
        const std::string op = std::string(R"({"op":"set","form":"Test.esp:000800","field":"DNAM.weight_slider_male","value":)") + value + "}";
        CHECK(f.ed->Apply(Op(op.c_str())).ok);
    }
    // set-flags takes the newly named bits as numbers, on any record.
    Fixture f(FlagPlugin());
    for (const char* bits : {"0x8000", "0x2000000", "0x20000000", "0x40000000"}) {
        const std::string set = std::string(R"({"op":"set-flags","form":"Test.esp:000802","set":")") + bits + "\"}";
        const std::string clear = std::string(R"({"op":"set-flags","form":"Test.esp:000802","clear":")") + bits + "\"}";
        CHECK(f.ed->Apply(Op(set.c_str())).ok);
        CHECK(f.ed->Apply(Op(clear.c_str())).ok);
    }
    CHECK(f.ed->Apply(Op(R"({"op":"set-header","esl":true})")).ok);
}

// The missing-subrecord warning says what it rests on, not that a save always writes them.
void TestMissingFieldsWarningText() {
    Fixture f(FlagPlugin());
    const OpResult r = f.ed->Apply(Op(R"({"op":"add-record","type":"WEAP","edid":"BareSword"})"));
    CHECK(r.ok);
    std::string all;
    for (const std::string& w : r.warnings) all += w + "\n";
    CHECK(all.find("WEAP: this record lacks these, which the Creation Kit's save code appears to write without a condition "
                   "(some base game records lack such fields too): ") != std::string::npos);
    CHECK(all.find("always writes") == std::string::npos);
}

void RunFlagNamesTests() {
    TestHeaderFlagNames();
    TestHeaderFlagsByNumber();
    TestMissingFieldsWarningText();
    TestFlagNamesOneRecord();
    TestFlagBitsUnlinked();
    TestSetEveryRecordOfType();
    TestSetEveryRecordOfTypeCli();
}
