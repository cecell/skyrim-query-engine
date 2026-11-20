// ESLification phase 1: the range rule of compact-light (2,048 own records or fewer: 0x800-0xFFF always; 2,049-4,095:
// 0x001-0xFFF only with HEDR 1.71 and a master; more: refused), what counts as an own record, the dependent header
// rule, the --esl option and the "already light" note.

// A plugin of KYWD records: the own IDs (under the plugin's own index), and IDs injected under index 0 (Skyrim.esm).
Bytes EslifyPlugin(float version, bool master, const std::vector<uint32_t>& own, const std::vector<uint32_t>& injected = {}, uint32_t tes4Flags = 0) {
    const uint32_t self = master ? 0x01000000 : 0;
    Bytes body;
    Bytes kw = Join({Sub("EDID", Str("K")), Sub("CNAM", Bytes{0, 0, 0, 0})});
    for (uint32_t id : injected) {
        Bytes r = Rec("KYWD", 0, id, kw);
        body.insert(body.end(), r.begin(), r.end());
    }
    for (uint32_t id : own) {
        Bytes r = Rec("KYWD", 0, self | id, kw);
        body.insert(body.end(), r.begin(), r.end());
    }
    Bytes hedr = Sub("HEDR", Hedr(version, static_cast<uint32_t>(own.size() + injected.size()), 0x9000));
    Bytes tes4 = master ? Join({hedr, Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})})
                        : Join({hedr, Sub("INTV", Bytes{1, 0, 0, 0})});
    return Join({Rec("TES4", tes4Flags, 0, tes4), Group(Label("KYWD"), 0, body)});
}

std::vector<uint32_t> EslifyIds(uint32_t from, size_t n) {
    std::vector<uint32_t> v;
    for (size_t i = 0; i < n; ++i) v.push_back(from + static_cast<uint32_t>(i));
    return v;
}

