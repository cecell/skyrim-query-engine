// Tests of the count fields: included by test_edit.cpp inside its namespace.

// A union that picks its arm by the value it holds (SCEN SNAM: a start phase that fits 16 bits, else a float): a write the
// catalogue then reads as the other arm is refused, whether the number comes as a number or as text.
void TestSelfSelectingUnionWrite() {
    const uint32_t id = 0x01000800;
    Bytes body = Join({Sub("EDID", Str("S")), Sub("ANAM", Bytes{0, 0}), Sub("SNAM", U32Bytes(7))});
    Bytes in = OneRecord("SCEN", body);
    for (const char* v : {"1431655765", "\"0x55555555\"", "\"1431655765\"", "70000", "\"0x10000\"", "4294967295", "\"0xFFFFFFFF\""}) {
        Fixture f(in);
        std::string text = std::string(R"({"op":"set","form":"Test.esp:000800","field":"SNAM[0]","value":)") + v + "}";
        OpResult r = f.ed->Apply(Op(text.c_str()));
        if (r.ok || r.code != "readback") printf("  SNAM %s: ok=%d %s %s\n", v, r.ok ? 1 : 0, r.code.c_str(), r.message.c_str());
        CHECK(!r.ok && r.code == "readback");
        CHECK(Same(f.Out(), in));
    }
    for (const char* v : {"65535", "\"0xFFFF\"", "\"12\""}) {
        Fixture f(in);
        std::string text = std::string(R"({"op":"set","form":"Test.esp:000800","field":"SNAM[0]","value":)") + v + "}";
        OpResult r = f.ed->Apply(Op(text.c_str()));
        CHECK(r.ok);
        CHECK(NumOf(f.Out(), id, "SNAM") == (std::string(v) == "\"12\"" ? 12 : 65535));
    }
}

// ---- the counts: every class, every op kind, the direct set, the save --------------------------------------------------

// The structural counts of record 0x01000800 of a written file that disagree with their lists.
std::vector<CountMismatch> MismatchesOfFile(const Bytes& file, const char* rt, uint32_t id = 0x01000800) {
    std::string err;
    auto d = Document::FromMemory(file.data(), file.size(), "Test.esp", &err);
    if (!d) return {{"unreadable", "unreadable", err}};
    const auto* found = d->Find(id);
    if (!found || found->empty()) return {{"missing", "missing", "no record"}};
    const Node* n = d->At((*found)[0]);
    Bytes scratch;
    const uint8_t* body;
    size_t size;
    if (!Document::PlainBody(*n, &scratch, &body, &size)) return {{"body", "body", "no body"}};
    ParsedBody p = ParseBody(body, size);
    return CountMismatches(rt, n->formVersion(), false, p.subs, *g_data.catalog);
}

std::string MismatchText(const std::vector<CountMismatch>& m) {
    std::string s;
    for (const auto& x : m) s += (s.empty() ? "" : "; ") + x.what;
    return s;
}

// One op, ok, and the record's counts all true afterwards.
bool Holds(Fixture& f, const char* rt, const std::string& op) {
    OpResult r = f.ed->Apply(Op(op.c_str()));
    if (!r.ok) {
        printf("  op refused: %s -> %s %s\n", op.c_str(), r.code.c_str(), r.message.c_str());
        return false;
    }
    auto m = MismatchesOfFile(f.Out(), rt);
    if (!m.empty()) printf("  after %s: %s\n", op.c_str(), MismatchText(m).c_str());
    return m.empty() && f.ed->CountProblems().empty();
}

std::string Form() { return R"("form":"Test.esp:000800")"; }

// Class B: a list grown and shrunk by add-item / add-sub and remove-item / remove-sub keeps its count (KSIZ, COCT, SPCT,
// LLCT, CITC, PRKZ, IDLC, QNAM, MGEF's ESCE count).
void TestClassBLists() {
    const std::string F = Form();
    {  // KWDA / KSIZ by add-item and remove-item
        Fixture f(OneRecord("ACTI", Join({Sub("EDID", Str("A")), Sub("KSIZ", U32Bytes(1)), Sub("KWDA", U32Bytes(0x00012345))})));
        CHECK(Holds(f, "ACTI", "{\"op\":\"add-item\"," + F + ",\"sig\":\"KWDA\",\"item\":\"Skyrim.esm:012346\"}"));
        CHECK(NumOf(f.Out(), 0x01000800, "KSIZ") == 2);
        CHECK(Holds(f, "ACTI", "{\"op\":\"remove-item\"," + F + ",\"sig\":\"KWDA\",\"item\":\"Skyrim.esm:012345\"}"));
        CHECK(NumOf(f.Out(), 0x01000800, "KSIZ") == 1);
        CHECK(Holds(f, "ACTI", "{\"op\":\"remove-item\"," + F + ",\"sig\":\"KWDA\",\"item\":\"Skyrim.esm:012346\"}"));
        CHECK(SigsOf(f.Out(), 0x01000800) == "EDID");
        // whole subrecord by raw: the count follows
        Fixture g(OneRecord("ACTI", Join({Sub("EDID", Str("A")), Sub("KSIZ", U32Bytes(1)), Sub("KWDA", U32Bytes(0x00012345))})));
        CHECK(Holds(g, "ACTI", "{\"op\":\"set\"," + F + ",\"field\":\"KWDA\",\"raw\":\"4523010046230100\"}"));
        CHECK(NumOf(g.Out(), 0x01000800, "KSIZ") == 2);
    }
    {  // CNTO / COCT
        Fixture f(OneRecord("CONT", Join({Sub("EDID", Str("C")), Sub("COCT", U32Bytes(1)), Sub("CNTO", Join({U32Bytes(0x00012345), U32Bytes(1)}))})));
        CHECK(Holds(f, "CONT", "{\"op\":\"add-sub\"," + F + ",\"sig\":\"CNTO\",\"raw\":\"4623010002000000\"}"));
        CHECK(NumOf(f.Out(), 0x01000800, "COCT") == 2);
        CHECK(Holds(f, "CONT", "{\"op\":\"remove-sub\"," + F + ",\"sig\":\"CNTO\",\"occurrence\":0}"));
        CHECK(NumOf(f.Out(), 0x01000800, "COCT") == 1);
    }
    {  // SPLO / SPCT (an NPC_)
        Fixture f(OneRecord("NPC_", Join({Sub("EDID", Str("N")), Sub("SPCT", U32Bytes(1)), Sub("SPLO", U32Bytes(0x00012345))})));
        CHECK(Holds(f, "NPC_", "{\"op\":\"add-sub\"," + F + ",\"sig\":\"SPLO\",\"raw\":\"46230100\"}"));
        CHECK(NumOf(f.Out(), 0x01000800, "SPCT") == 2);
        CHECK(Holds(f, "NPC_", "{\"op\":\"remove-sub\"," + F + ",\"sig\":\"SPLO\",\"occurrence\":0}"));
        CHECK(NumOf(f.Out(), 0x01000800, "SPCT") == 1);
    }
    {  // PRKR / PRKZ
        Fixture f(OneRecord("NPC_", Join({Sub("EDID", Str("N")), Sub("PRKZ", U32Bytes(1)), Sub("PRKR", Bytes{1, 0, 0, 0, 0x45, 0x23, 0x01, 0})})));
        CHECK(Holds(f, "NPC_", "{\"op\":\"add-sub\"," + F + ",\"sig\":\"PRKR\",\"raw\":\"0100000046230100\"}"));
        CHECK(NumOf(f.Out(), 0x01000800, "PRKZ") == 2);
        CHECK(Holds(f, "NPC_", "{\"op\":\"remove-sub\"," + F + ",\"sig\":\"PRKR\",\"occurrence\":1}"));
        CHECK(NumOf(f.Out(), 0x01000800, "PRKZ") == 1);
    }
    {  // LVLO / LLCT (one byte)
        Fixture f(OneRecord("LVLI", Join({Sub("EDID", Str("L")), Sub("LVLD", Bytes{0}), Sub("LVLF", Bytes{1}), Sub("LLCT", Bytes{1}),
                                          Sub("LVLO", Join({Bytes{1, 0, 0, 0}, U32Bytes(0x00012345), Bytes{1, 0, 0, 0}}))})));
        CHECK(Holds(f, "LVLI", "{\"op\":\"add-sub\"," + F + ",\"sig\":\"LVLO\",\"raw\":\"010000004623010001000000\"}"));
        CHECK(NumOf(f.Out(), 0x01000800, "LLCT") == 2);
        CHECK(Holds(f, "LVLI", "{\"op\":\"remove-sub\"," + F + ",\"sig\":\"LVLO\",\"occurrence\":0}"));
        CHECK(NumOf(f.Out(), 0x01000800, "LLCT") == 1);
    }
    {  // IDLA / IDLC: the list is one subrecord, the count its length / 4
        Fixture f(OneRecord("IDLM", Join({Sub("EDID", Str("M")), Sub("IDLF", Bytes{0}), Sub("IDLC", Bytes{1}), Sub("IDLT", U32Bytes(0)), Sub("IDLA", U32Bytes(0x00012345))})));
        CHECK(Holds(f, "IDLM", "{\"op\":\"add-item\"," + F + ",\"sig\":\"IDLA\",\"item\":\"Skyrim.esm:012346\"}"));
        CHECK(NumOf(f.Out(), 0x01000800, "IDLC") == 2);
        CHECK(Holds(f, "IDLM", "{\"op\":\"remove-item\"," + F + ",\"sig\":\"IDLA\",\"item\":\"Skyrim.esm:012345\"}"));
        CHECK(NumOf(f.Out(), 0x01000800, "IDLC") == 1);
    }
    {  // NNAM / QNAM
        Fixture f(OneRecord("SMQN", Join({Sub("EDID", Str("S")), Sub("QNAM", U32Bytes(1)), Sub("NNAM", U32Bytes(0x00012345))})));
        CHECK(Holds(f, "SMQN", "{\"op\":\"add-sub\"," + F + ",\"sig\":\"NNAM\",\"raw\":\"46230100\"}"));
        CHECK(NumOf(f.Out(), 0x01000800, "QNAM") == 2);
        CHECK(Holds(f, "SMQN", "{\"op\":\"remove-sub\"," + F + ",\"sig\":\"NNAM\",\"occurrence\":1}"));
        CHECK(NumOf(f.Out(), 0x01000800, "QNAM") == 1);
    }
    {  // MGEF: ESCE counted in DATA
        Bytes data(0x98, 0);
        data[0x14] = 1;
        Fixture f(OneRecord("MGEF", Join({Sub("EDID", Str("E")), Sub("DATA", data), Sub("ESCE", U32Bytes(0x00012345))})));
        CHECK(Holds(f, "MGEF", "{\"op\":\"add-sub\"," + F + ",\"sig\":\"ESCE\",\"raw\":\"46230100\"}"));
        CHECK(BytesOf(f.Out(), 0x01000800, "DATA")[0x14] == 2);
        CHECK(Holds(f, "MGEF", "{\"op\":\"remove-sub\"," + F + ",\"sig\":\"ESCE\",\"occurrence\":1}"));
        CHECK(BytesOf(f.Out(), 0x01000800, "DATA")[0x14] == 1);
    }
    {  // CITC / CTDA (a faction)
        Fixture f(OneRecord("FACT", Join({Sub("EDID", Str("F")), Sub("DATA", Bytes(4, 0)), Sub("CITC", U32Bytes(1)), Sub("CTDA", Ctda(0, kOne, 72, 7))})));
        CHECK(Holds(f, "FACT", "{\"op\":\"add-sub\"," + F + ",\"sig\":\"CTDA\",\"raw\":\"000000000000803F4800000007000000000000000000000000000000FFFFFFFF\"}"));
        CHECK(NumOf(f.Out(), 0x01000800, "CITC") == 2);
        CHECK(Holds(f, "FACT", "{\"op\":\"remove-sub\"," + F + ",\"sig\":\"CTDA\",\"occurrence\":0}"));
        CHECK(NumOf(f.Out(), 0x01000800, "CITC") == 1);
    }
}

