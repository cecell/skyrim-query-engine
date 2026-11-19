// skqeedit edit: the terminal edit menu, driven by a script of inputs on stdin (plain output, no console). Every
// change goes through set; the tests read the saved plugins and the menu's text.

struct MenuRun {
    int code = -1;
    std::string out, err;
};

std::wstring WideOf(const std::string& s) { return std::wstring(s.begin(), s.end()); }

// Runs `exe` (default: skqeedit.exe next to this test exe) with `args`, `input` on stdin; stdout and stderr captured.
MenuRun RunMenuWith(const std::filesystem::path& exe, const std::wstring& args, const std::string& input) {
    static int n = 0;
    const std::filesystem::path base = TestTemp() / (L"menu_run_" + std::to_wstring(++n));
    WriteBytes(base.wstring() + L".in", Bytes(input.begin(), input.end()));
    MenuRun r;
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE in = CreateFileW((base.wstring() + L".in").c_str(), GENERIC_READ, FILE_SHARE_READ, &sa, OPEN_EXISTING, 0, nullptr);
    HANDLE out = CreateFileW((base.wstring() + L".out").c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, 0, nullptr);
    HANDLE err = CreateFileW((base.wstring() + L".err").c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, 0, nullptr);
    std::wstring cmd = L"\"" + exe.wstring() + L"\" " + args;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in;
    si.hStdOutput = out;
    si.hStdError = err;
    PROCESS_INFORMATION pi{};
    DWORD code = static_cast<DWORD>(-1);
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, 60000);
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    CloseHandle(in);
    CloseHandle(out);
    CloseHandle(err);
    r.code = static_cast<int>(code);
    Bytes o = ReadBytes(base.wstring() + L".out"), e = ReadBytes(base.wstring() + L".err");
    r.out.assign(o.begin(), o.end());
    r.err.assign(e.begin(), e.end());
    return r;
}

std::filesystem::path EditExe() {
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    return std::filesystem::path(self).parent_path() / L"skqeedit.exe";
}

MenuRun RunMenu(const std::wstring& args, const std::string& input) { return RunMenuWith(EditExe(), args, input); }
// As a person would: a refusal asks again and the next line answers it (--keep-going).
MenuRun RunPerson(const std::wstring& args, const std::string& input) { return RunMenu(args + L" --keep-going", input); }

bool Has(const std::string& s, const char* what) { return s.find(what) != std::string::npos; }

// The menu numbers describe's values 1..N in describe's order (plain numbering): a value's number.
int MenuNumber(const std::filesystem::path& plugin, const char* form, const char* field) {
    Value v = RunJson(L"describe " + Q(plugin) + L" --form " + WideOf(form) + L" --json");
    const Value* leaves = v.Find("leaves");
    if (!leaves) return -1;
    for (size_t i = 0; i < leaves->Items().size(); ++i)
        if (StrAt(leaves->Items()[i], "field") == field) return static_cast<int>(i) + 1;
    return -1;
}

// An enum option's or a flag's number in the menu's list: its place in describe's full list.
int OptionNumber(const std::filesystem::path& plugin, const char* form, const char* field, const char* label) {
    Value v = RunJson(L"describe " + Q(plugin) + L" --form " + WideOf(form) + L" --field " + WideOf(field) + L" --json");
    const Value* l = LeafOf(v, field);
    if (!l) return -1;
    const Value* list = l->Find("options");
    if (!list) list = l->Find("flags");
    if (!list) return -1;
    for (size_t i = 0; i < list->Items().size(); ++i) {
        const Value& o = list->Items()[i];
        if (o.Items().size() == 2 && o.Items()[1].IsString() && o.Items()[1].AsString() == label) return static_cast<int>(i) + 1;
    }
    return -1;
}

std::string Line(int n) { return std::to_string(n) + "\n"; }
std::string Line(const std::filesystem::path& p) { return p.string() + "\n"; }

std::filesystem::path MenuTemp(const wchar_t* name) {
    auto temp = TestTemp() / name;
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    std::filesystem::create_directories(temp);
    return temp;
}