void TestEslifyRange() {
    auto newOf = [](const OpResult& r, uint32_t old) -> int64_t {
        if (!r.mapApplied) return -1;
        for (const auto& row : r.mapApplied->source.rows)
            if (row.oldId == old) return row.newId;
        return -1;
    };
    // The lowest and highest new ID of the map's rows.
    auto span = [](const OpResult& r, uint32_t* lo, uint32_t* hi) {
        *lo = 0xFFFFFFFF;
        *hi = 0;
        if (!r.mapApplied) return;
        for (const auto& row : r.mapApplied->source.rows) {
            *lo = std::min(*lo, row.newId);
            *hi = std::max(*hi, row.newId);
        }
    };
    // 1.71 with a master and 300 records: 0x800 and up, never 0x001.
    {
        Fixture f(EslifyPlugin(1.71f, true, EslifyIds(0x2000, 300)));
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        uint32_t lo, hi;
        span(r, &lo, &hi);
        CHECK(r.ok && lo == 0x800 && hi == 0x800 + 299);
    }
    // Records already in 0x800-0xFFF keep their IDs, the others fill the lowest free ones; a low record (0x005) of a 1.71
    // plugin is its own and moves up.
    {
        Fixture f(EslifyPlugin(1.71f, true, {0x005, 0x801, 0x900, 0x2000}));
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(r.ok && newOf(r, 0x801) == 0x801 && newOf(r, 0x900) == 0x900 && newOf(r, 0x005) == 0x800 && newOf(r, 0x2000) == 0x802);
    }
    // Exactly 2,048: 0x800-0xFFF.
    {
        Fixture f(EslifyPlugin(1.71f, true, EslifyIds(0x2000, 2048)));
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        uint32_t lo, hi;
        span(r, &lo, &hi);
        CHECK(r.ok && lo == 0x800 && hi == 0xFFF);
    }
    // 2,049 with HEDR 1.71 and a master: 0x001 up.
    {
        Fixture f(EslifyPlugin(1.71f, true, EslifyIds(0x2000, 2049)));
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        uint32_t lo, hi;
        span(r, &lo, &hi);
        CHECK(r.ok && lo == 0x001 && hi == 0x801);
    }
    // 2,049 with HEDR 1.70: refused, resave in the Creation Kit; nothing changes.
    {
        Bytes in = EslifyPlugin(1.70f, true, EslifyIds(0x2000, 2049));
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(!r.ok && r.code == "too_many_records" && r.message.find("resave in the Creation Kit first (header 1.71)") != std::string::npos);
        CHECK(Same(f.Out(), in));
    }
    // 2,049 with no master: refused, it does not fit.
    {
        Bytes in = EslifyPlugin(1.71f, false, EslifyIds(0x2000, 2049));
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(!r.ok && r.code == "too_many_records" && r.message.find("does not fit") != std::string::npos &&
              r.message.find("resave") == std::string::npos);
        CHECK(Same(f.Out(), in));
    }
    // 4,095 fits (1.71, master); 4,096 does not.
    {
        Fixture f(EslifyPlugin(1.71f, true, EslifyIds(0x2000, 4095)));
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        uint32_t lo, hi;
        span(r, &lo, &hi);
        CHECK(r.ok && lo == 0x001 && hi == 0xFFF);
        Bytes in = EslifyPlugin(1.71f, true, EslifyIds(0x2000, 4096));
        Fixture g(in);
        r = g.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(!r.ok && r.code == "too_many_records" && r.message.find("4095") != std::string::npos);
        CHECK(Same(g.Out(), in));
    }
    // HEDR 1.70: records below 0x800 name Skyrim.esm forms. They are not counted (2,048 + 2 low records still fits
    // 0x800-0xFFF) and not moved.
    {
        std::vector<uint32_t> ids = EslifyIds(0x2000, 2048);
        ids.push_back(0x002);
        ids.push_back(0x005);
        Bytes in = EslifyPlugin(1.70f, true, ids);
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(r.ok);
        std::string err;
        Bytes out = f.Out();
        auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
        CHECK(p && p->Find(0x01000002) && p->Find(0x01000005) && p->Find(0x01000800) && p->Find(0x01000FFF) && !p->Find(0x01000001));
        for (const auto& row : r.mapApplied ? r.mapApplied->source.rows : std::vector<MapRow>{})
            if (row.oldId == 0x002 || row.oldId == 0x005) CHECK(row.oldId == row.newId);
    }
    // Injected records (under a master's index) are not counted: 2,048 own + 5 injected on 1.70 still fits 0x800.
    {
        Bytes in = EslifyPlugin(1.70f, true, EslifyIds(0x2000, 2048), {0x00012345, 0x00012346, 0x00012347, 0x00012348, 0x00012349});
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(r.ok && newOf(r, 0x2000) == 0x800 && newOf(r, 0x12345) == -1);
        std::string err;
        Bytes out = f.Out();
        auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
        CHECK(p && p->Find(0x00012345) && p->Find(0x00012349));
    }
}

bool FlagLight(const Bytes& b) { return b.size() >= 12 && ((b[8] | b[9] << 8) & 0x200) != 0; }

