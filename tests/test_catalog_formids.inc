// Tests of the catalog-formids branch: included by test_edit.cpp inside its namespace.

// A COED: owner, +4 (a Global's FormID for an NPC_ owner, else a rank), item condition.
Bytes Coed(uint32_t owner, uint32_t second) { return Join({U32Bytes(owner), U32Bytes(second), F32Bytes(1.0f)}); }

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

// COED +4 is a Global's FormID when the owner is an NPC_, a rank otherwise: renumbering the Global moves it for the
// NPC_ owner only; a dependent whose owner is in a master follows apply-map when the master can be read (data
// folder), else keeps the number with a warning.
void TestCoedGlobalOfNpcOwner() {
    const uint32_t glob = 0x01000800, npc = 0x01000801, fact = 0x01000802, cont = 0x01000803;
    Bytes contBody = Join({Sub("EDID", Str("C")), Sub("COCT", U32Bytes(2)), Sub("CNTO", Join({U32Bytes(0x00012EB7), U32Bytes(1)})),
                           Sub("COED", Coed(npc, glob)), Sub("CNTO", Join({U32Bytes(0x00012EB7), U32Bytes(1)})), Sub("COED", Coed(fact, 2))});
    Bytes in = PluginOf({{"GLOB", glob, Join({Sub("EDID", Str("G"))})}, {"NPC_", npc, Join({Sub("EDID", Str("N"))})},
                         {"FACT", fact, Join({Sub("EDID", Str("F"))})}, {"CONT", cont, contBody}},
                        0x804);
    {
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000800","objectId":"000900"})"));
        CHECK(r.ok);
        CHECK(U32Of(f.Out(), cont, "COED", 4, 0) == 0x01000900);
        CHECK(U32Of(f.Out(), cont, "COED", 4, 1) == 2);  // the faction owner's rank
    }
    {
        // a faction owner's +4 is a rank even when it looks like an own FormID: the audit still asks about it
        Bytes odd = PluginOf({{"GLOB", glob, Join({Sub("EDID", Str("G"))})}, {"FACT", fact, Join({Sub("EDID", Str("F"))})},
                              {"CONT", cont, Join({Sub("EDID", Str("C")), Sub("CNTO", Join({U32Bytes(0x00012EB7), U32Bytes(1)})), Sub("COED", Coed(fact, glob))})}},
                             0x804);
        Fixture f(odd);
        OpResult r = f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000800","objectId":"000900"})"));
        CHECK(!r.ok && r.code == "possible_formids");
    }
    auto temp = TestTemp() / L"skqeedit_coed";
    std::filesystem::create_directories(temp / L"data");
    WriteText(temp / L"map.csv", "# plugin: Test.esp\n# map source: test\nold_id,new_id\n000800,000900\n");
    WriteBytes(temp / L"data" / L"Test.esp", in);
    Bytes dep = PluginOf({{"CONT", 0x02000800, Join({Sub("EDID", Str("DC")), Sub("CNTO", Join({U32Bytes(0x00012EB7), U32Bytes(1)})), Sub("COED", Coed(npc, glob))})}},
                         0x801, {"Test.esp"});
    const std::string apply = R"({"op":"apply-map","map":")" + JsonPath(temp / L"map.csv") + R"(")";
    {
        // the owner's type can be read from the master: +4 follows
        Fixture f(dep, "Dep.esp");
        f.ed->SetDataFolder((temp / L"data").wstring());
        OpResult r = f.ed->Apply(Op((apply + "}").c_str()));
        CHECK(r.ok);
        CHECK(U32Of(f.Out(), 0x02000800, "COED", 4, 0, "Dep.esp") == 0x01000900);
    }
    {
        // no data folder: +4 stays a number, with a warning naming it
        Fixture f(dep, "Dep.esp");
        OpResult r = f.ed->Apply(Op((apply + "}").c_str()));
        CHECK(r.ok && HasWarning(r, "COED owner 01000801: +4 = 01000800"));
        CHECK(U32Of(f.Out(), 0x02000800, "COED", 4, 0, "Dep.esp") == 0x01000800);
    }
}

