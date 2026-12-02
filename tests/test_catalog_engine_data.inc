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
    CHECK(FieldJson(OneOf("QUST", {{"EDID", Str("Q")}, {"ALCA", Bytes{0xFF, 0xFF, 0xFF, 0xFF}}}), "ALCA") == R"({"alias":"none"})");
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

// Fields read by where they sit in the record: SCEN.SNAM, LENS.DNAM, AVIF.CNAM, QUST.FNAM, PACK.PNAM; and
// selectors inside one field: XWCU actions, NVMI island data.
void TestContextFields() {
    Bytes scen = OneOf("SCEN", {{"EDID", Str("S")}, {"ANAM", Bytes{2, 0}}, {"INAM", U32Bytes(1)}, {"SNAM", U32Bytes(70)},
                                {"ENAM", U32Bytes(70)}, {"SNAM", F32Bytes(0.0f)}, {"ANAM", {}}, {"ANAM", Bytes{0, 0}},
                                {"INAM", U32Bytes(2)}, {"SNAM", U32Bytes(3)}, {"ENAM", U32Bytes(4)}, {"ANAM", {}}});
    CHECK(FieldsJson(scen, "SNAM") == (std::vector<std::string>{"70", "0.0", "3"}));
    {
        // The rebuild path: read, write back unchanged, same bytes.
        Fixture f(scen);
        CHECK(Same(f.Out(), scen));
    }
    Bytes lens = OneOf("LENS", {{"EDID", Str("L")}, {"DNAM", F32Bytes(1.0f)}, {"LFSP", U32Bytes(1)}, {"DNAM", Str("layer_dot_09")},
                                {"FNAM", Str("t.dds")}});
    CHECK(FieldsJson(lens, "DNAM") == (std::vector<std::string>{"1.0", R"("layer_dot_09")"}));
    Bytes avif = OneOf("AVIF", {{"EDID", Str("A")}, {"CNAM", U32Bytes(2)}, {"PNAM", U32Bytes(0)}, {"CNAM", U32Bytes(3)}, {"INAM", U32Bytes(0)}});
    CHECK(FieldsJson(avif, "CNAM") == (std::vector<std::string>{R"({"skill_category":2})", R"({"child_node":3})"}));
    Bytes qust = OneOf("QUST", {{"EDID", Str("Q")}, {"QOBJ", Bytes{1, 0}}, {"FNAM", U32Bytes(1)}, {"ALST", U32Bytes(0)},
                                {"FNAM", U32Bytes(0x241)}, {"ALED", {}}, {"ALLS", U32Bytes(1)}, {"FNAM", U32Bytes(0x201)}, {"ALED", {}}});
    CHECK(FieldsJson(qust, "FNAM") ==
          (std::vector<std::string>{R"({"flags_objective":1})", R"({"flags_ref_alias":577})", R"({"flags_loc_alias":513})"}));
    Bytes pack = OneOf("PACK", {{"EDID", Str("P")}, {"UNAM", Bytes{0}}, {"BNAM", Str("Location")}, {"PNAM", U32Bytes(1)},
                                {"ANAM", Str("Procedure")}, {"CITC", U32Bytes(0)}, {"PNAM", Str("Use")}});
    CHECK(FieldsJson(pack, "PNAM") == (std::vector<std::string>{"true", R"("Use")"}));
    // XWCU: three blocks per action, a fourth for action types 2 and 3 (the int32 in block 3's w).
    Bytes blk = Join({F32Bytes(1), F32Bytes(2), F32Bytes(3), F32Bytes(0)});
    Bytes typed = Join({F32Bytes(1), F32Bytes(2), F32Bytes(3), U32Bytes(3)});
    Bytes xwcu = Join({blk, blk, Join({F32Bytes(1), F32Bytes(2), F32Bytes(3), U32Bytes(0)}), blk, blk, typed, blk});
    std::string x = FieldJson(OneOf("REFR", {{"NAME", U32Bytes(0)}, {"XWCU", xwcu}}), "XWCU");
    CHECK(x.find(R"("action_type":0}],[)") != std::string::npos && x.find(R"("action_type":3},{)") != std::string::npos);
    // NVMI: island data whenever the byte is not 0.
    Bytes nvmi = Join({U32Bytes(0), U32Bytes(0), Bytes(16, 0), U32Bytes(0), U32Bytes(0), U32Bytes(0), Bytes{2}, Bytes(24, 0),
                       U32Bytes(0), U32Bytes(0), U32Bytes(0), U32Bytes(0), U32Bytes(0)});
    std::string n = FieldJson(OneOf("NAVI", {{"NVMI", nvmi}}), "NVMI");
    CHECK(n.find(R"("has_island_data":2,"island_data":{"island_min_x")") != std::string::npos);
}

