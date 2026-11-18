// Tests of the cleaning ops: undelete-refs, clean-itm, clean. Included by test_edit.cpp.

// A placed reference's body: base, optional extras, position.
Bytes CleanRef(uint32_t base, float x, float y, float z, const Bytes& extra = {}) {
    return Join({Sub("NAME", U32Bytes(base)), extra, Sub("DATA", Floats({x, y, z, 0, 0, 0}))});
}

// An interior cell with its persistent and temporary child groups.
Bytes CleanCell(uint32_t id, const char* edid, const Bytes& persistent, const Bytes& temporary, uint32_t flags = 0) {
    Bytes kids;
    if (!persistent.empty()) kids = Join({kids, Group(id, 8, persistent)});
    if (!temporary.empty()) kids = Join({kids, Group(id, 9, temporary)});
    Bytes cell = Rec("CELL", flags, id, Join({Sub("EDID", Str(edid)), Sub("DATA", Bytes{1, 0})}));
    return kids.empty() ? cell : Join({cell, Group(id, 6, kids)});
}

Bytes CleanTes4(uint32_t flags, std::initializer_list<const char*> masters, const Bytes& extra = {}) {
    Bytes tes4 = Sub("HEDR", Hedr(1.71f, 0, 0x800));
    for (const char* m : masters) tes4 = Join({tes4, Sub("MAST", Str(m)), Sub("DATA", Bytes(8, 0))});
    return Rec("TES4", flags, 0, Join({tes4, extra}));
}

// The HEDR count set to the true count.
Bytes WithTrueCount(const Bytes& file) {
    std::string err;
    auto d = Document::FromMemory(file.data(), file.size(), "x.esp", &err);
    if (!d) return file;
    Bytes out = file;
    uint32_t n = d->CountForHedr();
    // HEDR is the first subrecord of TES4: its count sits at 24 + 6 + 4.
    for (int i = 0; i < 4; ++i) out[34 + i] = static_cast<uint8_t>(n >> (8 * i));
    return out;
}

// Skyrim.esm and Update.esm for the cleaning tests, in their own folder.
//   Skyrim.esm: KYWD 000A01, 000A02; STAT 000B01; interior cells 000C01 (persistent REFR 000C05; temporary REFR
//   000C02, 000C03 with XTEL and an enable parent, 000C04 whose base 000B99 does not exist), 000D01 (REFR 000D02),
//   000E01 (REFR 000E02). Records at form version 40.
//   Update.esm: moves 000C02 (x 10) and deletes 000D02.
std::filesystem::path CleanMasters() {
    auto dir = TestTemp() / L"clean_data";
    std::filesystem::create_directories(dir);
    auto v40 = [](const char* t, uint32_t flags, uint32_t id, const Bytes& body) { return Rec(t, flags, id, body, 40); };
    Bytes xtel = Sub("XTEL", Join({U32Bytes(0x00000C02), Floats({1, 2, 3, 0, 0, 0}), U32Bytes(0)}));
    Bytes xesp = Sub("XESP", Join({U32Bytes(0x00000C02), Bytes{0, 0, 0, 0}}));
    auto cell = [&](uint32_t id, const char* edid, const Bytes& per, const Bytes& tmp) {
        Bytes kids;
        if (!per.empty()) kids = Join({kids, Group(id, 8, per)});
        if (!tmp.empty()) kids = Join({kids, Group(id, 9, tmp)});
        return Join({v40("CELL", 0, id, Join({Sub("EDID", Str(edid)), Sub("DATA", Bytes{1, 0})})), Group(id, 6, kids)});
    };
    Bytes skyrim = Join({CleanTes4(1, {}),
                         Group(Label("KYWD"), 0, Join({v40("KYWD", 0, 0xA01, Join({Sub("EDID", Str("KwA")), Sub("CNAM", Bytes{1, 2, 3, 4})})),
                                                       v40("KYWD", 0, 0xA02, Join({Sub("EDID", Str("KwB")), Sub("CNAM", Bytes{5, 6, 7, 8})}))})),
                         Group(Label("STAT"), 0, v40("STAT", 0, 0xB01, Sub("EDID", Str("Rock")))),
                         Group(Label("CELL"), 0, Group(0, 2, Group(0, 3, Join({
                             cell(0xC01, "CellA", v40("REFR", 0x400, 0xC05, CleanRef(0xB01, 5, 5, 5)),
                                  Join({v40("REFR", 0, 0xC02, CleanRef(0xB01, 1, 2, 3)),
                                        v40("REFR", 0, 0xC03, Join({Sub("NAME", U32Bytes(0xB01)), xtel, xesp, Sub("DATA", Floats({7, 8, 9, 0, 0, 0}))})),
                                        v40("REFR", 0, 0xC04, CleanRef(0xB99, 4, 4, 4))})),
                             cell(0xD01, "CellD", {}, v40("REFR", 0, 0xD02, CleanRef(0xB01, 6, 6, 6))),
                             cell(0xE01, "CellE", {}, v40("REFR", 0, 0xE02, CleanRef(0xB01, 9, 9, 9)))}))))});
    WriteFileBytes(dir / L"Skyrim.esm", WithTrueCount(skyrim));
    Bytes update = Join({CleanTes4(1, {"Skyrim.esm"}),
                         Group(Label("CELL"), 0, Group(0, 2, Group(0, 3, Join({
                             cell(0xC01, "CellA", {}, v40("REFR", 0, 0xC02, CleanRef(0xB01, 10, 2, 3))),
                             cell(0xD01, "CellD", {}, v40("REFR", 0x20, 0xD02, Sub("NAME", U32Bytes(0xB01))))}))))});
    WriteFileBytes(dir / L"Update.esm", WithTrueCount(update));
    return dir;
}