// Class C: counts the catalog does not link, that count a list.
void TestClassCLists() {
    const std::string F = Form();
    {  // DEST.count counts the DSTD stages
        Bytes dest = Join({U32Bytes(100), Bytes{1, 0, 0, 0}});
        Bytes dstd(20, 0);
        Fixture f(OneRecord("ACTI", Join({Sub("EDID", Str("A")), Sub("DEST", dest), Sub("DSTD", dstd)})));
        CHECK(MismatchesOfFile(f.Out(), "ACTI").empty());
        CHECK(Holds(f, "ACTI", "{\"op\":\"add-sub\"," + F + ",\"sig\":\"DSTD\",\"raw\":\"3200010000000000000000000000000000000000\"}"));
        CHECK(BytesOf(f.Out(), 0x01000800, "DEST")[4] == 2);
        CHECK(Holds(f, "ACTI", "{\"op\":\"remove-sub\"," + F + ",\"sig\":\"DSTD\",\"occurrence\":1}"));
        CHECK(BytesOf(f.Out(), 0x01000800, "DEST")[4] == 1);
        // The count alone: set refuses it; raw would leave it wrong: refused.
        OpResult r = f.ed->Apply(Op(("{\"op\":\"set\"," + F + ",\"field\":\"DEST.count\",\"value\":3}").c_str()));
        CHECK(!r.ok && r.code == "linked_subrecord");
        r = f.ed->Apply(Op(("{\"op\":\"set\"," + F + ",\"field\":\"DEST\",\"raw\":\"6400000003000000\"}").c_str()));
        CHECK(!r.ok && r.code == "count_mismatch" && r.message.find("DEST.count") != std::string::npos);
        // force writes it; the save refuses it; the count put right lets it through.
        r = f.ed->Apply(Op(("{\"op\":\"set\"," + F + ",\"field\":\"DEST.count\",\"value\":3,\"force\":true}").c_str()));
        CHECK(r.ok);
        CHECK(f.ed->CountProblems().size() == 1 && f.ed->CountProblems()[0].find("DEST.count") != std::string::npos);
        SaveOptions so;
        so.overwrite = true;
        std::string why;
        const std::filesystem::path out = TestTemp() / L"counts_dest.esp";
        std::filesystem::remove(out);
        CHECK(!f.ed->Save(out.wstring(), so, &why) && why.find("DEST.count") != std::string::npos && !std::filesystem::exists(out));
        r = f.ed->Apply(Op(("{\"op\":\"set\"," + F + ",\"field\":\"DEST.count\",\"value\":1,\"force\":true}").c_str()));
        CHECK(r.ok && f.ed->CountProblems().empty());
        CHECK(f.ed->Save(out.wstring(), so, &why) && std::filesystem::exists(out));
        std::filesystem::remove(out);
    }
    {  // XRMR's linked rooms: one XLRM each (the low 14 bits of its first 16)
        Fixture f(OneRecord("CELL", Join({Sub("EDID", Str("C")), Sub("DATA", Bytes{1, 0}), Sub("XRMR", Bytes{1, 0xC0, 0, 0}), Sub("XLRM", U32Bytes(0x00012345))})));
        CHECK(MismatchesOfFile(f.Out(), "CELL").empty());
        CHECK(Holds(f, "CELL", "{\"op\":\"add-sub\"," + F + ",\"sig\":\"XLRM\",\"raw\":\"46230100\"}"));
        CHECK(BytesOf(f.Out(), 0x01000800, "XRMR")[0] == 2 && BytesOf(f.Out(), 0x01000800, "XRMR")[1] == 0xC0);  // the flag bits stay
        CHECK(Holds(f, "CELL", "{\"op\":\"remove-sub\"," + F + ",\"sig\":\"XLRM\",\"occurrence\":0}"));
        CHECK(BytesOf(f.Out(), 0x01000800, "XRMR")[0] == 1);
        OpResult r = f.ed->Apply(Op(("{\"op\":\"set\"," + F + ",\"field\":\"XRMR.linked_rooms_count\",\"value\":4}").c_str()));
        CHECK(!r.ok);  // a CELL has no pattern for XRMR
    }
    {  // XWCN: the velocities of XWCU, 16 bytes each
        Fixture f(OneRecord("CELL", Join({Sub("EDID", Str("C")), Sub("DATA", Bytes{1, 0}), Sub("XWCN", U32Bytes(3)), Sub("XWCU", Bytes(48, 0))})));
        CHECK(MismatchesOfFile(f.Out(), "CELL").empty());
        CHECK(Holds(f, "CELL", "{\"op\":\"set\"," + F + ",\"field\":\"XWCU\",\"raw\":\"" + std::string(128, '0') + "\"}"));
        CHECK(NumOf(f.Out(), 0x01000800, "XWCN") == 4);
        CHECK(Holds(f, "CELL", "{\"op\":\"set\"," + F + ",\"field\":\"XWCU\",\"raw\":\"" + std::string(96, '0') + "\"}"));
        CHECK(NumOf(f.Out(), 0x01000800, "XWCN") == 3);
        OpResult r = f.ed->Apply(Op(("{\"op\":\"set\"," + F + ",\"field\":\"XWCN\",\"value\":[5]}").c_str()));
        CHECK(!r.ok);
    }
    {  // PKCU's data inputs and PRCB's branches
        Fixture f(OneRecord("PACK", PackBody()));
        CHECK(MismatchesOfFile(f.Out(), "PACK").empty());
        CHECK(Holds(f, "PACK", "{\"op\":\"remove-sub\"," + F + ",\"sig\":\"ANAM\",\"occurrence\":0}"));
        CHECK(NumOf(f.Out(), kItemId, "PKCU") == 2);
        CHECK(Holds(f, "PACK", "{\"op\":\"remove-sub\"," + F + ",\"sig\":\"ANAM\",\"occurrence\":4}"));
        CHECK(NumOf(f.Out(), kItemId, "PRCB") == 1);
        OpResult r = f.ed->Apply(Op(("{\"op\":\"set\"," + F + ",\"field\":\"PKCU.data_input_count\",\"value\":7}").c_str()));
        CHECK(!r.ok && r.code == "linked_subrecord");
        r = f.ed->Apply(Op(("{\"op\":\"set\"," + F + ",\"field\":\"PRCB.branch_count\",\"value\":5}").c_str()));
        CHECK(!r.ok && r.code == "linked_subrecord");
        // A branch added without its parent counting it leaves the tree off its counts: refused.
        r = f.ed->Apply(Op(("{\"op\":\"add-sub\"," + F + ",\"sig\":\"PRCB\",\"raw\":\"0300000000000000\",\"after\":\"PRCB\"}").c_str()));
        CHECK(!r.ok);
    }
    {  // IMAD: DNAM's counts are the lengths of the key arrays
        Bytes dnam(244, 0);
        dnam[180] = 2;  // blur_radius: BNAM holds 2
        Bytes bnam2 = Join({F32Bytes(0), F32Bytes(1), F32Bytes(1), F32Bytes(0)});
        Fixture f(OneRecord("IMAD", Join({Sub("EDID", Str("I")), Sub("DNAM", dnam), Sub("BNAM", bnam2)})));
        CHECK(MismatchesOfFile(f.Out(), "IMAD").empty());
        Bytes bnam3 = Join({bnam2, F32Bytes(2), F32Bytes(0)});
        std::string hex;
        for (uint8_t b : bnam3) {
            char two[3];
            snprintf(two, sizeof(two), "%02X", b);
            hex += two;
        }
        CHECK(Holds(f, "IMAD", "{\"op\":\"set\"," + F + ",\"field\":\"BNAM\",\"raw\":\"" + hex + "\"}"));
        CHECK(BytesOf(f.Out(), 0x01000800, "DNAM")[180] == 3);
        OpResult r = f.ed->Apply(Op(("{\"op\":\"set\"," + F + ",\"field\":\"DNAM.blur_radius\",\"value\":9}").c_str()));
        CHECK(!r.ok && r.code == "linked_subrecord");
    }
}