// MATO.DATA's 4-byte bools and TES4.DATA's master size (uint64).
void TestBool32Uint64Fields() {
    Bytes mato = Join({Bytes(28, 0), F32Bytes(0.5f), F32Bytes(1), F32Bytes(1), F32Bytes(1), U32Bytes(1), U32Bytes(2)});
    std::string m = FieldJson(OneOf("MATO", {{"EDID", Str("M")}, {"DATA", mato}}), "DATA");
    CHECK(m.find(R"("single_pass":true,"_4":2)") != std::string::npos);
    {
        Fixture f(OneOf("MATO", {{"EDID", Str("M")}, {"DATA", mato}}));
        CHECK(Same(f.Out(), OneOf("MATO", {{"EDID", Str("M")}, {"DATA", mato}})));  // 2 stays 2
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DATA.directional_data._1._4","value":false})"));
        CHECK(r.ok);
        Bytes out = BytesOf(f.Out(), 0x01000800, "DATA");
        CHECK(out.size() == 52 && out[48] == 0 && out[44] == 1);
    }
    // The header's MAST / DATA: 0x0000000100001000 as a number.
    std::string err;
    Bytes h = Rec("TES4", 0, 0, Join({Sub("HEDR", Hedr(1.71f, 0, 0x800)), Sub("MAST", Str("Skyrim.esm")),
                                      Sub("DATA", Bytes{0x00, 0x10, 0, 0, 1, 0, 0, 0})}));
    auto p = Plugin::FromMemory(h.data(), h.size(), "Test.esp", g_catalog, &err);
    std::string got;
    if (p)
        for (const auto& f : p->Fields(p->header()))
            if (f.sig == "DATA") got = ListJson(f.value);
    CHECK(got == R"("4294971392")");
}

// Display transforms: values as stored, as the CK shows them only when asked for.
void TestDisplayFields() {
    auto shown = [](const Bytes& file, const char* sig, bool display) {
        std::string err;
        auto p = Plugin::FromMemory(file.data(), file.size(), "Test.esp", g_catalog, &err);
        if (!p) return std::string();
        p->SetDisplay(display);
        const Record* r = p->Find(0x01000800);
        if (r)
            for (const auto& f : p->Fields(*r))
                if (f.sig == sig) return ListJson(f.value);
        return std::string();
    };
    Bytes xprm = Join({F32Bytes(1.5f), F32Bytes(2), F32Bytes(3), Bytes(12, 0), F32Bytes(0), U32Bytes(3)});
    Bytes refr = OneOf("REFR", {{"NAME", U32Bytes(0)}, {"XPRM", xprm}});
    CHECK(shown(refr, "XPRM", false).find(R"("bounds_x":1.5,"bounds_y":2.0,"bounds_z":3.0)") != std::string::npos);
    CHECK(shown(refr, "XPRM", true).find(R"("bounds_x":3.0,"bounds_y":2.0,"bounds_z":6.0)") != std::string::npos);  // a plane: x and z
    Bytes smqn = OneOf("SMQN", {{"RNAM", F32Bytes(48)}});
    CHECK(shown(smqn, "RNAM", false) == "48.0" && shown(smqn, "RNAM", true) == "2.0");
    {
        // A layout for rebuilding never takes the display.
        std::string err;
        auto p = Plugin::FromMemory(smqn.data(), smqn.size(), "Test.esp", g_catalog, &err);
        p->SetDisplay(true);
        RecordLayout layout;
        const FormIdCanon canon = [](uint32_t) { return true; };
        auto fs = p->Fields(*p->Find(0x01000800), nullptr, nullptr, &layout, &canon);
        CHECK(fs.size() == 1 && ListJson(fs[0].value) == "48.0");
    }
    // The transform reaches the schema (build-db's st_columns.disp_transform).
    const Pattern* tnam = g_catalog.Find("IMGS", "TNAM");
    Shape s = tnam ? ShapeOf(*tnam) : Shape();
    CHECK(s.fields.size() == 4 && s.fields[0].second.disp.empty() && s.fields[1].second.disp == "x255");
}

