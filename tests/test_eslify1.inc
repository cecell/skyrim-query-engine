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
    // Already flagged light: compact-light still works, with a note.
    {
        Fixture f(EslifyPlugin(1.71f, true, {0x805, 0x900, 0xA00}, {}, 0x200));
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(r.ok && HasText(r.notes, "already light") && FlagLight(f.Out()));
        Fixture g(EslifyPlugin(1.71f, true, {0x805, 0x900, 0xA00}, {}, 0x200));
        r = g.ed->Apply(Op(R"({"op":"compact-light","esl":true})"));
        CHECK(r.ok && HasText(r.notes, "already light") && FlagLight(g.Out()));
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