void TestMenuEnumPick() {
    auto temp = MenuTemp(L"menu_enum");
    const auto in = temp / L"Spell.esp", out = temp / L"Out.esp";
    WriteBytes(in, OneRecord("SPEL", Join({Sub("EDID", Str("Spell")), Sub("SPIT", SpitBytes(1))})));
    const int n = MenuNumber(in, "Spell.esp:000800", "SPIT.cast_type");
    const int k = OptionNumber(in, "Spell.esp:000800", "SPIT.cast_type", "Concentration");
    CHECK(n > 0 && k == 3);
    MenuRun r = RunMenu(L"edit " + Q(in) + L" --form Spell.esp:000800 --ascii", Line(n) + Line(k) + "/save " + Line(out) + "/exit\n");
    CHECK(r.code == 0);
    // The header says what it understood; the record's values are numbered in a table.
    CHECK(r.out.rfind("* SPEL Spell Spell.esp:000800", 0) == 0);
    CHECK(Has(r.out, "cast_type") && Has(r.out, "SPIT"));
    // The options, the current one marked.
    CHECK(Has(r.out, "| * | Fire and Forget"));
    CHECK(Has(r.out, "Concentration"));
    CHECK(U32At(BytesOf(ReadBytes(out), 0x01000800, "SPIT"), 16) == 2);
    // A label typed at the option prompt goes to set as it is (any case), the same syntax as everywhere.
    const auto out2 = temp / L"Out2.esp";
    r = RunMenu(L"edit " + Q(in) + L" --form Spell.esp:000800", Line(n) + "constant effect\n/save " + Line(out2) + "/exit\n");
    CHECK(r.code == 0 && U32At(BytesOf(ReadBytes(out2), 0x01000800, "SPIT"), 16) == 0);
    // The unicode bullet by default.
    CHECK(r.out.rfind("\xE2\x80\xA2 SPEL", 0) == 0);
}

void TestMenuAmbiguousLabel() {
    // DIAL DATA.subtype (now 1, ForceGreet): "Custom" is 0, 3 and 14. The list marks it; typing it is refused (asked again);
    // a number picks the value it stands for.
    auto temp = MenuTemp(L"menu_ambiguous");
    const auto in = temp / L"Dial.esp", out = temp / L"Out.esp";
    WriteBytes(in, OneRecord("DIAL", Join({Sub("EDID", Str("Topic")), Sub("DATA", Bytes{0, 0, 1, 0})})));
    const int n = MenuNumber(in, "Dial.esp:000800", "DATA.subtype");
    CHECK(n > 0);
    MenuRun r = RunPerson(L"edit " + Q(in) + L" --form Dial.esp:000800 --ascii", Line(n) + "Custom\n4\n/save " + Line(out) + "/exit\n");
    CHECK(r.code == 0);
    CHECK(Has(r.out, "| * | ForceGreet") && Has(r.out, "|   | Custom (several values: pick by number)"));
    CHECK(Has(r.out, "bad_value") && Has(r.out, "give the number"));
    size_t first = r.out.find("pick> "), second = first == std::string::npos ? first : r.out.find("pick> ", first + 1);
    CHECK(second != std::string::npos);
    Bytes data = BytesOf(ReadBytes(out), 0x01000800, "DATA");
    CHECK(data.size() == 4 && data[2] == 3 && data[3] == 0);
}

void TestMenuFlagToggle() {
    auto temp = MenuTemp(L"menu_flags");
    const auto in = temp / L"Test.esp", out = temp / L"Out.esp";
    WriteBytes(in, FlagPlugin());
    const int n = MenuNumber(in, "Test.esp:000800", "ACBS.flags");
    const int k = OptionNumber(in, "Test.esp:000800", "ACBS.flags", "Is CharGen Face Preset");
    CHECK(n > 0 && k > 0);
    MenuRun r = RunMenu(L"edit " + Q(in) + L" --form Test.esp:000800 --ascii", Line(n) + Line(k) + "\n/save " + Line(out) + "/exit\n");
    CHECK(r.code == 0);
    CHECK(Has(r.out, "| [x] | Is CharGen Face Preset"));
    CHECK(Has(r.out, "-> [ ] Is CharGen Face Preset"));
    CHECK(U32At(BytesOf(ReadBytes(out), 0x01000800, "ACBS"), 0) == (kFlagNpcA & ~0x4u));
    // Toggling twice is back where it was; the unnamed bits (9, 30) stay.
    const auto out2 = temp / L"Out2.esp";
    r = RunMenu(L"edit " + Q(in) + L" --form Test.esp:000800", Line(n) + Line(k) + Line(k) + "\n/save " + Line(out2) + "/exit\n");
    CHECK(r.code == 0 && U32At(BytesOf(ReadBytes(out2), 0x01000800, "ACBS"), 0) == kFlagNpcA);
}