// The dirty plugin (masters Skyrim.esm, Update.esm; INCC 3): KYWD 000A01 identical, 000A02 changed; cell 000C01
// identical with deleted references 000C02, 000C03, 000C04 (base missing), 000C99 (injected), its own 000801, a
// deleted NAVM 000C10 and the persistent 000C05 deleted; cell 000D01 identical with 000D02 deleted; cell 000E01 and
// REFR 000E02 identical. Header flags and extra subrecords as given (an ESM with ONAM).
Bytes CleanDirty(uint32_t tes4Flags = 0, const Bytes& headerExtra = {}) {
    Bytes del = Sub("NAME", U32Bytes(0xB01));
    Bytes kidsC = Join({Rec("REFR", 0x20, 0xC02, del), Rec("REFR", 0x20, 0xC03, del), Rec("REFR", 0x20, 0xC04, Sub("NAME", U32Bytes(0xB99))),
                        Rec("REFR", 0x20, 0xC99, del), Rec("REFR", 0x20, 0x02000801, del), Rec("NAVM", 0x20, 0xC10, {})});
    Bytes cells = Join({CleanCell(0xC01, "CellA", Rec("REFR", 0x420, 0xC05, del), kidsC), CleanCell(0xD01, "CellD", {}, Rec("REFR", 0x20, 0xD02, del)),
                        CleanCell(0xE01, "CellE", {}, Rec("REFR", 0, 0xE02, CleanRef(0xB01, 9, 9, 9)))});
    Bytes file = Join({CleanTes4(tes4Flags, {"Skyrim.esm", "Update.esm"}, Join({headerExtra, Sub("INTV", U32Bytes(1)), Sub("INCC", U32Bytes(3))})),
                       Group(Label("KYWD"), 0, Join({Rec("KYWD", 0, 0xA01, Join({Sub("EDID", Str("KwA")), Sub("CNAM", Bytes{1, 2, 3, 4})})),
                                                     Rec("KYWD", 0, 0xA02, Join({Sub("EDID", Str("KwB")), Sub("CNAM", Bytes{9, 9, 9, 9})}))})),
                       Group(Label("CELL"), 0, Group(0, 2, Group(0, 3, cells)))});
    return WithTrueCount(file);
}

