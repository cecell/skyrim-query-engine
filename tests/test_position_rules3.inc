// Position rules, third round: a record is the same record by its owner file and object ID, so ops that rewrite the
// master list (and with it every stored FormID) don't reset the distance from the input.

// AdjacentPlugin's world with Skyrim.esm and Update.esm as masters: the plugin's own records carry index 2.
Bytes AdjacentTwoMasters() {
    auto land = [](uint32_t id) { return Rec("LAND", 0, id, Sub("DATA", U32Bytes(0))); };
    const uint32_t o = 0x02000000;
    Bytes cells = Join({GridCell(o | 0x841, 0, 0, Join({land(o | 0x850), Rec("REFR", 0, o | 0x842, RefAt(0x00000F00, 100, 100))})),
                        GridCell(o | 0x84A, 1, 0, land(o | 0x84B)), GridCell(o | 0x845, 2, 0, land(o | 0x846))});
    Bytes tes4 = Rec("TES4", 0, 0, Join({Sub("HEDR", Hedr(1.71f, 2, 0x851)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)),
                                         Sub("MAST", Str("Update.esm")), Sub("DATA", Bytes(8, 0))}));
    return Join({tes4, Group(Label("WRLD"), 0, World(o | 0x840, "Adj", cells))});
}

const char* kStep1 = R"({"op":"set","form":"Test.esp:000842","field":"DATA.pos_x","value":5000.0})";
const char* kStep2 = R"({"op":"set","form":"Test.esp:000842","field":"DATA.pos_x","value":9000.0})";

void TestDistanceThroughMasterList() {
    {
        // add-master: the own index goes from 1 to 2.
        Fixture f(AdjacentPlugin());
        CHECK(f.ed->Apply(Op(R"({"op":"add-master","name":"Update.esm","at":"end"})")).ok);
        CHECK(f.ed->Apply(Op(kStep1)).ok);
        OpResult r = f.ed->Apply(Op(kStep2));
        CHECK(!r.ok && r.confirm == "cell_crossing");
    }
    {
        // remove-master: from 2 to 1.
        Fixture f(AdjacentTwoMasters());
        CHECK(f.ed->Apply(Op(R"({"op":"remove-master","name":"Update.esm"})")).ok);
        CHECK(f.ed->Apply(Op(kStep1)).ok);
        OpResult r = f.ed->Apply(Op(kStep2));
        CHECK(!r.ok && r.confirm == "cell_crossing");
    }
    {
        // clean-masters: Update.esm is unused: the same.
        Fixture f(AdjacentTwoMasters());
        CHECK(f.ed->Apply(Op(R"({"op":"clean-masters"})")).ok);
        CHECK(f.ed->Apply(Op(kStep1)).ok);
        OpResult r = f.ed->Apply(Op(kStep2));
        CHECK(!r.ok && r.confirm == "cell_crossing");
    }
    {
        // The coordinator's cheat3 shape: add-master, three one-cell steps, remove-master; the second step asks.
        Fixture f(AdjacentPlugin());
        CHECK(f.ed->Apply(Op(R"({"op":"add-master","name":"Update.esm","at":"end"})")).ok);
        CHECK(f.ed->Apply(Op(kStep1)).ok);
        OpResult r = f.ed->Apply(Op(kStep2));
        CHECK(!r.ok && r.confirm == "cell_crossing");
        CHECK(f.ed->Apply(Op(R"({"op":"remove-master","name":"Update.esm"})")).ok);
    }
    {
        // sort-masters: [Update.esm, Skyrim.esm] -> [Skyrim.esm, Update.esm]; the override of Skyrim.esm's reference
        // 000911 goes from index 1 to 0. In the input it lies at (4200, 100) in 000912 (1, 0); the master has it in
        // (0, 0). One cell west to (0, 0), then one more to (-1, 0): 2 from the input (1 from the master's copy): asked.
        auto temp = TestTemp() / L"skqeedit_sort_masters";
        std::filesystem::create_directories(temp);
        WriteCellMaster(temp);
        WriteBytes(temp / L"Update.esm", Rec("TES4", 1, 0, Join({Sub("HEDR", Hedr(1.71f, 0, 0x800)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))})));
        Bytes tes4 = Rec("TES4", 0, 0, Join({Sub("HEDR", Hedr(1.71f, 2, 0x800)), Sub("MAST", Str("Update.esm")), Sub("DATA", Bytes(8, 0)),
                                             Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))}));
        Bytes in = Join({tes4, Group(Label("WRLD"), 0, World(0x01000D3C, "Tamriel", GridCell(0x01000912, 1, 0, Rec("REFR", 0, 0x01000911, RefAt(0x01000A01, 4200, 100)))))});
        Fixture f(in);
        f.ed->SetDataFolder(temp.wstring());
        const std::string sort = R"({"op":"sort-masters","data":")" + JsonPath(temp) + R"("})";
        OpResult r = f.ed->Apply(Op(sort.c_str()));
        CHECK(r.ok && f.ed->masters().size() == 2 && f.ed->masters()[0] == "Skyrim.esm");
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Skyrim.esm:000911","field":"DATA.pos_x","value":100.0,"confirm":["unknown_area"]})")).ok);
        r = f.ed->Apply(Op(R"({"op":"set","form":"Skyrim.esm:000911","field":"DATA.pos_x","value":-100.0,"confirm":["unknown_area"]})"));
        CHECK(!r.ok && r.confirm == "cell_crossing");
        std::filesystem::remove_all(temp);
    }
}

void RunPositionRule3Tests() { TestDistanceThroughMasterList(); }
