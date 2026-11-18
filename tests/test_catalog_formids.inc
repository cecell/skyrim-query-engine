// Tests of the catalog-formids branch: included by test_edit.cpp inside its namespace.

// The U32 at `off` of a record's nth subrecord `sig` in a written file (0 when it is not there).
uint32_t U32Of(const Bytes& file, uint32_t id, const char* sig, size_t off = 0, int nth = 0, const char* name = "Test.esp") {
    (void)name;
    Bytes b;
    for (const auto& sub : SubsOf(file, id))
        if (sub.first == sig && nth-- == 0) b = sub.second;
    if (b.size() < off + 4) return 0;
    return b[off] | b[off + 1] << 8 | b[off + 2] << 16 | static_cast<uint32_t>(b[off + 3]) << 24;
}

// A plugin of records (type, form ID, body), one top group per type in the order given, mastered by Skyrim.esm and
// `more` masters after it.
Bytes PluginOf(const std::vector<std::tuple<const char*, uint32_t, Bytes>>& recs, uint32_t next,
               const std::vector<const char*>& more = {}) {
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, static_cast<uint32_t>(recs.size()), next)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
    for (const char* m : more) tes4 = Join({tes4, Sub("MAST", Str(m)), Sub("DATA", Bytes(8, 0))});
    Bytes out = Rec("TES4", 0, 0, tes4);
    for (size_t i = 0; i < recs.size();) {
        const char* type = std::get<0>(recs[i]);
        Bytes content;
        for (; i < recs.size() && std::strcmp(std::get<0>(recs[i]), type) == 0; ++i)
            content = Join({content, Rec(type, 0, std::get<1>(recs[i]), std::get<2>(recs[i]))});
        out = Join({out, Group(Label(type), 0, content)});
    }
    return out;
}

// The decoded value of a record's field as JSON ("" when absent).
std::string DecodedJson(const Bytes& file, uint32_t id, const char* sig, const char* name = "Test.esp") {
    std::string err;
    auto p = Plugin::FromMemory(file.data(), file.size(), name, g_catalog, &err);
    const Record* r = p ? p->Find(id) : nullptr;
    if (!r) return "";
    for (const auto& f : p->Fields(*r))
        if (f.sig == sig) return (f.decoded ? "" : "undecoded ") + ListJson(f.value);
    return "";
}

// PACK.CNAM with no ANAM before it is the package's Combat Style (a FormID): decoded as one, renumbered with its CSTY,
// no longer refused by the unmarked-FormID audit, and followed by apply-map in a dependent. A CNAM after an ANAM
// (package data) keeps its ANAM type.
void TestPackCombatStyle() {
    const uint32_t csty = 0x01000800, pack = 0x01000801;
    Bytes packBody = Join({Sub("EDID", Str("P")), Sub("CNAM", U32Bytes(csty)), Sub("ANAM", Str("Bool")), Sub("CNAM", Bytes{1})});
    Bytes in = PluginOf({{"CSTY", csty, Join({Sub("EDID", Str("CS"))})}, {"PACK", pack, packBody}}, 0x802);
    CHECK(DecodedJson(in, pack, "CNAM") == R"("Test.esp:000800")");
    {
        // own: change-formid of the CSTY moves the CNAM, with no possible_formids refusal
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000800","objectId":"000900"})"));
        CHECK(r.ok);
        CHECK(U32Of(f.Out(), pack, "CNAM") == 0x01000900);
        CHECK(BytesOf(f.Out(), pack, "CNAM", 1) == Bytes{1});  // the Bool input's value is no FormID
    }
    {
        // renumber: the same through a window
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"renumber","start":"000A00"})"));
        CHECK(r.ok);
        CHECK(U32Of(f.Out(), 0x01000A01, "CNAM") == 0x01000A00);
    }
    {
        // a dependent's package naming the master's CSTY follows apply-map
        auto temp = TestTemp() / L"skqeedit_packcnam";
        std::filesystem::create_directories(temp);
        WriteText(temp / L"map.csv", "# plugin: Test.esp\n# map source: test\nold_id,new_id\n000800,000900\n000801,000901\n");
        Bytes dep = PluginOf({{"PACK", 0x02000800, Join({Sub("EDID", Str("DP")), Sub("CNAM", U32Bytes(csty))})}}, 0x801, {"Test.esp"});
        Fixture f(dep, "Dep.esp");
        OpResult r = f.ed->Apply(Op((R"({"op":"apply-map","map":")" + JsonPath(temp / L"map.csv") + R"("})").c_str()));
        CHECK(r.ok);
        CHECK(U32Of(f.Out(), 0x02000800, "CNAM", 0, 0, "Dep.esp") == 0x01000900);
    }
}