// Selectors of check 2: texture hashes by form version, SPGD.DATA's extra slots, PERK quest entries by form
// version, WEAP.CRDT flags (the byte only).
void TestSelectorFields() {
    Bytes tri = Join({U32Bytes(0x11111111), Bytes{'d', 'd', 's', 0}, U32Bytes(0x22222222)});
    auto modt = [&](uint16_t fv, const Bytes& b) { return FieldJson(OneOf("STAT", {{"EDID", Str("S")}, {"MODT", b}}, fv), "MODT"); };
    CHECK(modt(44, U32Bytes(0)) == R"({"counter_count":0})");  // n = 0: no textures (was a 4-byte tail)
    CHECK(modt(44, Join({U32Bytes(2), U32Bytes(1), U32Bytes(0), tri})) ==
          R"({"counter_count":2,"texture_count":1,"addon_count":0,"_3":[{"file_hash":286331153,"extension":"64647300","folder_hash":572662306}],"_4":[]})");
    CHECK(modt(39, Join({U32Bytes(2), U32Bytes(1), U32Bytes(0)})) == R"([{"file_hash":2,"extension":"01000000","folder_hash":0}])");
    CHECK(modt(30, U32Bytes(2)) == R"("02000000")");  // not read before form version 38
    // BPTD.NAM5 uses the same rule after its size test.
    CHECK(FieldJson(OneOf("BPTD", {{"EDID", Str("B")}, {"NAM5", U32Bytes(0)}}), "NAM5") == R"({"counter_count":0})");
    Bytes spgd;
    for (int i = 0; i < 24; ++i) spgd = Join({spgd, U32Bytes(i < 12 ? 0 : i)});
    std::string s = FieldJson(OneOf("SPGD", {{"DATA", spgd}}), "DATA");
    CHECK(s.find(R"("extra_slots":[12,13,14,15,16,17,18,19,20,21,22,23])") != std::string::npos && s.find("undecoded") == std::string::npos);
    CHECK(FieldJson(OneOf("SPGD", {{"DATA", Bytes(48, 0)}}), "DATA").find(R"("extra_slots":null)") != std::string::npos);
    // PERK quest entries: a u16 stage from form version 43, a sign-extended byte before.
    Bytes quest = Join({U32Bytes(0), Bytes{200, 0, 0, 0}});
    auto perk = [&](uint16_t fv) {
        auto v = FieldsJson(OneOf("PERK", {{"EDID", Str("P")}, {"DATA", Bytes{0, 0, 1, 1, 0}}, {"PRKE", Bytes{0, 0, 0}}, {"DATA", quest},
                                           {"PRKF", {}}}, fv), "DATA");
        return v.size() == 2 ? v[1] : std::string();
    };
    CHECK(perk(44) == R"({"quest":null,"stage":200,"unused":"0000"})");
    CHECK(perk(42) == R"({"quest":null,"stage":-56,"unused":"000000"})");
    // WEAP.CRDT: the flags byte, never the padding after it.
    Bytes crdt = Join({Bytes{10, 0, 0, 0}, F32Bytes(1), Bytes{1, 0xFF, 0xFF, 0xFF}, Bytes(4, 0), U32Bytes(0), Bytes(4, 0)});
    CHECK(FieldJson(OneOf("WEAP", {{"EDID", Str("W")}, {"CRDT", crdt}}), "CRDT").find(R"("flags":1,)") != std::string::npos);
}