void TestEslifyEslFlag() {
    // --esl: the flag is set after a successful compact; without it, none.
    {
        Fixture f(EslifyPlugin(1.71f, true, EslifyIds(0x2000, 10)));
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(r.ok && !FlagLight(f.Out()));
        Fixture g(EslifyPlugin(1.71f, true, EslifyIds(0x2000, 10)));
        r = g.ed->Apply(Op(R"({"op":"compact-light","esl":true})"));
        CHECK(r.ok && FlagLight(g.Out()) && !HasText(r.notes, "already light"));
        // a refused compact sets nothing
        Bytes in = EslifyPlugin(1.70f, true, EslifyIds(0x2000, 2049));
        Fixture h(in);
        r = h.ed->Apply(Op(R"({"op":"compact-light","esl":true})"));
        CHECK(!r.ok && Same(h.Out(), in));
    }
    // A file named .esl gets no flag (it needs none), and a note.
    {
        Fixture f(EslifyPlugin(1.71f, true, EslifyIds(0x2000, 10)), "Test.esl");
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light","esl":true})"));
        CHECK(r.ok && !FlagLight(f.Out()) && HasText(r.notes, ".esl"));
    }
    // Already flagged light: refused (rule 3.1.1 is a STOP), nothing changes; force goes ahead with a warning.
    {
        Bytes in = EslifyPlugin(1.71f, true, {0x005, 0x805, 0x900, 0xA00}, {}, 0x200);
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(!r.ok && r.code == "already_light" && Same(f.Out(), in));
        r = f.ed->Apply(Op(R"({"op":"compact-light","esl":true})"));
        CHECK(!r.ok && r.code == "already_light" && Same(f.Out(), in));
        Fixture g(in);
        r = g.ed->Apply(Op(R"({"op":"compact-light","force":true})"));
        CHECK(r.ok && HasText(r.warnings, "already light") && FlagLight(g.Out()) && !Same(g.Out(), in));
    }
    // A .esl file without the flag is compacted in its light slot, no flag, no refusal.
    {
        Fixture f(EslifyPlugin(1.71f, true, {0x005, 0x2000}), "Test.esl");
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(r.ok && !FlagLight(f.Out()));
    }
}