// build-db: COED +4 of an NPC_ owner is an xref row (COED.global_variable_or_rank), also when the owner is in a
// master; a faction owner's rank is none. The column keeps the number as stored.
void TestCoedInDatabase() {
    auto temp = TestTemp() / L"skqe_coed_db";
    std::filesystem::create_directories(temp / L"Data");
    // Base.esm: no masters; GLOB 000800, NPC_ 000801, FACT 000802, a CONT with both kinds.
    Bytes base = Join({Rec("TES4", 1, 0, Join({Sub("HEDR", Hedr(1.71f, 4, 0x804))})),
                       Group(Label("GLOB"), 0, Rec("GLOB", 0, 0x800, Join({Sub("EDID", Str("G"))}))),
                       Group(Label("NPC_"), 0, Rec("NPC_", 0, 0x801, Join({Sub("EDID", Str("N"))}))),
                       Group(Label("FACT"), 0, Rec("FACT", 0, 0x802, Join({Sub("EDID", Str("F"))}))),
                       Group(Label("CONT"), 0, Rec("CONT", 0, 0x803, Join({Sub("EDID", Str("C")), Sub("CNTO", Join({U32Bytes(0x802), U32Bytes(1)})),
                                                                             Sub("COED", Coed(0x801, 0x800)), Sub("CNTO", Join({U32Bytes(0x802), U32Bytes(1)})),
                                                                             Sub("COED", Coed(0x802, 3))})))});
    // Dep.esp: a CONT whose COED names Base's NPC_ and Base's GLOB.
    Bytes dep = Join({Rec("TES4", 0, 0, Join({Sub("HEDR", Hedr(1.71f, 1, 0x801)), Sub("MAST", Str("Base.esm")), Sub("DATA", Bytes(8, 0))})),
                      Group(Label("CONT"), 0, Rec("CONT", 0, 0x01000800, Join({Sub("EDID", Str("D")), Sub("CNTO", Join({U32Bytes(0x802), U32Bytes(1)})),
                                                                                 Sub("COED", Coed(0x801, 0x800))})))});
    WriteBytes(temp / L"Data" / L"Base.esm", base);
    WriteBytes(temp / L"Data" / L"Dep.esp", dep);
    BuildOptions o;
    o.out = (temp / L"coed.db").wstring();
    o.data = (temp / L"Data").wstring() + L"\\";
    o.plugins = {"Base.esm", "Dep.esp"};
    o.patterns = g_testDataDir + L"patterns.json";
    o.quiet = true;
    o.threads = 1;
    std::string err;
    int rc = BuildDb(o, &err);
    CHECK(rc == 0);
    if (rc != 0) {
        printf("  build-db: %s\n", err.c_str());
        return;
    }
    sqlite3* db = nullptr;
    CHECK(sqlite3_open_v2(JsonPath(temp / L"coed.db").c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK);
    auto one = [&](const char* sql) {
        sqlite3_stmt* st = nullptr;
        std::string out;
        if (sqlite3_prepare_v2(db, sql, -1, &st, nullptr) == SQLITE_OK) {
            while (sqlite3_step(st) == SQLITE_ROW) {
                for (int c = 0; c < sqlite3_column_count(st); ++c)
                    out += std::string(c ? "," : "") + (sqlite3_column_text(st, c) ? reinterpret_cast<const char*>(sqlite3_column_text(st, c)) : "null");
                out += ";";
            }
        }
        sqlite3_finalize(st);
        return out;
    };
    // (referencing plugin, its form's object ID, the referenced form's object ID): Base's CONT and Dep's CONT name
    // Base's GLOB 000800; the faction's rank 3 is no row.
    CHECK(one("SELECT r.plugin_no, r.form_key & 16777215, r.ref_key & 16777215, r.ref_key >> 24 FROM form_refs r JOIN ref_paths p "
              "USING (path_id) WHERE p.path = 'COED.global_variable_or_rank' ORDER BY 1") == "0,2051,2048,0;1,2048,2048,0;");
    CHECK(one("SELECT dml_version FROM skqe_version") == std::to_string(DbDmlVersion()) + ";");
    CHECK(DbDmlVersion() >= 9);  // 9: the COED rows
    sqlite3_close(db);
}

// A plugin of records (type, form ID, body) with the given masters (none: an .esm with the ESM flag), one top group
// per type in the order given.
Bytes PluginWith(const std::vector<const char*>& masters, const std::vector<std::tuple<const char*, uint32_t, Bytes>>& recs, uint32_t next,
                 float version = 1.71f) {
    Bytes tes4 = Sub("HEDR", Hedr(version, static_cast<uint32_t>(recs.size()), next));
    for (const char* m : masters) tes4 = Join({tes4, Sub("MAST", Str(m)), Sub("DATA", Bytes(8, 0))});
    Bytes out = Rec("TES4", masters.empty() ? 1 : 0, 0, tes4);
    for (size_t i = 0; i < recs.size();) {
        const char* type = std::get<0>(recs[i]);
        Bytes content;
        for (; i < recs.size() && std::strcmp(std::get<0>(recs[i]), type) == 0; ++i)
            content = Join({content, Rec(type, 0, std::get<1>(recs[i]), std::get<2>(recs[i]))});
        out = Join({out, Group(Label(type), 0, content)});
    }
    return out;
}
// A CONT body with one CNTO + COED per (owner, +4).
Bytes ContWith(const char* edid, const std::vector<std::pair<uint32_t, uint32_t>>& coeds, uint32_t item) {
    Bytes b = Join({Sub("EDID", Str(edid)), Sub("COCT", U32Bytes(static_cast<uint32_t>(coeds.size())))});
    for (const auto& [o, s] : coeds) b = Join({b, Sub("CNTO", Join({U32Bytes(item), U32Bytes(1)})), Sub("COED", Coed(o, s))});
    return b;
}
bool WarningHas(const OpResult& r, const char* text) { return HasWarning(r, text); }

// COED +4 of -1 (and 0) is "none", never a FormID, whatever the owner: renumber gives no "broken reference" FFFFFF,
// change-formid may give out FFFFFF, compact-light never turns -1 into the record that held FFFFFF.
void TestCoedNoneIsNoFormId() {
    const uint32_t npc = 0x01000800, cont = 0x01000801;
    Bytes contBody = ContWith("OC", {{npc, 0xFFFFFFFF}, {0x00000007, 0xFFFFFFFF}}, 0x00012EB7);
    Bytes in = PluginOf({{"NPC_", npc, Join({Sub("EDID", Str("ON"))})}, {"CONT", cont, contBody}}, 0x802);
    {
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"renumber","start":"000900"})"));
        CHECK(r.ok);
        CHECK(!WarningHas(r, "FFFFFF"));
        CHECK(U32Of(f.Out(), 0x01000901, "COED", 4, 0) == 0xFFFFFFFF);
    }
    {
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000801","objectId":"FFFFFF"})"));
        CHECK(r.ok);
    }
    {
        // an own record at FFFFFF moves into the light range; -1 stays -1
        Bytes hi = PluginOf({{"MISC", 0x01FFFFFF, Join({Sub("EDID", Str("HI")), Sub("OBND", Bytes(12, 0))})},
                             {"NPC_", npc, Join({Sub("EDID", Str("ON"))})},
                             {"CONT", cont, contBody}},
                            0x802);
        Fixture f(hi);
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(r.ok);
        Bytes out = f.Out();
        CHECK(!SubsOf(out, 0x01FFFFFF).size());
        uint32_t contNow = 0;
        for (uint32_t id = 0x01000800; id < 0x01000810 && !contNow; ++id)
            if (U32Of(out, id, "COCT") == 2) contNow = id;
        CHECK(contNow != 0);
        CHECK(U32Of(out, contNow, "COED", 4, 0) == 0xFFFFFFFF);
        CHECK(U32Of(out, contNow, "COED", 4, 1) == 0xFFFFFFFF);
    }
}

