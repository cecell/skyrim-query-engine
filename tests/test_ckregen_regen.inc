// --- ck-regen: the regenerate op (info-chain, world-bounds, cell-fields) and CELL's DATA ---------------------

struct InfoIn {
    uint32_t id;
    int64_t pnam;  // -1: no PNAM
    bool deleted;
};
using InfoOut = std::tuple<uint32_t, int64_t, bool>;  // id, PNAM (-1: none), deleted

Bytes InfoRecs(const std::vector<InfoIn>& infos) {
    Bytes out;
    for (const InfoIn& i : infos) {
        Bytes body = Sub("EDID", Str("I"));
        if (i.pnam >= 0) body = Join({body, Sub("PNAM", U32Bytes(static_cast<uint32_t>(i.pnam)))});
        out = Join({out, Rec("INFO", i.deleted ? kFlagDeleted : 0, i.id, body)});
    }
    return out;
}

// A topic and its INFO group (no group when there is no INFO). tifc < 0: no TIFC.
Bytes DialTopic(uint32_t id, int64_t tifc, const std::vector<InfoIn>& infos) {
    Bytes body = Sub("EDID", Str("T"));
    if (tifc >= 0) body = Join({body, Sub("TIFC", U32Bytes(static_cast<uint32_t>(tifc)))});
    Bytes rec = Rec("DIAL", 0, id, body);
    return infos.empty() ? rec : Join({rec, Group(id, 7, InfoRecs(infos))});
}

Bytes DialPlugin(const std::vector<std::string>& masters, const Bytes& topics, uint32_t flags = 0) {
    return PluginWith(masters, Group(Label("DIAL"), 0, topics), flags);
}

// The INFOs of a topic in a written plugin, in file order, and the topic's TIFC (-1: none).
std::vector<InfoOut> InfosOf(const Bytes& file, uint32_t topic, int64_t* tifc = nullptr) {
    std::vector<InfoOut> out;
    std::string err;
    auto d = Document::FromMemory(file.data(), file.size(), "B.esp", &err);
    if (tifc) *tifc = -1;
    if (!d) return out;
    for (const NodePtr& top : d->root().children) {
        if (!top->isGroup || top->groupLabel() != Label("DIAL")) continue;
        for (const NodePtr& c : top->children) {
            if (!c->isGroup && c->formId() == topic && tifc) *tifc = NumOf(file, topic, "TIFC");
            if (!c->isGroup || c->groupType() != 7 || c->groupLabel() != topic) continue;
            for (const NodePtr& r : c->children) {
                int64_t pnam = -1;
                for (const auto& sub : SubsOf(file, r->formId()))
                    if (sub.first == "PNAM" && sub.second.size() == 4) pnam = static_cast<int64_t>(uint32_t(sub.second[0]) | uint32_t(sub.second[1]) << 8 | uint32_t(sub.second[2]) << 16 | uint32_t(sub.second[3]) << 24);
                out.emplace_back(r->formId(), pnam, (r->flags() & kFlagDeleted) != 0);
            }
        }
    }
    return out;
}

constexpr uint32_t kTopic = 0x000142AE, kV1 = 0x000142BA, kV2 = 0x0006AE3B, kV3 = 0x0006CB1D;

// The data folder of the INFO tests: Skyrim.esm with one topic of three INFOs (no PNAM, as in the game), A.esp that
// overrides it and adds N1 (after V3) and N2 (after N1) as the Creation Kit saved them, A5.esp with a topic of its own.
std::filesystem::path MakeInfoData() {
    auto dir = TestTemp() / L"regen_info_data";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    WriteBytes(dir / L"Skyrim.esm", PluginWith({}, Group(Label("DIAL"), 0, DialTopic(kTopic, 3, {{kV1, -1, false}, {kV2, -1, false}, {kV3, -1, false}})), 1));
    WriteBytes(dir / L"A.esp", DialPlugin({"Skyrim.esm"}, DialTopic(kTopic, 5, {{0x01000800, kV3, false}, {0x01000801, 0x01000800, false}})));
    WriteBytes(dir / L"A5.esp", DialPlugin({"Skyrim.esm"}, DialTopic(0x01000810, 3, {{0x01000811, 0, false}, {0x01000812, 0x01000811, false}, {0x01000813, 0x01000812, false}})));
    return dir;
}

struct InfoCase {
    const char* name;
    std::vector<std::string> masters;
    uint32_t topic;
    int64_t tifcIn;
    std::vector<InfoIn> in;
    int64_t tifcOut;
    std::vector<InfoOut> out;
};