// compact-light --dependents: the dependent header rule, and --esl reaching only the target.
void TestEslifyDependentsCli() {
    auto temp = TestTemp() / L"skqeedit_eslify1_cli";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    auto data = temp / L"Data";
    std::filesystem::create_directories(data);
    auto dependent = [&](float version, uint32_t keyword) {
        Bytes tes4 = Join({Sub("HEDR", Hedr(version, 1, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("MAST", Str("Test.esp")),
                           Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
        return Join({Rec("TES4", 0, 0, tes4), Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x02000800, Weap("Mine", {keyword})))});
    };
    auto run = [&](const wchar_t* lo, const std::filesystem::path& out, const wchar_t* more) {
        return RunJson(L"compact-light " + Q(data / L"Test.esp") + L" --dependents --load-order " + Q(temp / lo) + L" --data " + Q(data) + L" --out " +
                       Q(out / L"Test.esp") + L" " + more);
    };
    WriteText(temp / L"lo.txt", "*Test.esp\n*Old.esp\n");
    WriteText(temp / L"lo_new.txt", "*Test.esp\n*New.esp\n");
    // 2,049 records: they go to 0x001 up. Old.esp (HEDR 1.70) uses 0x1000, which would become 0x001: refused.
    WriteBytes(data / L"Test.esp", EslifyPlugin(1.71f, true, EslifyIds(0x1000, 2049)));
    WriteBytes(data / L"Old.esp", dependent(1.70f, 0x01001000));
    {
        Value v = run(L"lo.txt", temp / L"out_old", L"");
        CHECK(!OkOf(v) && StrAt(v, "code") == "dependent_header");
        std::string text = ListJson(v);
        CHECK(text.find("Old.esp") != std::string::npos && text.find("Resave these in the Creation Kit now") != std::string::npos);
        CHECK(FilesIn(temp / L"out_old") == 0);
    }
    // The same dependent with HEDR 1.71 is updated (and --esl flags the target only).
    std::filesystem::remove(data / L"Old.esp");
    WriteBytes(data / L"New.esp", dependent(1.71f, 0x01001000));
    {
        Value v = run(L"lo_new.txt", temp / L"out_new", L"--esl");
        CHECK(OkOf(v));
        CHECK(FlagLight(ReadBytes(temp / L"out_new" / L"Test.esp")) && !FlagLight(ReadBytes(temp / L"out_new" / L"New.esp")));
    }
    // Up to 2,048 records land in 0x800 and up: an old dependent needs no resave.
    WriteBytes(data / L"Test.esp", EslifyPlugin(1.71f, true, EslifyIds(0x1000, 2048)));
    std::filesystem::remove(data / L"New.esp");
    WriteBytes(data / L"Old.esp", dependent(1.70f, 0x01001000));
    {
        Value v = run(L"lo.txt", temp / L"out_old2", L"");
        CHECK(OkOf(v));
        std::string err;
        Bytes b = ReadBytes(temp / L"out_old2" / L"Test.esp");
        auto p = Plugin::FromMemory(b.data(), b.size(), "Test.esp", g_catalog, &err);
        CHECK(p && p->Find(0x01000800) && !p->Find(0x01000001) && !FlagLight(b));
    }
    std::filesystem::remove_all(temp, ec);
}

uint32_t EslifyNext(const Bytes& b) {
    std::string err;
    auto p = Plugin::FromMemory(b.data(), b.size(), "Test.esp", g_catalog, &err);
    return p ? p->info().nextObjectId & 0xFFFFFF : 0;
}

// M1: the next object ID after a compact into 0x800-0xFFF is one past the highest newly assigned ID; the next new
// record stays in the light range. A full range writes 0x1000 and warns.
void TestEslifyNextObjectId() {
    {
        std::vector<uint32_t> ids = EslifyIds(0x2000, 10);
        ids.push_back(0xFFF);
        Fixture f(EslifyPlugin(1.71f, true, ids));
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light","esl":true})"));
        CHECK(r.ok && FlagLight(f.Out()) && EslifyNext(f.Out()) == 0x80A);
        r = f.ed->Apply(Op(R"({"op":"add-record","type":"KYWD","edid":"New"})"));
        CHECK(r.ok && r.newForm == "Test.esp:00080A");
    }
    {
        Fixture f(EslifyPlugin(1.71f, true, EslifyIds(0x2000, 2048)));
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light","esl":true})"));
        CHECK(r.ok && EslifyNext(f.Out()) == 0x1000 && HasText(r.warnings, "no new records as light"));
    }
    {
        // The 0x001 range: one past the highest new ID too.
        Fixture f(EslifyPlugin(1.71f, true, EslifyIds(0x2000, 2049)));
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light","esl":true})"));
        CHECK(r.ok && EslifyNext(f.Out()) == 0x802);
    }
    {
        // Through --dependents: the target gets the same next ID.
        auto temp = TestTemp() / L"skqeedit_eslify1_next";
        std::error_code ec;
        std::filesystem::remove_all(temp, ec);
        auto data = temp / L"Data";
        std::filesystem::create_directories(data);
        WriteBytes(data / L"Test.esp", EslifyPlugin(1.71f, true, EslifyIds(0x2000, 10)));
        WriteText(temp / L"lo.txt", "*Test.esp\n");
        Value v = RunJson(L"compact-light " + Q(data / L"Test.esp") + L" --esl --dependents --load-order " + Q(temp / L"lo.txt") + L" --data " + Q(data) +
                          L" --out " + Q(temp / L"out" / L"Test.esp"));
        Bytes b = ReadBytes(temp / L"out" / L"Test.esp");
        CHECK(OkOf(v) && FlagLight(b) && EslifyNext(b) == 0x80A);
        // A flagged target is refused through --dependents too, nothing written.
        WriteBytes(data / L"Test.esp", EslifyPlugin(1.71f, true, EslifyIds(0x1, 10), {}, 0x200));
        v = RunJson(L"compact-light " + Q(data / L"Test.esp") + L" --dependents --load-order " + Q(temp / L"lo.txt") + L" --data " + Q(data) +
                    L" --out " + Q(temp / L"out2" / L"Test.esp"));
        CHECK(!OkOf(v) && ListJson(v).find("already_light") != std::string::npos && FilesIn(temp / L"out2") == 0);
        std::filesystem::remove_all(temp, ec);
    }
}

