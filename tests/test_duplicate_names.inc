// duplicate without edid: the copy is named the way the Creation Kit names a duplicate (stem + "DUPLICATE" + a
// 3-digit counter from 001 to the first free name; an existing number continues; no "DUPLICATE" twice).

// A plugin (master Skyrim.esm, or `master`) with own WEAPs at 0x800, 0x801, ... named by `edids`.
Bytes WeapsPlugin(const std::vector<std::string>& edids, const char* master = "Skyrim.esm") {
    Bytes recs;
    uint32_t id = 0x01000800;
    for (const std::string& e : edids) {
        Bytes body = e.empty() ? Sub("DATA", Bytes(10, 0)) : Join({Sub("EDID", Str(e.c_str())), Sub("DATA", Bytes(10, 0))});
        recs = Join({recs, Rec("WEAP", 0, id++, body)});
    }
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, static_cast<int>(edids.size()), id & 0xFFFFFF)), Sub("MAST", Str(master)), Sub("DATA", Bytes(8, 0))});
    return Join({Rec("TES4", 0, 0, tes4), Group(Label("WEAP"), 0, recs)});
}

// The editor ID of record `id` in the fixture's plugin as it is now ("" when none).
std::string EdidOf(Fixture& f, uint32_t id) {
    std::string j = FieldJson(f.Out(), id, "EDID");
    return j.size() >= 2 ? j.substr(1, j.size() - 2) : j;
}

bool JsonHas(const OpResult& r, const std::string& text) { return ResultJson(r).find(text) != std::string::npos; }

void TestDuplicateNamesRule() {
    // 001 first; the result says the name.
    Fixture f(SamplePlugin());
    OpResult r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800"})"));
    CHECK(r.ok && r.newForm == "Test.esp:000803");
    CHECK(EdidOf(f, 0x01000803) == "TestSwordDUPLICATE001");
    CHECK(JsonHas(r, "\"newEditorId\":\"TestSwordDUPLICATE001\""));
    // Duplicating the copy: its number continues, "DUPLICATE" is not added again.
    r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000803"})"));
    CHECK(r.ok && EdidOf(f, 0x01000804) == "TestSwordDUPLICATE002");
    // Three more of the original in the same session: 003, 004, 005 (001 and 002 are taken).
    uint32_t next = 0x01000805;
    for (const char* want : {"TestSwordDUPLICATE003", "TestSwordDUPLICATE004", "TestSwordDUPLICATE005"}) {
        r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800"})"));
        CHECK(r.ok && EdidOf(f, next++) == want);
        CHECK(JsonHas(r, std::string("\"newEditorId\":\"") + want + "\""));
    }
    // edid given: used as it is, and reported.
    r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800","edid":"MySword"})"));
    CHECK(r.ok && JsonHas(r, "\"newEditorId\":\"MySword\""));
    r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800","edid":"TestSword"})"));
    CHECK(!r.ok && r.code == "duplicate_edid");

    // Three duplicates in one apply of a fresh plugin: 001, 002, 003.
    Fixture t(WeapsPlugin({"IronDagger"}));
    for (const char* want : {"IronDaggerDUPLICATE001", "IronDaggerDUPLICATE002", "IronDaggerDUPLICATE003"}) {
        r = t.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800"})"));
        CHECK(r.ok && JsonHas(r, std::string("\"newEditorId\":\"") + want + "\""));
    }
}