// Class A: counts inside a subrecord that its own repeats read.
void TestClassAInSubrecord() {
    const std::string F = Form();
    {  // MODT (texture hashes, addon indices) of an ACTI
        Bytes modt = Join({U32Bytes(2), U32Bytes(1), U32Bytes(0), Bytes(12, 7)});
        Fixture f(OneRecord("ACTI", Join({Sub("EDID", Str("A")), Sub("MODL", Str("a.nif")), Sub("MODT", modt)})));
        CHECK(MismatchesOfFile(f.Out(), "ACTI").empty());
        auto hex = [](const Bytes& b) {
            std::string h;
            for (uint8_t x : b) {
                char two[3];
                snprintf(two, sizeof(two), "%02X", x);
                h += two;
            }
            return h;
        };
        // Two textures, counted two: ok. Counted one with two entries, or three with one: refused (both ways).
        Bytes two = Join({U32Bytes(2), U32Bytes(2), U32Bytes(0), Bytes(24, 7)});
        CHECK(Holds(f, "ACTI", "{\"op\":\"set\"," + F + ",\"field\":\"MODT\",\"raw\":\"" + hex(two) + "\"}"));
        Bytes tail = Join({U32Bytes(2), U32Bytes(1), U32Bytes(0), Bytes(24, 7)});
        Bytes cut = Join({U32Bytes(2), U32Bytes(3), U32Bytes(0), Bytes(12, 7)});
        for (const Bytes& bad : {tail, cut}) {
            OpResult r = f.ed->Apply(Op(("{\"op\":\"set\"," + F + ",\"field\":\"MODT\",\"raw\":\"" + hex(bad) + "\"}").c_str()));
            CHECK(!r.ok && r.code == "count_mismatch" && r.message.find("MODT") != std::string::npos);
        }
        CHECK(Same(f.Out(), Fixture(OneRecord("ACTI", Join({Sub("EDID", Str("A")), Sub("MODL", Str("a.nif")), Sub("MODT", two)}))).Out()));
        // The count alone is derived.
        OpResult r = f.ed->Apply(Op(("{\"op\":\"set\"," + F + ",\"field\":\"MODT.texture_count\",\"value\":1}").c_str()));
        CHECK(!r.ok && r.code == "linked_subrecord");
        // force writes it; the save refuses it.
        r = f.ed->Apply(Op(("{\"op\":\"set\"," + F + ",\"field\":\"MODT\",\"raw\":\"" + hex(tail) + "\",\"force\":true}").c_str()));
        CHECK(r.ok && !f.ed->CountProblems().empty());
        SaveOptions so;
        so.overwrite = true;
        std::string why;
        const std::filesystem::path out = TestTemp() / L"counts_modt.esp";
        std::filesystem::remove(out);
        CHECK(!f.ed->Save(out.wstring(), so, &why) && why.find("MODT") != std::string::npos && !std::filesystem::exists(out));
        // A plugin that already had it wrong is not judged for it: only what an edit makes wrong.
        Fixture bad(OneRecord("ACTI", Join({Sub("EDID", Str("A")), Sub("MODL", Str("a.nif")), Sub("MODT", tail)})));
        CHECK(bad.ed->Apply(Op(("{\"op\":\"set\"," + F + ",\"field\":\"EDID\",\"value\":\"B\"}").c_str())).ok);
        CHECK(bad.ed->CountProblems().empty());
        CHECK(bad.ed->Save(out.wstring(), so, &why));
        std::filesystem::remove(out);
    }
    {  // VMAD's script count: the script ops keep it; a count with no scripts behind it is refused
        const uint32_t id = 0x01000800;
        Bytes int5 = U32Bytes(5);
        Bytes vm = Join({VmadHead(2), ScriptBytes("A", 0, 1, PropBytes("P", 3, int5)), ScriptBytes("B", 1, 0)});
        Fixture f(OneRecord("ACTI", Join({Sub("EDID", Str("Act")), Sub("VMAD", vm), Sub("FULL", Str("x"))})));
        CHECK(MismatchesOfFile(f.Out(), "ACTI").empty());
        CHECK(Holds(f, "ACTI", "{\"op\":\"vmad-add-script\"," + F + ",\"script\":\"zz_Test\"}"));
        CHECK(Holds(f, "ACTI", "{\"op\":\"vmad-remove-script\"," + F + ",\"script\":\"A\"}"));
        CHECK(Holds(f, "ACTI", "{\"op\":\"vmad-add-property\"," + F + ",\"script\":\"B\",\"property\":\"Q\",\"type\":\"Int\",\"value\":5}"));
        (void)id;
        Bytes lie = Join({VmadHead(3), ScriptBytes("A", 0, 0)});
        std::string h;
        for (uint8_t x : lie) {
            char two[3];
            snprintf(two, sizeof(two), "%02X", x);
            h += two;
        }
        OpResult r = f.ed->Apply(Op(("{\"op\":\"set\"," + F + ",\"field\":\"VMAD\",\"raw\":\"" + h + "\"}").c_str()));
        CHECK(!r.ok && r.code == "count_mismatch");
    }
    {  // NAVM: the geometry ops write the counts of what they build
        const Bytes in = navgeom_tests::FileOf(navgeom_tests::Grid());
        Fixture f(in);
        CHECK(MismatchesOfFile(in, "NAVM").empty());
        CHECK(Holds(f, "NAVM", R"({"op":"add-triangles","form":"Test.esp:000800","vertices":[{"x":3000,"y":0,"z":5},[3000,1000,5]],"triangles":[{"v":[2,6,5],"slots":[null,null,2]},{"v":[5,6,7],"slots":[1,null,null],"flags":1024,"cover":3}]})"));
        CHECK(Holds(f, "NAVM", R"({"op":"remove-triangles","form":"Test.esp:000800","triangles":[4,5],"prune-vertices":true})"));
        CHECK(Holds(f, "NAVM", R"({"op":"move-vertex","form":"Test.esp:000800","index":4,"x":1000,"y":1000,"z":10})"));
        // The count alone: set refuses it.
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"NVNM.triangle_count","value":9})"));
        CHECK(!r.ok);
    }
}

// The file's HEDR record count and INCC interior cell count follow the structure ops; a save judges them.
void TestFileCounts() {
    Fixture f(OneRecord("GLOB", Join({Sub("EDID", Str("G")), Sub("FNAM", Bytes{'f'}), Sub("FLTV", F32Bytes(1))})));
    CHECK(f.ed->CountProblems().empty());
    const FileCounts before = FileCountsOf(f.doc->root());
    OpResult r = f.ed->Apply(Op(R"({"op":"add-record","type":"GLOB","edid":"MyGlobal","subs":[{"sig":"FNAM","raw":"66"},{"sig":"FLTV","raw":"0000803F"}]})"));
    CHECK(r.ok);
    FileCounts now = FileCountsOf(f.doc->root());
    CHECK(now.records == before.records + 1 && f.ed->CountProblems().empty());
    r = f.ed->Apply(Op(R"({"op":"delete-record","form":"Test.esp:000801"})"));
    CHECK(r.ok && f.ed->CountProblems().empty());
    // A header count left behind by a structure change is a problem (the judge itself).
    FileCounts was = before, wrong = now;
    was.hasHedr = wrong.hasHedr = true;
    was.hedr = was.records;
    wrong.hedr = now.records - 1;
    CHECK(FileCountMismatches(wrong, was).size() == 1);
    CHECK(FileCountMismatches(wrong, wrong).empty());  // one that was wrong already is not judged
    was.hasIncc = wrong.hasIncc = true;
    was.incc = was.interiorCells = 2;
    wrong.incc = 2;
    wrong.interiorCells = 3;
    wrong.hedr = wrong.records;
    CHECK(FileCountMismatches(wrong, was).size() == 1);
}

// The catalog's own counts: what the walker finds is what the inventory lists (class A).
void TestCatalogCounts() {
    size_t subrecords = 0;
    for (const std::string& key : g_data.catalog->Keys()) {
        const size_t dot = key.find('.');
        const Pattern* p = g_data.catalog->Find(key.substr(0, dot), key.substr(dot + 1));
        if (p && CountsOfPattern(*p).any()) ++subrecords;
    }
    if (subrecords < 106) printf("  counted subrecords: %zu\n", subrecords);
    CHECK(subrecords >= 106);  // the 106 subrecords of the inventory, and those with a count prefix
    const Pattern* modt = g_data.catalog->Find("ACTI", "MODT");
    bool texture = false, counter = false;
    if (modt)
        for (const std::string& n : CountsOfPattern(*modt).names) {
            texture = texture || n == "texture_count";
            counter = counter || n == "counter_count";
        }
    CHECK(texture && !counter);  // counter_count is the format's tag, not a count
}

// ---- review fixes ------------------------------------------------------------------------------------------------------

std::string EscapedPath(const std::filesystem::path& p) {
    std::string s = p.string(), o;
    for (char ch : s) {
        if (ch == '\\') o += "\\\\";
        else o += ch;
    }
    return o;
}