// M2: injected IDs are not kept free; a dangling own ID that takes a slot of a 2,048 plugin falls back to 0x001
// (HEDR 1.71 and a master) or is refused (said as dangling, not reserved).
void TestEslifyDanglingAndInjected() {
    auto withDangling = [](float version, bool master, uint32_t dangling) {
        Bytes kw = Join({Sub("EDID", Str("K")), Sub("CNAM", Bytes{0, 0, 0, 0})});
        Bytes body;
        for (uint32_t i = 0; i < 2047; ++i) {
            Bytes r = Rec("KYWD", 0, (master ? 0x01000000u : 0u) | (0x2000 + i), kw);
            body.insert(body.end(), r.begin(), r.end());
        }
        Bytes flst = Join({Sub("EDID", Str("L")), Sub("LNAM", U32Bytes((master ? 0x01000000u : 0u) | dangling))});
        Bytes hedr = Sub("HEDR", Hedr(version, 2048, 0x9000));
        Bytes tes4 = master ? Join({hedr, Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})})
                            : Join({hedr, Sub("INTV", Bytes{1, 0, 0, 0})});
        return Join({Rec("TES4", 0, 0, tes4), Group(Label("FLST"), 0, Rec("FLST", 0, (master ? 0x01000000u : 0u) | 0x1FFF, flst)), Group(Label("KYWD"), 0, body)});
    };
    {
        Fixture f(withDangling(1.71f, true, 0x900));
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(r.ok && HasText(r.warnings, "0x001-0xFFF"));
        std::string err;
        Bytes out = f.Out();
        auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
        // 0x800-0xFFF is filled first (the FLST, lowest old ID, takes 0x800); only the overflow goes below 0x800.
        CHECK(p && p->Find(0x01000800) && !p->Find(0x01000900) && p->Find(0x01000001) && !p->Find(0x01000002));
        CHECK(NumOf(out, 0x01000800, "LNAM") == 0x01000900);
    }
    {
        Bytes in = withDangling(1.70f, true, 0x900);
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(!r.ok && r.code == "too_many_records" && r.message.find("dangling") != std::string::npos && r.message.find("reserved") == std::string::npos);
        CHECK(Same(f.Out(), in));
    }
    {
        // An explicit reserve is still said as reserved.
        Bytes in = EslifyPlugin(1.70f, true, EslifyIds(0x2000, 2048));
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light","reserve":["000900"]})"));
        CHECK(!r.ok && r.message.find("reserved") != std::string::npos);
    }
    // An injecting patch's IDs are not kept free: a 2,048 plugin compacts.
    {
        auto temp = TestTemp() / L"skqeedit_eslify1_inj";
        std::error_code ec;
        std::filesystem::remove_all(temp, ec);
        auto data = temp / L"Data";
        std::filesystem::create_directories(data);
        WriteBytes(data / L"Test.esp", EslifyPlugin(1.71f, true, EslifyIds(0x2000, 2048)));
        Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 1, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("MAST", Str("Test.esp")),
                           Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
        WriteBytes(data / L"Inj.esp", Join({Rec("TES4", 0, 0, tes4), Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x01000900, Join({Sub("EDID", Str("Inj")), Sub("CNAM", Bytes{0, 0, 0, 0})})))}));
        WriteText(temp / L"lo.txt", "*Test.esp\n*Inj.esp\n");
        Value v = RunJson(L"compact-light " + Q(data / L"Test.esp") + L" --dependents --load-order " + Q(temp / L"lo.txt") + L" --data " + Q(data) +
                          L" --out " + Q(temp / L"out" / L"Test.esp"));
        CHECK(OkOf(v) && v.Find("kept_free") == nullptr);
        std::filesystem::remove_all(temp, ec);
    }
}