// VMAD's script status, property status and type names (the CK's), in the decoded value and in skqeedit's ops,
// which still take the earlier names.
void TestVmadNames() {
    Bytes arr = Join({U32Bytes(2), U32Bytes(7), U32Bytes(8)});
    Bytes vm = Join({VmadHead(1), ScriptBytes("A", 1, 1, PropBytes("P", 13, arr, 3))});
    Bytes in = OneOf("ACTI", {{"EDID", Str("X")}, {"VMAD", vm}});
    std::string j = FieldJson(in, "VMAD");
    CHECK(j.find(R"("Inherited and edited locally")") != std::string::npos && j.find(R"("Int[]")") != std::string::npos &&
          j.find(R"("Inherited and cleared locally")") != std::string::npos);
    CHECK(j.find("Array of") == std::string::npos && j.find(R"("Removed")") == std::string::npos);
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"vmad-add-property","form":"Test.esp:000800","script":"A","property":"Q","type":"Int[]","value":[1],"status":"Inherited and cleared locally"})"));
    CHECK(r.ok);
    r = f.ed->Apply(Op(R"({"op":"vmad-add-property","form":"Test.esp:000800","script":"A","property":"R","type":"Array of Int32","value":[2],"status":"Removed"})"));
    CHECK(r.ok);
    r = f.ed->Apply(Op(R"({"op":"vmad-set-script","form":"Test.esp:000800","script":"A","flags":"Inherited from parent"})"));
    CHECK(r.ok);
    r = f.ed->Apply(Op(R"({"op":"vmad-set-script","form":"Test.esp:000800","script":"A","flags":"Inherited"})"));
    CHECK(r.ok);
    Bytes one = Join({U32Bytes(1), U32Bytes(1)}), two = Join({U32Bytes(1), U32Bytes(2)});
    CHECK(BytesOf(f.Out(), 0x01000800, "VMAD") ==
          Join({VmadHead(1), ScriptBytes("A", 1, 3, Join({PropBytes("P", 13, arr, 3), PropBytes("Q", 13, one, 3), PropBytes("R", 13, two, 3)}))}));
}

// Review 313 M2 / M3: the generic set takes the earlier VMAD names; a place-chosen field whose leader is
// missing falls back to its bytes.
void TestReview313Fields() {
    Bytes vm = Join({VmadHead(1), ScriptBytes("A", 1, 1, PropBytes("P", 3, U32Bytes(5), 1))});
    Fixture f(OneOf("ACTI", {{"EDID", Str("X")}, {"VMAD", vm}}));
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"VMAD[3][0][1]","value":"Local"})"));
    CHECK(r.ok);
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"VMAD[3][0][3][0][2]","value":"Removed"})"));
    CHECK(r.ok);
    CHECK(BytesOf(f.Out(), 0x01000800, "VMAD") == Join({VmadHead(1), ScriptBytes("A", 0, 1, PropBytes("P", 3, U32Bytes(5), 3))}));
    // PACK: a procedure branch written without CITC after a data input; SCEN: a timer whose ENAM is missing;
    // LENS: a sprite name whose LFSP is missing.
    Bytes pack = OneOf("PACK", {{"EDID", Str("P")}, {"UNAM", Bytes{0}}, {"BNAM", Str("L")}, {"PNAM", U32Bytes(1)},
                                {"ANAM", Str("Procedure")}, {"PRCB", Bytes(8, 0)}, {"PNAM", Str("Travel")}});
    CHECK(FieldsJson(pack, "PNAM") == (std::vector<std::string>{"true", R"("Travel")"}));
    Bytes scen = OneOf("SCEN", {{"EDID", Str("S")}, {"SNAM", F32Bytes(2.5f)}, {"ANAM", Bytes{2, 0}}, {"SNAM", U32Bytes(70)},
                                {"SNAM", F32Bytes(2.5f)}});
    CHECK(FieldsJson(scen, "SNAM") == (std::vector<std::string>{"2.5", "70", "2.5"}));
    Bytes lens = OneOf("LENS", {{"EDID", Str("L")}, {"DNAM", F32Bytes(1.0f)}, {"DNAM", Str("layer_dot_09")}});
    CHECK(FieldsJson(lens, "DNAM") == (std::vector<std::string>{"1.0", R"("layer_dot_09")"}));
}