void TestMenuFloatReprompt() {
    auto temp = MenuTemp(L"menu_float");
    const auto in = temp / L"Music.esp", out = temp / L"Out.esp";
    // MUSC PNAM: priority 50, unused, ducking_db 100.00 (10000 / 100), range 0 to 655.35.
    WriteBytes(in, OneRecord("MUSC", Join({Sub("EDID", Str("Tune")), Sub("PNAM", Bytes{50, 0, 0x10, 0x27})})));
    const int n = MenuNumber(in, "Music.esp:000800", "PNAM.ducking_db");
    CHECK(n > 0);
    MenuRun r = RunPerson(L"edit " + Q(in) + L" --form Music.esp:000800", Line(n) + "1000\n12.5\n/save " + Line(out) + "/exit\n");
    CHECK(r.code == 0);
    CHECK(Has(r.out, "0.000000 - 655.350000"));
    CHECK(Has(r.out, "bad_value"));
    // Re-prompted after the refusal: two value prompts before the save.
    size_t first = r.out.find("value> "), second = first == std::string::npos ? first : r.out.find("value> ", first + 1);
    CHECK(second != std::string::npos);
    Bytes pnam = BytesOf(ReadBytes(out), 0x01000800, "PNAM");
    CHECK(pnam.size() == 4 && pnam[2] == (1250 & 0xFF) && pnam[3] == (1250 >> 8));
}

// A parent world 000820 "ParentWorld": cells (0,0) and (1,0) with LAND, (2,0) without. A child world 000830 "City"
// that uses the parent's land data (PNAM bit 0, WNAM 000820): cells (0,0) 000831 with REFR 000832 at (100,100), (1,0)
// and (2,0) without LAND of their own.
Bytes ChildWorldPlugin() {
    auto land = [](uint32_t id) { return Rec("LAND", 0, id, Sub("DATA", U32Bytes(0))); };
    Bytes parent = World(0x01000820, "ParentWorld",
                         Join({GridCell(0x01000821, 0, 0, land(0x01000822)), GridCell(0x01000823, 1, 0, land(0x01000824)), GridCell(0x01000825, 2, 0)}));
    Bytes child = World(0x01000830, "City",
                        Join({GridCell(0x01000831, 0, 0, Rec("REFR", 0, 0x01000832, RefAt(0x00000F00, 100, 100))), GridCell(0x01000833, 1, 0),
                              GridCell(0x01000835, 2, 0)}),
                        Join({Sub("WNAM", U32Bytes(0x01000820)), Sub("PNAM", Bytes{1, 0})}));
    return Join({Tes4WithSkyrim(), Group(Label("WRLD"), 0, Join({parent, child}))});
}