void TestInfoChain() {
    const auto dir = MakeInfoData();
    const uint32_t N1 = 0x01000800, N2 = 0x01000801, N3x = 0x01000802;  // the plugin's own new INFOs (one master), or A's (A is master 1)
    const uint32_t NT = 0x01000810, I1 = 0x01000811, I2 = 0x01000812, I3 = 0x01000813;
    const uint32_t M1 = 0x02000800, M2 = 0x02000801;  // B's own, on top of A
    const std::vector<std::string> one{"Skyrim.esm"}, onA{"Skyrim.esm", "A.esp"}, onA5{"Skyrim.esm", "A5.esp"};
    const std::vector<InfoCase> cases = {
        // One plugin on the game's topic.
        {"a01 new INFOs after the master's chain", one, kTopic, 3, {{N1, -1, false}, {N2, -1, false}}, 5, {{N1, kV3, false}, {N2, N1, false}}},
        {"a02 plus an override of V2", one, kTopic, 3, {{N1, -1, false}, {N2, -1, false}, {kV2, -1, false}}, 5, {{N1, kV3, false}, {N2, N1, false}, {kV2, N2, false}}},
        {"a03 planted PNAM and TIFC", one, kTopic, 99, {{N1, kV3, false}, {N2, N1, false}}, 5, {{N1, kV3, false}, {N2, N1, false}}},
        {"a04 file order N2 N1", one, kTopic, 3, {{N2, -1, false}, {N1, -1, false}}, 5, {{N2, kV3, false}, {N1, N2, false}}},
        {"a05 new topic", one, NT, 3, {{I1, -1, false}, {I2, -1, false}, {I3, -1, false}}, 3, {{I1, 0, false}, {I2, I1, false}, {I3, I2, false}}},
        {"a06 new topic, order I3 I1 I2", one, NT, 3, {{I3, -1, false}, {I1, -1, false}, {I2, -1, false}}, 3, {{I3, 0, false}, {I1, I3, false}, {I2, I1, false}}},
        {"a07 planted chain", one, NT, 7, {{I3, I2, false}, {I1, -1, false}, {I2, I1, false}}, 3, {{I3, 0, false}, {I1, I3, false}, {I2, I1, false}}},
        {"a08 own deleted INFO is dropped", one, NT, 3, {{I1, -1, false}, {I2, -1, true}, {I3, -1, false}}, 2, {{I1, 0, false}, {I3, I1, false}}},
        {"a09 new topic without INFOs", one, NT, 3, {}, 0, {}},
        {"a10 override without INFOs keeps TIFC", one, kTopic, 3, {}, 3, {}},
        {"a11 all three, vanilla order", one, kTopic, 3, {{kV1, -1, false}, {kV2, -1, false}, {kV3, -1, false}}, 3, {{kV1, 0, false}, {kV2, kV1, false}, {kV3, kV2, false}}},
        {"a12 all three, reversed", one, kTopic, 3, {{kV3, -1, false}, {kV2, -1, false}, {kV1, -1, false}}, 3, {{kV3, 0, false}, {kV2, kV3, false}, {kV1, kV2, false}}},
        {"a13 V2 deleted goes first", one, kTopic, 3, {{kV1, -1, false}, {kV2, -1, true}, {kV3, -1, false}}, 3, {{kV2, -1, true}, {kV1, kV2, false}, {kV3, kV1, false}}},
        {"a14 V2 alone follows the last", one, kTopic, 3, {{kV2, -1, false}}, 3, {{kV2, kV3, false}}},
        {"a15 planted PNAM into the master's chain", one, kTopic, 3, {{N1, kV1, false}}, 4, {{N1, kV1, false}}},
        // A PNAM naming an INFO that is not in the chain (yet) puts the INFO first, like a PNAM of 0.
        {"a16 PNAM to a later own INFO", one, kTopic, 3, {{N1, N3x, false}, {N2, N3x, false}, {N3x, -1, false}}, 6,
         {{N2, 0, false}, {N1, N2, false}, {N3x, kV3, false}}},
        {"a17 chain of forward PNAMs", one, kTopic, 3, {{N1, N2, false}, {N2, N3x, false}, {N3x, -1, false}}, 6,
         {{N2, 0, false}, {N1, N2, false}, {N3x, kV3, false}}},
        {"a18 PNAM to a form that does not exist", one, kTopic, 3, {{N1, 0x01000FF0, false}, {N2, 0x00FFFFF0, false}, {N3x, -1, false}}, 6,
         {{N2, 0, false}, {N1, N2, false}, {N3x, kV3, false}}},
        {"a19 PNAM to itself", one, kTopic, 3, {{N1, N1, false}, {N2, -1, false}, {N3x, -1, false}}, 6, {{N1, 0, false}, {N2, kV3, false}, {N3x, N2, false}}},
        {"a20 PNAM to a later INFO that names a master INFO", one, kTopic, 3, {{N1, N2, false}, {N2, kV1, false}, {N3x, -1, false}}, 6,
         {{N1, 0, false}, {N2, kV1, false}, {N3x, kV3, false}}},
        {"a21 PNAM to an INFO of another topic", one, kTopic, 3, {{N1, kV1 + 0x100, false}, {N2, -1, false}}, 5, {{N1, 0, false}, {N2, kV3, false}}},
        // A plugin on top of A.
        {"b01 override of the topic only", onA, kTopic, 5, {}, 5, {}},
        {"b02 one new INFO", onA, kTopic, 5, {{M1, -1, false}}, 6, {{M1, N2, false}}},
        {"b03 N1 then V1", onA, kTopic, 5, {{N1, kV3, false}, {kV1, -1, false}}, 5, {{N1, kV3, false}, {kV1, N2, false}}},
        {"b04 all five in reversed chain order", onA, kTopic, 5, {{N2, N1, false}, {N1, kV3, false}, {kV3, -1, false}, {kV2, -1, false}, {kV1, -1, false}}, 5,
         {{N1, 0, false}, {N2, N1, false}, {kV3, N2, false}, {kV2, kV3, false}, {kV1, kV2, false}}},
        {"b05 N1 and V2 deleted", onA, kTopic, 5, {{N1, -1, true}, {kV2, -1, true}}, 5, {{kV2, -1, true}, {N1, -1, true}}},
        {"b06 all five deleted", onA, kTopic, 5, {{N1, -1, true}, {N2, -1, true}, {kV1, -1, true}, {kV2, -1, true}, {kV3, -1, true}}, 5,
         {{kV1, -1, true}, {kV2, -1, true}, {kV3, -1, true}, {N1, -1, true}, {N2, -1, true}}},
        {"b07 N1, then two new ones", onA, kTopic, 5, {{N1, kV3, false}, {M1, -1, false}, {M2, -1, false}}, 7, {{N1, kV3, false}, {M1, N2, false}, {M2, M1, false}}},
        {"b08 planted PNAM names A's N1", onA, kTopic, 5, {{M1, N1, false}}, 6, {{M1, N1, false}}},
        // A plugin on top of A5's own topic.
        {"b09 one new INFO on A5's topic", onA5, NT, 3, {{M1, -1, false}}, 4, {{M1, I3, false}}},
        {"b10 A5's INFOs in file order I3 I1 I2", onA5, NT, 3, {{I3, I2, false}, {I1, 0, false}, {I2, I1, false}}, 3, {{I1, 0, false}, {I2, I1, false}, {I3, I2, false}}},
        {"b11 I2 deleted", onA5, NT, 3, {{I2, -1, true}}, 3, {{I2, -1, true}}},
        {"b12 all deleted", onA5, NT, 3, {{I1, -1, true}, {I2, -1, true}, {I3, -1, true}}, 3, {{I1, -1, true}, {I2, -1, true}, {I3, -1, true}}},
        // A deleted record that carries a PNAM loses it.
        {"deleted with a PNAM", onA, kTopic, 5, {{kV2, kV1, true}}, 5, {{kV2, -1, true}}},
    };
    for (const InfoCase& c : cases) {
        Bytes in = DialPlugin(c.masters, DialTopic(c.topic, c.tifcIn, c.in));
        Fixture f(in, "B.esp");
        if (!f.ed) {
            CHECK(false);
            continue;
        }
        f.ed->SetDataFolder(dir.wstring());
        OpResult r = f.ed->Apply(Op(R"({"op":"regenerate","what":"info-chain"})"));
        int64_t tifc = -2;
        std::vector<InfoOut> got = InfosOf(f.Out(), c.topic, &tifc);
        const bool ok = r.ok && got == c.out && tifc == c.tifcOut;
        if (!ok) {
            printf("info-chain case failed: %s (ok=%d %s tifc=%lld want %lld, %zu infos want %zu)\n", c.name, r.ok, r.message.c_str(),
                   static_cast<long long>(tifc), static_cast<long long>(c.tifcOut), got.size(), c.out.size());
        }
        CHECK(ok);
        CHECK(HedrCount(f.Out()) == CountForHedrOf(f.Out()) || HedrCount(f.Out()) == 0);
        // Run again: nothing more to change.
        Bytes once = f.Out();
        OpResult again = f.ed->Apply(Op(R"({"op":"regenerate","what":"info-chain"})"));
        CHECK(again.ok && Same(f.Out(), once));
    }
    // Dropping an INFO keeps HEDR's count right, and its emptied group goes.
    {
        Bytes in = DialPlugin(one, DialTopic(0x01000810, 1, {{0x01000811, -1, true}}));
        Fixture f(in, "B.esp");
        OpResult r = f.ed->Apply(Op(R"({"op":"regenerate","what":"info-chain"})"));
        CHECK(r.ok && r.counts["infos_dropped"] == 1);
        CHECK(CountType(f.Out(), "INFO") == 0);
        CHECK(HedrCount(f.Out()) == CountForHedrOf(f.Out()));
        int64_t tifc = -2;
        InfosOf(f.Out(), 0x01000810, &tifc);
        CHECK(tifc == 0);
    }
    // A topic without TIFC gets one. Changes and counts are reported.
    {
        Bytes in = DialPlugin(one, DialTopic(0x01000810, -1, {{0x01000811, -1, false}, {0x01000812, -1, false}}));
        Fixture f(in, "B.esp");
        OpResult r = f.ed->Apply(Op(R"({"op":"regenerate","what":"info-chain"})"));
        CHECK(r.ok);
        int64_t tifc = -2;
        InfosOf(f.Out(), 0x01000810, &tifc);
        CHECK(tifc == 2);
        CHECK(r.counts["topics"] == 1 && r.counts["pnam_changed"] == 2 && r.counts["tifc_changed"] == 1);
        CHECK(!r.changes.empty());
        // TIFC goes where the Creation Kit writes it: after the EDID.
        CHECK(SigsOf(f.Out(), 0x01000810) == "EDID TIFC");
    }
    // The masters are needed for a topic they own: without a data folder, or with a master missing, nothing is done.
    {
        Bytes in = DialPlugin(onA, DialTopic(kTopic, 5, {{M1, -1, false}}));
        Fixture f(in, "B.esp");
        OpResult r = f.ed->Apply(Op(R"({"op":"regenerate","what":"info-chain"})"));
        CHECK(!r.ok && r.code == "needs_data");
        CHECK(Same(f.Out(), in));
        auto empty = TestTemp() / L"regen_info_empty";
        std::filesystem::create_directories(empty);
        f.ed->SetDataFolder(empty.wstring());
        r = f.ed->Apply(Op(R"({"op":"regenerate","what":"info-chain"})"));
        CHECK(!r.ok && r.code == "master_missing" && r.message.find("Skyrim.esm") != std::string::npos);
        CHECK(Same(f.Out(), in));
        // A topic of the plugin's own needs no master at all.
        Bytes own = DialPlugin(onA, DialTopic(0x02000810, 9, {{0x02000811, -1, false}}));
        Fixture g(own, "B.esp");
        r = g.ed->Apply(Op(R"({"op":"regenerate","what":"info-chain"})"));
        CHECK(r.ok);
        int64_t tifc = -2;
        auto got = InfosOf(g.Out(), 0x02000810, &tifc);
        CHECK(tifc == 1 && got.size() == 1 && std::get<1>(got[0]) == 0);
        std::filesystem::remove_all(empty);
    }
    std::filesystem::remove_all(dir);
}