// The 20 FormID signatures the catalog lacked decode as FormIDs and follow a renumbering.
void TestNewFormIdSignatures() {
    const uint32_t k = 0x01000800;
    const Bytes id = U32Bytes(k);
    const Bytes two = Join({id, id});
    std::vector<std::tuple<const char*, uint32_t, Bytes>> recs = {
        {"KYWD", k, Join({Sub("EDID", Str("K"))})},
        {"FLOR", 0x01000801, Join({Sub("EDID", Str("F")), Sub("VNAM", id), Sub("WNAM", id), Sub("KNAM", id)})},
        {"FURN", 0x01000802, Join({Sub("EDID", Str("U")), Sub("SNAM", id), Sub("VNAM", id), Sub("WNAM", id)})},
        {"TACT", 0x01000803, Join({Sub("EDID", Str("T")), Sub("WNAM", id), Sub("KNAM", id)})},
        {"LVSP", 0x01000804, Join({Sub("EDID", Str("L")), Sub("LVLG", id)})},
        {"SCOL", 0x01000805, Join({Sub("EDID", Str("S")), Sub("ONAM", id), Sub("ONAM", id)})},
        {"BPTD", 0x01000806, Join({Sub("EDID", Str("B")), Sub("RAGA", id)})},
        {"NPC_", 0x01000807, Join({Sub("EDID", Str("N")), Sub("ENAM", id), Sub("HEAD", id)})},
        {"RACE", 0x01000808, Join({Sub("EDID", Str("R")), Sub("INAM", two), Sub("JNAM", two), Sub("XNAM", Join({U32Bytes(7), id, U32Bytes(1)}))})},
        {"PACK", 0x01000809, Join({Sub("EDID", Str("P")), Sub("PKDD", Join({F32Bytes(10.0f), id, Bytes{1, 0, 0, 0}, F32Bytes(0.0f), Bytes{1, 0, 0, 0}, U32Bytes(2)}))})},
        {"SCPT", 0x0100080A, Join({Sub("EDID", Str("C")), Sub("QNAM", id), Sub("SCRO", id), Sub("SCRO", id)})},
    };
    Bytes in = PluginOf(recs, 0x80B);
    CHECK(DecodedJson(in, 0x01000805, "ONAM") == R"("Test.esp:000800")");
    CHECK(DecodedJson(in, 0x01000808, "XNAM").find(R"("face_texture_set":"Test.esp:000800")") != std::string::npos);
    CHECK(DecodedJson(in, 0x01000809, "PKDD").find(R"("topic":"Test.esp:000800")") != std::string::npos);
    CHECK(g_catalog.IsMulti("SCOL", "ONAM") && g_catalog.IsMulti("SCPT", "SCRO"));
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000800","objectId":"000900"})"));
    CHECK(r.ok);
    Bytes out = f.Out();
    const uint32_t m = 0x01000900;
    CHECK(U32Of(out, 0x01000801, "VNAM") == m && U32Of(out, 0x01000801, "WNAM") == m && U32Of(out, 0x01000801, "KNAM") == m);
    CHECK(U32Of(out, 0x01000802, "SNAM") == m && U32Of(out, 0x01000802, "VNAM") == m && U32Of(out, 0x01000802, "WNAM") == m);
    CHECK(U32Of(out, 0x01000803, "WNAM") == m && U32Of(out, 0x01000803, "KNAM") == m);
    CHECK(U32Of(out, 0x01000804, "LVLG") == m);
    CHECK(U32Of(out, 0x01000805, "ONAM") == m && U32Of(out, 0x01000805, "ONAM", 0, 1) == m);
    CHECK(U32Of(out, 0x01000806, "RAGA") == m);
    CHECK(U32Of(out, 0x01000807, "ENAM") == m && U32Of(out, 0x01000807, "HEAD") == m);
    CHECK(U32Of(out, 0x01000808, "INAM") == m && U32Of(out, 0x01000808, "INAM", 4) == m && U32Of(out, 0x01000808, "JNAM", 4) == m);
    CHECK(U32Of(out, 0x01000808, "XNAM") == 7 && U32Of(out, 0x01000808, "XNAM", 4) == m && U32Of(out, 0x01000808, "XNAM", 8) == 1);
    CHECK(U32Of(out, 0x01000809, "PKDD", 4) == m && U32Of(out, 0x01000809, "PKDD", 20) == 2);
    CHECK(U32Of(out, 0x0100080A, "QNAM") == m && U32Of(out, 0x0100080A, "SCRO", 0, 1) == m);
}

// INFO.QSTI, NPC_ ENAM / HEAD and RACE INAM / JNAM / XNAM are read by the Creation Kit but never written: adding one
// is refused (load_only) unless forced. A written one (FLOR.KNAM) is placed by the order table.
void TestLoadOnlyFieldsRefused() {
    Bytes npc = Join({Sub("EDID", Str("N"))});
    Bytes in = PluginOf({{"KYWD", 0x01000800, Join({Sub("EDID", Str("K"))})}, {"NPC_", 0x01000801, npc}}, 0x802);
    {
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000801","sig":"ENAM","value":"Test.esp:000800","after":"EDID"})"));
        CHECK(!r.ok && r.code == "load_only");
        CHECK(Same(f.Out(), in));
        r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000801","sig":"ENAM","value":"Test.esp:000800","after":"EDID","force":true})"));
        CHECK(r.ok && HasWarning(r, "never writes"));
        CHECK(U32Of(f.Out(), 0x01000801, "ENAM") == 0x01000800);
    }
    {
        // add-record with such a sub: refused alike
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"add-record","type":"RACE","subs":[{"sig":"EDID","value":"R2"},{"sig":"XNAM","raw":"000000000008000101000000"}]})"));
        CHECK(!r.ok && r.code == "load_only");
    }
    {
        Bytes flor = PluginOf({{"KYWD", 0x01000800, Join({Sub("EDID", Str("K"))})},
                               {"FLOR", 0x01000801, Join({Sub("EDID", Str("F")), Sub("OBND", Bytes(12, 0)), Sub("PNAM", Bytes(4, 0)), Sub("FNAM", Bytes{0, 0}), Sub("PFPC", Bytes(4, 0))})}},
                              0x802);
        Fixture f(flor);
        OpResult r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000801","sig":"KNAM","value":"Test.esp:000800"})"));
        CHECK(r.ok);
        CHECK(SigsOf(f.Out(), 0x01000801) == "EDID OBND PNAM FNAM KNAM PFPC");
    }
}

void RunCatalogFormidTests() {
    TestPackCombatStyle();
    TestNewFormIdSignatures();
    TestLoadOnlyFieldsRefused();
}