std::string ConfirmOp(const char* form, const char* field, const char* value, const char* confirm) {
    return std::string(R"({"op":"set","form":")") + form + R"(","field":")" + field + R"(","value":)" + value +
           (confirm ? std::string(R"(,"confirm":)") + confirm : std::string()) + "}";
}

void TestConfirmKeys() {
    // Non-interactive: a question refuses with its kind as the code and in "confirm"; the op's "confirm" list passes
    // it. cell_crossing first, then unknown_area (FarWest (-2, 0) has no land).
    const Bytes in = CrossingPlugin();
    {
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(ConfirmOp("Test.esp:000812", "DATA.pos_x", "-5000.0", nullptr).c_str()));
        CHECK(!r.ok && r.code == "cell_crossing" && r.confirm == "cell_crossing" && Has(r.message, "FarWest"));
        CHECK(Has(ResultJson(r), "\"confirm\":\"cell_crossing\""));
        r = f.ed->Apply(Op(ConfirmOp("Test.esp:000812", "DATA.pos_x", "-5000.0", R"(["cell_crossing"])").c_str()));
        CHECK(!r.ok && r.code == "unknown_area" && r.confirm == "unknown_area" && Has(r.message, "known area of World") && Has(r.message, "(-2, 0)"));
        CHECK(Same(f.Out(), in));
        r = f.ed->Apply(Op(ConfirmOp("Test.esp:000812", "DATA.pos_x", "-5000.0", R"(["cell_crossing","unknown_area"])").c_str()));
        CHECK(r.ok && HasWarning(r, "confirmed"));
        CHECK(BytesOf(f.Out(), 0x01000812, "DATA") == Floats({-5000, 100, 0, 0, 0, 0}));
    }
    {
        // One string with commas (the CLI's --confirm a,b); an unknown kind is bad_op; force still passes both.
        Fixture f(in);
        CHECK(f.ed->Apply(Op(ConfirmOp("Test.esp:000812", "DATA.pos_x", "-5000.0", R"("cell_crossing,unknown_area")").c_str())).ok);
        OpResult r = f.ed->Apply(Op(ConfirmOp("Test.esp:000812", "DATA.pos_x", "100.0", R"(["cell_crosing"])").c_str()));
        CHECK(!r.ok && r.code == "bad_op" && Has(r.message, "cell_crossing"));
        Fixture g(in);
        r = g.ed->Apply(Op(SetOp("Test.esp:000812", "DATA.pos_x", "-5000.0", true).c_str()));
        CHECK(r.ok && HasWarning(r, "FarWest") && HasWarning(r, "known area"));
        // The whole subrecord as bytes asks the same questions.
        Fixture h(in);
        const std::string raw = std::string(R"({"op":"set","form":"Test.esp:000812","field":"DATA","raw":"00409CC50000C842)") + std::string(32, '0') + "\"";
        r = h.ed->Apply(Op((raw + "}").c_str()));
        CHECK(!r.ok && r.confirm == "cell_crossing");
        r = h.ed->Apply(Op((raw + R"(,"confirm":["cell_crossing"]})").c_str()));
        CHECK(!r.ok && r.confirm == "unknown_area");
        r = h.ed->Apply(Op((raw + R"(,"confirm":["cell_crossing","unknown_area"]})").c_str()));
        CHECK(r.ok);
    }
    {
        // A child world that uses its parent's land: (1, 0) has the parent's land (no unknown_area); (2, 0) has none.
        const Bytes cw = ChildWorldPlugin();
        Fixture f(cw);
        OpResult r = f.ed->Apply(Op(ConfirmOp("Test.esp:000832", "DATA.pos_x", "5000.0", R"(["cell_crossing"])").c_str()));
        CHECK(r.ok);
        Fixture g(cw);
        r = g.ed->Apply(Op(ConfirmOp("Test.esp:000832", "DATA.pos_x", "9000.0", R"(["cell_crossing"])").c_str()));
        CHECK(!r.ok && r.code == "unknown_area" && Has(r.message, "City") && Has(r.message, "uses the land of ParentWorld") && Has(r.message, "(2, 0)"));
        CHECK(g.ed->Apply(Op(ConfirmOp("Test.esp:000832", "DATA.pos_x", "9000.0", R"(["cell_crossing","unknown_area"])").c_str())).ok);
    }
    {
        // The CLI: --confirm.
        auto temp = MenuTemp(L"confirm_cli");
        WriteBytes(temp / L"World.esp", CrossingPlugin());
        const std::wstring base = L"set " + Q(temp / L"World.esp") + L" --form World.esp:000812 --field DATA.pos_x --value -5000 --dry-run";
        Value v = RunJson(base);
        CHECK(!OkOf(v) && ListJson(v).find("\"confirm\":\"cell_crossing\"") != std::string::npos);
        v = RunJson(base + L" --confirm cell_crossing,unknown_area");
        CHECK(OkOf(v));
        // describe marks the questions.
        v = RunJson(L"describe " + Q(temp / L"World.esp") + L" --form World.esp:000812 --field DATA.pos_x --json");
        const Value* l = LeafOf(v, "DATA.pos_x");
        CHECK(l && Has(ListJson(*l), "unknown_area") && Has(ListJson(*l), "\"confirm\":true"));
    }
}

