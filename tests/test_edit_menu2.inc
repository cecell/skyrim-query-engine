// skqe-w edit, second round: ops that move nothing are never asked; move-ref and new references are asked; a
// failed save onto the input keeps the session; scripts stop at a refusal; /find opens a row only in the plugin the
// row names; the output guard, the state folder, hard links, --confirm spacing and a BOM.

// Tamriel (Skyrim.esm:000D3C) grid cell (5, 5) Skyrim.esm:000910 overridden, with a REFR 000911 and an ACHR 000912 at
// (20500, 20500), inside the cell.
Bytes TamrielOverride() {
    return WorldPlugin(World(0x00000D3C, "Tamriel",
                             GridCell(0x00000910, 5, 5,
                                      Join({Rec("REFR", 0, 0x00000911, RefAt(0x00000A01, 20500, 20500)),
                                            Rec("ACHR", 0, 0x00000912, RefAt(0x00000A02, 20500, 20500))}))));
}

void TestMoveNothingNotAsked() {
    {
        // delete-record of an exterior reference or actor: the deleted record has no position; not asked.
        Fixture f(TamrielOverride());
        OpResult r = f.ed->Apply(Op(R"({"op":"delete-record","form":"Skyrim.esm:000911"})"));
        CHECK(r.ok && r.confirm.empty());
        r = f.ed->Apply(Op(R"({"op":"delete-record","form":"Skyrim.esm:000912"})"));
        CHECK(r.ok && r.confirm.empty());
    }
    // A plugin whose own reference already lies outside its cell (forced there): ops that change FormIDs move nothing.
    auto outside = [] {
        Fixture f(CrossingPlugin());
        // 9000 lies in (2, 0), where no cell is: it stays in its cell (0, 0), outside it.
        f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000812","field":"DATA.pos_x","value":9000.0,"force":true})"));
        return f.Out();
    };
    const Bytes out = outside();
    {
        Fixture f(out);
        OpResult r = f.ed->Apply(Op(R"({"op":"renumber","start":"000900"})"));
        CHECK(r.ok && r.confirm.empty());
    }
    {
        Fixture f(out);
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(r.ok && r.confirm.empty());
    }
    {
        Fixture f(out);
        OpResult r = f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000812","objectId":"000950"})"));
        CHECK(r.ok && r.confirm.empty());
    }
    {
        // Another value of that reference (its scale) is no move either.
        Fixture f(out);
        OpResult r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000812","sig":"XSCL","raw":"0000803F"})"));
        CHECK(r.ok && r.confirm.empty());
    }
}

void TestMoveRefAsked() {
    const Bytes in = CrossingPlugin();
    {
        // move-ref to a cell, no position: the position stays in (0, 0)'s grid, not East's (1, 0): cell_crossing.
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"move-ref","form":"Test.esp:000812","cell":"Test.esp:000814"})"));
        CHECK(!r.ok && r.confirm == "cell_crossing" && Has(r.message, "East") && Has(r.message, "(0, 0)"));
        CHECK(Same(f.Out(), in));
        r = f.ed->Apply(Op(R"({"op":"move-ref","form":"Test.esp:000812","cell":"Test.esp:000814","confirm":["cell_crossing"]})"));
        CHECK(!r.ok && r.confirm == "unknown_area");
        CHECK(f.ed->Apply(Op(R"({"op":"move-ref","form":"Test.esp:000812","cell":"Test.esp:000814","confirm":["cell_crossing","unknown_area"]})")).ok);
    }
    {
        // move-ref by position into a cell with no land: unknown_area.
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"move-ref","form":"Test.esp:000812","position":[4196.0,100.0,0.0]})"));
        CHECK(!r.ok && r.confirm == "unknown_area" && Has(r.message, "(1, 0)"));
        CHECK(f.ed->Apply(Op(R"({"op":"move-ref","form":"Test.esp:000812","position":[4196.0,100.0,0.0],"confirm":["unknown_area"]})")).ok);
    }
    {
        // add-record of a reference into a cell with no land: unknown_area; into one with land (the parent world's
        // cell 000821): asked nothing.
        Fixture f(in);
        const std::string east = std::string(R"({"op":"add-record","type":"REFR","parent":"Test.esp:000814","subs":[{"sig":"NAME","raw":"000F0000"},{"sig":"DATA","raw":"002083450000C842)") + std::string(32, '0') + "\"}]}";
        OpResult r = f.ed->Apply(Op(east.c_str()));
        CHECK(!r.ok && r.confirm == "unknown_area");
        Fixture g(ChildWorldPlugin());
        const std::string withLand = std::string(R"({"op":"add-record","type":"REFR","parent":"Test.esp:000821","subs":[{"sig":"NAME","raw":"000F0000"},{"sig":"DATA","raw":"0000C8420000C842)") + std::string(32, '0') + "\"}]}";
        r = g.ed->Apply(Op(withLand.c_str()));
        CHECK(r.ok);
    }
    {
        // --confirm with a space after the comma.
        Fixture f(in);
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000812","field":"DATA.pos_x","value":5000.0,"confirm":"cell_crossing, unknown_area"})")).ok);
    }
}