// --- world-bounds and cell-fields ---------------------------------------------------------------------------------

constexpr float kFltMax = 3.4028234663852886e+38f;

// A cell as a plugin holds it: DATA (when flags >= 0), XCLC (when grid), XCLW / LTMP when given.
Bytes ExtCellBody(int dataFlags, bool grid, int x, int y, bool xclw = false, bool ltmp = false) {
    Bytes b;
    if (dataFlags >= 0) b = Join({b, Sub("DATA", Bytes{static_cast<uint8_t>(dataFlags), 0})});
    if (grid) b = Join({b, Sub("XCLC", Xclc(x, y))});
    if (ltmp) b = Join({b, Sub("LTMP", U32Bytes(0x00001234))});
    if (xclw) b = Join({b, Sub("XCLW", Floats({-100.0f}))});
    return b;
}

// A grid cell with the body as given, inside its block and sub-block.
Bytes ExtCell(uint32_t id, int x, int y, const Bytes& body, uint32_t flags = 0) {
    return Group(Packed(x, y, 5), 4, Group(Packed(x, y, 3), 5, Rec("CELL", flags, id, body)));
}

Bytes WorldRec(uint32_t id, const Bytes& extra = {}) { return Rec("WRLD", 0, id, Join({Sub("EDID", Str("W")), extra})); }

Bytes PersistentCell(uint32_t id, const Bytes& body) { return Rec("CELL", 0x400, id, body); }

std::pair<float, float> Pair(const Bytes& b) {
    if (b.size() < 8) return {NAN, NAN};
    float x, y;
    std::memcpy(&x, b.data(), 4);
    std::memcpy(&y, b.data() + 4, 4);
    return {x, y};
}

constexpr uint32_t kWorld = 0x00000D3C;  // a master's world, as the tests' master calls it

// The data folder of the world tests: Skyrim.esm with a world of three cells (-3,-3), (2,2) and (0,0), a persistent cell.
std::filesystem::path MakeWorldData() {
    auto dir = TestTemp() / L"regen_world_data";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    Bytes cells = Join({PersistentCell(0x00000D74, ExtCellBody(2, false, 0, 0, true, true)), ExtCell(0x00000901, -3, -3, ExtCellBody(2, true, -3, -3, true, true)),
                        ExtCell(0x00000902, 2, 2, ExtCellBody(2, true, 2, 2, true, true)), ExtCell(0x00000903, 0, 0, ExtCellBody(2, true, 0, 0, true, true))});
    Bytes world = Join({WorldRec(kWorld, Sub("NAM0", Floats({-3 * 4096.0f, -3 * 4096.0f}))), Group(kWorld, 1, cells)});
    WriteBytes(dir / L"Skyrim.esm", PluginWith({}, Group(Label("WRLD"), 0, world), 1));
    return dir;
}