std::string CleanOp(const char* op, const std::filesystem::path& data) {
    return std::string(R"({"op":")") + op + R"(","data":")" + JsonPath(data) + R"("})";
}

std::set<std::string> ChangedForms(const OpResult& r, const char* what) {
    std::set<std::string> out;
    for (const auto& c : r.changes)
        if (c.what == what) out.insert(c.form);
    return out;
}

// A record's subrecord signatures, in order.
std::string CleanSigsOf(const Bytes& file, uint32_t id) {
    std::string err;
    auto d = Document::FromMemory(file.data(), file.size(), "Test.esp", &err);
    if (!d) return "?";
    const auto* paths = d->Find(id);
    if (!paths || paths->empty()) return "absent";
    Bytes scratch;
    const uint8_t* body;
    size_t size;
    if (!Document::PlainBody(*d->At((*paths)[0]), &scratch, &body, &size)) return "?";
    std::string s;
    for (const SubView& sv : ParseBody(body, size).subs) s += (s.empty() ? "" : " ") + SigText(sv.sig);
    return s;
}

const Node* NodeOf(const Document& d, uint32_t id) {
    const auto* paths = d.Find(id);
    return paths && !paths->empty() ? d.At((*paths)[0]) : nullptr;
}

float ZOf(const Bytes& file, uint32_t id) {
    Bytes data = BytesOf(file, id, "DATA");
    if (data.size() < 12) return 12345.0f;
    float z;
    std::memcpy(&z, data.data() + 8, 4);
    return z;
}
float XOf(const Bytes& file, uint32_t id) {
    Bytes data = BytesOf(file, id, "DATA");
    if (data.size() < 4) return 12345.0f;
    float x;
    std::memcpy(&x, data.data(), 4);
    return x;
}

// The forms skqe's ITM detection lists for a plugin file, with the masters in `data`.
std::set<uint32_t> DetectedItms(const Bytes& file, const std::filesystem::path& data, const wchar_t* name = L"Test.esp") {
    auto dir = TestTemp() / L"clean_detect";
    std::filesystem::create_directories(dir);
    WriteFileBytes(dir / name, file);
    SetItmMastersFolder(data.wstring());
    ItmResult r = FindItms((dir / name).wstring(), g_catalog);
    SetItmMastersFolder(L"");
    std::set<uint32_t> out;
    for (const auto& i : r.itms) out.insert(i.formId);
    return out;
}

void TestCleanRefusals() {
    auto data = CleanMasters();
    Bytes in = CleanDirty();
    for (const char* op : {"undelete-refs", "clean-itm", "clean"}) {
        Fixture f(in);
        // No data folder: refused.
        std::string noData = std::string(R"({"op":")") + op + R"("})";
        OpResult r = f.ed->Apply(Op(noData.c_str()));
        CHECK(!r.ok && r.code == "needs_data");
        // A master missing from the data folder: refused, naming it.
        auto partial = TestTemp() / L"clean_partial";
        std::filesystem::create_directories(partial);
        std::filesystem::copy_file(data / L"Skyrim.esm", partial / L"Skyrim.esm", std::filesystem::copy_options::overwrite_existing);
        r = f.ed->Apply(Op(CleanOp(op, partial).c_str()));
        CHECK(!r.ok && r.code == "master_missing" && r.message.find("Update.esm") != std::string::npos);
        CHECK(Same(f.Out(), in));
    }
}

void TestCleanItm() {
    auto data = CleanMasters();
    Bytes in = CleanDirty();
    std::set<uint32_t> listed = DetectedItms(in, data);
    // The detection lists the identical keyword, the identical cell 000E01 and its reference; never a cell that
    // keeps a child, nor the changed keyword.
    CHECK(listed == std::set<uint32_t>({0xA01, 0xE01, 0xE02}));
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(CleanOp("clean-itm", data).c_str()));
    CHECK(r.ok);
    // Exactly what the detection lists goes, nothing else.
    CHECK(ChangedForms(r, "remove-itm") == std::set<std::string>({"Skyrim.esm:000A01", "Skyrim.esm:000E01", "Skyrim.esm:000E02"}));
    CHECK(r.counts["itm_removed"] == 3);
    Bytes out = f.Out();
    CHECK(CleanSigsOf(out, 0xA01) == "absent" && CleanSigsOf(out, 0xE01) == "absent" && CleanSigsOf(out, 0xE02) == "absent");
    CHECK(BytesOf(out, 0xA02, "CNAM") == Bytes({9, 9, 9, 9}));
    CHECK(CleanSigsOf(out, 0xC01) == "EDID DATA" && CleanSigsOf(out, 0xD01) == "EDID DATA");
    CHECK(HedrCountTrue(out));
    CHECK(Tes4Sub(out, "INCC") == U32Bytes(2));  // one interior cell fewer
    {
        // The emptied cell left no group behind: the sub-block keeps the two other cells and their child groups.
        std::string err;
        auto d = Document::FromMemory(out.data(), out.size(), "Test.esp", &err);
        CHECK(d && !d->Find(0xE01));
        const auto* paths = d ? d->Find(0xC01) : nullptr;
        if (paths && !paths->empty()) {
            std::vector<const Node*> chain;
            d->At((*paths)[0], &chain);
            CHECK(chain[chain.size() - 2]->children.size() == 4);
        }
    }
    // The deleted references are untouched by clean-itm.
    CHECK(CleanSigsOf(out, 0xC02) == "NAME" && (NodeOf(*f.doc, 0xC02)->flags() & 0x20));
    // The result is clean: nothing more to remove, the bytes stay.
    CHECK(DetectedItms(out, data).empty());
    Fixture g(out);
    r = g.ed->Apply(Op(CleanOp("clean-itm", data).c_str()));
    CHECK(r.ok && ChangedForms(r, "remove-itm").empty() && Same(g.Out(), out));
}

void TestUndeleteRefs() {
    auto data = CleanMasters();
    Bytes in = CleanDirty();
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(CleanOp("undelete-refs", data).c_str()));
    CHECK(r.ok);
    CHECK(ChangedForms(r, "undelete-ref") ==
          std::set<std::string>({"Skyrim.esm:000C02", "Skyrim.esm:000C03", "Skyrim.esm:000C05", "Skyrim.esm:000D02"}));
    CHECK(r.counts["udr_undeleted"] == 4 && r.counts["udr_skipped"] == 3 && r.counts["deleted_navm"] == 1);
    CHECK(r.counts["udr_base_STAT"] == 4);
    auto skippedFor = [&](const char* form, const char* why) {
        for (const auto& s : r.skipped)
            if (s.find(form) == 0 && s.find(why) != std::string::npos) return true;
        return false;
    };
    CHECK(skippedFor("Skyrim.esm:000C04", "does not exist"));
    CHECK(skippedFor("Skyrim.esm:000C99", "injected"));
    CHECK(skippedFor("Test.esp:000801", "own reference"));
    CHECK(skippedFor("Skyrim.esm:000C10", "navmesh"));
    Bytes out = f.Out();
    const Node* c02 = NodeOf(*f.doc, 0xC02);
    // The latest master version (Update.esm moved it), initially disabled, sunk, the player as enable parent.
    CHECK(c02 && c02->flags() == 0x800 && c02->formVersion() == 40);
    CHECK(c02 && c02->U32At(16) == 0xABCD1234 && c02->U16At(22) == 0x77);  // its version-control bytes stay
    CHECK(CleanSigsOf(out, 0xC02) == "NAME XESP DATA");
    CHECK(XOf(out, 0xC02) == 10.0f && ZOf(out, 0xC02) == -30000.0f);
    CHECK(BytesOf(out, 0xC02, "XESP") == Join({U32Bytes(0x00000014), Bytes{1, 0, 0, 0}}));
    // A door's teleport goes, its own enable parent is replaced.
    CHECK(CleanSigsOf(out, 0xC03) == "NAME XESP DATA");
    CHECK(BytesOf(out, 0xC03, "XESP") == Join({U32Bytes(0x00000014), Bytes{1, 0, 0, 0}}));
    CHECK(XOf(out, 0xC03) == 7.0f && ZOf(out, 0xC03) == -30000.0f);
    bool warned = false;
    for (const auto& w : r.warnings) warned = warned || w.find("Skyrim.esm:000C03") != std::string::npos;
    CHECK(warned);
    // Persistent: its position stays.
    const Node* c05 = NodeOf(*f.doc, 0xC05);
    CHECK(c05 && c05->flags() == 0xC00 && ZOf(out, 0xC05) == 5.0f);
    // Deleted in Update.esm as well: Skyrim.esm's version.
    CHECK(XOf(out, 0xD02) == 6.0f && ZOf(out, 0xD02) == -30000.0f);
    // The skipped ones and the navmesh stay as they were.
    CHECK(NodeOf(*f.doc, 0xC04)->flags() == 0x20 && NodeOf(*f.doc, 0xC99)->flags() == 0x20 && NodeOf(*f.doc, 0x02000801)->flags() == 0x20);
    CHECK(NodeOf(*f.doc, 0xC10)->flags() == 0x20);
    CHECK(HedrCountTrue(out));
    // Nothing deleted is left to undelete that can be: the second run changes nothing.
    Fixture g(out);
    r = g.ed->Apply(Op(CleanOp("undelete-refs", data).c_str()));
    CHECK(r.ok && ChangedForms(r, "undelete-ref").empty() && Same(g.Out(), out));
}