void TestMenuOverwriteFailureKeepsSession() {
    auto temp = MenuTemp(L"menu_ro");
    const auto in = temp / L"Test.esp", other = temp / L"Other.esp";
    WriteBytes(in, FlagPlugin());
    const Bytes original = ReadBytes(in);
    skqe::platform::SetReadOnly(in, true);
    const int n = MenuNumber(in, "Test.esp:000800", "ACBS.Level");
    // A person (--keep-going: the script goes on as a person would): the edit stays, /diff and /ops show it, a save
    // elsewhere has it.
    const uint64_t t0 = TickCount();
    MenuRun r = RunMenu(L"edit " + Q(in) + L" --form Test.esp:000800 --overwrite --keep-going",
                        Line(n) + "5\n/save " + Line(in) + "/diff\n/ops\n/save " + Line(other) + "/exit\n");
    // a read-only input is refused at once: the move retries a held file for ten seconds, which a read-only attribute never ends
    CHECK(TickCount() - t0 < 7000);
    CHECK(r.code == 0);
    CHECK(Has(r.out, "not saved") && Has(r.out, "keeps its 1 change"));
    CHECK(Has(r.out, "ACBS.Level") && Has(r.out, "\"value\":\"5\""));
    Bytes acbs = BytesOf(ReadBytes(other), 0x01000800, "ACBS");
    CHECK(acbs.size() >= 10 && acbs[8] == 5);
    CHECK(ReadBytes(in) == original);
    // A script stops there (exit code 1, the reason on stderr).
    r = RunMenu(L"edit " + Q(in) + L" --form Test.esp:000800 --overwrite", Line(n) + "5\n/save " + Line(in) + "/exit\n");
    CHECK(r.code == 1 && Has(r.err, "not saved"));
    skqe::platform::SetReadOnly(in, false);
}