// Review 313b: set's read-back check fires again; a bool takes another number only with force; a packed
// integer's unnamed bits can be set; the reserved name.
void TestReview313bFields() {
    Bytes scen = OneOf("SCEN", {{"EDID", Str("S")}, {"ANAM", Bytes{2, 0}}, {"SNAM", U32Bytes(7)}, {"ENAM", U32Bytes(9)},
                                {"ANAM", {}}, {"INAM", Bytes{5, 0, 0, 0xC0}}});
    {
        // 70000 as a start phase reads back as a float (the arm the bytes pick): refused, nothing written.
        Fixture f(scen);
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"SNAM[0]","value":70000})"));
        CHECK(!r.ok && r.code == "readback");
        CHECK(Same(f.Out(), scen));
        r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"SNAM[0]","value":70})"));
        CHECK(r.ok && BytesOf(f.Out(), 0x01000800, "SNAM") == U32Bytes(70));
    }
    {
        // Unnamed bits: cleared, set again, and only bits no member names.
        Fixture f(scen);
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"INAM._unnamed_bits","value":0})"));
        CHECK(r.ok && BytesOf(f.Out(), 0x01000800, "INAM") == (Bytes{5, 0, 0, 0}));
        r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"INAM._unnamed_bits","value":1073741824})"));
        CHECK(r.ok && BytesOf(f.Out(), 0x01000800, "INAM") == (Bytes{5, 0, 0, 0x40}));
        r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"INAM._unnamed_bits","value":1})"));
        CHECK(!r.ok);
        r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"INAM","value":{"action_index":6,"_unnamed_bits":0}})"));
        CHECK(r.ok && BytesOf(f.Out(), 0x01000800, "INAM") == (Bytes{6, 0, 0, 0}));
    }
    {
        Bytes perk = OneOf("PERK", {{"EDID", Str("P")}, {"DATA", Bytes{0, 0, 1, 1, 0}}});
        Fixture f(perk);
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DATA.playable","value":3})"));
        CHECK(!r.ok && r.code == "bad_value" && Same(f.Out(), perk));
        r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DATA.playable","value":3,"force":true})"));
        CHECK(r.ok && BytesOf(f.Out(), 0x01000800, "DATA") == (Bytes{0, 0, 1, 3, 0}));
        r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DATA.playable","value":false})"));
        CHECK(r.ok && BytesOf(f.Out(), 0x01000800, "DATA") == (Bytes{0, 0, 1, 0, 0}));
    }
    CHECK(Refused(R"([{"t":"uint8","id":"_unnamed_bits"}])"));
    CHECK(Refused(R"({"t":"packed","size":"uint8","do":[{"id":"_unnamed_bits","bits":"0-3"}]})"));
}

// Review 313c: a bool that shows a number takes its own value back; add-sub of a packed integer does not list
// its unnamed bits as left at zero; the reserved name in any case.
void TestReview313cFields() {
    Bytes perk = OneOf("PERK", {{"EDID", Str("P")}, {"DATA", Bytes{0, 0, 1, 2, 0}}});
    Fixture f(perk);
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DATA.playable","value":2})"));
    CHECK(r.ok && Same(f.Out(), perk));
    Bytes scen = OneOf("SCEN", {{"EDID", Str("S")}});
    Fixture g(scen);
    r = g.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"INAM","value":{"action_index":3},"after":"EDID"})"));
    CHECK(r.ok && BytesOf(g.Out(), 0x01000800, "INAM") == U32Bytes(3));
    bool unnamedWarned = false;
    for (const auto& w : r.warnings) unnamedWarned = unnamedWarned || w.find("_unnamed_bits") != std::string::npos;
    CHECK(!unnamedWarned);
    CHECK(Refused(R"([{"t":"uint8","id":"_Unnamed_Bits"}])"));
    CHECK(Refused(R"({"t":"packed","size":"uint8","do":[{"id":"_UNNAMED_BITS","bits":"0-3"}]})"));
}