void TestWorldBounds() {
    const auto dir = MakeWorldData();
    const std::vector<std::string> one{"Skyrim.esm"};
    const char* kOp = R"({"op":"regenerate","what":"world-bounds"})";
    auto run = [&](const Bytes& file, uint32_t world, Fixture** keep = nullptr) {
        (void)keep;
        Fixture f(file);
        f.ed->SetDataFolder(dir.wstring());
        OpResult r = f.ed->Apply(Op(kOp));
        Bytes out = f.Out();
        struct Out {
            bool ok;
            std::string code;
            std::pair<float, float> lo, hi;
            Bytes bytes;
            OpResult r;
        };
        return Out{r.ok, r.code, Pair(BytesOf(out, world, "NAM0")), Pair(BytesOf(out, world, "NAM9")), out, r};
    };
    const uint32_t W = 0x01000800;
    auto own = [&](const Bytes& wrldExtra, const Bytes& cells) { return PluginWith(one, Group(Label("WRLD"), 0, Join({WorldRec(W, wrldExtra), Group(W, 1, cells)}))); };
    // Cells (0,0), (1,0), (-2,3): NAM0 (-2,0), NAM9 (2,4), in floats x 4096; planted bounds are ignored.
    {
        Bytes cells = Join({ExtCell(0x01000801, 0, 0, ExtCellBody(2, true, 0, 0)), ExtCell(0x01000802, 1, 0, ExtCellBody(2, true, 1, 0)), ExtCell(0x01000803, -2, 3, ExtCellBody(2, true, -2, 3))});
        auto r = run(own(Join({Sub("NAM0", Floats({-10 * 4096.0f, -10 * 4096.0f})), Sub("NAM9", Floats({10 * 4096.0f, 10 * 4096.0f}))}), cells), W);
        CHECK(r.ok && r.lo == std::make_pair(-2 * 4096.0f, 0.0f) && r.hi == std::make_pair(2 * 4096.0f, 4 * 4096.0f));
        CHECK(r.r.counts["worlds"] == 1 && r.r.counts["worlds_changed"] == 1);
        // Added where the Creation Kit has them (after DATA, NAM0 before NAM9) when the input had none.
        auto q = run(own({}, cells), W);
        CHECK(q.ok && q.lo == r.lo && q.hi == r.hi);
        CHECK(SigsOf(q.bytes, W) == "EDID NAM0 NAM9");
        // Nothing to change: said so, bytes untouched.
        Fixture again(r.bytes);
        again.ed->SetDataFolder(dir.wstring());
        OpResult second = again.ed->Apply(Op(kOp));
        CHECK(second.ok && second.changes.size() == 1 && second.changes[0].what == "unchanged" && Same(again.Out(), r.bytes));
    }
    // One empty cell (4,4): the box is that cell. No exterior cell: inverted at FLT_MAX.
    {
        auto r = run(own({}, ExtCell(0x01000801, 4, 4, ExtCellBody(2, true, 4, 4))), W);
        CHECK(r.lo == std::make_pair(4 * 4096.0f, 4 * 4096.0f) && r.hi == std::make_pair(5 * 4096.0f, 5 * 4096.0f));
        auto none = run(own({}, {}), W);
        CHECK(none.ok && none.lo == std::make_pair(kFltMax, kFltMax) && none.hi == std::make_pair(-kFltMax, -kFltMax));
        // A persistent cell does not count, with a far cell or alone.
        auto pc = run(own({}, Join({PersistentCell(0x01000802, ExtCellBody(2, true, 0, 0)), ExtCell(0x01000801, 5, 5, ExtCellBody(2, true, 5, 5))})), W);
        CHECK(pc.lo == std::make_pair(5 * 4096.0f, 5 * 4096.0f) && pc.hi == std::make_pair(6 * 4096.0f, 6 * 4096.0f));
        auto alone = run(own({}, PersistentCell(0x01000802, ExtCellBody(2, true, 0, 0))), W);
        CHECK(alone.lo == std::make_pair(kFltMax, kFltMax) && alone.hi == std::make_pair(-kFltMax, -kFltMax));
    }
    // A deleted cell is not counted: the extremes shrink.
    {
        Bytes cells = Join({ExtCell(0x01000801, 0, 0, ExtCellBody(2, true, 0, 0)), ExtCell(0x01000802, 1, 0, ExtCellBody(2, true, 1, 0)),
                            ExtCell(0x01000803, 2, 0, ExtCellBody(2, true, 2, 0), kFlagDeleted)});
        auto r = run(own({}, cells), W);
        CHECK(r.lo == std::make_pair(0.0f, 0.0f) && r.hi == std::make_pair(2 * 4096.0f, 1 * 4096.0f));
    }
    // An override of a master's world: the box covers the masters' cells too ((-3,-3), (2,2), (0,0) and the new (5,5)).
    {
        Bytes cells = ExtCell(0x01000900, 5, 5, ExtCellBody(2, true, 5, 5));
        Bytes in = PluginWith(one, Group(Label("WRLD"), 0, Join({WorldRec(kWorld), Group(kWorld, 1, cells)})));
        auto r = run(in, kWorld);
        CHECK(r.ok && r.lo == std::make_pair(-3 * 4096.0f, -3 * 4096.0f) && r.hi == std::make_pair(6 * 4096.0f, 6 * 4096.0f));
        // The override deletes the master's (-3,-3) and (2,2): the box is (0,0) and the new cell.
        Bytes dels = Join({ExtCell(0x00000901, -3, -3, {}, kFlagDeleted), ExtCell(0x00000902, 2, 2, {}, kFlagDeleted), cells});
        // (a deleted override's block and sub-block are the master's)
        auto d = run(PluginWith(one, Group(Label("WRLD"), 0, Join({WorldRec(kWorld), Group(kWorld, 1, dels)}))), kWorld);
        CHECK(d.ok && d.lo == std::make_pair(0.0f, 0.0f) && d.hi == std::make_pair(6 * 4096.0f, 6 * 4096.0f));
        // An override that adds no cell: the master's cells alone.
        auto plain = run(PluginWith(one, Group(Label("WRLD"), 0, WorldRec(kWorld))), kWorld);
        CHECK(plain.lo == std::make_pair(-3 * 4096.0f, -3 * 4096.0f) && plain.hi == std::make_pair(3 * 4096.0f, 3 * 4096.0f));
        // Without the masters' files it is refused and nothing changes.
        Fixture f(in);
        OpResult nr = f.ed->Apply(Op(kOp));
        CHECK(!nr.ok && nr.code == "needs_data" && Same(f.Out(), in));
        auto empty = TestTemp() / L"regen_world_empty";
        std::filesystem::create_directories(empty);
        f.ed->SetDataFolder(empty.wstring());
        nr = f.ed->Apply(Op(kOp));
        CHECK(!nr.ok && nr.code == "master_missing" && Same(f.Out(), in));
        std::filesystem::remove_all(empty);
        // A world of the plugin's own needs no master.
        Fixture g(own({}, ExtCell(0x01000801, 1, 1, ExtCellBody(2, true, 1, 1))));
        OpResult gr = g.ed->Apply(Op(kOp));
        CHECK(gr.ok);
    }
    // A child world (WNAM, whatever its PNAM use bits): its own cells only, not the parent's box (a child with no cells of its
    // own gets the empty values); a child of a master's world likewise.
    {
        const uint32_t W2 = 0x01000810, W3 = 0x01000811, W4 = 0x01000812;
        auto child = [&](uint32_t id, uint32_t parent, uint8_t use, const Bytes& cells) {
            return Join({WorldRec(id, Join({Sub("WNAM", U32Bytes(parent)), Sub("PNAM", Bytes{use, 0})})), cells.empty() ? Bytes{} : Group(id, 1, cells)});
        };
        Bytes parent = Join({WorldRec(W), Group(W, 1, Join({ExtCell(0x01000801, 0, 0, ExtCellBody(2, true, 0, 0)), ExtCell(0x01000802, 10, 10, ExtCellBody(2, true, 10, 10))}))});
        Bytes kids = Join({child(W2, W, 1, Join({ExtCell(0x01000821, 50, 50, ExtCellBody(2, true, 50, 50)), ExtCell(0x01000822, 51, 52, ExtCellBody(2, true, 51, 52))})),
                           child(W3, W, 0x13, {}),
                           child(W4, kWorld, 0, ExtCell(0x01000823, 5, 5, ExtCellBody(2, true, 5, 5)))});
        Bytes in = PluginWith(one, Group(Label("WRLD"), 0, Join({parent, kids})));
        auto p = run(in, W);
        CHECK(p.ok && p.lo == std::make_pair(0.0f, 0.0f) && p.hi == std::make_pair(11 * 4096.0f, 11 * 4096.0f));
        auto a = run(in, W2);
        CHECK(a.lo == std::make_pair(50 * 4096.0f, 50 * 4096.0f) && a.hi == std::make_pair(52 * 4096.0f, 53 * 4096.0f));
        auto b = run(in, W3);
        CHECK(b.lo == std::make_pair(kFltMax, kFltMax) && b.hi == std::make_pair(-kFltMax, -kFltMax));
        auto c = run(in, W4);
        CHECK(c.lo == std::make_pair(5 * 4096.0f, 5 * 4096.0f) && c.hi == std::make_pair(6 * 4096.0f, 6 * 4096.0f));
    }
    std::filesystem::remove_all(dir);
}