// /save onto an input that another program holds open (no delete sharing): a short wait for a scanner, then the refusal names the file; the
// session keeps its change and the input is untouched. (Windows: Linux has no sharing modes.)
void TestMenuSaveOntoHeldInput() {
#ifdef _WIN32
    auto temp = MenuTemp(L"menu_held");
    const auto in = temp / L"Test.esp";
    WriteBytes(in, FlagPlugin());
    const Bytes original = ReadBytes(in);
    const int n = MenuNumber(in, "Test.esp:000800", "ACBS.Level");
    HANDLE h = CreateFileW(in.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(h != INVALID_HANDLE_VALUE);
    const uint64_t t0 = TickCount();
    MenuRun r = RunMenu(L"edit " + Q(in) + L" --form Test.esp:000800 --overwrite --keep-going", Line(n) + "5\n/save " + Line(in) + "/exit\n");
    const uint64_t took = TickCount() - t0;
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    CHECK(r.code == 0);
    CHECK(Has(r.out, "not saved") && Has(r.out, "Test.esp") && Has(r.out, "could not be replaced") && Has(r.out, "keeps its 1 change"));
    CHECK(took < 8000);  // (the old wait was ten seconds on top of the run)
    CHECK(ReadBytes(in) == original);
#else
    SKIP_TEST("an input held open without delete sharing is a Windows case");
#endif
}

void TestMenuScriptStops() {
    auto temp = MenuTemp(L"menu_script");
    const auto in = temp / L"Test.esp", out = temp / L"Out.esp";
    WriteBytes(in, FlagPlugin());
    const int level = MenuNumber(in, "Test.esp:000800", "ACBS.Level");
    const int edid = MenuNumber(in, "Test.esp:000800", "EDID");
    // A refused value stops the script: nothing after it runs.
    MenuRun r = RunMenu(L"edit " + Q(in) + L" --form Test.esp:000800", Line(level) + "1.5x\n5\n/save " + Line(out) + "/exit\n");
    CHECK(r.code == 1 && Has(r.err, "script line 2") && !std::filesystem::exists(out));
    // An unknown number and an unknown command too.
    r = RunMenu(L"edit " + Q(in) + L" --form Test.esp:000800", "999\n/exit\n");
    CHECK(r.code == 1 && Has(r.err, "999"));
    r = RunMenu(L"edit " + Q(in) + L" --form Test.esp:000800", "/nope\n/exit\n");
    CHECK(r.code == 1 && Has(r.err, "/nope"));
    // A /command at a sub-prompt leaves it and runs; "//" gives a value that starts with "/".
    r = RunMenu(L"edit " + Q(in) + L" --form Test.esp:000800", Line(edid) + "/diff\n" + Line(edid) + "//slash\n/save " + Line(out) + "/exit\n");
    CHECK(r.code == 0 && Has(r.out, "no changes"));
    CHECK(BytesOf(ReadBytes(out), 0x01000800, "EDID") == Str("/slash"));
    // A question the script does not answer by name stops it; one it answers ("cell_crossing 3") goes on.
    const auto world = temp / L"World.esp";
    WriteBytes(world, CrossingPlugin());
    const int x = MenuNumber(world, "World.esp:000812", "DATA.pos_x");
    r = RunMenu(L"edit " + Q(world) + L" --form World.esp:000812", Line(x) + "-5000\n1\n/exit\n");
    CHECK(r.code == 1 && Has(r.err, "cell_crossing") && Has(r.err, "does not answer"));
    r = RunMenu(L"edit " + Q(world) + L" --form World.esp:000812", Line(x) + "-5000\ncell_crossing 3\n/diff\n/exit\n");
    CHECK(r.code == 0 && Has(r.out, "no changes"));
    // A UTF-8 BOM before the first line (Notepad) is passed by.
    const auto out2 = temp / L"Out2.esp";
    r = RunMenu(L"edit " + Q(in) + L" --form Test.esp:000800", "\xEF\xBB\xBF" + Line(level) + "6\n/save " + Line(out2) + "/exit\n");
    CHECK(r.code == 0);
    Bytes acbs = BytesOf(ReadBytes(out2), 0x01000800, "ACBS");
    CHECK(acbs.size() >= 10 && acbs[8] == 6);
}

void TestMenuGuardsAndState() {
    auto temp = MenuTemp(L"menu_guard");
    const auto in = temp / L"Test.esp";
    WriteBytes(in, FlagPlugin());
    std::filesystem::create_directories(temp / L"Game" / L"Data");
    WriteBytes(temp / L"Game" / L"SkyrimSE.exe", Bytes{0});
    const auto root = temp / L"Game" / L"Root.esp", data = temp / L"Game" / L"Data" / L"F.esp", ops = temp / L"Game" / L"Data" / L"ops.json";
    const std::wstring prefixed = L"\\\\?\\" + data.wstring();
    const int n = MenuNumber(in, "Test.esp:000800", "ACBS.Level");
    MenuRun r = RunMenu(L"edit " + Q(in) + L" --form Test.esp:000800 --keep-going",
                        Line(n) + "5\n/save " + Line(root) + "/save " + std::string(prefixed.begin(), prefixed.end()) + "\n/ops " + Line(ops) + "/exit\n/exit\n");
    CHECK(r.code == 0);
    CHECK(!std::filesystem::exists(root) && !std::filesystem::exists(data) && !std::filesystem::exists(ops));
    CHECK(Has(r.out, "game's folder"));
    // A hard link of the input is the input (with --overwrite: refused, it would part the two names).
    const auto link = temp / L"Link.esp";
    CHECK(skqe::platform::HardLink(link, in));
    const Bytes original = ReadBytes(in);
    r = RunMenu(L"edit " + Q(in) + L" --form Test.esp:000800 --overwrite --keep-going", Line(n) + "5\n/save " + Line(link) + "/exit\n/exit\n");
    CHECK(r.code == 0 && Has(r.out, "hard link") && ReadBytes(in) == original);
    // The state folder is made when missing; edit_settings.json keeps keys it does not know; a reset that can't be
    // written says so.
    const std::wstring old = GetEnvW(L"SKQE_DBQ_STATE") ? GetEnvW(L"SKQE_DBQ_STATE") : L"";
    const auto state = temp / L"new" / L"state";
    PutEnvW(L"SKQE_DBQ_STATE", state.wstring().c_str());
    const auto world = temp / L"World.esp";
    WriteBytes(world, CrossingPlugin());
    const int x = MenuNumber(world, "World.esp:000812", "DATA.pos_x");
    r = RunMenu(L"edit " + Q(world) + L" --form World.esp:000812", Line(x) + "-5000\ncell_crossing 4\n/exit\n");
    CHECK(r.code == 0 && std::filesystem::exists(state / L"edit_settings.json") && std::filesystem::exists(state / L"edit_history.jsonl"));
    WriteBytes(state / L"edit_settings.json", Bytes{'{', '"', 'o', '"', ':', '1', ',', '"', 'a', 'n', 's', 'w', 'e', 'r', 's', '"', ':', '{', '}', '}'});
    r = RunMenu(L"edit " + Q(world) + L" --form World.esp:000812", Line(x) + "-5000\ncell_crossing 2\nunknown_area 3\n/exit\n");
    Bytes sb = ReadBytes(state / L"edit_settings.json");
    CHECK(Has(std::string(sb.begin(), sb.end()), "\"o\":1") && Has(std::string(sb.begin(), sb.end()), "\"cell_crossing\":\"yes\""));
    // A kept yes (a person; a script ignores kept answers) does not say "written" before the next question is answered.
    r = RunPerson(L"edit " + Q(world) + L" --form World.esp:000812", Line(x) + "-5000\n3\n\n/diff\n/exit\n");
    CHECK(r.code == 0 && !Has(r.out, "written (your saved answer") && Has(r.out, "cell_crossing: yes (your saved answer") && Has(r.out, "no changes"));
    skqe::platform::SetReadOnly((state / L"edit_settings.json"), true);
    r = RunMenu(L"edit " + Q(world) + L" --form World.esp:000812", "/prompts reset\n/prompts\n/exit\n");
    if (skqe::platform::ProbeWritable(state / L"edit_settings.json") == 0) SKIP_TEST("this process can write a read-only file (it runs as root), so a read-only settings file cannot be provoked");
    else CHECK(Has(r.out, "not reset") && Has(r.out, "always yes"));
    skqe::platform::SetReadOnly((state / L"edit_settings.json"), false);
    PutEnvW(L"SKQE_DBQ_STATE", old.c_str());
}

// Two plugins overriding the same NPC_ (Skyrim.esm:000900) in a database: /find opens the row's own plugin's copy.
void TestMenuFindRowPlugin() {
    std::filesystem::path skqe = EditExe().parent_path() / kSkqeExe;
    if (!std::filesystem::exists(skqe)) {
        SKIP_TEST("skqe.exe not built beside the tests: /find row test skipped");
        return;
    }
    auto temp = MenuTemp(L"menu_findrow");
    const auto dir = temp / L"Data";
    std::filesystem::create_directories(dir);
    auto npc = [](const char* edid, uint32_t flags) {
        Bytes tes4 = Rec("TES4", 0, 0, Join({Sub("HEDR", Hedr(1.71f, 1, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))}));
        return Join({tes4, Group(Label("NPC_"), 0, Rec("NPC_", 0, 0x00000900, FlagNpc(edid, flags)))});
    };
    WriteBytes(dir / L"C.esp", npc("FromC", 0x1));
    WriteBytes(dir / L"T.esp", npc("FromT", 0x1));
    WriteBytes(temp / L"plugins.txt", Bytes{'*', 'C', '.', 'e', 's', 'p', '\n', '*', 'T', '.', 'e', 's', 'p', '\n'});
    const auto db = temp / L"x.db";
    {
        std::string ignored;
        RunCaptured(L"\"" + skqe.wstring() + L"\" build-db --out " + Q(db) + L" --data " + Q(dir) + L" --load-order " + Q(temp / L"plugins.txt"), &ignored, nullptr, true);
    }
    CHECK(std::filesystem::exists(db));
    const std::wstring old = GetEnvW(L"SKQE_DBQ_STATE") ? GetEnvW(L"SKQE_DBQ_STATE") : L"";
    PutEnvW(L"SKQE_DBQ_STATE", (temp / L"state").wstring().c_str());  // dbq logs its questions there
    // "records in T.esp" (no plugin column: the question's plugin) opens T.esp's copy in a new menu, which reads the
    // next script line (/exit) and comes back.
    MenuRun r = RunMenu(L"edit " + Q(dir / L"C.esp") + L" --form Skyrim.esm:000900 --db " + Q(db), "/find records in T.esp\n1\n/exit\n/exit\n");
    CHECK(r.code == 0 && Has(r.out, "opening Skyrim.esm:000900 in T.esp") && Has(r.out, "NPC_ FromT"));
    // "npcs" (winner holds a plugin name): the winner's copy, T.esp.
    r = RunMenu(L"edit " + Q(dir / L"C.esp") + L" --form Skyrim.esm:000900 --db " + Q(db), "/find npcs\n1\n/exit\n/exit\n");
    CHECK(r.code == 0 && Has(r.out, "NPC_ FromT"));
    // "records in C.esp": this session.
    r = RunMenu(L"edit " + Q(dir / L"C.esp") + L" --form Skyrim.esm:000900 --db " + Q(db), "/find records in C.esp\n1\n/exit\n");
    CHECK(r.code == 0 && !Has(r.out, "opening") && Has(r.out, "NPC_ FromC"));
    PutEnvW(L"SKQE_DBQ_STATE", old.c_str());
}

void RunEditMenu2Tests() {
    TestMoveNothingNotAsked();
    TestMoveRefAsked();
    TestMenuOverwriteFailureKeepsSession();
    TestMenuSaveOntoHeldInput();
    TestMenuScriptStops();
    TestMenuGuardsAndState();
    TestMenuFindRowPlugin();
}