// L1, L2, L3, L4.
void TestEslifyLows() {
    // L1: HEDR 1.705 is an old header everywhere: 2,049 records are refused with the resave advice, and set-header
    // refuses the light flag on a record below 0x800.
    {
        Bytes in = EslifyPlugin(1.705f, true, EslifyIds(0x2000, 2049));
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(!r.ok && r.message.find("resave in the Creation Kit first") != std::string::npos);
        Fixture g(EslifyPlugin(1.705f, true, {0x005, 0x900}));
        r = g.ed->Apply(Op(R"({"op":"set-header","esl":true})"));
        CHECK(!r.ok && r.code == "low_id_needs_171");
    }
    // L2: --esl on a 1.70 plugin with a record below 0x800: refused, resave in the Creation Kit, never "set version".
    {
        Bytes in = EslifyPlugin(1.70f, true, {0x002, 0x2000});
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light","esl":true})"));
        CHECK(!r.ok && r.message.find("resave in the Creation Kit first (header 1.71)") != std::string::npos && r.message.find("set version") == std::string::npos);
        CHECK(Same(f.Out(), in));
    }
    // L3: a 1.71 plugin with no master: IDs below 0x800 are the engine's forms, neither counted nor moved.
    {
        std::vector<uint32_t> ids = EslifyIds(0x2000, 2048);
        ids.push_back(0x002);
        ids.push_back(0x005);
        Fixture f(EslifyPlugin(1.71f, false, ids));
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(r.ok);
        std::string err;
        Bytes out = f.Out();
        auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
        CHECK(p && p->Find(0x00000002) && p->Find(0x00000005) && p->Find(0x00000800) && p->Find(0x00000FFF));
    }
    // L4: a broken own reference inside 0x001-0x7FF, in the 0x001 range: no record takes the ID, the reference stays.
    {
        Bytes kw = Join({Sub("EDID", Str("K")), Sub("CNAM", Bytes{0, 0, 0, 0})});
        Bytes body;
        for (uint32_t i = 0; i < 2048; ++i) {
            Bytes r = Rec("KYWD", 0, 0x01002000 + i, kw);
            body.insert(body.end(), r.begin(), r.end());
        }
        Bytes flst = Join({Sub("EDID", Str("L")), Sub("LNAM", U32Bytes(0x01000002))});
        Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 2049, 0x9000)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
        Fixture f(Join({Rec("TES4", 0, 0, tes4), Group(Label("FLST"), 0, Rec("FLST", 0, 0x01001FFF, Join({Sub("EDID", Str("L")), Sub("LNAM", U32Bytes(0x01000002))}))),
                        Group(Label("KYWD"), 0, body)}));
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(r.ok && HasText(r.warnings, "not given out"));
        std::string err;
        Bytes out = f.Out();
        auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
        CHECK(p && !p->Find(0x01000002) && p->Find(0x01000001) && p->Find(0x01000003));
        // the FLST (old 0x1FFF, the lowest) took 0x001 and still names 0x002
        CHECK(NumOf(out, 0x01000001, "LNAM") == 0x01000002);
    }
}

// Round 3. N2: nothing to move, --esl: the next object ID is still computed. N4: a dangling 0xFFF does not make a
// plugin full. Refresh-header and check agree with compact-light.
void TestEslifyRound3() {
    {
        Fixture f(EslifyPlugin(1.71f, true, EslifyIds(0x800, 10)));
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light","esl":true})"));
        CHECK(r.ok && FlagLight(f.Out()) && EslifyNext(f.Out()) == 0x80A);
        r = f.ed->Apply(Op(R"({"op":"add-record","type":"KYWD","edid":"New"})"));
        CHECK(r.ok && r.newForm == "Test.esp:00080A");
    }
    {
        // refresh-header agrees after a full-range compact: 0x1000 stays.
        Fixture f(EslifyPlugin(1.71f, true, EslifyIds(0x2000, 2048)));
        CHECK(f.ed->Apply(Op(R"({"op":"compact-light","esl":true})")).ok && EslifyNext(f.Out()) == 0x1000);
        CHECK(f.ed->Apply(Op(R"({"op":"refresh-header"})")).ok && EslifyNext(f.Out()) == 0x1000);
    }
    {
        // N4: a broken reference to 0xFFF; 0x803-0xFFE are free.
        Bytes kw = Join({Sub("EDID", Str("K")), Sub("CNAM", Bytes{0, 0, 0, 0})});
        Bytes body;
        for (uint32_t i = 0; i < 3; ++i) {
            Bytes r = Rec("KYWD", 0, 0x01002000 + i, kw);
            body.insert(body.end(), r.begin(), r.end());
        }
        Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 4, 0x9000)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
        Fixture f(Join({Rec("TES4", 0, 0, tes4),
                        Group(Label("FLST"), 0, Rec("FLST", 0, 0x01002003, Join({Sub("EDID", Str("L")), Sub("LNAM", U32Bytes(0x01000FFF))}))),
                        Group(Label("KYWD"), 0, body)}));
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light","esl":true})"));
        CHECK(r.ok && EslifyNext(f.Out()) == 0x804 && !HasText(r.warnings, "no new records as light"));
        r = f.ed->Apply(Op(R"({"op":"add-record","type":"KYWD","edid":"New"})"));
        CHECK(r.ok);
        // refresh-header and check do not call it full either
        CHECK(f.ed->Apply(Op(R"({"op":"refresh-header"})")).ok && EslifyNext(f.Out()) <= 0x805);
    }
}