void TestCellFields() {
    const std::vector<std::string> one{"Skyrim.esm"};
    const uint32_t W = 0x01000800;
    const char* kOp = R"({"op":"regenerate","what":"cell-fields"})";
    auto plugin = [&](const Bytes& worldExtra, const Bytes& cells) {
        return PluginWith(one, Group(Label("WRLD"), 0, Join({WorldRec(W, worldExtra), Group(W, 1, cells)})));
    };
    // DATA: ORed with 0x02 (the others kept), added when missing; XCLW = FLT_MAX and LTMP none when absent, kept when there.
    {
        Bytes cells = Join({ExtCell(0x01000801, 0, 0, ExtCellBody(0, true, 0, 0)), ExtCell(0x01000802, 1, 0, ExtCellBody(0x10, true, 1, 0, true, true)),
                            ExtCell(0x01000803, 2, 0, ExtCellBody(-1, true, 2, 0)), ExtCell(0x01000804, 3, 0, ExtCellBody(0x0A, true, 3, 0)),
                            ExtCell(0x01000805, 4, 0, ExtCellBody(0, true, 4, 0), kFlagDeleted)});
        Fixture f(plugin({}, cells));
        OpResult r = f.ed->Apply(Op(kOp));
        CHECK(r.ok);
        Bytes out = f.Out();
        CHECK(BytesOf(out, 0x01000801, "DATA") == (Bytes{2, 0}));
        CHECK(BytesOf(out, 0x01000802, "DATA") == (Bytes{0x12, 0}));
        CHECK(BytesOf(out, 0x01000803, "DATA") == (Bytes{2, 0}));
        CHECK(BytesOf(out, 0x01000804, "DATA") == (Bytes{0x0A, 0}));
        CHECK(BytesOf(out, 0x01000801, "XCLW") == Floats({kFltMax}));
        CHECK(BytesOf(out, 0x01000801, "LTMP") == U32Bytes(0));
        CHECK(BytesOf(out, 0x01000802, "XCLW") == Floats({-100.0f}));
        CHECK(BytesOf(out, 0x01000802, "LTMP") == U32Bytes(0x1234));
        // The Creation Kit's order: DATA, XCLC, LTMP, XCLW.
        CHECK(SigsOf(out, 0x01000801) == "DATA XCLC LTMP XCLW");
        CHECK(SigsOf(out, 0x01000803) == "DATA XCLC LTMP XCLW");
        // A deleted cell is left as it is; the XCLC is never touched.
        CHECK(SigsOf(out, 0x01000805) == "DATA XCLC");
        CHECK(BytesOf(out, 0x01000805, "DATA") == (Bytes{0, 0}));
        CHECK(BytesOf(out, 0x01000801, "XCLC") == Xclc(0, 0));
        CHECK(r.counts["cells"] == 4 && r.counts["cells_changed"] == 4);
        Bytes once = out;
        OpResult again = f.ed->Apply(Op(kOp));
        CHECK(again.ok && Same(f.Out(), once));
    }
    // The persistent cell: XCLC (0, 0, 0) when it has none, DATA 2, XCLW, LTMP. One that has an XCLC keeps it.
    {
        Fixture f(plugin({}, Join({PersistentCell(0x01000801, Sub("EDID", Str("P"))), ExtCell(0x01000802, 0, 0, ExtCellBody(2, true, 0, 0, true, true))})));
        OpResult r = f.ed->Apply(Op(kOp));
        CHECK(r.ok);
        Bytes out = f.Out();
        CHECK(BytesOf(out, 0x01000801, "XCLC") == Join({U32Bytes(0), U32Bytes(0), U32Bytes(0)}));
        CHECK(BytesOf(out, 0x01000801, "DATA") == (Bytes{2, 0}));
        CHECK(BytesOf(out, 0x01000801, "XCLW") == Floats({kFltMax}));
        CHECK(SigsOf(out, 0x01000801) == "EDID DATA XCLC LTMP XCLW");
        CHECK(NumOf(out, 0x01000801, "XCLC") == 0 && (FlagsOf(out, 0x01000801) & 0x400));
        Fixture g(plugin({}, PersistentCell(0x01000801, Join({Sub("DATA", Bytes{2, 0}), Sub("XCLC", Xclc(7, 8))}))));
        CHECK(g.ed->Apply(Op(kOp)).ok);
        CHECK(BytesOf(g.Out(), 0x01000801, "XCLC") == Xclc(7, 8));
    }
    // An interior cell is not touched (nor a cell the op has no business with).
    {
        Bytes in = Join({Tes4WithSkyrim(), Group(Label("CELL"), 0, Group(1, 2, Group(0, 3, Rec("CELL", 0, 0x01000801, Sub("DATA", Bytes{1, 0})))))});
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(kOp));
        CHECK(r.ok && Same(f.Out(), in) && r.changes.size() == 1 && r.changes[0].what == "unchanged");
    }
    // A world of the plugin's own gets what a new world is saved with (the bytes the Creation Kit wrote); one it only
    // overrides gets nothing; what the world has is kept.
    {
        Fixture f(plugin({}, {}));
        OpResult r = f.ed->Apply(Op(kOp));
        CHECK(r.ok);
        Bytes out = f.Out();
        CHECK(SigsOf(out, W) == "EDID NAM2 NAM3 NAM4 DNAM MNAM ONAM NAMA DATA");
        CHECK(BytesOf(out, W, "NAM2") == U32Bytes(0x18) && BytesOf(out, W, "NAM3") == U32Bytes(0x18));
        CHECK(BytesOf(out, W, "NAM4") == Floats({0.0f}));
        CHECK(BytesOf(out, W, "DNAM") == Floats({-2048.0f, 0.0f}));
        CHECK(BytesOf(out, W, "MNAM") == Join({U32Bytes(0), U32Bytes(0), U32Bytes(0), U32Bytes(0), Floats({50000.0f, 80000.0f, 50.0f})}));
        CHECK(BytesOf(out, W, "ONAM") == Floats({1.0f, 0.0f, 0.0f, 0.0f}));
        CHECK(BytesOf(out, W, "NAMA") == Floats({1.0f}));
        CHECK(BytesOf(out, W, "DATA") == (Bytes{1}));
        Fixture g(plugin(Join({Sub("NAM4", Floats({7.0f})), Sub("DATA", Bytes{0})}), {}));
        CHECK(g.ed->Apply(Op(kOp)).ok);
        CHECK(BytesOf(g.Out(), W, "NAM4") == Floats({7.0f}) && BytesOf(g.Out(), W, "DATA") == (Bytes{0}));
        Bytes ov = PluginWith(one, Group(Label("WRLD"), 0, WorldRec(kWorld)));
        Fixture h(ov);
        OpResult hr = h.ed->Apply(Op(kOp));
        CHECK(hr.ok && Same(h.Out(), ov));
    }
    // A child world's defaults: what it takes from its parent (the PNAM use bits) is not added.
    {
        auto sigsOf = [&](const Bytes& extra) {
            Fixture f(plugin(extra, {}));
            CHECK(f.ed->Apply(Op(kOp)).ok);
            return " " + SigsOf(f.Out(), W) + " ";
        };
        const Bytes wnam = Sub("WNAM", U32Bytes(0x00000D3C));
        auto has = [](const std::string& s, const char* sig) { return s.find(std::string(" ") + sig + " ") != std::string::npos; };
        std::string land = sigsOf(Join({wnam, Sub("PNAM", Bytes{1, 0})}));
        CHECK(!has(land, "DNAM") && has(land, "NAM4") && has(land, "MNAM") && has(land, "NAM2") && has(land, "NAM3") && has(land, "ONAM") && has(land, "DATA"));
        std::string none = sigsOf(Join({wnam, Sub("PNAM", Bytes{0, 0})}));
        CHECK(has(none, "DNAM") && has(none, "NAM4") && has(none, "MNAM") && has(none, "NAM2"));
        std::string all = sigsOf(Join({wnam, Sub("PNAM", Bytes{0x1F, 0})}));
        CHECK(!has(all, "DNAM") && !has(all, "NAM4") && !has(all, "MNAM") && !has(all, "NAM2") && !has(all, "NAM3") && has(all, "ONAM") && has(all, "NAMA") && has(all, "DATA"));
        // A world with no WNAM (or a null one) has no parent to take from.
        std::string orphan = sigsOf(Sub("PNAM", Bytes{1, 0}));
        CHECK(has(orphan, "DNAM"));
    }
    // RNAM and OFST go (every RNAM), unless keep_rnam_ofst; the old key drop_rnam_ofst: true is a no-op alias.
    {
        Bytes extra = Join({Sub("RNAM", Bytes(8, 1)), Sub("RNAM", Bytes(8, 3)), Sub("OFST", Bytes(8, 2))});  // RNAM: one per cell
        Bytes in = PluginWith(one, Group(Label("WRLD"), 0, WorldRec(kWorld, extra)));
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(kOp));
        CHECK(r.ok && SigsOf(f.Out(), kWorld) == "EDID");
        Fixture k(in);
        CHECK(k.ed->Apply(Op(R"({"op":"regenerate","what":"cell-fields","keep_rnam_ofst":true})")).ok && Same(k.Out(), in));
        Fixture nb(in);
        OpResult nbr = nb.ed->Apply(Op(R"({"op":"regenerate","what":"cell-fields","keep_rnam_ofst":"yes"})"));
        CHECK(!nbr.ok && nbr.code == "bad_op" && Same(nb.Out(), in));
        Fixture o(in);
        CHECK(o.ed->Apply(Op(R"({"op":"regenerate","what":"cell-fields","drop_rnam_ofst":true})")).ok && SigsOf(o.Out(), kWorld) == "EDID");
        Fixture n(in);
        OpResult nr = n.ed->Apply(Op(R"({"op":"regenerate","what":"cell-fields","drop_rnam_ofst":false})"));
        CHECK(!nr.ok && nr.code == "bad_op" && Same(n.Out(), in));
        // An override of a master's world loses them too.
        Bytes ov = PluginWith(one, Group(Label("WRLD"), 0, WorldRec(kWorld, extra)));
        Fixture w(ov);
        CHECK(w.ed->Apply(Op(kOp)).ok && SigsOf(w.Out(), kWorld) == "EDID");
    }
}