void TestPlacementPaths() {
    // Every path that writes a reference's position is judged on the final position.
    const Bytes in = CrossingPlugin();
    {
        // M1: raw:<hex> on one value (-5000.0f = 0xC59C4000: 2 cells away).
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000812","field":"DATA.pos_x","value":"raw:00409CC5"})"));
        CHECK(!r.ok && r.code == "cell_crossing" && Has(r.message, "FarWest"));
        CHECK(Same(f.Out(), in));
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000812","field":"DATA.pos_x","value":"raw:00409CC5","confirm":["cell_crossing","unknown_area"]})")).ok);
    }
    {
        // L1: a several-value set is judged once, on where it ends: a reference outside its cell (forced there) comes
        // back in one op, whatever the member order.
        Fixture f(in);
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000812","field":"DATA","value":{"pos_x":5000.0,"pos_y":9000.0},"force":true})")).ok);
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000812","field":"DATA","value":{"pos_x":100.0,"pos_y":200.0}})"));
        CHECK(r.ok);
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000812","field":"DATA","value":{"pos_y":9000.0,"pos_x":5000.0},"force":true})")).ok);
        r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000812","field":"DATA","value":{"pos_y":200.0,"pos_x":100.0}})"));
        CHECK(r.ok);
        CHECK(BytesOf(f.Out(), 0x01000812, "DATA") == Floats({100, 200, 0, 0, 0, 0}));
    }
    {
        // L2: remove-sub DATA, then add-sub DATA: raw bytes or values, judged on what is given.
        Fixture f(in);
        CHECK(f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000812","sig":"DATA"})")).ok);
        const std::string raw = std::string(R"({"op":"add-sub","form":"Test.esp:000812","sig":"DATA","raw":"00409CC50000C842)") + std::string(32, '0') + "\"}";
        OpResult r = f.ed->Apply(Op(raw.c_str()));
        CHECK(!r.ok && r.code == "cell_crossing");
        r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000812","sig":"DATA","value":{"pos_x":-5000.0,"pos_y":100.0}})"));
        CHECK(!r.ok && r.code == "cell_crossing");
        r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000812","sig":"DATA","value":{"pos_x":300.0,"pos_y":100.0}})"));
        CHECK(r.ok);
    }
    {
        // L2: add-record of a reference in an exterior cell: with a position in another cell, or none (it lies at
        // (0, 0)): FarWest (-2, 0) is 2 cells from (0, 0).
        Fixture f(in);
        const std::string away = std::string(R"({"op":"add-record","type":"REFR","parent":"Test.esp:00081A","subs":[{"sig":"NAME","raw":"000F0000"},{"sig":"DATA","raw":"0000C8420000C842)") + std::string(32, '0') + "\"}]}";
        OpResult r = f.ed->Apply(Op(away.c_str()));
        CHECK(!r.ok && r.code == "cell_crossing" && Has(r.message, "(0, 0)"));
        r = f.ed->Apply(Op(R"({"op":"add-record","type":"REFR","parent":"Test.esp:00081A","subs":[{"sig":"NAME","raw":"000F0000"}]})"));
        CHECK(!r.ok && r.code == "cell_crossing");
        CHECK(Same(f.Out(), in));
        // Inside its cell (4196, 100), but East has no land: unknown_area. An ACHR without DATA: cell_crossing.
        const std::string inside = std::string(R"({"op":"add-record","type":"REFR","parent":"Test.esp:000814","subs":[{"sig":"NAME","raw":"000F0000"},{"sig":"DATA","raw":"002083450000C842)") + std::string(32, '0') + "\"}]}";
        r = f.ed->Apply(Op(inside.c_str()));
        CHECK(!r.ok && r.confirm == "unknown_area");  // East has no land
        r = f.ed->Apply(Op(R"({"op":"add-record","type":"ACHR","parent":"Test.esp:00081A","subs":[{"sig":"NAME","raw":"070D0100"}]})"));
        CHECK(!r.ok && r.code == "cell_crossing");
        // In an interior cell or the persistent cell: any position.
        CHECK(f.ed->Apply(Op(R"({"op":"add-record","type":"REFR","parent":"Test.esp:000801","subs":[{"sig":"NAME","raw":"000F0000"}]})")).ok);
    }
}

void TestMenuCellCrossing() {
    auto temp = MenuTemp(L"menu_cell");
    const auto in = temp / L"World.esp";
    WriteBytes(in, CrossingPlugin());
    const int n = MenuNumber(in, "World.esp:000812", "DATA.pos_x");
    CHECK(n > 0);
    const std::wstring args = L"edit " + Q(in) + L" --form World.esp:000812";
    // 3 (No): nothing written; the value prompt again.
    MenuRun r = RunPerson(args, Line(n) + "-5000\n3\n\n/diff\n/exit\n");
    CHECK(r.code == 0);
    // The hint: the cell's x range.
    CHECK(Has(r.out, "0 <= x <= 4095.99"));
    // The question names the destination cell, its grid and world, and offers the four answers.
    CHECK(Has(r.out, "? cell_crossing") && Has(r.out, "FarWest") && Has(r.out, "(-2, 0)") && Has(r.out, "World"));
    CHECK(Has(r.out, "1  Yes") && Has(r.out, "2  Yes and don't show this again") && Has(r.out, "3  No") && Has(r.out, "4  No and don't show this again"));
    CHECK(Has(r.out, "no changes"));
    CHECK(!Has(r.out, "? unknown_area"));
    // 1 (Yes) to both questions: written; /ops carries the confirm.
    const auto out = temp / L"Out.esp", ops = temp / L"ops.json";
    r = RunPerson(args, Line(n) + "-5000\n1\n1\n/ops " + Line(ops) + "/save " + Line(out) + "/exit\n");
    CHECK(r.code == 0 && Has(r.out, "? unknown_area") && Has(r.out, "known area of World"));
    CHECK(BytesOf(ReadBytes(out), 0x01000812, "DATA") == Floats({-5000, 100, 0, 0, 0, 0}));
    Bytes j = ReadBytes(ops);
    CHECK(Has(std::string(j.begin(), j.end()), "\"confirm\":[\"cell_crossing\",\"unknown_area\"]"));
    // A position inside the cell asks nothing.
    const auto out2 = temp / L"Out2.esp";
    r = RunPerson(args, Line(n) + "4000\n/save " + Line(out2) + "/exit\n");
    CHECK(r.code == 0 && std::filesystem::exists(out2) && !Has(r.out, "? cell_crossing"));
}