// N1 through --dependents: the fallback range puts only the overflow below 0x800, so a 1.70 dependent that names a
// record that stays in 0x800-0xFFF is not refused; one that names the overflow record still is.
void TestEslifyFallbackDependents() {
    auto temp = TestTemp() / L"skqeedit_eslify1_fallback";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    auto data = temp / L"Data";
    std::filesystem::create_directories(data);
    Bytes kw = Join({Sub("EDID", Str("K")), Sub("CNAM", Bytes{0, 0, 0, 0})});
    Bytes body;
    for (uint32_t i = 0; i < 2047; ++i) {
        Bytes r = Rec("KYWD", 0, 0x01002000 + i, kw);
        body.insert(body.end(), r.begin(), r.end());
    }
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 2048, 0x9000)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    WriteBytes(data / L"Test.esp", Join({Rec("TES4", 0, 0, tes4),
                                          Group(Label("FLST"), 0, Rec("FLST", 0, 0x01001FFF, Join({Sub("EDID", Str("L")), Sub("LNAM", U32Bytes(0x01000900))}))),
                                          Group(Label("KYWD"), 0, body)}));
    auto dependent = [&](uint32_t keyword) {
        Bytes dt = Join({Sub("HEDR", Hedr(1.70f, 1, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("MAST", Str("Test.esp")),
                         Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
        return Join({Rec("TES4", 0, 0, dt), Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x02000800, Weap("Mine", {keyword})))});
    };
    WriteText(temp / L"lo.txt", "*Test.esp\n*Old.esp\n");
    auto run = [&](const wchar_t* out) {
        return RunJson(L"compact-light " + Q(data / L"Test.esp") + L" --dependents --load-order " + Q(temp / L"lo.txt") + L" --data " + Q(data) +
                       L" --out " + Q(temp / out / L"Test.esp"));
    };
    WriteBytes(data / L"Old.esp", dependent(0x01002000));
    CHECK(OkOf(run(L"out_ok")));
    WriteBytes(data / L"Old.esp", dependent(0x010027FE));  // the last record: the overflow, it goes below 0x800
    Value v = run(L"out_bad");
    CHECK(!OkOf(v) && StrAt(v, "code") == "dependent_header" && FilesIn(temp / L"out_bad") == 0);
    std::filesystem::remove_all(temp, ec);
}

// force passes only already_light: through --dependents too, and not the identity checks (apply-map's key is built
// without it).
void TestEslifyForceScope() {
    auto temp = TestTemp() / L"skqeedit_eslify1_force";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    auto data = temp / L"Data";
    std::filesystem::create_directories(data);
    WriteBytes(data / L"Test.esp", EslifyPlugin(1.71f, true, EslifyIds(0x1, 10), {}, 0x200));
    WriteText(temp / L"lo.txt", "*Test.esp\n");
    auto run = [&](const wchar_t* out, const wchar_t* more) {
        return RunJson(L"compact-light " + Q(data / L"Test.esp") + L" --dependents --load-order " + Q(temp / L"lo.txt") + L" --data " + Q(data) +
                       L" --out " + Q(temp / out / L"Test.esp") + L" " + more);
    };
    CHECK(!OkOf(run(L"o1", L"")));
    Value v = run(L"o2", L"--force");
    CHECK(OkOf(v));
    // compact-light's force alone no longer means force-identity: force-identity still has its own key
    CHECK(OkOf(run(L"o3", L"--force --force-identity")));
    std::filesystem::remove_all(temp, ec);
}
