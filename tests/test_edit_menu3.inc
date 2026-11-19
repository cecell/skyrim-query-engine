// skqeedit edit, third round: an adjoining cell is no question (the reference goes into the cell its position lies in);
// 2 or more cells away asks; a Persistent round trip is judged against the input; persistent references are asked
// about land; scripts answer only by their own lines; the save guard's game folder; no "0 changes" after undo.

// World 000840 "Adj": cells (0,0) 000841 (land, REFR 000842 at (100,100)), (1,0) 00084A (land), (1,1) 000843 (land),
// (2,0) 000845 (land), (-1,-1) 000847 (land), (0,1) 000849 (no land).
Bytes AdjacentPlugin() {
    auto land = [](uint32_t id) { return Rec("LAND", 0, id, Sub("DATA", U32Bytes(0))); };
    Bytes cells = Join({GridCell(0x01000841, 0, 0, Join({land(0x01000850), Rec("REFR", 0, 0x01000842, RefAt(0x00000F00, 100, 100))})),
                        GridCell(0x0100084A, 1, 0, land(0x0100084B)), GridCell(0x01000843, 1, 1, land(0x01000844)),
                        GridCell(0x01000845, 2, 0, land(0x01000846)), GridCell(0x01000847, -1, -1, land(0x01000848)), GridCell(0x01000849, 0, 1)});
    return Join({Tes4WithSkyrim(), Group(Label("WRLD"), 0, World(0x01000840, "Adj", cells))});
}

// A note of the result (its JSON "notes"), holding `text`.
bool HasNote(const OpResult& r, const char* text) {
    Value v;
    std::string err;
    if (!ParseJson(ResultJson(r), &v, &err)) return false;
    const Value* notes = v.Find("notes");
    if (!notes) return false;
    for (const Value& n : notes->Items())
        if (n.IsString() && n.AsString().find(text) != std::string::npos) return true;
    return false;
}

std::pair<uint32_t, uint32_t> HomeOf(const Bytes& out, uint32_t ref) {
    auto g = GroupsOf(out, ref);
    return g.empty() ? std::make_pair(0u, 0u) : g[0];
}

void TestAdjacentCells() {
    const Bytes in = AdjacentPlugin();
    const char* ref = "Test.esp:000842";
    auto set = [&](Fixture& f, const char* field, const char* value, const char* confirm = nullptr) {
        return f.ed->Apply(Op(ConfirmOp(ref, field, value, confirm).c_str()));
    };
    {
        // Into the adjoining cell (1, 0): not asked; the reference is now in that cell, with a note.
        Fixture f(in);
        OpResult r = set(f, "DATA.pos_x", "5000.0");
        CHECK(r.ok && r.confirm.empty() && HasNote(r, "Test.esp:00084A") && HasNote(r, "(1, 0)"));
        CHECK(HomeOf(f.Out(), 0x01000842) == std::make_pair(9u, 0x0100084Au));
        CHECK(BytesOf(f.Out(), 0x01000842, "DATA") == Floats({5000, 100, 0, 0, 0, 0}));
    }
    {
        // Diagonal (1, 1): the same.
        Fixture f(in);
        OpResult r = set(f, "DATA", R"({"pos_x":5000.0,"pos_y":5000.0})");
        CHECK(r.ok && r.confirm.empty() && HasNote(r, "Test.esp:000843"));
        CHECK(HomeOf(f.Out(), 0x01000842) == std::make_pair(9u, 0x01000843u));
    }
    {
        // Negative grid (-1, -1): adjoining too.
        Fixture f(in);
        OpResult r = set(f, "DATA", R"({"pos_x":-100.0,"pos_y":-100.0})");
        CHECK(r.ok && r.confirm.empty());
        CHECK(HomeOf(f.Out(), 0x01000842) == std::make_pair(9u, 0x01000847u));
    }
    {
        // 2 cells away (2, 0): cell_crossing; a yes moves it there.
        Fixture f(in);
        OpResult r = set(f, "DATA.pos_x", "9000.0");
        CHECK(!r.ok && r.confirm == "cell_crossing" && Has(r.message, "2 cells away") && Has(r.message, "Test.esp:000845"));
        CHECK(Same(f.Out(), in));
        r = set(f, "DATA.pos_x", "9000.0", R"(["cell_crossing"])");
        CHECK(r.ok && HasNote(r, "Test.esp:000845"));
        CHECK(HomeOf(f.Out(), 0x01000842) == std::make_pair(9u, 0x01000845u));
    }
    {
        // Into the adjoining cell (0, 1) that has no land: unknown_area only.
        Fixture f(in);
        OpResult r = set(f, "DATA.pos_y", "5000.0");
        CHECK(!r.ok && r.confirm == "unknown_area");
        r = set(f, "DATA.pos_y", "5000.0", R"(["unknown_area"])");
        CHECK(r.ok && HomeOf(f.Out(), 0x01000842) == std::make_pair(9u, 0x01000849u));
    }
    {
        // The menu: an adjoining move is not asked; the note names the new cell.
        auto temp = MenuTemp(L"menu_adjacent");
        const auto plugin = temp / L"Adj.esp", out = temp / L"Out.esp";
        WriteBytes(plugin, in);
        const int n = MenuNumber(plugin, "Adj.esp:000842", "DATA.pos_x");
        MenuRun m = RunMenu(L"edit " + Q(plugin) + L" --form Adj.esp:000842", Line(n) + "5000\n/save " + Line(out) + "/exit\n");
        CHECK(m.code == 0 && !Has(m.out, "? cell_crossing") && Has(m.out, "is now in cell Adj.esp:00084A (1, 0)"));
        CHECK(HomeOf(ReadBytes(out), 0x01000842) == std::make_pair(9u, 0x0100084Au));
    }
}