void TestRegenerateOp() {
    const auto dir = MakeInfoData();
    const std::vector<std::string> one{"Skyrim.esm"};
    Bytes in = DialPlugin(one, DialTopic(0x01000810, 9, {{0x01000811, -1, false}}));
    // what: a list, a comma string, "all".
    for (const char* spec : {R"({"op":"regenerate","what":["info-chain","cell-fields"]})", R"({"op":"regenerate","what":"world-bounds, info-chain"})",
                             R"({"op":"regenerate","what":"all"})", R"({"op":"regenerate","what":["ALL"]})"}) {
        Fixture f(in, "B.esp");
        f.ed->SetDataFolder(dir.wstring());
        OpResult r = f.ed->Apply(Op(spec));
        int64_t tifc = -2;
        InfosOf(f.Out(), 0x01000810, &tifc);
        CHECK(r.ok && tifc == 1);
    }
    // Refusals leave the document alone: unknown name, none, a name among good ones, a bad key.
    for (const char* spec : {R"({"op":"regenerate","what":"nope"})", R"({"op":"regenerate"})", R"({"op":"regenerate","what":[]})",
                             R"({"op":"regenerate","what":"info-chain,nope"})", R"({"op":"regenerate","what":5})",
                             R"({"op":"regenerate","what":"info-chain","bogus":1})"}) {
        Fixture f(in, "B.esp");
        f.ed->SetDataFolder(dir.wstring());
        OpResult r = f.ed->Apply(Op(spec));
        CHECK(!r.ok && r.code == "bad_op" && Same(f.Out(), in));
    }
    // Undo puts it back.
    {
        Fixture f(in, "B.esp");
        CHECK(f.ed->Apply(Op(R"({"op":"regenerate","what":"info-chain"})")).ok);
        CHECK(!Same(f.Out(), in));
        CHECK(f.ed->Undo() && Same(f.Out(), in));
    }
    std::filesystem::remove_all(dir);
}

// add-record CELL: the Creation Kit stops on saving an exterior or persistent cell without DATA, so those get one with
// the flag it saves them with; an interior cell is as before.
void TestAddRecordCellData() {
    Fixture f(Tes4WithSkyrim());
    CHECK(f.ed->Apply(Op(R"({"op":"add-record","type":"WRLD","edid":"World"})")).ok);  // 000801
    CHECK(f.ed->Apply(Op(R"({"op":"add-record","type":"CELL","edid":"Ext","parent":"Test.esp:000801","grid":[3,-2]})")).ok);  // 000802
    CHECK(BytesOf(f.Out(), 0x01000802, "DATA") == (Bytes{2, 0}));
    CHECK(SigsOf(f.Out(), 0x01000802) == "EDID DATA XCLC");
    CHECK(f.ed->Apply(Op(R"({"op":"add-record","type":"CELL","edid":"P1","parent":"Test.esp:000801","persistentCell":true})")).ok);  // 000803
    CHECK(BytesOf(f.Out(), 0x01000803, "DATA") == (Bytes{2, 0}));
    // A DATA given is kept as given.
    CHECK(f.ed->Apply(Op(R"({"op":"add-record","type":"CELL","parent":"Test.esp:000801","grid":[1,1],"subs":[{"sig":"DATA","raw":"0000"}]})")).ok);  // 000804
    CHECK(BytesOf(f.Out(), 0x01000804, "DATA") == (Bytes{0, 0}));
    // An interior cell: as add-record has always written it (what it is given).
    CHECK(f.ed->Apply(Op(R"({"op":"add-record","type":"CELL","edid":"Inside"})")).ok);  // 000805
    CHECK(BytesOf(f.Out(), 0x01000805, "DATA").empty());
    // Then the regenerated cell-fields have nothing left to add to these but XCLW and LTMP.
    OpResult r = f.ed->Apply(Op(R"({"op":"regenerate","what":"cell-fields"})"));
    CHECK(r.ok);
    CHECK(SigsOf(f.Out(), 0x01000802) == "EDID DATA XCLC LTMP XCLW");
}

// --- review fixes: master lists in another order, opaque bodies, unnamed owners, split INFO groups ---------------------

Bytes CompRec(const char* type, uint32_t id, const Bytes& plain, uint32_t extraFlags = 0) {
    Bytes z;
    ZlibDeflate(plain.data(), plain.size(), &z);
    Bytes body = U32Bytes(static_cast<uint32_t>(plain.size()));
    body.insert(body.end(), z.begin(), z.end());
    return Rec(type, kFlagCompressed | extraFlags, id, body);
}
// A compressed record whose body will not inflate.
Bytes BadRec(const char* type, uint32_t id) { return Rec(type, kFlagCompressed, id, Join({U32Bytes(64), Bytes(12, 0xAB)})); }

Bytes ExtCellRec(int x, int y, const Bytes& rec) { return Group(Packed(x, y, 5), 4, Group(Packed(x, y, 3), 5, rec)); }

void TestInfoChainMasterLists() {
    auto dir = MakeInfoData();
    WriteBytes(dir / L"X.esp", PluginWith({"Skyrim.esm"}, {}));
    // B lists A.esp as master 2 (A lists only Skyrim.esm; A's own INFOs are 01 in A, 02 in B): A's INFOs are remapped.
    const std::vector<std::string> bm{"Skyrim.esm", "X.esp", "A.esp"};
    const uint32_t AN1 = 0x02000800, AN2 = 0x02000801, BN = 0x03000800;
    {
        Bytes in = DialPlugin(bm, DialTopic(kTopic, 9, {{AN2, -1, false}, {BN, -1, false}}));
        Fixture f(in, "B.esp");
        f.ed->SetDataFolder(dir.wstring());
        OpResult r = f.ed->Apply(Op(R"({"op":"regenerate","what":"info-chain"})"));
        int64_t tifc = -2;
        auto got = InfosOf(f.Out(), kTopic, &tifc);
        CHECK(r.ok);
        CHECK(tifc == 6);
        CHECK((got == std::vector<InfoOut>{{AN2, AN1, false}, {BN, AN2, false}}));
        // An INFO of A's chain that B overrides with a PNAM of 0 goes first.
        Bytes in2 = DialPlugin(bm, DialTopic(kTopic, 9, {{AN1, 0, false}}));
        Fixture g(in2, "B.esp");
        g.ed->SetDataFolder(dir.wstring());
        CHECK(g.ed->Apply(Op(R"({"op":"regenerate","what":"info-chain"})")).ok);
        got = InfosOf(g.Out(), kTopic, &tifc);
        CHECK((got == std::vector<InfoOut>{{AN1, 0, false}}) && tifc == 5);
    }
    std::filesystem::remove_all(dir);
}