// apply-map on a dependent of a renumbered master: an owner the map renumbers is found through the map (the row's
// type, else the compacted copy at the new ID), with the compacted copy in --data as apply-map requires.
void TestCoedOwnerThroughMap() {
    auto temp = TestTemp() / L"skqeedit_coed_map";
    std::filesystem::create_directories(temp / L"orig");
    std::filesystem::create_directories(temp / L"new");
    auto edid = [](const char* s) { return Join({Sub("EDID", Str(s))}); };
    // Big.esm before and after compaction: MISC D00000 -> 800, NPC_ D01000 -> 801, GLOB D02000 -> 802, FACT D03000 -> 803.
    Bytes bigOld = PluginWith({}, {{"GLOB", 0xD02000, edid("G")}, {"MISC", 0xD00000, edid("M")}, {"NPC_", 0xD01000, edid("N")}, {"FACT", 0xD03000, edid("F")}},
                              0xD04000);
    Bytes bigNew = PluginWith({}, {{"GLOB", 0x802, edid("G")}, {"MISC", 0x800, edid("M")}, {"NPC_", 0x801, edid("N")}, {"FACT", 0x803, edid("F")}}, 0x804);
    WriteBytes(temp / L"orig" / L"Big.esm", bigOld);
    WriteBytes(temp / L"new" / L"Big.esm", bigNew);
    WriteText(temp / L"typed.csv", "# plugin: Big.esm\n# map source: test\nold_id,new_id,type,editor_id,how\n"
                                   "D00000,000800,MISC,M,\nD01000,000801,NPC_,N,\nD02000,000802,GLOB,G,\nD03000,000803,FACT,F,\n");
    WriteText(temp / L"untyped.csv", "# plugin: Big.esm\n# map source: test\nold_id,new_id\nD00000,000800\nD01000,000801\nD02000,000802\nD03000,000803\n");
    Bytes dep = PluginWith({"Big.esm"}, {{"CONT", 0x01000800, ContWith("DC", {{0x00D01000, 0x00D02000}, {0x00D03000, 2}}, 0x00D00000)}}, 0x801);
    auto run = [&](const std::filesystem::path& map, const std::filesystem::path& data, const std::string& extra, Bytes* out) {
        Fixture f(dep, "Dep.esp");
        f.ed->SetDataFolder(data.wstring());
        OpResult r = f.ed->Apply(Op((R"({"op":"apply-map","map":")" + JsonPath(map) + "\"" + extra + "}").c_str()));
        *out = f.Out();
        return r;
    };
    Bytes out;
    {
        // the compacted master in the data folder, a typed map: +4 follows the Global, the rank stays
        OpResult r = run(temp / L"typed.csv", temp / L"new", "", &out);
        CHECK(r.ok);
        CHECK(!WarningHas(r, "COED"));
        CHECK(U32Of(out, 0x01000800, "COED", 0, 0, "Dep.esp") == 0x00000801);
        CHECK(U32Of(out, 0x01000800, "COED", 4, 0, "Dep.esp") == 0x00000802);
        CHECK(U32Of(out, 0x01000800, "COED", 4, 1, "Dep.esp") == 2);
    }
    {
        // an untyped map without CRC32s: the data folder's copy can't be told from the original, so the owner's type
        // is not known: +4 stays a number, named, and the audit asks about it (it equals an old ID of the map)
        OpResult r = run(temp / L"untyped.csv", temp / L"new", "", &out);
        CHECK(!r.ok && r.code == "possible_formids");
        CHECK(WarningHas(r, "can't be told from the original"));
    }
    {
        // the same map naming the compacted copy's CRC32: identified, the owner's new ID is looked at
        FileIdentity id;
        CHECK(IdentityOf((temp / L"new" / L"Big.esm").wstring(), &id));
        WriteText(temp / L"untyped_crc.csv", "# plugin: Big.esm\n# map source: test\n# compacted: size " + std::to_string(id.size) + ", mtime x, crc32 " +
                                                 id.crc32 + "\nold_id,new_id\nD00000,000800\nD01000,000801\nD02000,000802\nD03000,000803\n");
        OpResult r = run(temp / L"untyped_crc.csv", temp / L"new", "", &out);
        CHECK(r.ok);
        CHECK(U32Of(out, 0x01000800, "COED", 4, 0, "Dep.esp") == 0x00000802);
    }
    {
        // an untyped map, the original in the data folder and the compacted copy as target_file
        OpResult r = run(temp / L"untyped.csv", temp / L"orig", R"(,"target_file":")" + JsonPath(temp / L"new" / L"Big.esm") + "\"", &out);
        CHECK(r.ok);
        CHECK(U32Of(out, 0x01000800, "COED", 4, 0, "Dep.esp") == 0x00000802);
    }
    // A map from elsewhere that swaps an NPC_ and a FACT (the data folder holds the renumbered master): the FACT
    // owner's rank 2 is never taken for a Global, although the old ID names the NPC_ in the renumbered copy.
    std::filesystem::create_directories(temp / L"perm");
    WriteBytes(temp / L"perm" / L"Perm.esm",
               PluginWith({}, {{"GLOB", 0x802, edid("G")}, {"MISC", 0x803, edid("M")}, {"NPC_", 0x800, edid("N")}, {"FACT", 0x801, edid("F")}}, 0x804));
    WriteText(temp / L"perm.csv", "# plugin: Perm.esm\n# map source: test\nold_id,new_id\n000002,000803\n000800,000801\n000801,000800\n");
    Bytes dep3 = PluginWith({"Perm.esm"}, {{"CONT", 0x01000800, ContWith("DC", {{0x00000800, 2}}, 0x00000002)}}, 0x801);
    {
        Fixture f(dep3, "Dep.esp");
        f.ed->SetDataFolder((temp / L"perm").wstring());
        OpResult r = f.ed->Apply(Op((R"({"op":"apply-map","map":")" + JsonPath(temp / L"perm.csv") + "\"}").c_str()));
        // the rank equals an old ID of the map: the audit asks about it, as for any rank
        CHECK(!r.ok && r.code == "possible_formids");
    }
    {
        Fixture f(dep3, "Dep.esp");
        f.ed->SetDataFolder((temp / L"perm").wstring());
        OpResult r = f.ed->Apply(Op((R"({"op":"apply-map","map":")" + JsonPath(temp / L"perm.csv") + R"(","force-possible":true})").c_str()));
        CHECK(r.ok);
        CHECK(U32Of(f.Out(), 0x01000800, "COED", 0, 0, "Dep.esp") == 0x00000801);
        CHECK(U32Of(f.Out(), 0x01000800, "COED", 4, 0, "Dep.esp") == 2);
    }
}

