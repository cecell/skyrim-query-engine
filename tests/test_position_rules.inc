// Position rules and the save guard, through ops and the CLI: map documents and reports are guarded; a re-home needs
// its destination cell (needs_data / no_cell); cell copies a re-home leaves empty go again; the distance counts from
// the input; far positions don't overflow; a re-home's changes are marked as such.

bool HasChange(const OpResult& r, const char* what, const char* field = nullptr) {
    for (const Change& c : r.changes)
        if (c.what == what && (!field || c.field.find(field) != std::string::npos)) return true;
    return false;
}

void TestGuardEveryFile() {
    auto temp = MenuTemp(L"guard_files");
    std::filesystem::create_directories(temp / L"Game" / L"Data");
    WriteBytes(temp / L"Game" / L"SkyrimSE.exe", Bytes{0});
    const auto data = temp / L"Game" / L"Data";
    // The map document of a renumbering, named into the Data folder: refused, nothing written there.
    const auto in = temp / L"Test.esp";
    WriteBytes(in, MapTarget());
    int code = RunTool(L"renumber " + Q(in) + L" --start 000A00 --out " + Q(temp / L"Out.esp") + L" --map-doc " + Q(data / L"map.json"));
    CHECK(code != 0 && !std::filesystem::exists(data / L"map.json") && !std::filesystem::exists(data / L"map.csv"));
    // Reports: check, roundtrip and mastercheck --csv, and placement-proof's output.
    CHECK(RunTool(L"check " + Q(in) + L" --csv " + Q(data / L"c.csv")) == 2 && !std::filesystem::exists(data / L"c.csv"));
    CHECK(RunTool(L"roundtrip " + Q(in) + L" --csv " + Q(data / L"r.csv")) == 2 && !std::filesystem::exists(data / L"r.csv"));
    CHECK(RunTool(L"mastercheck " + Q(in) + L" --csv " + Q(data / L"m.csv")) == 2 && !std::filesystem::exists(data / L"m.csv"));
    CHECK(RunTool(L"roundtrip " + Q(in) + L" --csv " + Q(temp / L"Game" / L"r.csv")) == 2 && !std::filesystem::exists(temp / L"Game" / L"r.csv"));
    // Outside the game's folders: written.
    CHECK(RunTool(L"roundtrip " + Q(in) + L" --csv " + Q(temp / L"r.csv")) == 0 && std::filesystem::exists(temp / L"r.csv"));
}

void TestRehomeNeedsItsCell() {
    // The master's world: cells (0,0) 000910 (with the reference 000911, overridden here) and (1,0) 000912, which this
    // plugin lacks. Without the masters' files the adjoining move can't be re-homed: needs_data, nothing written.
    auto temp = TestTemp() / L"skqeedit_rehome_cell";
    std::filesystem::create_directories(temp);
    WriteCellMaster(temp);
    const Bytes ov = WorldPlugin(World(0x00000D3C, "Tamriel", GridCell(0x00000910, 0, 0, Rec("REFR", 0, 0x00000911, RefAt(0x00000A01, 100, 100)))));
    const char* toEast = R"({"op":"set","form":"Skyrim.esm:000911","field":"DATA.pos_x","value":4200.0,"confirm":["unknown_area"]})";
    {
        Fixture f(ov);
        OpResult r = f.ed->Apply(Op(toEast));
        CHECK(!r.ok && r.code == "needs_data");
        CHECK(Same(f.Out(), ov));
        // force: written, outside its cell, with a warning.
        r = f.ed->Apply(Op(R"({"op":"set","form":"Skyrim.esm:000911","field":"DATA.pos_x","value":4200.0,"force":true})"));
        CHECK(r.ok && HasWarning(r, "outside its cell"));
    }
    {
        // With them: re-homed into a copy of 000912; the change list marks the re-home.
        Fixture f(ov);
        f.ed->SetDataFolder(temp.wstring());
        OpResult r = f.ed->Apply(Op(toEast));
        CHECK(r.ok && HasChange(r, "re-home", "cell") && !HasChange(r, "move-ref") && !HasChange(r, "copy-as-override"));
        CHECK(HasChange(r, "set", "DATA.pos_x"));
        // Back again: the copy of 000912 it left is empty and as the master has it: it goes. 000910 (in the input) stays.
        r = f.ed->Apply(Op(R"({"op":"set","form":"Skyrim.esm:000911","field":"DATA.pos_x","value":100.0,"confirm":["unknown_area"]})"));
        CHECK(r.ok && HasChange(r, "re-home", "emptied cell copy removed"));
        const Bytes out = f.Out();
        CHECK(SubsOf(out, 0x00000912).empty());
        CHECK(!SubsOf(out, 0x00000910).empty());
        CHECK(!GroupsOf(out, 0x00000911).empty() && GroupsOf(out, 0x00000911)[0] == std::make_pair(9u, 0x00000910u));
    }
    {
        // No cell at all there (masters read): no_cell.
        Fixture f(ov);
        f.ed->SetDataFolder(temp.wstring());
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Skyrim.esm:000911","field":"DATA.pos_y","value":-100.0,"confirm":["unknown_area"]})"));
        CHECK(!r.ok && r.code == "no_cell");
    }
    std::filesystem::remove_all(temp);
}

void TestDistanceFromInput() {
    // AdjacentPlugin: (0,0) -> (1,0) is one cell; then (2,0) is one more, but 2 from the input: asked. Back to (1,1),
    // one cell from the input: not asked.
    Fixture f(AdjacentPlugin());
    CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000842","field":"DATA.pos_x","value":5000.0})")).ok);
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000842","field":"DATA.pos_x","value":9000.0})"));
    CHECK(!r.ok && r.confirm == "cell_crossing" && Has(r.message, "2 cells away"));
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000842","field":"DATA","value":{"pos_x":5000.0,"pos_y":5000.0}})"));
    CHECK(r.ok && r.confirm.empty());
}

void TestFarPosition() {
    // 2^43 units: far outside any grid; the grid does not wrap to a negative number.
    Fixture f(AdjacentPlugin());
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000842","field":"DATA.pos_x","value":8796093022208.0})"));
    CHECK(!r.ok && r.confirm == "cell_crossing" && Has(r.message, "far outside") && !Has(r.message, "-2147483648"));
}

void RunPositionRuleTests() {
    TestGuardEveryFile();
    TestRehomeNeedsItsCell();
    TestDistanceFromInput();
    TestFarPosition();
}
