// An encounter zone's max level below form version 39: the game and the Creation Kit read it as 0, so an op that leaves one
// there raises the record to form version 44. Included by test_edit.cpp inside its namespace.

namespace eczn_tests {

// ECZN 000800 (own) of a given form version; DATA: owner, location, rank, min level, flags, max level (the tail only when asked).
Bytes EcznPlugin(uint16_t version, int maxLevel, bool tail = true, int minLevel = 1) {
    Bytes data = Join({U32Bytes(0), U32Bytes(0)});
    if (tail) data = Join({data, Bytes{0, static_cast<uint8_t>(minLevel), 0, static_cast<uint8_t>(maxLevel)}});
    return Join({Tes4WithSkyrim(), Group(Label("ECZN"), 0, Rec("ECZN", 0, 0x01000800, Join({Sub("EDID", Str("Z")), Sub("DATA", data)}), version))});
}

uint16_t VersionOf(const Bytes& file, uint32_t id) {
    std::string err;
    auto d = Document::FromMemory(file.data(), file.size(), "Test.esp", &err);
    if (!d) return 0xFFFF;
    const auto* found = d->Find(id);
    return !found || found->empty() ? 0xFFFF : d->At((*found)[0])->formVersion();
}

const char* const kF = "Test.esp:000800";

void TestEcznRaise() {
    // below 39, a non-zero max level written: raised to 44, with a warning and a ripple
    for (uint16_t old : {0, 38}) {
        Fixture f(EcznPlugin(old, 0));
        OpResult r = f.ed->Apply(Op((std::string(R"({"op":"set","form":")") + kF + R"(","field":"DATA[2].max_level","value":9})").c_str()));
        if (!r.ok) printf("  set max_level: %s %s\n", r.code.c_str(), r.message.c_str());
        CHECK(r.ok);
        CHECK(VersionOf(f.Out(), 0x01000800) == 44);
        CHECK(HasWarning(r, ("raised from form version " + std::to_string(old) + " to 44").c_str()));
        bool ripple = false;
        for (const auto& rp : r.ripples) ripple = ripple || (rp.form == kF && rp.field == "record.form_version");
        CHECK(ripple);
        CHECK(BytesOf(f.Out(), 0x01000800, "DATA").size() == 12 && BytesOf(f.Out(), 0x01000800, "DATA")[11] == 9);
    }
    // the same by raw bytes of the whole DATA, and with the tail absent (8 bytes) and added by the raw set
    {
        Fixture f(EcznPlugin(38, 0, false));
        OpResult r = f.ed->Apply(Op((std::string(R"({"op":"set","form":")") + kF + R"(","field":"DATA","raw":"000000000000000000010007"})").c_str()));
        CHECK(r.ok);
        CHECK(VersionOf(f.Out(), 0x01000800) == 44);
        CHECK(HasWarning(r, "raised from form version 38 to 44"));
    }
    // a max level of 0 stays as it is
    {
        Fixture f(EcznPlugin(38, 5));
        OpResult r = f.ed->Apply(Op((std::string(R"({"op":"set","form":")") + kF + R"(","field":"DATA[2].max_level","value":0})").c_str()));
        CHECK(r.ok);
        CHECK(VersionOf(f.Out(), 0x01000800) == 38);
        CHECK(!HasWarning(r, "raised from"));
    }
    // 39 and above keep their version
    for (uint16_t v : {39, 44}) {
        Fixture f(EcznPlugin(v, 0));
        OpResult r = f.ed->Apply(Op((std::string(R"({"op":"set","form":")") + kF + R"(","field":"DATA[2].max_level","value":9})").c_str()));
        CHECK(r.ok);
        CHECK(VersionOf(f.Out(), 0x01000800) == v);
        CHECK(!HasWarning(r, "raised from"));
    }
    // another field of an old record (one that already holds a max level the game ignores) is not the max level: untouched
    {
        Fixture f(EcznPlugin(38, 7));
        OpResult r = f.ed->Apply(Op((std::string(R"({"op":"set","form":")") + kF + R"(","field":"DATA[2].min_level","value":3})").c_str()));
        CHECK(r.ok);
        CHECK(VersionOf(f.Out(), 0x01000800) == 38);
        CHECK(!HasWarning(r, "raised from"));
        Fixture g(EcznPlugin(38, 0));
        CHECK(g.ed->Apply(Op((std::string(R"({"op":"set","form":")") + kF + R"(","field":"EDID","value":"Z2"})").c_str())).ok);
        CHECK(VersionOf(g.Out(), 0x01000800) == 38);
    }
    // another record type of an old version: not touched
    {
        Bytes in = Join({Tes4WithSkyrim(), Group(Label("ACTI"), 0, Rec("ACTI", 0, 0x01000800, Sub("EDID", Str("A")), 38))});
        Fixture f(in);
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"EDID","value":"B"})")).ok);
        CHECK(VersionOf(f.Out(), 0x01000800) == 38);
    }
    // nothing else of the header moves: the version control fields and the flags stay
    {
        Fixture f(EcznPlugin(38, 0));
        const Bytes before = f.Out();
        CHECK(f.ed->Apply(Op((std::string(R"({"op":"set","form":")") + kF + R"(","field":"DATA[2].max_level","value":9})").c_str())).ok);
        Bytes after = f.Out();
        std::string e1, e2;
        auto d1 = Document::FromMemory(before.data(), before.size(), "Test.esp", &e1);
        auto d2 = Document::FromMemory(after.data(), after.size(), "Test.esp", &e2);
        const Node* a = d1->At((*d1->Find(0x01000800))[0]);
        const Node* b = d2->At((*d2->Find(0x01000800))[0]);
        bool same = true;
        for (size_t i = 0; i < kHeaderSize; ++i)
            if (i != 20 && i != 21 && a->header[i] != b->header[i]) same = false;  // the version is the only header byte that moves
        CHECK(same);
        CHECK(a->header[20] == 38 && b->header[20] == 44 && b->header[21] == 0);
    }
    // an undo gives the old version back
    {
        Fixture f(EcznPlugin(38, 0));
        CHECK(f.ed->Apply(Op((std::string(R"({"op":"set","form":")") + kF + R"(","field":"DATA[2].max_level","value":9})").c_str())).ok);
        CHECK(f.ed->Undo());
        CHECK(VersionOf(f.Out(), 0x01000800) == 38);
    }
}

// An older-format (HEDR 0.94) plugin: the raise goes to 43, which the game reads, and upgrade-le later brings to 44 like any
// record of 40 or above; a Special Edition plugin still goes to 44.
void TestEcznRaiseLe() {
    namespace fs = std::filesystem;
    fs::path dir = TestTemp() / ("skqeedit_eczn_le_" + std::to_string(GetCurrentProcessId()));
    fs::create_directories(dir);
    WriteFile(dir / "Skyrim.esm", Join({Rec("TES4", 1, 0, Sub("HEDR", Hedr(1.71f, 1, 0x800))), Bytes{}}));
    std::string op = R"({"op":"upgrade-le","data":")";
    for (char ch : dir.string()) op += ch == '\\' ? std::string("\\\\") : std::string(1, ch);
    op += R"("})";
    auto le = [](uint16_t version) {
        Bytes data = Join({U32Bytes(0), U32Bytes(0), Bytes{0, 1, 0, 0}});
        return LePlugin({"Skyrim.esm"}, Group(Label("ECZN"), 0, Rec("ECZN", 0, 0x01000800, Join({Sub("EDID", Str("Z")), Sub("DATA", data)}), version)));
    };
    for (uint16_t old : {31, 38}) {
        Fixture f(le(old));
        OpResult r = f.ed->Apply(Op((std::string(R"({"op":"set","form":")") + kF + R"(","field":"DATA[2].max_level","value":9})").c_str()));
        if (!r.ok) printf("  set max_level (LE): %s %s\n", r.code.c_str(), r.message.c_str());
        CHECK(r.ok);
        CHECK(VersionOf(f.Out(), 0x01000800) == 43);
        CHECK(HasWarning(r, ("raised from form version " + std::to_string(old) + " to 43").c_str()));
        CHECK(!HasWarning(r, "to 44"));
        bool ripple = false;
        for (const auto& rp : r.ripples) ripple = ripple || (rp.form == kF && rp.field == "record.form_version" && rp.why.find("raised to 43") != std::string::npos);
        CHECK(ripple);
        f.ed->SetDataFolder(dir.wstring());
        OpResult u = f.ed->Apply(Op(op.c_str()));
        if (!u.ok) printf("  upgrade-le after the raise: %s %s\n", u.code.c_str(), u.message.c_str());
        CHECK(u.ok);
        CHECK(VersionOf(f.Out(), 0x01000800) == 44);  // upgrade-le's rule: a record of 40 or above is written at 44
        CHECK(BytesOf(f.Out(), 0x01000800, "DATA").size() == 12 && BytesOf(f.Out(), 0x01000800, "DATA")[11] == 9);
    }
    {   // an HEDR that is neither 0.94 nor Special Edition (1.0): upgrade-le would refuse it, so no 43: it gets 44
        Bytes data = Join({U32Bytes(0), U32Bytes(0), Bytes{0, 1, 0, 0}});
        Bytes odd = Join({Rec("TES4", 0, 0, Join({Sub("HEDR", Hedr(1.0f, 1, 0x900)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))}), 43),
                          Group(Label("ECZN"), 0, Rec("ECZN", 0, 0x01000800, Join({Sub("EDID", Str("Z")), Sub("DATA", data)}), 38))});
        Fixture f(odd);
        OpResult r = f.ed->Apply(Op((std::string(R"({"op":"set","form":")") + kF + R"(","field":"DATA[2].max_level","value":9})").c_str()));
        if (!r.ok) printf("  set max_level (HEDR 1.0): %s %s\n", r.code.c_str(), r.message.c_str());
        CHECK(r.ok);
        CHECK(VersionOf(f.Out(), 0x01000800) == 44);
        CHECK(HasWarning(r, "raised from form version 38 to 44"));
    }
    {   // the Special Edition case is still 44
        Fixture f(EcznPlugin(38, 0));
        OpResult r = f.ed->Apply(Op((std::string(R"({"op":"set","form":")") + kF + R"(","field":"DATA[2].max_level","value":9})").c_str()));
        CHECK(r.ok);
        CHECK(VersionOf(f.Out(), 0x01000800) == 44);
        CHECK(HasWarning(r, "raised from form version 38 to 44"));
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
}

// A record a copy writes is the source's: it is not raised, whatever FormID it lands on.
void TestEcznCopyNotRaised() {
    auto temp = TestTemp() / L"skqeedit_eczn_copy";
    std::filesystem::create_directories(temp / L"data");
    auto zone = [](uint32_t id, int maxLevel, uint16_t version) {
        Bytes data = Join({U32Bytes(0), U32Bytes(0), Bytes{0, 1, 0, static_cast<uint8_t>(maxLevel)}});
        return Rec("ECZN", 0, id, Join({Sub("EDID", Str("Z")), Sub("DATA", data)}), version);
    };
    auto plugin = [&](const std::vector<std::string>& masters, const Bytes& records, uint32_t next) {
        Bytes tes4 = Sub("HEDR", Hedr(1.71f, 1, next));
        for (const auto& m : masters) tes4 = Join({tes4, Sub("MAST", Str(m.c_str())), Sub("DATA", Bytes(8, 0))});
        return Join({Rec("TES4", 0, 0, tes4), Group(Label("ECZN"), 0, records)});
    };
    WriteBytes(temp / L"data" / L"Skyrim.esm", plugin({}, zone(0x00000700, 0, 38), 0x801));
    WriteBytes(temp / L"data" / L"Mod.esp", plugin({"Skyrim.esm"}, Join({zone(0x00000700, 9, 38), zone(0x01000800, 9, 38)}), 0x801));
    const std::string from = JsonPath(temp / L"data" / L"Mod.esp");
    {   // (a) the override lands on the FormID the plugin's own record had before the master was added
        Fixture f(EcznPlugin(38, 0));
        f.ed->SetDataFolder((temp / L"data").wstring());
        OpResult r = f.ed->Apply(Op((R"({"op":"copy-as-override","from":")" + from + R"(","form":"Mod.esp:000800"})").c_str()));
        if (!r.ok) printf("  copy-as-override: %s %s\n", r.code.c_str(), r.message.c_str());
        CHECK(r.ok);
        CHECK(VersionOf(f.Out(), 0x01000800) == 38);  // the copy, as its source has it
        CHECK(!HasWarning(r, "raised from"));
    }
    {   // (b) replace: the override that was there is not the record before
        Bytes in = Join({Tes4WithSkyrim(), Group(Label("ECZN"), 0, zone(0x00000700, 0, 38))});
        Fixture f(in);
        f.ed->SetDataFolder((temp / L"data").wstring());
        OpResult r = f.ed->Apply(Op((R"({"op":"copy-as-override","replace":true,"from":")" + from + R"(","form":"Skyrim.esm:000700"})").c_str()));
        if (!r.ok) printf("  copy-as-override replace: %s %s\n", r.code.c_str(), r.message.c_str());
        CHECK(r.ok);
        CHECK(VersionOf(f.Out(), 0x00000700) == 38);
        CHECK(!HasWarning(r, "raised from"));
    }
}

// check: an input ECZN below form version 39 with a max level (the game reads it as 0).
void TestEcznCheckRule() {
    auto count = [](const Bytes& file) {
        CheckOptions o;
        o.validation.rules = &validation_tests::ShippedRules();
        o.validation.lowest = 2;
        o.validation.only = {"B-ECZN-004"};
        CheckReport r = CheckBytes(file.data(), file.size(), "Test.esp", g_data, o);
        return validation_tests::Rule(r, "B-ECZN-004");
    };
    CHECK(count(EcznPlugin(38, 5)) == 1);
    CHECK(count(EcznPlugin(38, 0)) == 0);
    CHECK(count(EcznPlugin(39, 5)) == 0);
    CHECK(count(EcznPlugin(44, 5)) == 0);
    CHECK(count(EcznPlugin(38, 0, false)) == 0);
    const RuleSet& rules = validation_tests::ShippedRules();
    const ValidationRule* rule = rules.Find("B-ECZN-004");
    CHECK(rule && rule->severity == "warning" && rule->status == "expr");
}

}  // namespace eczn_tests

void RunEcznTests() {
    eczn_tests::TestEcznRaise();
    eczn_tests::TestEcznRaiseLe();
    eczn_tests::TestEcznCopyNotRaised();
    eczn_tests::TestEcznCheckRule();
}