void TestDuplicateNamesSuffixes() {
    // An existing number is taken off and continues; "duplicate" anywhere (any case) is not added again; past 999
    // the number simply grows; an all-digit name keeps its first character; one character is never scanned.
    Fixture f(WeapsPlugin({"IronDaggerDUPLICATE001", "Sword01", "Sword9", "MyDuplicateSword", "FooDUPLICATE999", "12345", "7",
                           "BarDUPLICATE"}));
    const std::pair<const char*, const char*> cases[] = {
        {"Test.esp:000800", "IronDaggerDUPLICATE002"}, {"Test.esp:000801", "SwordDUPLICATE002"},
        {"Test.esp:000802", "SwordDUPLICATE010"},      {"Test.esp:000803", "MyDuplicateSword001"},
        {"Test.esp:000804", "FooDUPLICATE1000"},       {"Test.esp:000805", "1DUPLICATE2346"},
        {"Test.esp:000806", "7DUPLICATE001"},          {"Test.esp:000807", "BarDUPLICATE001"}};
    for (const auto& c : cases) {
        std::string op = std::string(R"({"op":"duplicate","form":")") + c.first + "\"}";
        OpResult r = f.ed->Apply(Op(op.c_str()));
        CHECK(r.ok && JsonHas(r, std::string("\"newEditorId\":\"") + c.second + "\""));
        if (!r.ok || !JsonHas(r, std::string("\"newEditorId\":\"") + c.second + "\"")) printf("  case %s: %s\n", c.first, ResultJson(r).c_str());
    }
    // A number past what the counter holds is refused.
    Fixture big(WeapsPlugin({"Sword99999999999"}));
    OpResult r = big.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800"})"));
    CHECK(!r.ok && r.code == "edid_number_too_large");
}

void TestDuplicateNamesCollisions() {
    // A name the plugin has already (any case) is skipped.
    Fixture f(WeapsPlugin({"IronDagger", "IRONDAGGERDUPLICATE001", "IronDaggerDuplicate002"}));
    OpResult r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800"})"));
    CHECK(r.ok && JsonHas(r, "\"newEditorId\":\"IronDaggerDUPLICATE003\""));

    // Names in the masters count too (every loaded file, as in the Creation Kit), masters' masters included.
    auto temp = TestTemp() / L"skqeedit_dupnames";
    std::filesystem::create_directories(temp);
    WriteBytes(temp / L"Base.esm", Join({Rec("TES4", 1, 0, Sub("HEDR", Hedr(1.71f, 1, 0x901))),
                                         Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x00000900, Sub("EDID", Str("IronDaggerDUPLICATE002"))))}));
    WriteBytes(temp / L"Mid.esm", Join({Rec("TES4", 1, 0, Join({Sub("HEDR", Hedr(1.71f, 1, 0x901)), Sub("MAST", Str("Base.esm")), Sub("DATA", Bytes(8, 0))})),
                                        Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x01000900, Sub("EDID", Str("ironDaggerDUPLICATE001"))))}));
    Fixture m(WeapsPlugin({"IronDagger"}, "Mid.esm"));
    // Without the data folder: named from the plugin alone, and the result says the masters were not read.
    r = m.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800"})"));
    CHECK(r.ok && JsonHas(r, "\"newEditorId\":\"IronDaggerDUPLICATE001\"") && HasWarning(r, "masters' editor IDs were not read"));
    CHECK(m.ed->Undo());
    m.ed->SetDataFolder(temp.wstring());
    r = m.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800"})"));
    CHECK(r.ok && JsonHas(r, "\"newEditorId\":\"IronDaggerDUPLICATE003\"") && r.warnings.empty());
    r = m.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800"})"));
    CHECK(r.ok && JsonHas(r, "\"newEditorId\":\"IronDaggerDUPLICATE004\""));
    // A master missing from the data folder: named, and the result names the master not read.
    std::filesystem::remove(temp / L"Base.esm");
    Fixture n(WeapsPlugin({"IronDagger"}, "Mid.esm"));
    n.ed->SetDataFolder(temp.wstring());
    r = n.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800"})"));
    CHECK(r.ok && JsonHas(r, "\"newEditorId\":\"IronDaggerDUPLICATE002\"") && HasWarning(r, "Base.esm"));
    std::filesystem::remove_all(temp);
}