void TestPersistentRoundTrip() {
    {
        // Persistent, moved, temporary again: judged against the input (cell (0, 0)): 2 cells away is cell_crossing,
        // and (2, 0) has no land: unknown_area. While persistent only land is asked.
        Fixture f(ChildWorldPlugin());
        CHECK(f.ed->Apply(Op(R"({"op":"set-flags","form":"Test.esp:000832","set":"0x400"})")).ok);
        OpResult r = f.ed->Apply(Op(ConfirmOp("Test.esp:000832", "DATA.pos_x", "9000.0", nullptr).c_str()));
        CHECK(!r.ok && r.confirm == "unknown_area");
        CHECK(f.ed->Apply(Op(ConfirmOp("Test.esp:000832", "DATA.pos_x", "9000.0", R"(["unknown_area"])").c_str())).ok);
        r = f.ed->Apply(Op(R"({"op":"set-flags","form":"Test.esp:000832","clear":"0x400"})"));
        CHECK(!r.ok && r.confirm == "cell_crossing");
        r = f.ed->Apply(Op(R"({"op":"set-flags","form":"Test.esp:000832","clear":"0x400","confirm":["cell_crossing"]})"));
        CHECK(!r.ok && r.confirm == "unknown_area");
        CHECK(f.ed->Apply(Op(R"({"op":"set-flags","form":"Test.esp:000832","clear":"0x400","confirm":["cell_crossing","unknown_area"]})")).ok);
    }
    {
        // A reference persistent in the input made temporary where there is no land: unknown_area.
        Fixture f(CrossingPlugin());
        OpResult r = f.ed->Apply(Op(R"({"op":"set-flags","form":"Test.esp:000817","clear":"0x400"})"));
        CHECK(!r.ok && r.confirm == "unknown_area");
        // A persistent reference moved where there is no land: unknown_area, no cell_crossing.
        Fixture g(CrossingPlugin());
        r = g.ed->Apply(Op(ConfirmOp("Test.esp:000817", "DATA.pos_x", "90000.0", nullptr).c_str()));
        CHECK(!r.ok && r.confirm == "unknown_area");
        CHECK(g.ed->Apply(Op(ConfirmOp("Test.esp:000817", "DATA.pos_x", "90000.0", R"(["unknown_area"])").c_str())).ok);
    }
}

void TestMenuScriptAnswersOnly() {
    auto temp = MenuTemp(L"menu_answers");
    const auto in = temp / L"World.esp", out = temp / L"Out.esp";
    WriteBytes(in, CrossingPlugin());
    const int x = MenuNumber(in, "World.esp:000812", "DATA.pos_x");
    const std::wstring args = L"edit " + Q(in) + L" --form World.esp:000812";
    // A question followed by a /command: the script stops (exit 1), naming --keep-going; nothing saved.
    MenuRun r = RunMenu(args, Line(x) + "-5000\n/save " + Line(out) + "/exit\n");
    CHECK(r.code == 1 && Has(r.err, "does not answer") && Has(r.err, "--keep-going") && !std::filesystem::exists(out));
    // Kept answers don't count in a script: with "cell_crossing" kept as yes, the script is still asked.
    const auto state = TestTemp() / L"dbq_state";
    WriteBytes(state / L"edit_settings.json", Bytes{'{', '"', 'a', 'n', 's', 'w', 'e', 'r', 's', '"', ':', '{', '"', 'c', 'e', 'l', 'l', '_', 'c', 'r', 'o', 's',
                                                    's', 'i', 'n', 'g', '"', ':', '"', 'y', 'e', 's', '"', '}', '}'});
    r = RunMenu(args, Line(x) + "-5000\ncell_crossing 1\nunknown_area 1\n/save " + Line(out) + "/exit\n");
    CHECK(r.code == 0 && Has(r.out, "? cell_crossing") && std::filesystem::exists(out));
    // --confirm answers up front.
    const auto out2 = temp / L"Out2.esp";
    r = RunMenu(args + L" --confirm \"cell_crossing, unknown_area\"", Line(x) + "-5000\n/save " + Line(out2) + "/exit\n");
    CHECK(r.code == 0 && !Has(r.out, "? cell_crossing") && Has(r.out, "cell_crossing: yes (--confirm)") && std::filesystem::exists(out2));
    WriteBytes(state / L"edit_settings.json", Bytes{'{', '}'});
    // The stop leaves the session's ops in the state folder.
    const int level = MenuNumber(in, "World.esp:000812", "DATA.pos_z");
    r = RunMenu(args + L" --script", Line(level) + "5\n" + Line(x) + "-5000\n/exit\n");
    CHECK(r.code == 1 && Has(r.err, "edit_recovery_ops.json") && std::filesystem::exists(state / L"edit_recovery_ops.json"));
}