// Audit 314: signed enums, STAT.DNAM by form version, an empty TES4.INCC, QUST.ALCA none, PROJ type bits,
// WRLD.MHDT display.
void TestAudit314Fields() {
    CHECK(FieldJson(OneOf("NPC_", {{"EDID", Str("N")}, {"CSDT", U32Bytes(0xFFFFFFFF)}}), "CSDT") == R"({"sound_type":-1})");
    Bytes stat = Join({F32Bytes(30), U32Bytes(0), Bytes{1, 0, 0, 0}});
    CHECK(FieldJson(OneOf("STAT", {{"EDID", Str("S")}, {"DNAM", stat}}, 43), "DNAM") == R"({"max_angle":30.0,"material":null})");
    CHECK(FieldJson(OneOf("STAT", {{"EDID", Str("S")}, {"DNAM", stat}}, 44), "DNAM").find(R"("considered_snow":1)") != std::string::npos);
    // Form version 0 (no version, written by a tool) reads as the newest layouts: the 12-byte DNAM keeps its snow flag.
    CHECK(FieldJson(OneOf("STAT", {{"EDID", Str("S")}, {"DNAM", stat}}, 0), "DNAM").find(R"("considered_snow":1)") != std::string::npos);
    {
        Fixture f(OneOf("STAT", {{"EDID", Str("S")}, {"DNAM", stat}}, 43));
        CHECK(Same(f.Out(), OneOf("STAT", {{"EDID", Str("S")}, {"DNAM", stat}}, 43)));  // the unread bytes stay
    }
    std::string err;
    Bytes h = Rec("TES4", 0, 0, Join({Sub("HEDR", Hedr(1.71f, 0, 0x800)), Sub("INCC", {})}));
    auto p = Plugin::FromMemory(h.data(), h.size(), "Test.esp", g_catalog, &err);
    bool incc = false;
    if (p)
        for (const auto& fl : p->Fields(p->header()))
            if (fl.sig == "INCC") incc = fl.decoded && fl.value.IsNull();
    CHECK(incc);
    CHECK(FieldJson(OneOf("QUST", {{"EDID", Str("Q")}, {"ALCA", U32Bytes(0xFFFFFFFF)}}), "ALCA") == R"({"alias":"none"})");
    CHECK(FieldJson(OneOf("QUST", {{"EDID", Str("Q")}, {"ALCA", Bytes{5, 0, 0, 0x80}}}), "ALCA") == R"({"alias":5,"create":1})");
    std::string proj = FieldJson(OneOf("PROJ", {{"EDID", Str("P")}, {"DATA", Join({Bytes{0, 0, 1, 0x80}, Bytes(84, 0)})}}), "DATA");
    CHECK(proj.find(R"("flags":0,"type":1,"_unnamed_bits":2147483648)") != std::string::npos);
    const Pattern* mhdt = g_catalog.Find("WRLD", "MHDT");
    if (mhdt) {
        DecodeContext shown;
        shown.display = true;
        Bytes in = Join({Bytes(8, 0), Bytes{64, 65}});
        CHECK(DecodeJson(*mhdt, in, shown).find(R"("cell_heights":[0.0,256.0])") != std::string::npos);
    }
}

void RunCatalogEngineDataTests() {
    TestAudit314Fields();
    TestReview313cFields();
    TestReview313bFields();
    TestReview313Fields();
    TestVmadNames();
    TestSelectorFields();
    TestDisplayFields();
    TestPackedFields();
    TestContextFields();
    TestBool32Uint64Fields();
}