void TestMenuMutedAnswers() {
    auto temp = MenuTemp(L"menu_mute");
    const auto in = temp / L"World.esp";
    WriteBytes(in, CrossingPlugin());
    const int n = MenuNumber(in, "World.esp:000812", "DATA.pos_x");
    const std::wstring args = L"edit " + Q(in) + L" --form World.esp:000812";
    const auto settings = TestTemp() / L"dbq_state" / L"edit_settings.json";
    // 4 (No, don't show again): not written, kept in the settings file.
    MenuRun r = RunPerson(args, Line(n) + "-5000\n4\n\n/exit\n");
    CHECK(r.code == 0 && std::filesystem::exists(settings));
    Bytes sb = ReadBytes(settings);
    CHECK(Has(std::string(sb.begin(), sb.end()), "\"cell_crossing\":\"no\""));
    // The next run answers no silently: one dim line, no question.
    r = RunPerson(args, Line(n) + "-5000\n\n/diff\n/prompts\n/exit\n");
    CHECK(r.code == 0 && !Has(r.out, "? cell_crossing") && Has(r.out, "cell_crossing: no (your saved answer") && Has(r.out, "no changes"));
    CHECK(Has(r.out, "always no"));
    // 2 (Yes, don't show again) after a reset of that one: then answered yes silently.
    const auto out = temp / L"Out.esp";
    r = RunPerson(args, "/prompts reset cell_crossing\n" + Line(n) + "-5000\n2\n1\n/exit\n/exit\n");
    CHECK(r.code == 0 && Has(r.out, "reset: cell_crossing") && Has(r.out, "? cell_crossing"));
    sb = ReadBytes(settings);
    CHECK(Has(std::string(sb.begin(), sb.end()), "\"cell_crossing\":\"yes\""));
    r = RunPerson(args, Line(n) + "-5000\n1\n/save " + Line(out) + "/prompts\n/exit\n");
    CHECK(r.code == 0 && !Has(r.out, "? cell_crossing") && Has(r.out, "cell_crossing: yes (your saved answer") && Has(r.out, "? unknown_area"));
    CHECK(Has(r.out, "always yes"));
    CHECK(BytesOf(ReadBytes(out), 0x01000812, "DATA") == Floats({-5000, 100, 0, 0, 0, 0}));
    // /prompts reset (all): asked again.
    r = RunPerson(args, "/prompts reset\n" + Line(n) + "-5000\n3\n\n/exit\n");
    CHECK(r.code == 0 && Has(r.out, "every question is asked again") && Has(r.out, "? cell_crossing"));
    sb = ReadBytes(settings);
    CHECK(!Has(std::string(sb.begin(), sb.end()), "cell_crossing"));
}

void TestMenuUnknownAreaChildWorld() {
    // In the menu: a child world using its parent's land: (1, 0) is adjoining and has land: nothing asked; on to (2, 0),
    // adjoining again but without land: unknown_area.
    auto temp = MenuTemp(L"menu_child");
    const auto in = temp / L"City.esp";
    WriteBytes(in, ChildWorldPlugin());
    const int n = MenuNumber(in, "City.esp:000832", "DATA.pos_x");
    CHECK(n > 0);
    MenuRun r = RunPerson(L"edit " + Q(in) + L" --form City.esp:000832", Line(n) + "5000\n" + Line(n) + "9000\n1\n3\n\n/exit\n/exit\n");
    CHECK(r.code == 0);
    const size_t second = r.out.find("value> 9000");
    const size_t ask = r.out.find("? unknown_area");
    CHECK(second != std::string::npos && ask != std::string::npos && ask > second);
    CHECK(Has(r.out, "uses the land of ParentWorld"));
}

