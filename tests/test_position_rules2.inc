// Position rules, second round: the input copy is found through the session's FormID changes; only cells a re-home
// copied are removed again; a grid two cells claim is refused.

// The stored FormID of the first record of a type in a file (0: none).
uint32_t FirstOfType(const Bytes& file, const char* type) {
    std::string err;
    auto d = Document::FromMemory(file.data(), file.size(), "Test.esp", &err);
    if (!d) return 0;
    uint32_t found = 0;
    std::function<void(const Node&)> walk = [&](const Node& n) {
        for (const auto& c : n.children) {
            if (found) return;
            if (c->isGroup) walk(*c);
            else if (SigText(c->sig()) == type) found = c->formId();
        }
    };
    walk(d->root());
    return found;
}

std::string FormText(uint32_t stored) {
    char b[32];
    snprintf(b, sizeof b, "Test.esp:%06X", stored & 0xFFFFFF);
    return b;
}

void TestDistanceThroughRenumbering() {
    auto setX = [](const std::string& form, const char* x) {
        return std::string(R"({"op":"set","form":")") + form + R"(","field":"DATA.pos_x","value":)" + x + "}";
    };
    {
        // change-formid, then one cell and one more: 2 cells from the input: asked.
        Fixture f(AdjacentPlugin());
        CHECK(f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000842","objectId":"000900"})")).ok);
        CHECK(f.ed->Apply(Op(setX("Test.esp:000900", "5000.0").c_str())).ok);
        OpResult r = f.ed->Apply(Op(setX("Test.esp:000900", "9000.0").c_str()));
        CHECK(!r.ok && r.confirm == "cell_crossing" && Has(r.message, "2 cells away"));
        // Undo of the change-formid goes back to the input's ID; the rule still counts from the input.
        CHECK(f.ed->Undo() && f.ed->Undo());
        r = f.ed->Apply(Op(setX("Test.esp:000842", "9000.0").c_str()));
        CHECK(!r.ok && r.confirm == "cell_crossing");
    }
    {
        // renumber: the same.
        Fixture f(AdjacentPlugin());
        CHECK(f.ed->Apply(Op(R"({"op":"renumber","start":"000A00"})")).ok);
        const std::string ref = FormText(FirstOfType(f.Out(), "REFR"));
        CHECK(ref != "Test.esp:000842");
        CHECK(f.ed->Apply(Op(setX(ref, "5000.0").c_str())).ok);
        OpResult r = f.ed->Apply(Op(setX(ref, "9000.0").c_str()));
        CHECK(!r.ok && r.confirm == "cell_crossing");
    }
}

void TestUserCellCopyKept() {
    // The user copies the master's cell 000912 on purpose; a re-home into it and back leaves it.
    auto temp = TestTemp() / L"skqeedit_user_cell";
    std::filesystem::create_directories(temp);
    WriteCellMaster(temp);
    const Bytes ov = WorldPlugin(World(0x00000D3C, "Tamriel", GridCell(0x00000910, 0, 0, Rec("REFR", 0, 0x00000911, RefAt(0x00000A01, 100, 100)))));
    Fixture f(ov);
    f.ed->SetDataFolder(temp.wstring());
    const std::string copy = R"({"op":"copy-as-override","from":")" + JsonPath(temp / L"Skyrim.esm") + R"(","form":"Skyrim.esm:000912"})";
    CHECK(f.ed->Apply(Op(copy.c_str())).ok);
    CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Skyrim.esm:000911","field":"DATA.pos_x","value":4200.0,"confirm":["unknown_area"]})")).ok);
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Skyrim.esm:000911","field":"DATA.pos_x","value":100.0,"confirm":["unknown_area"]})"));
    CHECK(r.ok && !HasChange(r, "re-home", "emptied cell copy removed"));
    CHECK(!SubsOf(f.Out(), 0x00000912).empty());
    std::filesystem::remove_all(temp);
}

void TestGridClaimedTwice() {
    {
        // Own world: 00084A at (1, 0), and 000843 whose XCLC was forced to (1, 0) too (it sits in the same block):
        // a move to (1, 0) can't tell which cell is there: cell_conflict.
        auto land = [](uint32_t id) { return Rec("LAND", 0, id, Sub("DATA", U32Bytes(0))); };
        Bytes forced = Group(Packed(1, 1, 5), 4, Group(Packed(1, 1, 3), 5, Rec("CELL", 0, 0x01000843, Join({Sub("DATA", Bytes{0, 0}), Sub("XCLC", Xclc(1, 0))}))));
        Bytes cells = Join({GridCell(0x01000841, 0, 0, Join({land(0x01000850), Rec("REFR", 0, 0x01000842, RefAt(0x00000F00, 100, 100))})),
                            GridCell(0x0100084A, 1, 0, land(0x0100084B)), forced});
        Fixture f(Join({Tes4WithSkyrim(), Group(Label("WRLD"), 0, World(0x01000840, "Adj", cells))}));
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000842","field":"DATA.pos_x","value":5000.0})"));
        CHECK(!r.ok && r.code == "cell_conflict" && Has(r.message, "both have XCLC (1, 0)"));
    }
    {
        // A master's cell 000912 (1, 0) overridden here with its XCLC forced to (2, 0): a move to (1, 0) is refused,
        // not copied again (already_here) or put into the wrong cell.
        auto temp = TestTemp() / L"skqeedit_forced_xclc";
        std::filesystem::create_directories(temp);
        WriteCellMaster(temp);
        Bytes moved = Group(Packed(1, 0, 5), 4, Group(Packed(1, 0, 3), 5, Rec("CELL", 0, 0x00000912, Join({Sub("DATA", Bytes{0, 0}), Sub("XCLC", Xclc(2, 0))}))));
        const Bytes ov = WorldPlugin(World(0x00000D3C, "Tamriel", Join({GridCell(0x00000910, 0, 0, Rec("REFR", 0, 0x00000911, RefAt(0x00000A01, 100, 100))), moved})));
        Fixture f(ov);
        f.ed->SetDataFolder(temp.wstring());
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Skyrim.esm:000911","field":"DATA.pos_x","value":4200.0,"confirm":["unknown_area"]})"));
        CHECK(!r.ok && r.code == "cell_conflict" && Has(r.message, "Skyrim.esm:000912") && Has(r.message, "XCLC (2, 0)"));
        std::filesystem::remove_all(temp);
    }
}

void RunPositionRule2Tests() {
    TestDistanceThroughRenumbering();
    TestUserCellCopyKept();
    TestGridClaimedTwice();
}