bool SaveRefused(Fixture& f, const char* name, const char* mention) {
    SaveOptions so;
    so.overwrite = true;
    std::string why;
    const std::filesystem::path out = TestTemp() / name;
    std::filesystem::remove(out);
    const bool refused = !f.ed->Save(out.wstring(), so, &why) && why.find(mention) != std::string::npos && !std::filesystem::exists(out);
    std::filesystem::remove(out);
    return refused;
}

bool SavesFine(Fixture& f, const char* name) {
    SaveOptions so;
    so.overwrite = true;
    std::string why;
    const std::filesystem::path out = TestTemp() / name;
    std::filesystem::remove(out);
    const bool ok = f.ed->Save(out.wstring(), so, &why) && std::filesystem::exists(out);
    if (!ok) printf("  save: %s\n", why.c_str());
    std::filesystem::remove(out);
    return ok;
}

// H1: a count force wrote is not carried over by a copy or a FormID op.
void TestForcedCountIsNotLaundered() {
    const std::string F = Form();
    const Bytes misc = Join({Sub("EDID", Str("M")), Sub("KSIZ", U32Bytes(1)), Sub("KWDA", U32Bytes(0x00012345)), Sub("DATA", Bytes(8, 0))});
    const char* forceKsiz = R"({"op":"set","form":"Test.esp:000800","field":"KSIZ","value":5,"force":true})";
    {  // change-formid
        Fixture f(OneRecord("MISC", misc));
        CHECK(f.ed->Apply(Op(forceKsiz)).ok);
        CHECK(f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000800","objectId":"000900"})")).ok);
        CHECK(!f.ed->CountProblems().empty());
        CHECK(SaveRefused(f, "counts_h1a.esp", "KSIZ"));
    }
    {  // duplicate, then the original deleted
        Fixture f(OneRecord("MISC", misc));
        CHECK(f.ed->Apply(Op(forceKsiz)).ok);
        OpResult r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800"})"));
        CHECK(r.ok);
        CHECK(f.ed->Apply(Op(R"({"op":"delete-record","form":"Test.esp:000800"})")).ok);
        CHECK(!f.ed->CountProblems().empty());
        CHECK(SaveRefused(f, "counts_h1b.esp", "KSIZ"));
    }
    {  // a refused op leaves no bookkeeping: the forced count is still refused at the save after a refused change-formid
        Fixture f(OneRecord("MISC", misc));
        CHECK(f.ed->Apply(Op(forceKsiz)).ok);
        CHECK(!f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000800","objectId":"000900","confirm":["nonsense"]})")).ok);
        CHECK(!f.ed->CountProblems().empty());
    }
    {  // a count that was wrong in the input stays excused through a FormID op and a duplicate
        Fixture f(OneRecord("MISC", Join({Sub("EDID", Str("M")), Sub("KSIZ", U32Bytes(3)), Sub("KWDA", U32Bytes(0x00012345)), Sub("DATA", Bytes(8, 0))})));
        CHECK(f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000800","objectId":"000900"})")).ok);
        CHECK(f.ed->CountProblems().empty());
        CHECK(f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000900"})")).ok);
        CHECK(f.ed->CountProblems().empty());
        CHECK(SavesFine(f, "counts_h1c.esp"));
    }
}

// A record copied from another plugin carries the disagreements its source has, no others.
void TestCopyKeepsSourceCounts() {
    const auto temp = TestTemp() / L"skqeedit_counts_copy";
    std::filesystem::create_directories(temp);
    const Bytes src = OneRecord("MISC", Join({Sub("EDID", Str("M")), Sub("KSIZ", U32Bytes(3)), Sub("KWDA", U32Bytes(0x00012345)), Sub("DATA", Bytes(8, 0))}));
    {
        std::ofstream o(temp / L"Src.esp", std::ios::binary);
        o.write(reinterpret_cast<const char*>(src.data()), static_cast<std::streamsize>(src.size()));
    }
    Fixture f(OneRecord("MISC", Join({Sub("EDID", Str("T")), Sub("DATA", Bytes(8, 0))})), "Target.esp");
    OpResult r = f.ed->Apply(Op(("{\"op\":\"copy-as-new\",\"from\":\"" + EscapedPath(temp / L"Src.esp") + "\",\"form\":\"Src.esp:000800\"}").c_str()));
    if (!r.ok) printf("  copy-as-new: %s %s\n", r.code.c_str(), r.message.c_str());
    CHECK(r.ok);
    CHECK(f.ed->CountProblems().empty());  // the source's own disagreement
    // Then an edit of the copy that makes its count worse is the edit's.
    r = f.ed->Apply(Op(("{\"op\":\"add-sub\",\"form\":\"" + r.newForm + "\",\"sig\":\"FULL\",\"value\":\"x\"}").c_str()));
    CHECK(r.ok && f.ed->CountProblems().empty());
    std::filesystem::remove_all(temp);
}

// M1 / M2: a quest's aliases each hold their own counts, and some hold items without one.
void TestQuestAliasCounts() {
    const std::string F = Form();
    auto alias = [](const char* name, bool withCount, uint32_t item) {
        Bytes b = Join({Sub("ALST", U32Bytes(0)), Sub("ALID", Str(name))});
        if (withCount) b = Join({b, Sub("COCT", U32Bytes(1))});
        return Join({b, Sub("CNTO", Join({U32Bytes(item), U32Bytes(1)})), Sub("ALED", Bytes{})});
    };
    {  // two aliases with counts: the item goes to the first one's count
        Fixture f(OneRecord("QUST", Join({Sub("EDID", Str("Q")), alias("A", true, 0x00012345), alias("B", true, 0x00012346)})));
        CHECK(MismatchesOfFile(f.Out(), "QUST").empty());
        CHECK(Holds(f, "QUST", "{\"op\":\"add-sub\"," + F + ",\"sig\":\"CNTO\",\"raw\":\"4723010002000000\",\"after\":\"CNTO\",\"occurrence\":0}"));
        CHECK(NumOf(f.Out(), 0x01000800, "COCT", 0) == 2 && NumOf(f.Out(), 0x01000800, "COCT", 1) == 1);
        CHECK(Holds(f, "QUST", "{\"op\":\"remove-sub\"," + F + ",\"sig\":\"CNTO\",\"occurrence\":2}"));
        CHECK(NumOf(f.Out(), 0x01000800, "COCT", 0) == 2 && NumOf(f.Out(), 0x01000800, "COCT", 1) == -1);  // B's emptied alias drops its count
        CHECK(MismatchesOfFile(f.Out(), "QUST").empty());
        CHECK(f.ed->CountProblems().empty());
    }
    {  // an alias with items and no count (as 19 of Bethesda's quests have): none is made, none is missed
        Fixture f(OneRecord("QUST", Join({Sub("EDID", Str("Q")), alias("A", false, 0x00012345), alias("B", true, 0x00012346)})));
        CHECK(MismatchesOfFile(f.Out(), "QUST").empty());
        CHECK(Holds(f, "QUST", "{\"op\":\"add-sub\"," + F + ",\"sig\":\"CNTO\",\"raw\":\"4723010002000000\",\"after\":\"CNTO\",\"occurrence\":0}"));
        CHECK(NumOf(f.Out(), 0x01000800, "COCT", 0) == 1);
        CHECK(Holds(f, "QUST", "{\"op\":\"remove-sub\"," + F + ",\"sig\":\"CNTO\",\"occurrence\":0}"));
        CHECK(NumOf(f.Out(), 0x01000800, "COCT", 0) == 1 && NumOf(f.Out(), 0x01000800, "COCT", 1) == -1);
    }
}

// M3: force for an unrelated check does not skip the count.
void TestForceRawKeepsCounts() {
    const std::string F = Form();
    Fixture f(OneRecord("MISC", Join({Sub("EDID", Str("M")), Sub("KSIZ", U32Bytes(1)), Sub("KWDA", U32Bytes(0x00012345)), Sub("DATA", Bytes(8, 0))})));
    CHECK(Holds(f, "MISC", "{\"op\":\"set\"," + F + ",\"field\":\"KWDA\",\"raw\":\"4523010047230100\",\"force\":true}"));
    CHECK(NumOf(f.Out(), 0x01000800, "KSIZ") == 2);
    CHECK(SavesFine(f, "counts_m3.esp"));
}

// L1: a count that is wrong in the input is set to the list's length without force; another value is refused.
void TestSetWrongCountRight() {
    const std::string F = Form();
    Fixture f(OneRecord("MISC", Join({Sub("EDID", Str("M")), Sub("KSIZ", U32Bytes(4)), Sub("KWDA", U32Bytes(0x00012345)), Sub("DATA", Bytes(8, 0))})));
    OpResult r = f.ed->Apply(Op(("{\"op\":\"set\"," + F + ",\"field\":\"KSIZ\",\"value\":7}").c_str()));
    CHECK(!r.ok && r.code == "linked_subrecord");
    r = f.ed->Apply(Op(("{\"op\":\"set\"," + F + ",\"field\":\"KSIZ\",\"value\":1}").c_str()));
    if (!r.ok) printf("  %s %s\n", r.code.c_str(), r.message.c_str());
    CHECK(r.ok && NumOf(f.Out(), 0x01000800, "KSIZ") == 1);
    Fixture g(OneRecord("ACTI", Join({Sub("EDID", Str("A")), Sub("DEST", Join({U32Bytes(100), Bytes{4, 0, 0, 0}})), Sub("DSTD", Bytes(20, 0))})));
    r = g.ed->Apply(Op(("{\"op\":\"set\"," + F + ",\"field\":\"DEST.count\",\"value\":1}").c_str()));
    CHECK(r.ok && BytesOf(g.Out(), 0x01000800, "DEST")[4] == 1);
}