void TestMenuUndo() {
    auto temp = MenuTemp(L"menu_undo");
    const auto in = temp / L"Test.esp", out = temp / L"Out.esp";
    WriteBytes(in, FlagPlugin());
    const int n = MenuNumber(in, "Test.esp:000800", "ACBS.Level");
    CHECK(n > 0);
    MenuRun r = RunMenu(L"edit " + Q(in) + L" --form Test.esp:000800",
                        Line(n) + "5\n" + Line(n) + "7\n/undo\n/diff\n/save " + Line(out) + "/exit\n");
    CHECK(r.code == 0);
    CHECK(Has(r.out, "undone"));
    Bytes acbs = BytesOf(ReadBytes(out), 0x01000800, "ACBS");
    CHECK(acbs.size() >= 10 && acbs[8] == 5 && acbs[9] == 0);
    // Everything undone: the saved plugin is the input, byte for byte; nothing to undo after that.
    const auto out2 = temp / L"Out2.esp";
    r = RunMenu(L"edit " + Q(in) + L" --form Test.esp:000800", Line(n) + "5\n/undo\n/undo\n/save " + Line(out2) + "/exit\n");
    CHECK(r.code == 0 && Has(r.out, "nothing to undo"));
    CHECK(ReadBytes(out2) == ReadBytes(in));
}

void TestMenuOpsReplay() {
    auto temp = MenuTemp(L"menu_ops");
    const auto in = temp / L"Spell.esp", a = temp / L"A.esp", b = temp / L"B.esp", ops = temp / L"ops.json";
    WriteBytes(in, OneRecord("SPEL", Join({Sub("EDID", Str("Spell")), Sub("SPIT", SpitBytes(1))})));
    const int cast = MenuNumber(in, "Spell.esp:000800", "SPIT.cast_type");
    const int cost = MenuNumber(in, "Spell.esp:000800", "SPIT.base_cost");
    const int charge = MenuNumber(in, "Spell.esp:000800", "SPIT.charge_time");
    CHECK(cast > 0 && cost > 0 && charge > 0);
    MenuRun r = RunMenu(L"edit " + Q(in) + L" --form Spell.esp:000800",
                        Line(cast) + "3\n" + Line(cost) + "250\n" + Line(charge) + "1.25\n" + Line(cost) + "300\n/undo\n/ops\n/ops " + Line(ops) +
                            "/save " + Line(a) + "/exit\n");
    CHECK(r.code == 0);
    CHECK(Has(r.out, "\"op\":\"set\""));
    CHECK(std::filesystem::exists(ops));
    CHECK(RunTool(L"apply " + Q(in) + L" --ops " + Q(ops) + L" --out " + Q(b)) == 0);
    CHECK(!ReadBytes(a).empty() && ReadBytes(a) == ReadBytes(b));
    // The undone set is not in the list.
    Bytes j = ReadBytes(ops);
    std::string text(j.begin(), j.end());
    CHECK(Has(text, "250") && !Has(text, "300"));
}

void TestMenuSaveRefusals() {
    auto temp = MenuTemp(L"menu_save");
    const auto in = temp / L"Test.esp";
    WriteBytes(in, FlagPlugin());
    const Bytes original = ReadBytes(in);
    // A fake game folder: SkyrimSE.exe beside Data.
    std::filesystem::create_directories(temp / L"Game" / L"Data" / L"Sub");
    WriteBytes(temp / L"Game" / L"SkyrimSE.exe", Bytes{0});
    const auto inData = temp / L"Game" / L"Data" / L"X.esp", inSub = temp / L"Game" / L"Data" / L"Sub" / L"X.esp", ok = temp / L"Ok.esp";
    const int n = MenuNumber(in, "Test.esp:000800", "ACBS.Level");
    MenuRun r = RunPerson(L"edit " + Q(in) + L" --form Test.esp:000800",
                        Line(n) + "5\n/save " + Line(inData) + "/save " + Line(inSub) + "/save " + Line(in) + "/save\n/save " + Line(ok) + "/exit\n");
    CHECK(r.code == 0);
    CHECK(!std::filesystem::exists(inData) && !std::filesystem::exists(inSub));
    CHECK(Has(r.out, "Data folder"));
    CHECK(Has(r.out, "--overwrite"));
    CHECK(ReadBytes(in) == original);
    CHECK(std::filesystem::exists(ok));
    // The folder named by --data counts as the game's.
    std::filesystem::create_directories(temp / L"Masters");
    const auto inMasters = temp / L"Masters" / L"Y.esp";
    r = RunPerson(L"edit " + Q(in) + L" --form Test.esp:000800 --data " + Q(temp / L"Masters"), Line(n) + "6\n/save " + Line(inMasters) + "/exit\n/exit\n");
    CHECK(r.code == 0 && !std::filesystem::exists(inMasters) && Has(r.out, "--data"));
    // Leaving with changes not saved asks once; the second /exit leaves.
    CHECK(Has(r.out, "not saved"));
    // --overwrite: onto the input itself.
    r = RunPerson(L"edit " + Q(in) + L" --form Test.esp:000800 --overwrite", Line(n) + "9\n/save " + Line(in) + "/exit\n");
    CHECK(r.code == 0);
    Bytes acbs = BytesOf(ReadBytes(in), 0x01000800, "ACBS");
    CHECK(acbs.size() >= 10 && acbs[8] == 9);
}