void TestCleanCombined() {
    auto data = CleanMasters();
    Bytes in = CleanDirty();
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(CleanOp("clean", data).c_str()));
    CHECK(r.ok);
    CHECK(ChangedForms(r, "undelete-ref").size() == 4);
    CHECK(ChangedForms(r, "remove-itm") == std::set<std::string>({"Skyrim.esm:000A01", "Skyrim.esm:000E01", "Skyrim.esm:000E02"}));
    Bytes out = f.Out();
    // The cells that hold an undeleted reference stay (undelete first, then the ITM pass).
    CHECK(CleanSigsOf(out, 0xD01) == "EDID DATA" && CleanSigsOf(out, 0xC01) == "EDID DATA");
    // The same as the two ops one after the other.
    Fixture g(in);
    CHECK(g.ed->Apply(Op(CleanOp("undelete-refs", data).c_str())).ok);
    CHECK(g.ed->Apply(Op(CleanOp("clean-itm", data).c_str())).ok);
    CHECK(Same(g.Out(), out));
    // An undeleted reference is not ITM afterwards; cleaning the result again changes nothing.
    CHECK(DetectedItms(out, data).empty());
    Fixture h(out);
    r = h.ed->Apply(Op(CleanOp("clean", data).c_str()));
    CHECK(r.ok && ChangedForms(r, "undelete-ref").empty() && ChangedForms(r, "remove-itm").empty() && Same(h.Out(), out));
    // The header facts that changed are reported.
    bool count = false, incc = false;
    Fixture k(in);
    r = k.ed->Apply(Op(CleanOp("clean", data).c_str()));
    for (const auto& c : r.changes) {
        if (c.what == "header" && c.field == "HEDR.count") count = true;
        if (c.what == "header" && c.field == "INCC") incc = c.before == "3" && c.after == "2";
    }
    CHECK(count && incc);
}