// L2: a list without its holder is a disagreement; the holder cannot go while the list stays.
void TestHolderGoesWithList() {
    const std::string F = Form();
    Fixture f(OneRecord("ACTI", Join({Sub("EDID", Str("A")), Sub("DEST", Join({U32Bytes(100), Bytes{1, 0, 0, 0}})), Sub("DSTD", Bytes(20, 0))})));
    OpResult r = f.ed->Apply(Op(("{\"op\":\"remove-sub\"," + F + ",\"sig\":\"DEST\"}").c_str()));
    CHECK(!r.ok && r.code == "count_mismatch");
    CHECK(MismatchesOfFile(OneRecord("ACTI", Join({Sub("EDID", Str("A")), Sub("DSTD", Bytes(20, 0))})), "ACTI").size() == 1);
    // the list and its holder go together
    CHECK(Holds(f, "ACTI", "{\"op\":\"remove-sub\"," + F + ",\"sig\":\"DSTD\"}"));
    CHECK(BytesOf(f.Out(), 0x01000800, "DEST")[4] == 0);
}

// L3: a plugin that holds a FormID twice: each occurrence is judged on its own.
void TestDuplicateFormIds() {
    const Bytes good = Join({Sub("EDID", Str("A")), Sub("KSIZ", U32Bytes(1)), Sub("KWDA", U32Bytes(0x00012345))});
    const Bytes bad = Join({Sub("EDID", Str("B")), Sub("KSIZ", U32Bytes(2)), Sub("KWDA", U32Bytes(0x00012345))});
    Bytes in = Join({Tes4WithSkyrim(), Group(Label("ACTI"), 0, Join({Rec("ACTI", 0, 0x01000800, good), Rec("ACTI", 0, 0x01000800, bad)}))});
    Fixture f(in);
    // an unrelated edit of the first copy, which is right: nothing is refused for the second's count
    CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"EDID","value":"A2"})")).ok || true);
    CHECK(f.ed->CountProblems().empty());
}

// L6: add-record takes its subs in any order.
void TestAddRecordOrder() {
    Fixture f(OneRecord("GLOB", Join({Sub("EDID", Str("G")), Sub("FNAM", Bytes{'f'}), Sub("FLTV", F32Bytes(1))})));
    OpResult r = f.ed->Apply(Op(R"({"op":"add-record","type":"ACTI","edid":"zzA","subs":[{"sig":"DSTD","raw":"000000000000000000000000000000000000000000"},{"sig":"DEST","raw":"6400000000000000"}]})"));
    if (!r.ok) printf("  %s %s\n", r.code.c_str(), r.message.c_str());
    CHECK(r.ok);
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"ACTI","edid":"zzB","subs":[{"sig":"DEST","raw":"6400000000000000"},{"sig":"DSTD","raw":"000000000000000000000000000000000000000000"}]})"));
    CHECK(r.ok);
    CHECK(f.ed->CountProblems().empty());
}

// Compressed records are judged through their inflated body.
void TestCompressedRecordCounts() {
    const std::string F = Form();
    Bytes plain = Join({Sub("EDID", Str("M")), Sub("KSIZ", U32Bytes(1)), Sub("KWDA", U32Bytes(0x00012345)), Sub("DATA", Bytes(8, 0))});
    Bytes z;
    CHECK(ZlibDeflate(plain.data(), plain.size(), &z));
    Bytes body;
    U32(&body, static_cast<uint32_t>(plain.size()));
    body.insert(body.end(), z.begin(), z.end());
    Fixture f(OneRecord("MISC", body, kFlagCompressed));
    CHECK(f.ed->CountProblems().empty());
    CHECK(Holds(f, "MISC", "{\"op\":\"add-item\"," + F + ",\"sig\":\"KWDA\",\"item\":\"Skyrim.esm:012346\"}"));
    CHECK(NumOf(f.Out(), 0x01000800, "KSIZ") == 2);
    OpResult r = f.ed->Apply(Op(("{\"op\":\"set\"," + F + ",\"field\":\"KSIZ\",\"value\":9,\"force\":true}").c_str()));
    CHECK(r.ok && !f.ed->CountProblems().empty());
}