void TestDuplicateNamesEdges() {
    // A record without an editor ID: the copy has none either.
    Fixture f(SamplePlugin());
    OpResult r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000802"})"));
    CHECK(r.ok && EdidOf(f, 0x01000803) == "" && JsonHas(r, "\"newEditorId\":\"\""));
    // The Creation Kit's 260-byte buffer: a name of 259 characters is made, a longer one is refused.
    Fixture l(WeapsPlugin({std::string(247, 'A'), std::string(248, 'B')}));
    r = l.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800"})"));
    CHECK(r.ok && EdidOf(l, 0x01000802) == std::string(247, 'A') + "DUPLICATE001");
    r = l.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000801"})"));
    CHECK(!r.ok && r.code == "edid_too_long");
    // A game setting still needs edid.
    Bytes gmst = Join({Sub("EDID", Str("fTestSetting")), Sub("DATA", Bytes{0, 0, 0x80, 0x3F})});
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 2, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
    Fixture g(Join({Rec("TES4", 0, 0, tes4), Group(Label("GMST"), 0, Rec("GMST", 0, 0x01000800, gmst))}));
    r = g.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800"})"));
    CHECK(!r.ok && r.code == "gmst_edid");
}

// The EDID bytes of record `id` in the fixture's plugin as written (no NUL; empty when none).
std::string RawEdidOf(Fixture& f, uint32_t id) {
    for (const auto& s : SubsOf(f.Out(), id))
        if (s.first == "EDID") {
            std::string b(s.second.begin(), s.second.end());
            size_t z = b.find('\0');
            return z == std::string::npos ? b : b.substr(0, z);
        }
    return "";
}

void TestDuplicateNamesRawBytes() {
    // Review 333: names are built from the EDID's bytes as stored (never re-encoded), then stripped to
    // A-Z a-z 0-9 _ & % as the Creation Kit's SetEditorID does; lengths are bytes.
    Fixture f(WeapsPlugin({"NonAscii\xC9\xE9", "My-Sword", "--", std::string(245, 'E') + "\xC9" + "E", "Rapier.v2"}));
    OpResult r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800"})"));
    CHECK(r.ok && RawEdidOf(f, 0x01000805) == "NonAsciiDUPLICATE001" && JsonHas(r, "\"newEditorId\":\"NonAsciiDUPLICATE001\""));
    r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000801"})"));
    CHECK(r.ok && RawEdidOf(f, 0x01000806) == "MySwordDUPLICATE001");
    // Only stripping leaves no stem: the suffix alone.
    r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000802"})"));
    CHECK(r.ok && RawEdidOf(f, 0x01000807) == "DUPLICATE001");
    // 247 bytes (one of them non-ASCII): 259 bytes before stripping, made; 258 after.
    r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000803"})"));
    CHECK(r.ok && RawEdidOf(f, 0x01000808) == std::string(246, 'E') + "DUPLICATE001");
    // Trailing digits after a stripped character: counted on, then stripped ("Rapier.v2" -> "Rapier.vDUPLICATE003").
    r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000804"})"));
    CHECK(r.ok && RawEdidOf(f, 0x01000809) == "RapiervDUPLICATE003");

    // The stripped name taken (any case): the Creation Kit renames from the name that holds it.
    Fixture g(WeapsPlugin({"My-Sword", "MYSWORDDUPLICATE001", "--", "DUPLICATE001"}));
    r = g.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800"})"));
    CHECK(r.ok && RawEdidOf(g, 0x01000804) == "MYSWORDDUPLICATE002");
    r = g.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000802"})"));
    CHECK(r.ok && RawEdidOf(g, 0x01000805) == "DUPLICATE002");
    // Case folds for ASCII only: a non-ASCII byte is never equal to another by case.
    Fixture c(WeapsPlugin({"Ab", "aBDUPLICATE001"}));
    r = c.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800"})"));
    CHECK(r.ok && RawEdidOf(c, 0x01000802) == "AbDUPLICATE002");
    // A source over 259 bytes: the Creation Kit can't copy it into its buffer.
    Fixture l(WeapsPlugin({std::string(250, 'Z') + std::string(20, '0')}));
    r = l.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800"})"));
    CHECK(!r.ok && r.code == "edid_too_long");
}