void TestCleanOnam() {
    // An ESM with ONAM: the deleted temporary 000C02 (listed: accepted) and the ITM temporary 000E02 (listed).
    auto data = CleanMasters();
    Bytes in = CleanDirty(1, Sub("ONAM", Ids({0x00000C02, 0x00000E02})));
    Fixture f(in, "Test.esm");
    OpResult r = f.ed->Apply(Op(CleanOp("clean", data).c_str()));
    CHECK(r.ok);
    Bytes out = f.Out();
    // 000E02 left with its record; the undeleted temporary references belong, so 000C02 stays, 000C03 and 000D02
    // come in at their sorted places; the persistent 000C05 does not belong.
    CHECK(Tes4Sub(out, "ONAM") == Ids({0x00000C02, 0x00000C03, 0x00000D02}));
}

void TestCleanCli() {
    auto data = CleanMasters();
    auto dir = TestTemp() / L"clean_cli";
    std::filesystem::create_directories(dir);
    WriteFileBytes(dir / L"Dirty.esp", CleanDirty());
    std::wstring in = L"\"" + (dir / L"Dirty.esp").wstring() + L"\"";
    std::wstring d = L" --data \"" + data.wstring() + L"\"";
    // Dry run: nothing written.
    CHECK(RunTool(L"clean " + in + d + L" --dry-run") == 0);
    CHECK(RunTool(L"undelete-refs " + in + d + L" --dry-run") == 0);
    CHECK(RunTool(L"clean-itm " + in + d + L" --dry-run") == 0);
    CHECK(!std::filesystem::exists(dir / L"Clean.esp"));
    // Without --data: refused, nothing written.
    CHECK(RunTool(L"clean " + in + L" --out \"" + (dir / L"Clean.esp").wstring() + L"\"") == 1);
    CHECK(!std::filesystem::exists(dir / L"Clean.esp"));
    CHECK(RunTool(L"clean " + in + d + L" --out \"" + (dir / L"Clean.esp").wstring() + L"\"") == 0);
    CHECK(std::filesystem::exists(dir / L"Clean.esp"));
    Fixture f(CleanDirty(), "Dirty.esp");
    CHECK(f.ed->Apply(Op(CleanOp("clean", data).c_str())).ok);
    CHECK(Same(ReadBytes(dir / L"Clean.esp"), f.Out()));
}

void RunCleanTests() {
    TestCleanRefusals();
    TestCleanItm();
    TestUndeleteRefs();
    TestCleanCombined();
    TestCleanOnam();
    TestCleanCli();
}