// build-db: -1 and 0 at COED +4 are "none": no xref row and no dangling reference, whatever the owner.
void TestCoedNoneInDatabase() {
    auto temp = TestTemp() / L"skqe_coed_none_db";
    std::filesystem::create_directories(temp / L"Data");
    auto edid = [](const char* s) { return Join({Sub("EDID", Str(s))}); };
    Bytes base = PluginWith({}, {{"GLOB", 0x801, edid("G")}, {"MISC", 0x800, edid("M")}, {"NPC_", 0x802, edid("N")}, {"FACT", 0x803, edid("F")},
                                 {"CONT", 0x804, ContWith("BC", {{0x802, 0xFFFFFFFF}, {0x803, 0xFFFFFFFF}, {0x802, 0x801}, {0x802, 0}}, 0x800)}},
                            0x805);
    WriteBytes(temp / L"Data" / L"Base.esm", base);
    BuildOptions o;
    o.out = (temp / L"none.db").wstring();
    o.data = (temp / L"Data").wstring() + L"\\";
    o.plugins = {"Base.esm"};
    o.patterns = g_testDataDir + L"patterns.json";
    o.quiet = true;
    o.threads = 1;
    std::string err;
    int rc = BuildDb(o, &err);
    CHECK(rc == 0);
    if (rc != 0) return;
    sqlite3* db = nullptr;
    CHECK(sqlite3_open_v2(JsonPath(temp / L"none.db").c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK);
    auto one = [&](const char* sql) {
        sqlite3_stmt* st = nullptr;
        std::string out;
        if (sqlite3_prepare_v2(db, sql, -1, &st, nullptr) == SQLITE_OK) {
            while (sqlite3_step(st) == SQLITE_ROW) {
                for (int c = 0; c < sqlite3_column_count(st); ++c)
                    out += std::string(c ? "," : "") + (sqlite3_column_text(st, c) ? reinterpret_cast<const char*>(sqlite3_column_text(st, c)) : "null");
                out += ";";
            }
        }
        sqlite3_finalize(st);
        return out;
    };
    CHECK(one("SELECT r.form_key & 16777215, r.ref_key & 16777215 FROM form_refs r JOIN ref_paths p USING (path_id) "
              "WHERE p.path = 'COED.global_variable_or_rank'") == "2052,2049;");
    CHECK(one("SELECT count(*) FROM dangling_refs") == "0;");
    sqlite3_close(db);
}

// Copy paths: copy-as-override moves COED +4 with its Global for an NPC_ owner, into a plugin whose master list
// puts the source at another index.
void TestCoedCopied() {
    auto temp = TestTemp() / L"skqeedit_coed_copy";
    std::filesystem::create_directories(temp / L"data");
    auto edid = [](const char* s) { return Join({Sub("EDID", Str(s))}); };
    Bytes base = PluginWith({}, {{"GLOB", 0x801, edid("G")}, {"MISC", 0x800, edid("M")}, {"NPC_", 0x802, edid("N")}, {"FACT", 0x803, edid("F")},
                                 {"CONT", 0x804, ContWith("BC", {{0x802, 0x801}, {0x803, 3}}, 0x800)}},
                            0x805);
    WriteBytes(temp / L"data" / L"Base.esm", base);
    WriteBytes(temp / L"data" / L"Other.esm", PluginWith({}, {{"MISC", 0x800, edid("OM")}}, 0x801));
    Bytes dep5 = PluginWith({"Other.esm", "Base.esm"}, {{"MISC", 0x02000800, edid("X")}}, 0x801);
    Fixture f(dep5, "Dep5.esp");
    f.ed->SetDataFolder((temp / L"data").wstring());
    OpResult r = f.ed->Apply(Op((R"({"op":"copy-as-override","from":")" + JsonPath(temp / L"data" / L"Base.esm") + R"(","form":"Base.esm:000804"})").c_str()));
    CHECK(r.ok);
    CHECK(U32Of(f.Out(), 0x01000804, "COED", 0, 0, "Dep5.esp") == 0x01000802);
    CHECK(U32Of(f.Out(), 0x01000804, "COED", 4, 0, "Dep5.esp") == 0x01000801);
    CHECK(U32Of(f.Out(), 0x01000804, "COED", 4, 1, "Dep5.esp") == 3);
}

// The warning for a +4 kept as a number: a Global below 0x100 is named; the reason is right (no data folder, or the
// owner is no record); remove-master names a +4 pointing into the removed master; probes name nothing.
void TestCoedWarnings() {
    auto temp = TestTemp() / L"skqeedit_coed_warn";
    std::filesystem::create_directories(temp / L"data");
    auto edid = [](const char* s) { return Join({Sub("EDID", Str(s))}); };
    WriteBytes(temp / L"data" / L"Base.esm", PluginWith({}, {{"GLOB", 0x38, edid("G")}, {"NPC_", 0x802, edid("N")}}, 0x803));
    WriteText(temp / L"low.csv", "# plugin: Base.esm\n# map source: skqeedit renumber\nold_id,new_id\n000038,000900\n");
    // owner 000999: no record of Base.esm
    Bytes dep = PluginWith({"Base.esm"}, {{"CONT", 0x01000800, ContWith("DC", {{0x00000999, 0x00000038}}, 0x00000802)}}, 0x801);
    const std::string op = R"({"op":"apply-map","map":")" + JsonPath(temp / L"low.csv") + R"(","check_target":false})";
    {
        Fixture f(dep, "Dep.esp");
        OpResult r = f.ed->Apply(Op(op.c_str()));
        CHECK(r.ok && WarningHas(r, "+4 = 00000038 (no data folder to read Base.esm from (give --data))"));
    }
    {
        Fixture f(dep, "Dep.esp");
        f.ed->SetDataFolder((temp / L"data").wstring());
        OpResult r = f.ed->Apply(Op(op.c_str()));
        CHECK(r.ok && WarningHas(r, "+4 = 00000038 (no record of Base.esm"));
        CHECK(!WarningHas(r, "give --data"));
    }
    // remove-master Other.esm: nothing marked points at it, a +4 with an owner of unknown type does
    Bytes rm = PluginWith({"Base.esm", "Other.esm"}, {{"CONT", 0x02000800, ContWith("DC", {{0x00000999, 0x01000801}}, 0x00000802)}}, 0x801);
    {
        Fixture f(rm, "Rm.esp");
        OpResult r = f.ed->Apply(Op(R"({"op":"remove-master","name":"Other.esm"})"));
        CHECK(r.ok && WarningHas(r, "+4 = 01000801"));
    }
    {
        // a probe-only op (set-header to 1.70 reads every FormID) names nothing
        Fixture f(rm, "Rm.esp");
        OpResult r = f.ed->Apply(Op(R"({"op":"set-header","version":1.70})"));
        CHECK(!WarningHas(r, "COED"));
    }
}

// HEDR below 1.71: an owner below 0x800 is Skyrim.esm's whatever its index, so it is looked up there.
void TestCoedOwnerOldHedr() {
    auto temp = TestTemp() / L"skqeedit_coed_hedr";
    std::filesystem::create_directories(temp / L"data");
    auto edid = [](const char* s) { return Join({Sub("EDID", Str(s))}); };
    WriteBytes(temp / L"data" / L"Skyrim.esm", PluginWith({}, {{"NPC_", 0x7, edid("Player")}}, 0x800));
    WriteBytes(temp / L"data" / L"Base.esm", PluginWith({}, {{"GLOB", 0x801, edid("G")}}, 0x802));
    WriteText(temp / L"m.csv", "# plugin: Base.esm\n# map source: test\nold_id,new_id\n000801,000900\n");
    // owner 01000007: index 1 is Base.esm, but HEDR 1.70 reads it as Skyrim.esm:000007 (the NPC_)
    Bytes dep = PluginWith({"Skyrim.esm", "Base.esm"}, {{"CONT", 0x02000800, ContWith("DC", {{0x01000007, 0x01000801}}, 0x00000007)}}, 0x801, 1.70f);
    Fixture f(dep, "Dep.esp");
    f.ed->SetDataFolder((temp / L"data").wstring());
    OpResult r = f.ed->Apply(Op((R"({"op":"apply-map","map":")" + JsonPath(temp / L"m.csv") + R"(","check_target":false})").c_str()));
    CHECK(r.ok);
    CHECK(U32Of(f.Out(), 0x02000800, "COED", 4, 0, "Dep.esp") == 0x01000900);
}

// Round 2 (review 307b).
// N1: a map without types and CRC32s, the ORIGINAL master in the data folder: the copy can't be identified, so the
// FACT owner's rank is never taken for a Global (it was rewritten to 000803). With the original's CRC32 in the map the
// copy is identified and a renumbered NPC_ owner's Global follows (as 36aea38 did).
void TestCoedUnidentifiedCopy() {
    auto temp = TestTemp() / L"skqeedit_coed_n1";
    std::filesystem::create_directories(temp / L"data");
    auto edid = [](const char* s) { return Join({Sub("EDID", Str(s))}); };
    // Perm.esm as the map's source has it: MISC 000002, FACT 000800, NPC_ 000801, GLOB 000802
    WriteBytes(temp / L"data" / L"Perm.esm",
               PluginWith({}, {{"GLOB", 0x802, edid("G")}, {"MISC", 0x002, edid("M")}, {"NPC_", 0x801, edid("N")}, {"FACT", 0x800, edid("F")}}, 0x803));
    WriteText(temp / L"map.csv", "# plugin: Perm.esm\n# map source: test\nold_id,new_id\n000002,000803\n000800,000801\n000801,000800\n");
    Bytes dep = PluginWith({"Perm.esm"}, {{"CONT", 0x01000800, ContWith("DC", {{0x00000800, 2}}, 0x00000002)}}, 0x801);
    auto apply = [&](const Bytes& plugin, const std::filesystem::path& map, const char* extra, Bytes* out) {
        Fixture f(plugin, "Dep.esp");
        f.ed->SetDataFolder((temp / L"data").wstring());
        OpResult r = f.ed->Apply(Op((R"({"op":"apply-map","map":")" + JsonPath(map) + "\"" + extra + "}").c_str()));
        *out = f.Out();
        return r;
    };
    Bytes out;
    {
        OpResult r = apply(dep, temp / L"map.csv", "", &out);
        CHECK(!r.ok && r.code == "possible_formids");  // the rank equals an old ID of the map: the audit asks
    }
    {
        OpResult r = apply(dep, temp / L"map.csv", R"(,"force-possible":true)", &out);
        CHECK(r.ok);
        CHECK(U32Of(out, 0x01000800, "COED", 0, 0, "Dep.esp") == 0x00000801);
        CHECK(U32Of(out, 0x01000800, "COED", 4, 0, "Dep.esp") == 2);
        CHECK(WarningHas(r, "can't be told from the original"));
    }
    // N1b: NPC_ owner 000801 -> 000800, its Global 000802 -> 000900; the map names the original's CRC32
    FileIdentity id;
    CHECK(IdentityOf((temp / L"data" / L"Perm.esm").wstring(), &id));
    WriteText(temp / L"mapb.csv", "# plugin: Perm.esm\n# map source: skqeedit renumber\n# original: size " + std::to_string(id.size) + ", mtime x, crc32 " + id.crc32 +
                                      "\nold_id,new_id\n000800,000801\n000801,000800\n000802,000900\n");
    Bytes depb = PluginWith({"Perm.esm"}, {{"CONT", 0x01000800, ContWith("DC", {{0x00000801, 0x00000802}}, 0x00000002)}}, 0x801);
    {
        OpResult r = apply(depb, temp / L"mapb.csv", R"(,"check_target":false)", &out);
        CHECK(r.ok);
        CHECK(U32Of(out, 0x01000800, "COED", 0, 0, "Dep.esp") == 0x00000800);
        CHECK(U32Of(out, 0x01000800, "COED", 4, 0, "Dep.esp") == 0x00000900);
    }
}