void TestMenuFindWithoutSkqe() {
    // skqeedit.exe alone in a folder (its data files beside it), no skqe.exe there: /find says so and the menu goes on.
    auto temp = MenuTemp(L"menu_find");
    const auto dir = temp / L"alone";
    std::filesystem::create_directories(dir);
    std::error_code ec;
    std::filesystem::copy_file(EditExe(), dir / L"skqeedit.exe", ec);
    for (const wchar_t* f : {L"patterns.json", L"field_order.csv", L"catalog_open.csv", L"ut_reference.sql"})
        std::filesystem::copy_file(std::filesystem::path(g_testDataDir) / f, dir / f, ec);
    const auto in = temp / L"Test.esp";
    WriteBytes(in, FlagPlugin());
    MenuRun r = RunMenuWith(dir / L"skqeedit.exe", L"edit " + Q(in) + L" --form Test.esp:000800 --keep-going", "/find npcs in Test.esp\n/help\n/exit\n");
    CHECK(r.code == 0);
    CHECK(Has(r.out, "skqe.exe") && Has(r.out, "not found"));
    CHECK(Has(r.out, "/find"));  // the help after it: the menu went on
}

void TestMenuReadOnlyAndErrors() {
    auto temp = MenuTemp(L"menu_misc");
    const auto in = temp / L"Armor.esp";
    WriteBytes(in, OneRecord("ARMO", Join({Sub("EDID", Str("Armor")), Sub("KSIZ", U32Bytes(1)), Sub("KWDA", U32Bytes(0x00000F00))})));
    const int n = MenuNumber(in, "Armor.esp:000800", "KSIZ");
    CHECK(n > 0);
    MenuRun r = RunPerson(L"edit " + Q(in) + L" --form Armor.esp:000800", Line(n) + "/exit\n");
    CHECK(r.code == 0 && Has(r.out, "read-only") && Has(r.out, "KWDA"));
    // A number past the list, and an unknown command: said, and the menu goes on.
    r = RunPerson(L"edit " + Q(in) + L" --form Armor.esp:000800", "999\n/nope\n/exit\n");
    CHECK(r.code == 0 && Has(r.out, "999") && Has(r.out, "/nope"));
    // End of input leaves (quit).
    r = RunPerson(L"edit " + Q(in) + L" --form Armor.esp:000800", "");
    CHECK(r.code == 0);
    // Errors: exit code not 0, the reason on stderr.
    r = RunPerson(L"edit " + Q(in) + L" --form Armor.esp:000999", "/exit\n");
    CHECK(r.code != 0 && Has(r.err, "000999"));
    r = RunPerson(L"edit " + Q(in), "/exit\n");
    CHECK(r.code != 0 && Has(r.err, "usage"));
    r = RunPerson(L"edit " + Q(temp / L"Missing.esp") + L" --form Missing.esp:000800", "/exit\n");
    CHECK(r.code != 0 && !r.err.empty());
}

void TestMenuState() {
    // The menu's history is its own file in the dbq state folder; dbq's files are never written.
    const auto state = TestTemp() / L"dbq_state";
    CHECK(std::filesystem::exists(state / L"edit_history.jsonl"));
    CHECK(!std::filesystem::exists(state / L"state.json"));
    CHECK(!std::filesystem::exists(state / L"history.jsonl"));
}

void RunEditMenuTests() {
    const auto state = TestTemp() / L"dbq_state";
    std::filesystem::create_directories(state);
    SetEnvironmentVariableW(L"SKQE_DBQ_STATE", state.wstring().c_str());
    TestMenuEnumPick();
    TestMenuAmbiguousLabel();
    TestMenuFlagToggle();
    TestMenuFloatReprompt();
    TestConfirmKeys();
    TestPlacementPaths();
    TestMenuCellCrossing();
    TestMenuMutedAnswers();
    TestMenuUnknownAreaChildWorld();
    TestMenuUndo();
    TestMenuOpsReplay();
    TestMenuSaveRefusals();
    TestMenuFindWithoutSkqe();
    TestMenuReadOnlyAndErrors();
    TestMenuState();
}