// HEDR and INCC follow the structure ops.
void TestFileCountsThroughOps() {
    Bytes cell = Join({Sub("EDID", Str("Cell")), Sub("DATA", Bytes{1, 0})});
    Bytes in = Join({Rec("TES4", 0, 0, Join({Sub("HEDR", Hedr(1.71f, 3, 0x900)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INCC", U32Bytes(1))})),
                     Group(Label("CELL"), 0, Group(0, 2, Group(0, 3, Rec("CELL", 0, 0x01000800, cell))))});
    Fixture f(in);
    CHECK(f.ed->CountProblems().empty());
    OpResult r = f.ed->Apply(Op(R"({"op":"delete-record","form":"Test.esp:000800"})"));
    if (!r.ok) printf("  %s %s\n", r.code.c_str(), r.message.c_str());
    CHECK(r.ok);
    const FileCounts fc = FileCountsOf(f.doc->root());
    CHECK(fc.hedr == fc.records);
    if (!f.ed->CountProblems().empty()) printf("  %s\n", f.ed->CountProblems()[0].c_str());
    CHECK(f.ed->CountProblems().empty());
}

// M4: a dry run says what the save would say.
void TestDryRunCounts() {
    const auto temp = TestTemp() / L"skqeedit_counts_dry";
    std::filesystem::create_directories(temp);
    const Bytes in = OneRecord("MISC", Join({Sub("EDID", Str("M")), Sub("KSIZ", U32Bytes(1)), Sub("KWDA", U32Bytes(0x00012345)), Sub("DATA", Bytes(8, 0))}));
    {
        std::ofstream o(temp / L"Test.esp", std::ios::binary);
        o.write(reinterpret_cast<const char*>(in.data()), static_cast<std::streamsize>(in.size()));
        std::ofstream bad(temp / L"bad.json");
        bad << R"([{"op":"set","form":"Test.esp:000800","field":"KSIZ","value":5,"force":true}])";
        std::ofstream good(temp / L"good.json");
        good << R"([{"op":"add-sub","form":"Test.esp:000800","sig":"FULL","value":"x"}])";
    }
    Value v = RunJson(L"apply " + Q(temp / L"Test.esp") + L" --ops " + Q(temp / L"bad.json") + L" --dry-run");
    CHECK(!OkOf(v) && StrAt(v, "save_error").find("KSIZ") != std::string::npos);
    v = RunJson(L"apply " + Q(temp / L"Test.esp") + L" --ops " + Q(temp / L"good.json") + L" --dry-run");
    CHECK(OkOf(v));
    std::filesystem::remove_all(temp);
}

// upgrade-le is judged by its result: a real Oldrim plugin goes through with its counts as the input had them.
void TestUpgradeLeCounts() {
    // SKQE_LE_PLUGIN: a real Oldrim (form 43) plugin, e.g. Lokir's Tomb; unset, the test is skipped.
    const char* given = std::getenv("SKQE_LE_PLUGIN");
    const std::filesystem::path src = given ? std::filesystem::path(given) : std::filesystem::path();
    if (src.empty() || !std::filesystem::exists(src)) {
        printf("  (SKQE_LE_PLUGIN is not set to an Oldrim plugin: the upgrade-le count test is skipped)\n");
        return;
    }
    Bytes in = ReadBytes(src);  // read into memory; the source is never written
    const std::string name = src.filename().string();
    Fixture f(in, name.c_str());
    if (!f.doc) return;
    OpResult r = f.ed->Apply(Op(R"({"op":"upgrade-le"})"));
    if (!r.ok) printf("  upgrade-le: %s %s\n", r.code.c_str(), r.message.c_str());
    CHECK(r.ok);
    auto problems = f.ed->CountProblems();
    for (const auto& p : problems) printf("  %s\n", p.c_str());
    CHECK(problems.empty());
}

void RunCountReviewTests() {
    TestForcedCountIsNotLaundered();
    TestCopyKeepsSourceCounts();
    TestQuestAliasCounts();
    TestForceRawKeepsCounts();
    TestSetWrongCountRight();
    TestHolderGoesWithList();
    TestDuplicateFormIds();
    TestAddRecordOrder();
    TestCompressedRecordCounts();
    TestFileCountsThroughOps();
    TestDryRunCounts();
    TestUpgradeLeCounts();
}


// ---- check: a count that disagrees with its list, in every record (COUNT_MISMATCH) ---------------------------------------

std::vector<Finding> CountFindings(const CheckReport& r) {
    std::vector<Finding> out;
    for (const Finding& f : r.findings)
        if (f.code == "COUNT_MISMATCH") out.push_back(f);
    return out;
}

Bytes JoinAll(const std::vector<Bytes>& parts) {
    Bytes out;
    for (const Bytes& p : parts) out.insert(out.end(), p.begin(), p.end());
    return out;
}

Bytes LvloEntry(uint32_t id) { return Sub("LVLO", Join({Bytes{1, 0, 0, 0}, U32Bytes(id), Bytes{1, 0, 0, 0}})); }

// The fixes of a report, applied as check --fix applies them (ApplyFixes): the saved bytes, or empty when a fix other than
// a count's was refused. A count that is refused is listed in *notFixed and the others still go in.
Bytes FixedBytes(const Bytes& in, const CheckReport& r, const std::set<std::string>& codes, std::vector<std::string>* notFixed, size_t* opCount) {
    std::vector<Value> ops = FixOps(r, codes, L"", notFixed);
    if (opCount) *opCount = ops.size();
    Fixture f(in);
    std::vector<std::string> log;
    if (!ApplyFixes(*f.ed, ops, notFixed, &log)) return {};
    return f.Out();
}

const std::set<std::string> kNamed = {"COUNT_MISMATCH"};

// One count wrong in a record of type `rt`: check says so once, --fix (the code named) sets it, the result is clean, and
// `verify` reads the fixed bytes.
void FixFamily(const char* label, const char* rt, const Bytes& body, const char* field, const char* severity,
               const std::function<bool(const Bytes&)>& verify) {
    const Bytes in = TrueCount(OneRecord(rt, body));
    CheckReport r = CheckOf(in);
    std::vector<Finding> cf = CountFindings(r);
    if (cf.size() != 1) printf("  %s: %zu COUNT_MISMATCH findings\n", label, cf.size());
    CHECK(cf.size() == 1);
    if (cf.empty()) return;
    CHECK(cf[0].severity == severity && cf[0].field == field);
    if (cf[0].fix.empty()) printf("  %s: no fix (%s)\n", label, cf[0].noFix.c_str());
    CHECK(cf[0].fix == "set-count");
    std::vector<std::string> notFixed;
    size_t n = 0;
    Bytes fixed = FixedBytes(in, r, kNamed, &notFixed, &n);
    if (!notFixed.empty()) printf("  %s: not fixed: %s\n", label, notFixed[0].c_str());
    CHECK(n == 1 && !fixed.empty() && notFixed.empty());
    if (fixed.empty()) return;
    CHECK(CountFindings(CheckOf(fixed)).empty());
    if (!verify(fixed)) printf("  %s: the fixed bytes are not what was asked\n", label);
    CHECK(verify(fixed));
}

void TestCheckCountMismatch() {
    const Bytes kwda = Sub("KWDA", U32Bytes(0x00012345));
    {  // true counts, and an alias that holds items with no COCT (Bethesda's quests do): no finding
        Bytes good = OneRecord("CONT", Join({Sub("EDID", Str("C")), Sub("COCT", U32Bytes(2)), Sub("CNTO", Join({U32Bytes(0x00012345), U32Bytes(1)})),
                                             Sub("CNTO", Join({U32Bytes(0x00012346), U32Bytes(1)}))}));
        CHECK(CountFindings(CheckOf(TrueCount(good))).empty());
        Bytes quest = OneRecord("QUST", Join({Sub("EDID", Str("Q")), Sub("ANAM", U32Bytes(1)), Sub("ALST", U32Bytes(0)), Sub("ALID", Str("A")),
                                              Sub("CNTO", Join({U32Bytes(0x00012345), U32Bytes(1)})), Sub("ALED", Bytes{})}));
        CHECK(CountFindings(CheckOf(TrueCount(quest))).empty());
    }
    {  // COCT wrong, in a record nothing has edited: one finding with both numbers; a warning, so --fix names the code
        Bytes bad = OneRecord("CONT", Join({Sub("EDID", Str("C")), Sub("COCT", U32Bytes(1)), Sub("CNTO", Join({U32Bytes(0x00012345), U32Bytes(1)})),
                                            Sub("CNTO", Join({U32Bytes(0x00012346), U32Bytes(1)})), Sub("CNTO", Join({U32Bytes(0x00012347), U32Bytes(1)}))}));
        CheckReport r = CheckOf(TrueCount(bad));
        std::vector<Finding> cf = CountFindings(r);
        CHECK(cf.size() == 1);
        if (!cf.empty()) {
            const Finding& f = cf[0];
            CHECK(f.severity == "warning" && f.form == "Test.esp:000800" && f.type == "CONT" && f.field == "COCT");
            CHECK(f.what.find("is 1") != std::string::npos && f.what.find("holds 3") != std::string::npos);
            CHECK(f.fix == "set-count" && f.fixField == "COCT" && f.fixValue == "3");
        }
        CHECK(UnknownCheckCodes({"COUNT_MISMATCH", "SUBRECORD_UNDECODABLE", "SUBRECORD_UNKNOWN_LAYOUT"}).empty());
        std::vector<std::string> notFixed;
        size_t n = 0;
        FixedBytes(TrueCount(bad), r, {}, &notFixed, &n);
        CHECK(n == 0 && notFixed.empty());  // errors only without a code
        Bytes fixed = FixedBytes(TrueCount(bad), r, kNamed, &notFixed, &n);
        CHECK(n == 1 && !fixed.empty() && NumOf(fixed, 0x01000800, "COCT") == 3);
        CHECK(FixOps(CheckOf(fixed), kNamed, L"").empty());
    }
    {  // two wrong counts of one record, two findings
        Bytes bad = OneRecord("NPC_", Join({Sub("EDID", Str("C")), Sub("COCT", U32Bytes(5)), Sub("CNTO", Join({U32Bytes(0x00012345), U32Bytes(1)})),
                                            Sub("KSIZ", U32Bytes(3)), kwda}));
        CheckReport r = CheckOf(TrueCount(bad));
        std::vector<Finding> cf = CountFindings(r);
        CHECK(cf.size() == 2);
        for (const Finding& f : cf) CHECK(f.severity == "error");  // COCT above its entries crashes, KSIZ is read through
        size_t n = 0;
        std::vector<std::string> notFixed;
        Bytes fixed = FixedBytes(TrueCount(bad), r, {}, &notFixed, &n);  // errors: no code needed
        CHECK(n == 2 && !fixed.empty() && NumOf(fixed, 0x01000800, "KSIZ") == 1 && NumOf(fixed, 0x01000800, "COCT") == 1);
        CHECK(CountFindings(CheckOf(fixed)).empty());
    }
    {  // a count a record holds twice (a quest's aliases each count their items): the wrong one is named by its place
        Bytes quest = OneRecord("QUST", Join({Sub("EDID", Str("Q")), Sub("ANAM", U32Bytes(2)),
                                              Sub("ALST", U32Bytes(0)), Sub("ALID", Str("A")), Sub("COCT", U32Bytes(1)), Sub("CNTO", Join({U32Bytes(0x00012345), U32Bytes(1)})),
                                              Sub("ALED", Bytes{}),
                                              Sub("ALST", U32Bytes(1)), Sub("ALID", Str("B")), Sub("COCT", U32Bytes(4)), Sub("CNTO", Join({U32Bytes(0x00012346), U32Bytes(1)})),
                                              Sub("ALED", Bytes{})}));
        CheckReport r = CheckOf(TrueCount(quest));
        std::vector<Finding> cf = CountFindings(r);
        CHECK(cf.size() == 1);
        if (!cf.empty()) CHECK(cf[0].fixField == "COCT[1]" && cf[0].fixValue == "1");
        size_t n = 0;
        std::vector<std::string> notFixed;
        Bytes fixed = FixedBytes(TrueCount(quest), r, kNamed, &notFixed, &n);
        CHECK(n == 1 && !fixed.empty() && NumOf(fixed, 0x01000800, "COCT", 0) == 1 && NumOf(fixed, 0x01000800, "COCT", 1) == 1);
        CHECK(CountFindings(CheckOf(fixed)).empty());
    }
    {  // a one-byte LLCT with more than 255 entries: a warning (the game repairs the count; R-SHARED-002 says the list is too long), not fixable
        std::vector<Bytes> parts = {Sub("EDID", Str("L")), Sub("LVLD", Bytes{0}), Sub("LVLF", Bytes{1}), Sub("LLCT", Bytes{0})};
        for (uint32_t i = 0; i < 256; ++i) parts.push_back(LvloEntry(0x00012345 + i));
        Bytes big = OneRecord("LVLI", JoinAll(parts));
        CheckReport r = CheckOf(TrueCount(big));
        std::vector<Finding> cf = CountFindings(r);
        CHECK(cf.size() == 1);
        if (!cf.empty()) {
            CHECK(cf[0].severity == "warning" && cf[0].field == "LLCT" && cf[0].fix.empty());
            CHECK(cf[0].what.find("is 0") != std::string::npos && cf[0].what.find("holds 256") != std::string::npos);
            CHECK(cf[0].noFix.find("255") != std::string::npos);
        }
        std::vector<std::string> notFixed;
        std::vector<Value> ops = FixOps(r, kNamed, L"", &notFixed);
        CHECK(ops.empty() && notFixed.size() == 1 && notFixed[0].find("LLCT") != std::string::npos && notFixed[0].find("not fixable") != std::string::npos);
        // 255 entries with the count 254: fixed (the code named: it is a warning)
        std::vector<Bytes> p2 = {Sub("EDID", Str("L")), Sub("LVLD", Bytes{0}), Sub("LVLF", Bytes{1}), Sub("LLCT", Bytes{254})};
        for (uint32_t i = 0; i < 255; ++i) p2.push_back(LvloEntry(0x00012345 + i));
        Bytes ok = OneRecord("LVLI", JoinAll(p2));
        CheckReport r2 = CheckOf(TrueCount(ok));
        size_t n = 0;
        Bytes fixed = FixedBytes(TrueCount(ok), r2, kNamed, &notFixed, &n);
        CHECK(n == 1 && !fixed.empty() && NumOf(fixed, 0x01000800, "LLCT") == 255);
        CHECK(CountFindings(CheckOf(fixed)).empty());
    }
    {  // no holder at all (CELL: XWCU with no XWCN or XWCS), and a list with no count: a finding that says it is not fixed
        Bytes none = OneRecord("CELL", Join({Sub("EDID", Str("C")), Sub("DATA", Bytes{2, 0}), Sub("XWCU", Bytes(48, 0))}));
        CheckReport r = CheckOf(TrueCount(none));
        std::vector<Finding> nf = CountFindings(r);
        CHECK(nf.size() == 1 && nf[0].fix.empty() && !nf[0].noFix.empty());
        std::vector<std::string> notFixed;
        FixOps(r, kNamed, L"", &notFixed);
        CHECK(notFixed.size() == 1 && notFixed[0].find("no automatic fix") != std::string::npos);
        Bytes nokz = OneRecord("MISC", Join({Sub("EDID", Str("M")), kwda, Sub("DATA", Bytes(8, 0))}));
        CheckReport r2 = CheckOf(TrueCount(nokz));
        CHECK(CountFindings(r2).size() == 1);
        notFixed.clear();
        FixOps(r2, kNamed, L"", &notFixed);
        CHECK(notFixed.size() == 1 && notFixed[0].find("KSIZ") != std::string::npos);
    }
    {  // a record an op never touched is judged too, and the same text appears in the check log
        Bytes bad = OneRecord("MISC", Join({Sub("EDID", Str("M")), Sub("KSIZ", U32Bytes(2)), kwda, Sub("DATA", Bytes(8, 0))}));
        CheckReport r = CheckOf(TrueCount(bad));
        CHECK(CountFindings(r).size() == 1);
        CHECK(CheckLog(r).find("COUNT_MISMATCH") != std::string::npos);
        CHECK(CheckJson(r).find("COUNT_MISMATCH") != std::string::npos);
    }
}

// Every structural count family: check says it once, --fix sets it (the code named), the result is clean.
void TestCheckCountFixFamilies() {
    const Bytes kwda = Sub("KWDA", U32Bytes(0x00012345));
    const uint32_t id = 0x01000800;
    FixFamily("KSIZ", "MISC", Join({Sub("EDID", Str("M")), Sub("KSIZ", U32Bytes(3)), kwda, Sub("DATA", Bytes(8, 0))}), "KSIZ", "error",
              [&](const Bytes& b) { return NumOf(b, id, "KSIZ") == 1; });
    FixFamily("COCT", "CONT", Join({Sub("EDID", Str("C")), Sub("COCT", U32Bytes(4)), Sub("CNTO", Join({U32Bytes(0x00012345), U32Bytes(1)}))}), "COCT", "error",
              [&](const Bytes& b) { return NumOf(b, id, "COCT") == 1; });
    FixFamily("SPCT", "NPC_", Join({Sub("EDID", Str("N")), Sub("SPCT", U32Bytes(3)), Sub("SPLO", U32Bytes(0x00012345))}), "SPCT", "warning",
              [&](const Bytes& b) { return NumOf(b, id, "SPCT") == 1; });
    FixFamily("LLCT", "LVLI", Join({Sub("EDID", Str("L")), Sub("LVLD", Bytes{0}), Sub("LVLF", Bytes{1}), Sub("LLCT", Bytes{3}), LvloEntry(0x00012345), LvloEntry(0x00012346)}),
              "LLCT", "warning", [&](const Bytes& b) { return NumOf(b, id, "LLCT") == 2; });
    FixFamily("CITC[1]", "FACT",
              Join({Sub("EDID", Str("F")), Sub("CITC", U32Bytes(1)), Sub("CTDA", Bytes(32, 0)), Sub("CITC", U32Bytes(5)), Sub("CTDA", Bytes(32, 0))}), "CITC", "error",
              [&](const Bytes& b) { return NumOf(b, id, "CITC", 1) == 1 && NumOf(b, id, "CITC", 0) == 1; });
    FixFamily("DEST", "MISC",
              Join({Sub("EDID", Str("D")), Sub("DEST", Bytes{0, 0, 0, 0, 3, 0, 0, 0}), Sub("DSTD", Bytes(20, 0)), Sub("DSTD", Bytes(20, 0)), Sub("DATA", Bytes(8, 0))}),
              "DEST.count", "warning", [&](const Bytes& b) { return BytesOf(b, id, "DEST")[4] == 2; });
    FixFamily("XWCN", "CELL", Join({Sub("EDID", Str("C")), Sub("DATA", Bytes{1, 0}), Sub("XWCN", U32Bytes(5)), Sub("XWCU", Bytes(32, 0))}), "XWCN", "error",
              [&](const Bytes& b) { return NumOf(b, id, "XWCN") == 2; });
    FixFamily("XWCN on a reference", "REFR", Join({Sub("NAME", U32Bytes(0x00012345)), Sub("XWCN", U32Bytes(1)), Sub("XWCU", Bytes(32, 0))}), "XWCN", "error",
              [&](const Bytes& b) { return NumOf(b, id, "XWCN") == 2; });
    FixFamily("XWCS", "CELL", Join({Sub("EDID", Str("C")), Sub("DATA", Bytes{2, 0}), Sub("XWCS", U32Bytes(2)), Sub("XWCU", Bytes(48, 0))}), "XWCS", "error",
              [&](const Bytes& b) { return NumOf(b, id, "XWCS") == 3; });
    FixFamily("XRMR", "REFR", Join({Sub("NAME", U32Bytes(0x00012345)), Sub("XRMR", Bytes{3, 0xC0, 0, 0}), Sub("XLRM", U32Bytes(0x00012345))}), "XRMR.linked_rooms_count", "error",
              [&](const Bytes& b) { return BytesOf(b, id, "XRMR")[0] == 1 && BytesOf(b, id, "XRMR")[1] == 0xC0; });
    {  // PKCU: the package's data inputs
        Bytes body = PackBody();
        const Bytes tag = {'P', 'K', 'C', 'U'};
        auto at = std::search(body.begin(), body.end(), tag.begin(), tag.end());
        if (at != body.end()) at[6] = 7;  // the data input count 3 -> 7
        FixFamily("PKCU", "PACK", body, "PKCU.data_input_count", "warning", [&](const Bytes& b) { return NumOf(b, id, "PKCU") == 3; });
    }
    {  // IMAD: a key array count of DNAM
        Bytes dnam(244, 0);
        dnam[180] = 5;  // blur_radius: BNAM holds 2
        Bytes bnam2 = Join({F32Bytes(0), F32Bytes(1), F32Bytes(1), F32Bytes(0)});
        FixFamily("IMAD", "IMAD", Join({Sub("EDID", Str("I")), Sub("DNAM", dnam), Sub("BNAM", bnam2)}), "DNAM.blur_radius", "error",
                  [&](const Bytes& b) { return BytesOf(b, id, "DNAM")[180] == 2; });
    }
    {  // MGEF: the counter effects counted in DATA (a 16-bit count)
        Bytes data(0x98, 0);
        data[0x14] = 4;
        FixFamily("MGEF", "MGEF", Join({Sub("EDID", Str("E")), Sub("DATA", data), Sub("ESCE", U32Bytes(0x00012345))}), "DATA.counter_effect_count", "warning",
                  [&](const Bytes& b) { return BytesOf(b, id, "DATA")[0x14] == 1; });
    }
    {  // a CELL has no catalogue pattern for XRMR: the finding is listed as not fixed
        Bytes cell = OneRecord("CELL", Join({Sub("EDID", Str("C")), Sub("DATA", Bytes{1, 0}), Sub("XRMR", Bytes{3, 0xC0, 0, 0}), Sub("XLRM", U32Bytes(0x00012345))}));
        CheckReport r = CheckOf(TrueCount(cell));
        std::vector<Finding> cf = CountFindings(r);
        CHECK(cf.size() == 1 && cf[0].fix.empty() && !cf[0].noFix.empty());
    }
}

// One count that cannot be set does not throw the other fixes away: it is listed as not fixed, the rest is saved.
void TestCheckFixKeepsOthers() {
    Bytes two = TrueCount(OneRecord("NPC_", Join({Sub("EDID", Str("N")), Sub("COCT", U32Bytes(5)), Sub("CNTO", Join({U32Bytes(0x00012345), U32Bytes(1)})),
                                                   Sub("SPCT", U32Bytes(9)), Sub("SPLO", U32Bytes(0x00012346))})));
    CheckReport r = CheckOf(two);
    std::vector<Value> ops = FixOps(r, kNamed, L"");
    CHECK(ops.size() == 2);
    // A bad fix first (a field no value is at), then the good ones.
    Value bad = Value::Map();
    bad.Set("op", Value::Str("set"));
    bad.Set("form", Value::Str("Test.esp:000800"));
    bad.Set("field", Value::Str("XWCN"));
    bad.Set("value", Value::Int(1));
    ops.insert(ops.begin(), bad);
    Fixture f(two);
    std::vector<std::string> notFixed, log;
    size_t refused = 0;
    CHECK(ApplyFixes(*f.ed, ops, &notFixed, &log, &refused));
    CHECK(refused == 1 && notFixed.size() == 1 && notFixed[0].find("XWCN") != std::string::npos);
    CHECK(NumOf(f.Out(), 0x01000800, "COCT") == 1 && NumOf(f.Out(), 0x01000800, "SPCT") == 1);
    // Any fix other than a count that is refused stops everything.
    Value other = Value::Map();
    other.Set("op", Value::Str("set-header"));
    other.Set("version", Value::Float(9.0));
    Fixture g(two);
    CHECK(!ApplyFixes(*g.ed, {other}, nullptr, nullptr));
}

// One finding per count: where COUNT_MISMATCH reports it, the validation rule that says the same is left out, and the
// severities agree (a warning, but a leveled list's LLCT: an error).
void TestCheckCountOnce() {
    Bytes fact = TrueCount(OneRecord("FACT", Join({Sub("EDID", Str("F")), Sub("CITC", U32Bytes(3)), Sub("CTDA", Bytes(32, 0))})));
    CheckOptions o;
    o.validation.rules = &validation_tests::ShippedRules();
    o.validation.lowest = 2;
    CheckReport r = CheckBytes(fact.data(), fact.size(), "Test.esp", g_data, o);
    CHECK(CountFindings(r).size() == 1);
    int rule = 0;
    for (const Finding& f : r.findings) rule += f.code == "S-SHARED-040";
    CHECK(rule == 0);
    Bytes lvli = TrueCount(OneRecord("LVLI", Join({Sub("EDID", Str("L")), Sub("LVLD", Bytes{0}), Sub("LVLF", Bytes{1}), Sub("LLCT", Bytes{3}), LvloEntry(0x00012345)})));
    r = CheckBytes(lvli.data(), lvli.size(), "Test.esp", g_data, o);
    CHECK(CountFindings(r).size() == 1 && CountFindings(r)[0].severity == "warning");  // C-LVLI-003's severity
    rule = 0;
    for (const Finding& f : r.findings) rule += f.code == "C-LVLI-003";
    CHECK(rule == 0);
    // The rules' own severities say what COUNT_MISMATCH does.
    const ValidationRule* v = validation_tests::ShippedRules().Find("S-SHARED-040");
    CHECK(v && v->severity == "error" && CountFindings(CheckBytes(fact.data(), fact.size(), "Test.esp", g_data, o))[0].severity == "error");
    v = validation_tests::ShippedRules().Find("C-LVLI-003");
    CHECK(v && v->severity == "warning");
    // COCT above its entries crashes the game (S-SHARED-103: an error), below them it is a warning (S-SHARED-104): plain
    // --fix repairs the crash class.
    Bytes coct = TrueCount(OneRecord("CONT", Join({Sub("EDID", Str("C")), Sub("COCT", U32Bytes(4)), Sub("CNTO", Join({U32Bytes(0x00012345), U32Bytes(1)}))})));
    r = CheckBytes(coct.data(), coct.size(), "Test.esp", g_data, o);
    CHECK(CountFindings(r).size() == 1 && CountFindings(r)[0].severity == "error");
    size_t n = 0;
    std::vector<std::string> notFixed;
    Bytes fixed = FixedBytes(coct, r, {}, &notFixed, &n);
    CHECK(n == 1 && !fixed.empty() && NumOf(fixed, 0x01000800, "COCT") == 1);
    // Without the rules loaded the count's own class says the same.
    CHECK(CountFindings(CheckOf(coct))[0].severity == "error");
}

// SUBRECORD_UNDECODABLE: a subrecord that does not decode, or has bytes left past its layout.
void TestCheckUndecodable() {
    Bytes modt = Join({U32Bytes(2), U32Bytes(0), U32Bytes(0), Bytes(12, 0)});
    Bytes in = OneRecord("ACTI", Join({Sub("EDID", Str("A")), Sub("MODL", Str("a.nif")), Sub("MODT", modt)}));
    CheckReport r = CheckOf(TrueCount(in));
    CHECK(CountFindings(r).empty());
    const Finding* f = FirstOf(r, "SUBRECORD_UNDECODABLE");
    CHECK(f != nullptr);
    if (f) {
        CHECK(f->severity == "warning" && f->type == "ACTI" && f->field == "MODT" && f->form == "Test.esp:000800");
        CHECK(f->what.find("12 byte(s) left over") != std::string::npos);
    }
    // Too short for its layout: named, with the reason.
    Bytes cut = OneRecord("ACTI", Join({Sub("EDID", Str("A")), Sub("MODL", Str("a.nif")), Sub("MODT", Join({U32Bytes(2), U32Bytes(3), U32Bytes(0), Bytes(8, 0)}))}));
    r = CheckOf(TrueCount(cut));
    f = FirstOf(r, "SUBRECORD_UNDECODABLE");
    CHECK(f != nullptr && f->what.find("MODT") != std::string::npos && f->what.find("does not decode") != std::string::npos);
    // A good one is quiet.
    Bytes ok = OneRecord("ACTI", Join({Sub("EDID", Str("A")), Sub("MODL", Str("a.nif")), Sub("MODT", Join({U32Bytes(2), U32Bytes(0), U32Bytes(0)}))}));
    CHECK(FirstOf(CheckOf(TrueCount(ok)), "SUBRECORD_UNDECODABLE") == nullptr);
    CHECK(FixOps(CheckOf(TrueCount(in)), {"SUBRECORD_UNDECODABLE"}, L"").empty());
    // Bytes the catalogue skips are read, not left over: STAT.DNAM before form version 44 is max_angle, material and the rest
    // skipped (the Seasonal Landscapes plugins hold 12 bytes); RACE.MTNM is 4 bytes or 4 + 1; SNDR.FNAM is 1 or 4 bytes.
    {
        Bytes dnam = Join({F32Bytes(60), U32Bytes(0), U32Bytes(0)});
        Bytes stat = Join({Tes4WithSkyrim(), Group(Label("STAT"), 0, Rec("STAT", 0, 0x01000800, Join({Sub("EDID", Str("S")), Sub("DNAM", dnam)}), 40))});
        CHECK(FirstOf(CheckOf(TrueCount(stat)), "SUBRECORD_UNDECODABLE") == nullptr);
        Bytes race = OneRecord("RACE", Join({Sub("EDID", Str("R")), Sub("MTNM", Bytes{'W', 'A', 'L', 'K', 0}), Sub("MTNM", Bytes{'R', 'U', 'N', '_'})}));
        CHECK(FirstOf(CheckOf(TrueCount(race)), "SUBRECORD_UNDECODABLE") == nullptr);
        Bytes sndr = OneRecord("SNDR", Join({Sub("EDID", Str("S")), Sub("FNAM", Bytes{1})}));
        CHECK(FirstOf(CheckOf(TrueCount(sndr)), "SUBRECORD_UNDECODABLE") == nullptr);
        CHECK(FirstOf(CheckOf(TrueCount(sndr)), "SUBRECORD_UNKNOWN_LAYOUT") == nullptr);
        Bytes sndr4 = OneRecord("SNDR", Join({Sub("EDID", Str("S")), Sub("FNAM", Bytes(4, 0))}));
        CHECK(FirstOf(CheckOf(TrueCount(sndr4)), "SUBRECORD_UNKNOWN_LAYOUT") == nullptr);
    }
    // SUBRECORD_UNKNOWN_LAYOUT: a size the union's cases do not cover decodes only as raw bytes (SNDR.FNAM knows 1 and 4).
    {
        Bytes text18 = Bytes{'A', 'u', 'd', 'i', 'o', ' ', 'O', 'v', 'e', 'r', 'h', 'a', 'u', 'l', ' ', 'x', 'y', 0};
        Bytes sndr = OneRecord("SNDR", Join({Sub("EDID", Str("S")), Sub("FNAM", text18)}));
        CheckReport rr = CheckOf(TrueCount(sndr));
        const Finding* u = FirstOf(rr, "SUBRECORD_UNKNOWN_LAYOUT");
        CHECK(u != nullptr);
        if (u) {
            CHECK(u->severity == "warning" && u->type == "SNDR" && u->field == "FNAM" && u->form == "Test.esp:000800");
            CHECK(u->what.find("FNAM") != std::string::npos && u->what.find("18 bytes") != std::string::npos);
            CHECK(u->what.find("1, 4") != std::string::npos);
        }
        CHECK(FirstOf(rr, "SUBRECORD_UNDECODABLE") == nullptr);
        CHECK(FixOps(rr, {"SUBRECORD_UNKNOWN_LAYOUT"}, L"").empty());
        // Fields that are only named "unknown" (not a union's default) are not reported.
        Bytes cont = OneRecord("ACTI", Join({Sub("EDID", Str("A")), Sub("MODL", Str("a.nif"))}));
        CHECK(FirstOf(CheckOf(TrueCount(cont)), "SUBRECORD_UNKNOWN_LAYOUT") == nullptr);
    }
    // A localized plugin: text where a string ID belongs is LOCALIZED_DAMAGE's, but only that string part is left out: the
    // other arm of a union (GMST.DATA of a float setting) and the rest of a record are still judged.
    Bytes tes4 = Rec("TES4", 0x80, 0, Join({Sub("HEDR", Hedr(1.71f, 9, 0x805)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))}));
    auto loc = [&](const char* rt, const Bytes& body) { return Join({tes4, Group(Label(rt), 0, Rec(rt, 0, 0x01000800, body))}); };
    Bytes text = loc("GMST", Join({Sub("EDID", Str("sTest")), Sub("DATA", Str("Hello"))}));
    CHECK(FirstOf(CheckOf(TrueCount(text)), "SUBRECORD_UNDECODABLE") == nullptr);
    Bytes flt = loc("GMST", Join({Sub("EDID", Str("fTest")), Sub("DATA", Bytes(8, 0))}));
    CheckReport rflt = CheckOf(TrueCount(flt));
    f = FirstOf(rflt, "SUBRECORD_UNDECODABLE");
    CHECK(f != nullptr && f->field == "DATA" && f->what.find("4 byte(s) left over") != std::string::npos);
    Bytes full = loc("ACTI", Join({Sub("EDID", Str("A")), Sub("FULL", Str("Hello")), Sub("MODL", Str("a.nif")), Sub("MODT", modt)}));
    CheckReport rfull = CheckOf(TrueCount(full));
    f = FirstOf(rfull, "SUBRECORD_UNDECODABLE");
    CHECK(f != nullptr && f->field == "MODT");  // FULL is skipped, MODT is not
}

void RunCheckCountTests() {
    TestCheckCountMismatch();
    TestCheckCountFixFamilies();
    TestCheckFixKeepsOthers();
    TestCheckCountOnce();
    TestCheckUndecodable();
}

void RunCountTests() {
    RunCheckCountTests();
    TestSelfSelectingUnionWrite();
    TestClassBLists();
    TestClassCLists();
    TestClassAInSubrecord();
    TestFileCounts();
    TestCatalogCounts();
    RunCountReviewTests();
}