// N2: a copy whose COED Global lives in a plugin the destination doesn't have as a master: that plugin is added and
// +4 takes its index (it kept the source's, naming Base.esm's MISC).
void TestCoedCopyAddsGlobalMaster() {
    auto temp = TestTemp() / L"skqeedit_coed_n2";
    std::filesystem::create_directories(temp / L"data");
    auto edid = [](const char* s) { return Join({Sub("EDID", Str(s))}); };
    WriteBytes(temp / L"data" / L"Base.esm",
               PluginWith({}, {{"GLOB", 0x801, edid("G")}, {"MISC", 0x800, edid("M")}, {"NPC_", 0x802, edid("N")}, {"FACT", 0x803, edid("F")}}, 0x804));
    WriteBytes(temp / L"data" / L"GlobMod.esm", PluginWith({}, {{"GLOB", 0x800, edid("GM")}}, 0x801));
    WriteBytes(temp / L"data" / L"Src.esp",
               PluginWith({"GlobMod.esm", "Base.esm"}, {{"CONT", 0x02000800, ContWith("SC", {{0x01000802, 0x00000800}}, 0x01000800)}}, 0x801));
    Bytes dest = PluginWith({"Base.esm"}, {{"MISC", 0x01000800, edid("X")}}, 0x801);
    for (const char* opName : {"copy-as-new", "copy-as-override"}) {
        Fixture f(dest, "Dest.esp");
        f.ed->SetDataFolder((temp / L"data").wstring());
        OpResult r = f.ed->Apply(Op((std::string(R"({"op":")") + opName + R"(","from":")" + JsonPath(temp / L"data" / L"Src.esp") +
                                    R"(","form":"Src.esp:000800"})").c_str()));
        CHECK(r.ok);
        uint32_t gm = UINT32_MAX, base = UINT32_MAX;
        for (size_t i = 0; i < f.ed->masters().size(); ++i) {
            if (f.ed->masters()[i] == "GlobMod.esm") gm = static_cast<uint32_t>(i);
            if (f.ed->masters()[i] == "Base.esm") base = static_cast<uint32_t>(i);
        }
        CHECK(gm != UINT32_MAX);
        uint32_t cont = 0;
        Bytes out = f.Out();
        for (uint32_t idx = 0; idx < 4 && !cont; ++idx)
            for (uint32_t id : {0x800u, 0x801u})
                if (U32Of(out, idx << 24 | id, "COCT", 0, 0, "Dest.esp") == 1) cont = idx << 24 | id;
        CHECK(cont != 0);
        CHECK(U32Of(out, cont, "COED", 0, 0, "Dest.esp") == (base << 24 | 0x802));
        CHECK(U32Of(out, cont, "COED", 4, 0, "Dest.esp") == (gm << 24 | 0x800));
    }
}

// N3: remove-override without a data folder: an own GLOB that a COED +4 holds, owner a master's form of unknown
// type, is a possible reference (refused as with --data, where the owner is known to be an NPC_).
void TestCoedRemoveUnknownOwner() {
    auto edid = [](const char* s) { return Join({Sub("EDID", Str(s))}); };
    auto n4 = [&](uint32_t owner) {
        return PluginWith({"Base.esm"}, {{"GLOB", 0x01000800, edid("OG")}, {"NPC_", 0x01000801, edid("ON")}, {"FACT", 0x01000802, edid("OF")},
                                         {"CONT", 0x01000803, ContWith("C", {{owner, 0x01000800}}, 0x00000800)}},
                          0x804);
    };
    {
        Fixture f(n4(0x00000802), "MasterNpc.esp");
        OpResult r = f.ed->Apply(Op(R"({"op":"remove-override","form":"MasterNpc.esp:000800"})"));
        CHECK(!r.ok && r.code == "referenced");
    }
    {
        // a faction owner here: a rank, no reference
        Fixture f(n4(0x01000802), "OwnFact.esp");
        OpResult r = f.ed->Apply(Op(R"({"op":"remove-override","form":"OwnFact.esp:000800"})"));
        CHECK(r.ok);
    }
}

// N5: copies of the owner differ in type (Base.esm's NPC_ 000802, Over.esp's FACT): the last master that holds it
// decides, as build-db takes the last copy in load order. Here a FACT: +4 is a rank, so change-formid of the GLOB
// whose ID it equals is asked about by the audit.
// N6: HEDR 1.70 without Skyrim.esm as a master: owner 00000007 is Skyrim.esm's (the player), read from the data folder.
void TestCoedOwnerCopyRules() {
    auto temp = TestTemp() / L"skqeedit_coed_n5";
    std::filesystem::create_directories(temp / L"data");
    auto edid = [](const char* s) { return Join({Sub("EDID", Str(s))}); };
    WriteBytes(temp / L"data" / L"Base.esm",
               PluginWith({}, {{"GLOB", 0x801, edid("G")}, {"MISC", 0x800, edid("M")}, {"NPC_", 0x802, edid("N")}, {"FACT", 0x803, edid("F")}}, 0x804));
    WriteBytes(temp / L"data" / L"Over.esp", PluginWith({"Base.esm"}, {{"FACT", 0x00000802, edid("NasF")}}, 0x800));
    {
        Bytes dep = PluginWith({"Base.esm", "Over.esp"}, {{"GLOB", 0x02000800, edid("OG")}, {"CONT", 0x02000801, ContWith("C", {{0x00000802, 0x02000800}}, 0x00000800)}},
                               0x802);
        Fixture f(dep, "Dep.esp");
        f.ed->SetDataFolder((temp / L"data").wstring());
        OpResult r = f.ed->Apply(Op(R"({"op":"change-formid","form":"Dep.esp:000800","objectId":"000900"})"));
        CHECK(!r.ok && r.code == "possible_formids");
    }
    WriteBytes(temp / L"data" / L"Skyrim.esm", PluginWith({}, {{"NPC_", 0x7, edid("Player")}}, 0x800, 1.70f));
    WriteBytes(temp / L"data" / L"Mod.esm", PluginWith({}, {{"FACT", 0x7, edid("ModFaction")}}, 0x801));
    {
        Bytes noSky = PluginWith({"Mod.esm"}, {{"GLOB", 0x01000800, edid("OG")}, {"CONT", 0x01000801, ContWith("C", {{0x00000007, 0x01000800}}, 0x01000800)}}, 0x802,
                                 1.70f);
        Fixture f(noSky, "NoSky170.esp");
        f.ed->SetDataFolder((temp / L"data").wstring());
        OpResult r = f.ed->Apply(Op(R"({"op":"change-formid","form":"NoSky170.esp:000800","objectId":"000900"})"));
        CHECK(r.ok);
        CHECK(U32Of(f.Out(), 0x01000801, "COED", 4, 0, "NoSky170.esp") == 0x01000900);
    }
}

// N7: a master rewritten at the same path, same size and same write time (Save, then the time put back): the owner
// types read before are not used again.
// N9: apply-map with target_file and no data folder: an owner the map doesn't move is looked up in target_file.
void TestCoedCacheAndTargetFile() {
    auto temp = TestTemp() / L"skqeedit_coed_n7";
    std::filesystem::create_directories(temp / L"data");
    auto edid = [](const char* s) { return Join({Sub("EDID", Str(s))}); };
    const auto basePath = temp / L"data" / L"Base.esm";
    WriteBytes(basePath, PluginWith({}, {{"GLOB", 0x801, edid("G")}, {"NPC_", 0x802, edid("N")}}, 0x803));
    Bytes dep = PluginWith({"Base.esm"}, {{"GLOB", 0x01000800, edid("OG")}, {"CONT", 0x01000801, ContWith("C", {{0x00000802, 0x01000800}}, 0x00000800)}}, 0x802);
    const char* op = R"({"op":"change-formid","form":"Dep.esp:000800","objectId":"000900"})";
    {
        Fixture f(dep, "Dep.esp");
        f.ed->SetDataFolder((temp / L"data").wstring());
        OpResult r = f.ed->Apply(Op(op));
        CHECK(r.ok && U32Of(f.Out(), 0x01000801, "COED", 4, 0, "Dep.esp") == 0x01000900);
    }
    {
        // Base.esm saved again with 000802 a FACT (same size), its write time put back
        HANDLE h = CreateFileW(basePath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        FILETIME before{};
        GetFileTime(h, nullptr, nullptr, &before);
        CloseHandle(h);
        Fixture b(PluginWith({}, {{"GLOB", 0x801, edid("G")}, {"FACT", 0x802, edid("N")}}, 0x803), "Base.esm");
        SaveOptions so;
        so.overwrite = true;
        std::string err;
        CHECK(b.ed->Save(basePath.wstring(), so, &err));
        h = CreateFileW(basePath.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        SetFileTime(h, nullptr, nullptr, &before);
        CloseHandle(h);
    }
    {
        Fixture f(dep, "Dep.esp");
        f.ed->SetDataFolder((temp / L"data").wstring());
        OpResult r = f.ed->Apply(Op(op));
        CHECK(!r.ok && r.code == "possible_formids");  // a FACT owner now: a rank equal to the own ID
    }
    // N9: Big.esm compacted copy where the NPC_ keeps its ID, the map moves MISC and GLOB (no types)
    std::filesystem::create_directories(temp / L"tf");
    WriteBytes(temp / L"tf" / L"Big.esm", PluginWith({}, {{"GLOB", 0x802, edid("G")}, {"MISC", 0x800, edid("M")}, {"NPC_", 0xD01000, edid("N")}}, 0xD01001));
    WriteText(temp / L"tf.csv", "# plugin: Big.esm\n# map source: test\nold_id,new_id\nD00000,000800\nD02000,000802\n");
    Bytes depBig = PluginWith({"Big.esm"}, {{"CONT", 0x01000800, ContWith("DC", {{0x00D01000, 0x00D02000}}, 0x00D00000)}}, 0x801);
    {
        Fixture f(depBig, "Dep.esp");
        OpResult r = f.ed->Apply(Op((R"({"op":"apply-map","map":")" + JsonPath(temp / L"tf.csv") + R"(","target_file":")" +
                                     JsonPath(temp / L"tf" / L"Big.esm") + "\"}").c_str()));
        CHECK(r.ok);
        CHECK(U32Of(f.Out(), 0x01000800, "COED", 4, 0, "Dep.esp") == 0x00000802);
    }
}

// Round 3 (review 307c).
// M1: a plugin with no masters and HEDR 1.70 (the shape of Skyrim.esm): its own NPC_ 000007 owns the COED, found in
// the plugin itself, with or without a data folder whose Skyrim.esm holds 000007 as something else.
// L2 / L3: a map with CRC32s, the copy matching neither: the reason says so; an explicit target_file is warned about.
void TestCoedRound3() {
    auto temp = TestTemp() / L"skqeedit_coed_r3";
    std::filesystem::create_directories(temp / L"data");
    auto edid = [](const char* s) { return Join({Sub("EDID", Str(s))}); };
    WriteBytes(temp / L"data" / L"Skyrim.esm", PluginWith({}, {{"FACT", 0x7, edid("NotThePlayer")}}, 0x800, 1.70f));
    Bytes solo = PluginWith({}, {{"GLOB", 0x900, edid("G")}, {"MISC", 0x901, edid("M")}, {"NPC_", 0x007, edid("Player")},
                                 {"CONT", 0x902, ContWith("C", {{0x007, 0x900}}, 0x901)}},
                            0x903, 1.70f);
    const char* op = R"({"op":"change-formid","form":"Solo170.esm:000900","objectId":"000A00"})";
    for (bool data : {false, true}) {
        Fixture f(solo, "Solo170.esm");
        if (data) f.ed->SetDataFolder((temp / L"data").wstring());
        OpResult r = f.ed->Apply(Op(op));
        CHECK(r.ok);
        CHECK(U32Of(f.Out(), 0x902, "COED", 4, 0, "Solo170.esm") == 0x00000A00);
    }
    // L2 / L3
    std::filesystem::create_directories(temp / L"new");
    WriteBytes(temp / L"new" / L"Big.esm", PluginWith({}, {{"GLOB", 0x802, edid("G")}, {"MISC", 0x800, edid("M")}, {"NPC_", 0x801, edid("N")}}, 0x803));
    WriteText(temp / L"crc.csv", "# plugin: Big.esm\n# map source: test\n# original: size 1, mtime x, crc32 00000001\n# compacted: size 1, mtime x, crc32 00000002\n"
                                 "old_id,new_id\nD00000,000800\nD01000,000801\nD02000,000802\n");
    Bytes dep = PluginWith({"Big.esm"}, {{"CONT", 0x01000800, ContWith("DC", {{0x00D01000, 0x00D02000}}, 0x00D00000)}}, 0x801);
    {
        Fixture f(dep, "Dep.esp");
        f.ed->SetDataFolder((temp / L"new").wstring());
        OpResult r = f.ed->Apply(Op((R"({"op":"apply-map","map":")" + JsonPath(temp / L"crc.csv") + R"(","force-identity":true,"force-possible":true})").c_str()));
        CHECK(r.ok && WarningHas(r, "matches neither the map's compacted nor its original CRC32"));
        CHECK(!WarningHas(r, "the map has no CRC32s"));
    }
    {
        Fixture f(dep, "Dep.esp");
        OpResult r = f.ed->Apply(Op((R"({"op":"apply-map","map":")" + JsonPath(temp / L"crc.csv") + R"(","force-identity":true,"target_file":")" +
                                     JsonPath(temp / L"new" / L"Big.esm") + "\"}").c_str()));
        CHECK(r.ok && WarningHas(r, "is neither the map's compacted nor its original copy"));
        CHECK(U32Of(f.Out(), 0x01000800, "COED", 4, 0, "Dep.esp") == 0x00000802);
    }
}

void RunCatalogFormidTests() {
    TestCoedRound3();
    TestCoedUnidentifiedCopy();
    TestCoedCopyAddsGlobalMaster();
    TestCoedRemoveUnknownOwner();
    TestCoedOwnerCopyRules();
    TestCoedCacheAndTargetFile();
    TestCoedNoneIsNoFormId();
    TestCoedOwnerThroughMap();
    TestCoedNoneInDatabase();
    TestCoedCopied();
    TestCoedWarnings();
    TestCoedOwnerOldHedr();
    TestPackCombatStyle();
    TestNewFormIdSignatures();
    TestLoadOnlyFieldsRefused();
    TestCoedGlobalOfNpcOwner();
    TestCoedInDatabase();
}