void TestInfoChainUnnamedAndSplit() {
    auto dir = MakeInfoData();
    // M.esp lists Z.esp as its master 1; Z's INFO is 01000800 in M, M's own is 02000800.
    const uint32_t ZI = 0x01000800, MI = 0x02000800;
    WriteBytes(dir / L"M.esp", DialPlugin({"Skyrim.esm", "Z.esp"}, DialTopic(kTopic, 4, {{ZI, kV3, false}, {MI, ZI, false}})));
    WriteBytes(dir / L"M2.esp", DialPlugin({"Skyrim.esm", "Z.esp"}, DialTopic(kTopic, 4, {{MI, ZI, false}})));  // PNAM names Z's INFO
    const std::vector<std::string> onM{"Skyrim.esm", "M.esp"}, onM2{"Skyrim.esm", "M2.esp"};
    const uint32_t BI = 0x02000900;
    for (const auto& masters : {onM, onM2}) {
        Bytes in = DialPlugin(masters, DialTopic(kTopic, 3, {{BI, -1, false}}));
        Fixture f(in, "B.esp");
        f.ed->SetDataFolder(dir.wstring());
        OpResult r = f.ed->Apply(Op(R"({"op":"regenerate","what":"info-chain"})"));
        CHECK(!r.ok && r.code == "unnamed_form" && r.message.find("Z.esp") != std::string::npos);
        CHECK(Same(f.Out(), in));
        // Through "all" as well: nothing of the run stays.
        Fixture g(in, "B.esp");
        g.ed->SetDataFolder(dir.wstring());
        r = g.ed->Apply(Op(R"({"op":"regenerate","what":"all"})"));
        CHECK(!r.ok && r.code == "unnamed_form" && Same(g.Out(), in));
    }
    // A topic the plugin holds no INFO of needs no chain: nothing is refused.
    {
        Bytes in = DialPlugin(onM, DialTopic(kTopic, 4, {}));
        Fixture f(in, "B.esp");
        f.ed->SetDataFolder(dir.wstring());
        CHECK(f.ed->Apply(Op(R"({"op":"regenerate","what":"info-chain"})")).ok);
    }
    // INFOs of a topic in two groups, or in a group away from its DIAL: refused, the document unchanged.
    {
        const uint32_t T = 0x01000810, T2 = 0x01000820;
        const std::vector<std::string> one{"Skyrim.esm"};
        Bytes d1 = Rec("DIAL", 0, T, Join({Sub("EDID", Str("T")), Sub("TIFC", U32Bytes(1))}));
        Bytes d2 = Rec("DIAL", 0, T2, Join({Sub("EDID", Str("T2")), Sub("TIFC", U32Bytes(1))}));
        Bytes two = DialPlugin(one, Join({d1, Group(T, 7, InfoRecs({{0x01000811, -1, false}})), Group(T, 7, InfoRecs({{0x01000812, -1, false}}))}));
        Bytes away = DialPlugin(one, Join({d1, d2, Group(T, 7, InfoRecs({{0x01000811, -1, false}}))}));
        for (const Bytes& in : {two, away}) {
            Fixture f(in, "B.esp");
            f.ed->SetDataFolder(dir.wstring());
            OpResult r = f.ed->Apply(Op(R"({"op":"regenerate","what":"info-chain"})"));
            CHECK(!r.ok && r.code == "split_info_group" && Same(f.Out(), in));
            Fixture g(in, "B.esp");
            g.ed->SetDataFolder(dir.wstring());
            r = g.ed->Apply(Op(R"({"op":"regenerate","what":"all"})"));
            CHECK(!r.ok && r.code == "split_info_group" && Same(g.Out(), in));
        }
        // An empty extra group holds nothing to lose: fine.
        Bytes empty = DialPlugin(one, Join({d1, Group(T, 7, InfoRecs({{0x01000811, -1, false}})), d2, Group(T2, 7, {})}));
        Fixture h(empty, "B.esp");
        h.ed->SetDataFolder(dir.wstring());
        CHECK(h.ed->Apply(Op(R"({"op":"regenerate","what":"info-chain"})")).ok);
    }
    std::filesystem::remove_all(dir);
}

void TestInfoChainCompressed() {
    auto dir = TestTemp() / L"regen_info_comp";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    auto infoBody = [](int64_t pnam) {
        Bytes b = Sub("EDID", Str("I"));
        if (pnam >= 0) b = Join({b, Sub("PNAM", U32Bytes(static_cast<uint32_t>(pnam)))});
        return b;
    };
    // The master's INFOs are compressed; V2 and V3 carry a PNAM.
    Bytes minfos = Join({CompRec("INFO", kV1, infoBody(-1)), CompRec("INFO", kV2, infoBody(kV1)), CompRec("INFO", kV3, infoBody(kV2))});
    WriteBytes(dir / L"Skyrim.esm", PluginWith({}, Group(Label("DIAL"), 0, Join({Rec("DIAL", 0, kTopic, Join({Sub("EDID", Str("T")), Sub("TIFC", U32Bytes(3))})), Group(kTopic, 7, minfos)})), 1));
    // The plugin's own INFOs are compressed too: a new one, then V2; both end up chained.
    const uint32_t N1 = 0x01000800;
    Bytes in = DialPlugin({"Skyrim.esm"}, Join({Rec("DIAL", 0, kTopic, Join({Sub("EDID", Str("T")), Sub("TIFC", U32Bytes(9))})),
                                                 Group(kTopic, 7, Join({CompRec("INFO", N1, infoBody(0x12345)), CompRec("INFO", kV2, infoBody(-1))}))}));
    Fixture f(in, "B.esp");
    f.ed->SetDataFolder(dir.wstring());
    OpResult r = f.ed->Apply(Op(R"({"op":"regenerate","what":"info-chain"})"));
    CHECK(r.ok);
    int64_t tifc = -2;
    auto got = InfosOf(f.Out(), kTopic, &tifc);
    // chain: V1 V2 V3 (the master's); N1's PNAM names no INFO of the chain: N1 goes first; V2 has no PNAM: it moves to the end.
    CHECK(tifc == 4);
    CHECK((got == std::vector<InfoOut>{{N1, 0, false}, {kV2, kV3, false}}));
    // A master INFO that will not inflate is refused, nothing changes.
    Bytes minfosBad = Join({CompRec("INFO", kV1, infoBody(-1)), BadRec("INFO", kV2)});
    // (Skyrim.esm is shared by path across editors, so the broken copy goes in a folder of its own.)
    auto bad = TestTemp() / L"regen_info_comp_bad";
    std::filesystem::create_directories(bad);
    WriteBytes(bad / L"Skyrim.esm", PluginWith({}, Group(Label("DIAL"), 0, Join({Rec("DIAL", 0, kTopic, Sub("EDID", Str("T"))), Group(kTopic, 7, minfosBad)})), 1));
    Fixture g(in, "B.esp");
    g.ed->SetDataFolder(bad.wstring());
    r = g.ed->Apply(Op(R"({"op":"regenerate","what":"info-chain"})"));
    CHECK(!r.ok && r.code == "opaque_record" && Same(g.Out(), in));
    std::filesystem::remove_all(bad);
    std::filesystem::remove_all(dir);
}