void TestMenuGuardGameFolder() {
    auto temp = MenuTemp(L"menu_guard2");
    const auto in = temp / L"Test.esp";
    WriteBytes(in, FlagPlugin());
    std::filesystem::create_directories(temp / L"Game" / L"Data" / L"Sub");
    std::filesystem::create_directories(temp / L"Game" / L"MO2" / L"mods");
    WriteBytes(temp / L"Game" / L"SkyrimSE.exe", Bytes{0});
    const auto root = temp / L"Game" / L"R.esp", data = temp / L"Game" / L"Data" / L"Sub" / L"D.esp", mo2 = temp / L"Game" / L"MO2" / L"mods" / L"M.esp",
               ops = temp / L"Game" / L"MO2" / L"ops.json";
    const int n = MenuNumber(in, "Test.esp:000800", "ACBS.Level");
    MenuRun r = RunPerson(L"edit " + Q(in) + L" --form Test.esp:000800",
                          Line(n) + "5\n/save " + Line(root) + "/save " + Line(data) + "/save " + Line(mo2) + "/ops " + Line(ops) + "/exit\n");
    CHECK(r.code == 0 && !std::filesystem::exists(root) && !std::filesystem::exists(data));
    CHECK(std::filesystem::exists(mo2) && std::filesystem::exists(ops));
    CHECK(Has(r.out, "game's folder") && Has(r.out, "game's Data folder"));
}

void TestSaveGuardApply() {
    // The engine's rule, through apply --out: the game's folder itself and its Data folder (and below) are refused;
    // another folder inside the game's folder (an MO2 instance) is not.
    auto temp = MenuTemp(L"apply_guard");
    const auto in = temp / L"Test.esp", ops = temp / L"ops.json";
    WriteBytes(in, FlagPlugin());
    const std::string opText = R"([{"op":"set","form":"Test.esp:000800","field":"ACBS.Level","value":5}])";
    WriteBytes(ops, Bytes(opText.begin(), opText.end()));
    std::filesystem::create_directories(temp / L"Game" / L"Data" / L"Sub");
    std::filesystem::create_directories(temp / L"Game" / L"MO2" / L"mods");
    WriteBytes(temp / L"Game" / L"SkyrimSE.exe", Bytes{0});
    auto apply = [&](const std::filesystem::path& out) { return RunTool(L"apply " + Q(in) + L" --ops " + Q(ops) + L" --out " + Q(out)); };
    CHECK(apply(temp / L"Game" / L"R.esp") != 0 && !std::filesystem::exists(temp / L"Game" / L"R.esp"));
    CHECK(apply(temp / L"Game" / L"Data" / L"D.esp") != 0 && !std::filesystem::exists(temp / L"Game" / L"Data" / L"D.esp"));
    CHECK(apply(temp / L"Game" / L"Data" / L"Sub" / L"S.esp") != 0 && !std::filesystem::exists(temp / L"Game" / L"Data" / L"Sub" / L"S.esp"));
    const std::filesystem::path prefixed = L"\\\\?\\" + (temp / L"Game" / L"Data" / L"P.esp").wstring();
    CHECK(apply(prefixed) != 0 && !std::filesystem::exists(temp / L"Game" / L"Data" / L"P.esp"));
    CHECK(apply(temp / L"Game" / L"MO2" / L"mods" / L"M.esp") == 0 && std::filesystem::exists(temp / L"Game" / L"MO2" / L"mods" / L"M.esp"));
}

void TestMenuUndoAllNotDirty() {
    auto temp = MenuTemp(L"menu_undoall");
    const auto in = temp / L"Test.esp";
    WriteBytes(in, FlagPlugin());
    const int n = MenuNumber(in, "Test.esp:000800", "ACBS.Level");
    MenuRun r = RunMenu(L"edit " + Q(in) + L" --form Test.esp:000800", Line(n) + "5\n/undo\n/exit\n");
    CHECK(r.code == 0 && !Has(r.out, "not saved"));
    // After a save, undoing past it is a change again.
    const auto out = temp / L"Out.esp";
    r = RunPerson(L"edit " + Q(in) + L" --form Test.esp:000800", Line(n) + "5\n/save " + Line(out) + "/undo\n/exit\n/exit\n");
    CHECK(r.code == 0 && Has(r.out, "not saved"));
}

void RunEditMenu3Tests() {
    TestAdjacentCells();
    TestPersistentRoundTrip();
    TestMenuScriptAnswersOnly();
    TestSaveGuardApply();
    TestMenuGuardGameFolder();
    TestMenuUndoAllNotDirty();
}