void TestCopyAsNewSameName() {
    // copy-as-new decides "this plugin" by the file, not the name: another file named like the target is refused.
    auto temp = TestTemp() / L"skqeedit_samename";
    std::filesystem::create_directories(temp / L"other");
    WriteBytes(temp / L"Test.esp", WeapsPlugin({"Mine"}));
    WriteBytes(temp / L"other" / L"Test.esp", WeapsPlugin({"Theirs"}));
    std::string err;
    auto d = Document::Open((temp / L"Test.esp").wstring(), &err);
    CHECK(d != nullptr);
    if (d) {
        Editor ed(d.get(), &g_data);
        std::string other = (temp / L"other" / L"Test.esp").string();
        std::string self = (temp / L"Test.esp").string();
        Value op = Op(R"({"op":"copy-as-new","form":"Test.esp:000800"})");
        op.Set("from", Value::Str(other));
        OpResult r = ed.Apply(op);
        CHECK(!r.ok && r.code == "same_name_source");
        op.Set("from", Value::Str(self));
        r = ed.Apply(op);
        CHECK(r.ok && JsonHas(r, "\"newEditorId\":\"MineDUPLICATE001\""));
    }
    // A plugin opened from memory has no file: a source named like it is another file.
    Fixture m(WeapsPlugin({"Mine"}));
    Value op = Op(R"({"op":"copy-as-new","form":"Test.esp:000800"})");
    op.Set("from", Value::Str((temp / L"Test.esp").string()));
    OpResult r = m.ed->Apply(op);
    CHECK(!r.ok && r.code == "same_name_source");
    d.reset();
    std::filesystem::remove_all(temp);
}

void TestDuplicateNamesHolderOrder() {
    // Re-look 333 L4: the name a loaded file holds is the first loaded file's: masters' masters, then the masters in
    // the plugin's list order, then the plugin. Masters A.esm then B.esm both hold the stripped name; A's (in A's
    // letter case) is counted on.
    auto temp = TestTemp() / L"skqeedit_dupholder";
    std::filesystem::create_directories(temp);
    auto master = [](const char* edid) {
        return Join({Rec("TES4", 1, 0, Sub("HEDR", Hedr(1.71f, 1, 0x901))), Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x00000900, Sub("EDID", Str(edid))))});
    };
    WriteBytes(temp / L"A.esm", master("IRONDAGGERDUPLICATE001"));
    WriteBytes(temp / L"B.esm", master("IronDaggerDuplicate001"));
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 1, 0x801)), Sub("MAST", Str("A.esm")), Sub("DATA", Bytes(8, 0)), Sub("MAST", Str("B.esm")),
                       Sub("DATA", Bytes(8, 0))});
    Fixture f(Join({Rec("TES4", 0, 0, tes4), Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x02000800, Join({Sub("EDID", Str("Iron-Dagger")), Sub("DATA", Bytes(10, 0))})))}));
    f.ed->SetDataFolder(temp.wstring());
    OpResult r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800"})"));
    CHECK(r.ok && JsonHas(r, "\"newEditorId\":\"IRONDAGGERDUPLICATE002\""));
    if (!r.ok || !JsonHas(r, "\"newEditorId\":\"IRONDAGGERDUPLICATE002\"")) printf("  holder order: %s\n", ResultJson(r).c_str());
    std::filesystem::remove_all(temp);
}

void TestDuplicateNamesTooLongMessage() {
    // Re-look 333 L6: the refusal names the source as it is and says the limit counts bytes before stripping.
    std::string src = std::string(240, '-') + "AAAAAAAA";
    Fixture f(WeapsPlugin({src}));
    OpResult r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800"})"));
    CHECK(!r.ok && r.code == "edid_too_long" && r.message.find(src) != std::string::npos && r.message.find("260 bytes") != std::string::npos &&
          r.message.find("before") != std::string::npos);
    Fixture g(WeapsPlugin({std::string(270, 'Q')}));
    r = g.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800"})"));
    CHECK(!r.ok && r.code == "edid_too_long" && r.message.find(std::string(270, 'Q')) != std::string::npos && r.message.find("270 bytes") != std::string::npos);
}

void RunDuplicateNameTests() {
    TestDuplicateNamesRule();
    TestDuplicateNamesSuffixes();
    TestDuplicateNamesCollisions();
    TestDuplicateNamesEdges();
    TestDuplicateNamesRawBytes();
    TestCopyAsNewSameName();
    TestDuplicateNamesHolderOrder();
    TestDuplicateNamesTooLongMessage();
}