void TestWorldBoundsMasterListsAndCompressed() {
    auto dir = TestTemp() / L"regen_world_lists";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    const Bytes skyrimCells = Join({ExtCell(0x00000901, -3, -3, ExtCellBody(2, true, -3, -3)), ExtCell(0x00000902, 2, 2, ExtCellBody(2, true, 2, 2)),
                                    ExtCell(0x00000903, 0, 0, ExtCellBody(2, true, 0, 0))});
    WriteBytes(dir / L"Skyrim.esm", PluginWith({}, Group(Label("WRLD"), 0, Join({WorldRec(kWorld), Group(kWorld, 1, skyrimCells)})), 1));
    // M.esp lists its masters the other way round (Other.esp, Skyrim.esm): Skyrim is 01 there. It adds the cell
    // (9,9) as 02000900 and deletes Skyrim's (2,2).
    Bytes mcells = Join({ExtCell(0x02000900, 9, 9, ExtCellBody(2, true, 9, 9)), ExtCell(0x01000902, 2, 2, {}, kFlagDeleted)});
    WriteBytes(dir / L"M.esp", PluginWith({"Other.esp", "Skyrim.esm"}, Group(Label("WRLD"), 0, Join({WorldRec(0x01000D3C), Group(0x01000D3C, 1, mcells)}))));
    const std::vector<std::string> bm{"Skyrim.esm", "M.esp"};  // here Skyrim is 00 and M is 01; B is 02
    const char* kOp = R"({"op":"regenerate","what":"world-bounds"})";
    auto run = [&](const Bytes& cells) {
        Bytes in = PluginWith(bm, Group(Label("WRLD"), 0, Join({WorldRec(kWorld), Group(kWorld, 1, cells)})));
        Fixture f(in);
        f.ed->SetDataFolder(dir.wstring());
        OpResult r = f.ed->Apply(Op(kOp));
        Bytes out = f.Out();
        return std::make_tuple(r.ok, Pair(BytesOf(out, kWorld, "NAM0")), Pair(BytesOf(out, kWorld, "NAM9")));
    };
    const float S = 4096.0f;
    {
        // The cell deleted in M (a later master) is gone; M's new cell counts; B's own too.
        auto [ok, lo, hi] = run(ExtCell(0x02000901, -5, 1, ExtCellBody(2, true, -5, 1)));
        CHECK(ok && lo == std::make_pair(-5 * S, -3 * S) && hi == std::make_pair(10 * S, 10 * S));
        // B deletes M's cell, written as B names it (01000900): the master lists differ, the cell is still found.
        auto [ok2, lo2, hi2] = run(Join({ExtCell(0x02000901, -5, 1, ExtCellBody(2, true, -5, 1)), ExtCell(0x01000900, 9, 9, {}, kFlagDeleted)}));
        CHECK(ok2 && lo2 == std::make_pair(-5 * S, -3 * S) && hi2 == std::make_pair(1 * S, 2 * S));
        // B brings Skyrim's (2,2) back (an override that M deleted).
        auto [ok3, lo3, hi3] = run(ExtCell(0x00000902, 2, 2, ExtCellBody(2, true, 2, 2)));
        CHECK(ok3 && hi3 == std::make_pair(10 * S, 10 * S));
    }
    // Compressed CELLs: in a master, and in the plugin itself.
    {
        WriteBytes(dir / L"Skyrim.esm", PluginWith({}, Group(Label("WRLD"), 0, Join({WorldRec(kWorld),
                                                  Group(kWorld, 1, ExtCellRec(10, 10, CompRec("CELL", 0x00000901, ExtCellBody(2, true, 10, 10))))})), 1));
        WriteBytes(dir / L"M.esp", PluginWith({"Skyrim.esm"}, {}));
        Bytes own = ExtCellRec(12, 3, CompRec("CELL", 0x02000901, ExtCellBody(0, true, 12, 3)));
        Bytes in = PluginWith(bm, Group(Label("WRLD"), 0, Join({WorldRec(kWorld), Group(kWorld, 1, own)})));
        Fixture f(in);
        f.ed->SetDataFolder(dir.wstring());
        OpResult r = f.ed->Apply(Op(R"({"op":"regenerate","what":["world-bounds","cell-fields"]})"));
        CHECK(r.ok);
        CHECK(Pair(BytesOf(f.Out(), kWorld, "NAM0")) == std::make_pair(10 * S, 3 * S));
        CHECK(Pair(BytesOf(f.Out(), kWorld, "NAM9")) == std::make_pair(13 * S, 11 * S));
        // The compressed own cell was edited: DATA got its bit, LTMP and XCLW were added.
        CHECK(BytesOf(f.Out(), 0x02000901, "DATA") == (Bytes{2, 0}));
        CHECK(SigsOf(f.Out(), 0x02000901) == "DATA XCLC LTMP XCLW");
        // A master cell that will not inflate: refused, nothing changes.
        auto bad = TestTemp() / L"regen_world_lists_bad";
        std::filesystem::create_directories(bad);
        WriteBytes(bad / L"Skyrim.esm", PluginWith({}, Group(Label("WRLD"), 0, Join({WorldRec(kWorld), Group(kWorld, 1, ExtCellRec(10, 10, BadRec("CELL", 0x00000901)))})), 1));
        WriteBytes(bad / L"M.esp", PluginWith({"Skyrim.esm"}, {}));
        Fixture g(in);
        g.ed->SetDataFolder(bad.wstring());
        r = g.ed->Apply(Op(R"({"op":"regenerate","what":"world-bounds"})"));
        CHECK(!r.ok && r.code == "opaque_record" && Same(g.Out(), in));
        std::filesystem::remove_all(bad);
    }
    std::filesystem::remove_all(dir);
}

void TestCellFieldsOwnership() {
    const std::vector<std::string> one{"Skyrim.esm"};
    const char* kOp = R"({"op":"regenerate","what":"cell-fields"})";
    // An override (a master's cell) gets DATA 0x02 and nothing else; a new cell gets the lot.
    Bytes cells = Join({ExtCell(0x00000901, 0, 0, ExtCellBody(0, true, 0, 0)), ExtCell(0x00000902, 1, 0, ExtCellBody(-1, true, 1, 0)),
                        PersistentCell(0x00000D74, Sub("EDID", Str("P"))), ExtCell(0x01000801, 2, 0, ExtCellBody(-1, true, 2, 0))});
    Bytes in = PluginWith(one, Group(Label("WRLD"), 0, Join({WorldRec(kWorld), Group(kWorld, 1, cells)})));
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(kOp));
    CHECK(r.ok);
    Bytes out = f.Out();
    CHECK(SigsOf(out, 0x00000901) == "DATA XCLC" && BytesOf(out, 0x00000901, "DATA") == (Bytes{2, 0}));
    CHECK(SigsOf(out, 0x00000902) == "DATA XCLC" && BytesOf(out, 0x00000902, "DATA") == (Bytes{2, 0}));
    CHECK(SigsOf(out, 0x00000D74) == "EDID DATA" && BytesOf(out, 0x00000D74, "DATA") == (Bytes{2, 0}));
    CHECK(SigsOf(out, 0x01000801) == "DATA XCLC LTMP XCLW");
    CHECK(r.counts["cells"] == 4 && r.counts["cells_changed"] == 4);
    // worlds_changed counts a world once, though two parts of the op changed it.
    Bytes own = PluginWith(one, Group(Label("WRLD"), 0, Join({WorldRec(0x01000800), Group(0x01000800, 1, ExtCell(0x01000801, 1, 1, ExtCellBody(2, true, 1, 1)))})));
    Fixture g(own);
    OpResult gr = g.ed->Apply(Op(R"({"op":"regenerate","what":["cell-fields","world-bounds"]})"));
    CHECK(gr.ok && gr.counts["worlds_changed"] == 1);
    Fixture h(own);
    gr = h.ed->Apply(Op(R"({"op":"regenerate","what":["world-bounds"]})"));
    CHECK(gr.ok && gr.counts["worlds_changed"] == 1);
}

void RunCkRegenTests() {
    TestSeqEntries();
    TestSeqWrite();
    TestInfoChain();
    TestWorldBounds();
    TestCellFields();
    TestRegenerateOp();
    TestAddRecordCellData();
    TestInfoChainMasterLists();
    TestInfoChainUnnamedAndSplit();
    TestInfoChainCompressed();
    TestWorldBoundsMasterListsAndCompressed();
    TestCellFieldsOwnership();
}
