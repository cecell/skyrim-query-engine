// ESMification (skqe-w esmify): each rule on a fixture that has one case of it, the finished file, the load order, refusals,
// --with-masters, repair of a plugin flagged without the fixes, rollback, and the verifier against files broken on purpose.

namespace esmify_tests {

using persist::Ref;
using persist::Top;
using persist::Vmad;

constexpr uint32_t kRock = 0x00000A01, kUnique = 0x00000A02;

Bytes Tes4(std::initializer_list<const char*> masters, uint32_t flags = 0, const Bytes& extra = {}) {
    Bytes b = Sub("HEDR", Hedr(1.71f, 1, 0x900));
    for (const char* m : masters) b = Join({b, Sub("MAST", Str(m)), Sub("DATA", Bytes(8, 0))});
    return Rec("TES4", flags, 0, Join({b, extra, Sub("INTV", U32Bytes(1))}));
}

Bytes InteriorCells(const Bytes& cells) { return Top("CELL", Group(0, 2, Group(0, 3, cells))); }

Bytes InteriorCell(uint32_t id, const Bytes& temporary, const Bytes& persistent = {}) {
    Bytes kids;
    if (!persistent.empty()) kids = Join({kids, Group(id, 8, persistent)});
    if (!temporary.empty()) kids = Join({kids, Group(id, 9, temporary)});
    Bytes cell = Rec("CELL", 0, id, Join({Sub("EDID", Str("Inside")), Sub("DATA", Bytes{1, 0})}));
    return kids.empty() ? cell : Join({cell, Group(id, 6, kids)});
}

Bytes Stat(uint32_t id, const char* edid, int16_t size = 10) {
    Bytes obnd;
    for (int16_t v : {int16_t(-size), int16_t(-size), int16_t(-size), size, size, size}) U16(&obnd, static_cast<uint16_t>(v));
    return Rec("STAT", 0, id, Join({Sub("EDID", Str(edid)), Sub("OBND", obnd)}));
}

// Skyrim.esm: a rock, a unique NPC; Tamriel (its RNAM lists 000913 as a large reference) with its persistent cell 000A00 (persistent 000A10), the grid cell 000910 with the
// temporary references 000913 and 000914 and a LAND; the interior cell 000920 with the persistent 000921.
Bytes Skyrim() {
    Bytes acbs(24, 0);
    acbs[0] = 0x20;  // Unique
    Bytes persistentCell = Join({Rec("CELL", 0x400, 0xA00, Join({Sub("DATA", Bytes{2, 0}), Sub("XCLC", Xclc(0, 0))})), Group(0xA00, 6, Group(0xA00, 8, Ref("REFR", 0x400, 0xA10, kRock)))});
    Bytes grid = GridCell(0x910, 0, 0, Join({Rec("LAND", 0, 0x911, Sub("DATA", U32Bytes(0))), Ref("REFR", 0, 0x913, kRock), Ref("REFR", 0, 0x914, kRock)}));
    return TrueCount(Join({Tes4({}, 1), Top("STAT", Stat(kRock, "Rock")), Top("NPC_", Rec("NPC_", 0, kUnique, Join({Sub("EDID", Str("Somebody")), Sub("ACBS", acbs)}))),
                           InteriorCells(InteriorCell(0x920, {}, Ref("REFR", 0x400, 0x921, kRock))), Top("WRLD", World(0xD3C, "Tamriel", Join({persistentCell, grid}), Sub("RNAM", Ids({0, 1, 0x913, 0}))))}));
}

// Test.esp, one case of each rule (own forms 01xxxxxx):
//   801 linked by Dep.esp's script (exterior)            E-01     802 nothing
//   803 persistent in the grid cell's own group          E-04     910 the override of the grid cell
//   810 an exterior cell the quest's script names        E-31     913 changed, 914 deleted: ONAM
//   821 a forced alias of the quest (interior)           E-01     822 persistent among the temporary ones  E-05
//   823 has a script                                     E-33     824 a unique actor                       E-06
//   825 named by a compiled script                       E-02     826 named by a config                    E-02
//   827 nothing                                                   921 a temporary change of a persistent one  E-03
// Tamriel has an OFST (E-07).
Bytes TestPlugin(uint32_t flags = 0, const char* master = "Skyrim.esm") {
    const uint32_t rock = kRock;
    Bytes grid = GridCell(0x910, 0, 0,
                          Join({Ref("REFR", 0, 0x913, rock, {}, 300, 300), Ref("REFR", 0x20, 0x914, rock), Ref("REFR", 0, 0x01000801, rock), Ref("REFR", 0, 0x01000802, rock)}),
                          Ref("REFR", 0x400, 0x01000803, rock));
    Bytes own = GridCell(0x01000810, 40, -3);
    Bytes world = World(0xD3C, "Tamriel", Join({grid, own}), Sub("OFST", U32Bytes(0x1234)));
    Bytes inside = InteriorCell(0x01000820, Join({Ref("REFR", 0, 0x01000821, rock), Ref("REFR", 0x400, 0x01000822, rock), Ref("REFR", 0, 0x01000823, rock, Sub("VMAD", Vmad(0))),
                                                  Ref("ACHR", 0, 0x01000824, kUnique), Ref("REFR", 0, 0x01000825, rock), Ref("REFR", 0, 0x01000826, rock), Ref("REFR", 0, 0x01000827, rock)}));
    Bytes quest = Rec("QUST", 0, 0x01000830, Join({Sub("EDID", Str("Quest")), Sub("VMAD", Vmad(0x01000810)), Sub("ALFR", U32Bytes(0x01000821))}));
    return TrueCount(Join({Tes4({master}, flags), Top("STAT", Stat(kRock, "Rock", 20)), InteriorCells(Join({InteriorCell(0x920, Ref("REFR", 0, 0x921, rock, {}, 200, 200)), inside})),
                           Top("WRLD", world), Top("QUST", quest)}));
}

struct Fixture {
    std::filesystem::path temp, data, out;
    explicit Fixture(const wchar_t* name) : temp(TestTemp() / name), data(temp / L"Data"), out(temp / L"out") {
        std::error_code ec;
        std::filesystem::remove_all(temp, ec);
        std::filesystem::create_directories(data / L"Scripts");
        WriteBytes(data / L"Skyrim.esm", Skyrim());
        WriteBytes(data / L"Test.esp", TestPlugin());
        // Dep.esp (master Test.esp only): a script property names 000801.
        WriteBytes(data / L"Dep.esp", TrueCount(Join({Tes4({"Test.esp"}), Top("ACTI", Rec("ACTI", 0, 0x01000800, Join({Sub("EDID", Str("Lever")), Sub("VMAD", Vmad(0x00000801))})))})));
        // Other.esp loads before Test.esp and changes the rock and the reference 000913.
        WriteBytes(data / L"Other.esp", TrueCount(Join({Tes4({"Skyrim.esm"}), Top("STAT", Stat(kRock, "Rock", 30)),
                                                        Top("WRLD", World(0xD3C, "Tamriel", GridCell(0x910, 0, 0, Ref("REFR", 0, 0x913, kRock, {}, 500, 500))))})));
        const std::string pex = pexfx::ScriptWith("Finder", {}, {{"OnInit", {pexfx::Call({"Game", "GetFormFromFile", {{'i', "", 0x825}, {'s', "Test.esp"}}})}}});
        WriteBytes(data / L"Scripts" / L"finder.pex", Bytes(pex.begin(), pex.end()));
        WriteText(data / L"Things_DISTR.ini", "Item = 0x826~Test.esp|NONE\n");
        WriteText(data / L"Things_SWAP.ini", "[References]\n0x827~Test.esp|0x800~Dep.esp\n");  // compared as a reference loads: nothing to keep
        WriteText(temp / L"lo.txt", "*Other.esp\n*Test.esp\n*Dep.esp\n");
    }
    ~Fixture() {
        std::error_code ec;
        std::filesystem::remove_all(temp, ec);
    }
    std::string Run(const std::wstring& sub, int* rc, const std::wstring& more = L"", const wchar_t* plugin = L"Test.esp") {
        std::wstring a = L"esmify " + sub + L" --data \"" + data.wstring() + L"\" --plugin \"" + plugin + L"\" --load-order \"" + (temp / L"lo.txt").wstring() + L"\" " + more;
        if (sub == L"run") a += L" --out \"" + out.wstring() + L"\"";
        return E4RunBoth(a, rc);
    }
};

bool Has(const std::string& s, const char* what) { return s.find(what) != std::string::npos; }

std::unique_ptr<Document> Opened(const std::filesystem::path& p) {
    std::string err;
    return Document::Open(p.wstring(), &err);
}

// "flags/group types outermost first" of a record: "400:0,1,6,8". "" when it is not there.
std::string Where(const Document& d, uint32_t id) {
    const auto* f = d.Find(id);
    if (!f || f->size() != 1) return "";
    std::vector<const Node*> chain;
    const Node* n = d.At(f->front(), &chain);
    char b[16];
    snprintf(b, sizeof b, "%X:", n->flags());
    std::string s = b;
    for (size_t i = 1; i + 1 < chain.size(); ++i) s += (i > 1 ? "," : "") + std::to_string(chain[i]->groupType());
    return s;
}

void TestRun() {
    Fixture f(L"skqeedit_esmify_run");
    const auto dataBefore = E4Tree(f.data);
    int rc = -1;
    const std::string text = f.Run(L"run", &rc);
    CHECK(rc == 0);
    if (rc != 0) printf("%s\n", text.c_str());
    CHECK(E4Tree(f.data) == dataBefore);
    const auto d = Opened(f.out / L"Test.esp");
    CHECK(d != nullptr);
    if (!d) return;
    CHECK((d->tes4()->flags() & 1) == 1);
    // Exterior ones under the world's persistent cell (a copy of Skyrim.esm's), interior ones in their cell's persistent group.
    CHECK(Where(*d, 0xA00) == "400:0,1");
    CHECK(Where(*d, 0x01000801) == "400:0,1,6,8");
    CHECK(Where(*d, 0x01000803) == "400:0,1,6,8");
    for (uint32_t id : {0x01000821u, 0x01000822u, 0x01000824u, 0x01000825u, 0x01000826u, 0x921u}) CHECK(Where(*d, id) == "400:0,2,3,6,8");
    // The rest as it was.
    CHECK(Where(*d, 0x01000802) == "0:0,1,4,5,6,9");
    CHECK(Where(*d, 0x913) == "0:0,1,4,5,6,9");
    CHECK(Where(*d, 0x914) == "20:0,1,4,5,6,9");
    CHECK(Where(*d, 0x01000823) == "0:0,2,3,6,9");
    CHECK(Where(*d, 0x01000827) == "0:0,2,3,6,9");
    // ONAM: the changed and the deleted temporary override, not the one that became persistent. No OFST.
    const Bytes file = ReadBytes(f.out / L"Test.esp");
    CHECK(Tes4Sub(file, "ONAM") == Ids({0x913, 0x914}));
    CHECK(SubBytes(file, 0xD3C, "OFST").empty());
    CHECK(U32At(Tes4Sub(file, "HEDR"), 4) == d->CountForHedr());
    // Reported, not changed.
    const std::string report = [&] {
        std::string t;
        for (const auto& e : std::filesystem::directory_iterator(f.out / L"ESLification" / L"projects")) {
            const Bytes b = ReadBytes(e.path() / L"report.txt");
            t.assign(b.begin(), b.end());
        }
        return t;
    }();
    CHECK(Has(report, "E-31") && Has(report, "Test.esp:000810 CELL"));
    CHECK(Has(report, "E-33") && Has(report, "Test.esp:000823"));
    CHECK(Has(report, "in Dep.esp"));
    CHECK(Has(report, "Scripts\\finder.pex (OnInit) names it"));
    CHECK(Has(report, "Things_DISTR.ini:1 names it"));
    // Other.esp's plain copies of the rock, 000913, the cell and the world win now; the first two differ.
    CHECK(Has(report, "loses 4 record(s); 2 hold different data"));
    CHECK(Has(report, "Other.esp: 2 different, 2 the same"));
    // The finished file needs nothing more; a second run writes nothing.
    f.Run(L"check", &rc, L"--overlay \"" + f.out.wstring() + L"\"");
    CHECK(rc == 0);
    const auto outBefore = E4Tree(f.out)["test.esp"];
    const std::string again = f.Run(L"run", &rc);
    CHECK(rc == 0 && Has(again, "nothing to do, nothing written"));
    CHECK(E4Tree(f.out)["test.esp"] == outBefore);
}

void TestPlanAndDryRun() {
    Fixture f(L"skqeedit_esmify_plan");
    int rc = -1;
    const auto plan = f.temp / L"plan";
    const std::string text = f.Run(L"plan", &rc, L"--out-plan \"" + plan.wstring() + L"\"");
    CHECK(rc == 0 && Has(text, "can be converted"));
    CHECK(std::filesystem::exists(plan / L"report.txt") && std::filesystem::exists(plan / L"report.json") && std::filesystem::exists(plan / L"load_order_changes.csv"));
    CHECK(!std::filesystem::exists(plan / L"staging"));
    f.Run(L"run", &rc, L"--dry-run");
    CHECK(rc == 0 && !std::filesystem::exists(f.out / L"Test.esp"));
    // Never into Data.
    E4RunBoth(L"esmify run --data \"" + f.data.wstring() + L"\" --plugin Test.esp --out \"" + (f.data / L"sub").wstring() + L"\"", &rc);
    CHECK(rc == 2 && !std::filesystem::exists(f.data / L"sub"));
    // --persist and --persist-scripted; a form that is no reference is refused.
    f.Run(L"run", &rc, L"--persist Test.esp:000827 --persist-scripted");
    CHECK(rc == 0);
    if (const auto d = Opened(f.out / L"Test.esp")) {
        CHECK(Where(*d, 0x01000827) == "400:0,2,3,6,8");
        CHECK(Where(*d, 0x01000823) == "400:0,2,3,6,8");
    }
    const std::string bad = f.Run(L"check", &rc, L"--persist Test.esp:000830");
    CHECK(rc == 2 && Has(bad, "no placed reference"));
}

void TestRefusals() {
    Fixture f(L"skqeedit_esmify_refuse");
    int rc = -1;
    auto refused = [&](const Bytes& plugin, const char* what) {
        WriteBytes(f.data / L"Test.esp", plugin);
        const std::string t = f.Run(L"run", &rc);
        CHECK(rc == 2);
        CHECK(Has(t, what));
        if (!Has(t, what)) printf("expected %s in:\n%s\n", what, t.c_str());
        CHECK(!std::filesystem::exists(f.out / L"Test.esp"));
    };
    auto worldWith = [&](const Bytes& kids) { return TrueCount(Join({Tes4({"Skyrim.esm"}), Top("WRLD", World(0xD3C, "Tamriel", kids))})); };
    const Bytes ref = Ref("REFR", 0, 0x01000801, kRock);
    const Bytes cell = Rec("CELL", 0, 0x01000810, Join({Sub("DATA", Bytes{0, 0}), Sub("XCLC", Xclc(40, -3))}));
    // E-21: the wrong block, the wrong sub-block, a grid twice, an unmarked persistent cell, a marked grid cell, no world record.
    refused(worldWith(Group(Packed(0, 0, 5), 4, Group(Packed(40, -3, 3), 5, cell))), "another block");
    refused(worldWith(Group(Packed(40, -3, 5), 4, Group(Packed(0, 0, 3), 5, cell))), "another block");
    refused(worldWith(Join({GridCell(0x01000810, 1, 1), GridCell(0x01000811, 1, 1)})), "only finds the first");
    refused(worldWith(Rec("CELL", 0, 0x01000810, Sub("DATA", Bytes{0, 0}))), "not marked persistent");
    refused(worldWith(Group(Packed(40, -3, 5), 4, Group(Packed(40, -3, 3), 5, Rec("CELL", 0x400, 0x01000810, Join({Sub("DATA", Bytes{0, 0}), Sub("XCLC", Xclc(40, -3))}))))), "marked persistent");
    refused(TrueCount(Join({Tes4({"Skyrim.esm"}), Top("WRLD", Group(0xD3C, 1, GridCell(0x01000810, 1, 1)))})), "no world record");
    // E-22: what the cell load does not read.
    auto inside = [&](const Bytes& kids) {
        return TrueCount(Join({Tes4({"Skyrim.esm"}), InteriorCells(Join({Rec("CELL", 0, 0x01000820, Sub("DATA", Bytes{1, 0})), Group(0x01000820, 6, kids)}))}));
    };
    const uint32_t c = 0x01000820;
    refused(inside(Join({Group(c, 10, ref), Group(c, 9, Ref("REFR", 0, 0x01000802, kRock))})), "Visible When Distant");
    refused(inside(Join({Group(c, 8, Ref("REFR", 0x400, 0x01000802, kRock)), Group(c, 8, Ref("REFR", 0x400, 0x01000803, kRock)), Group(c, 9, ref)})), "does not reach the temporary");
    refused(inside(Group(c, 9, Join({Rec("STAT", 0, 0x01000809, Sub("EDID", Str("S"))), ref}))), "stops reading the cell");
    // Temporary before persistent is read: not refused.
    WriteBytes(f.data / L"Test.esp", inside(Join({Group(c, 9, ref), Group(c, 8, Ref("REFR", 0x400, 0x01000802, kRock))})));
    f.Run(L"check", &rc);
    CHECK(!Has(f.Run(L"check", &rc), "REFUSED"));
    // E-23: a record twice, a missing master.
    refused(TrueCount(Join({Tes4({"Skyrim.esm"}), Top("STAT", Join({Stat(0x01000800, "A"), Stat(0x01000800, "B")}))})), "in the plugin twice");
    refused(TrueCount(Join({Tes4({"Nowhere.esm"}), Top("STAT", Stat(0x01000800, "A"))})), "is not in the data folder");
}

// Test.esp made a dependent of the plain Base.esp: refused, then both converted, the master first.
void TestWithMasters() {
    Fixture f(L"skqeedit_esmify_chain");
    // Base.esp: an interior cell with the temporary 000801; Test.esp changes it, and its form list names it.
    WriteBytes(f.data / L"Base.esp", TrueCount(Join({Tes4({"Skyrim.esm"}), InteriorCells(InteriorCell(0x01000820, Join({Ref("REFR", 0, 0x01000801, kRock), Ref("REFR", 0, 0x01000802, kRock)})))})));
    WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm", "Base.esp"}), InteriorCells(InteriorCell(0x01000820, Ref("REFR", 0, 0x01000801, kRock, {}, 700, 700))),
                                                     Top("FLST", Rec("FLST", 0, 0x02000800, Join({Sub("EDID", Str("L")), Sub("LNAM", U32Bytes(0x01000801))})))})));
    WriteText(f.temp / L"lo.txt", "*Other.esp\n*Base.esp\n*Test.esp\n");
    int rc = -1;
    std::string t = f.Run(L"run", &rc);
    CHECK(rc == 2 && Has(t, "Base.esp is a master of the plugin and has no ESM flag") && !std::filesystem::exists(f.out / L"Test.esp"));
    t = f.Run(L"run", &rc, L"--with-masters");
    CHECK(rc == 0);
    const auto base = Opened(f.out / L"Base.esp"), test = Opened(f.out / L"Test.esp");
    CHECK(base && test);
    if (!base || !test) return;
    CHECK((base->tes4()->flags() & 1) && (test->tes4()->flags() & 1));
    CHECK(Where(*base, 0x01000801) == "400:0,2,3,6,8");
    CHECK(Where(*base, 0x01000802) == "0:0,2,3,6,9");
    CHECK(Where(*test, 0x01000801) == "400:0,2,3,6,8");
}

// What is only reported: large references, a deleted navmesh, another plugin's stale ONAM, a master's ignored change.
void TestReports() {
    Fixture f(L"skqeedit_esmify_reports");
    const Bytes navm = Rec("NAVM", 0x20, 0x00000950, {});
    WriteBytes(f.data / L"Test.esp",
               TrueCount(Join({Tes4({"Skyrim.esm"}), Top("STAT", Stat(0x01000900, "Mountain", 4000)),
                               Top("WRLD", World(0xD3C, "Tamriel", GridCell(0x910, 0, 0, Join({Ref("REFR", 0, 0x913, kRock, {}, 300, 300), Ref("REFR", 0, 0x01000801, 0x01000900), Ref("REFR", 0, 0x01000802, kRock), navm}))))})));
    // Late.esp lists Test.esp:000802 in its ONAM and has no record for it. Mod.esm changes 000801 as a temporary reference.
    WriteBytes(f.data / L"Late.esp", TrueCount(Join({Tes4({"Test.esp"}, 0, Sub("ONAM", Ids({0x802}))), Top("STAT", Stat(0x01000800, "S"))})));
    WriteBytes(f.data / L"Mod.esm", TrueCount(Join({Tes4({"Skyrim.esm", "Test.esp"}, 1, Sub("ONAM", Ids({0x01000801}))),
                                                    Top("WRLD", World(0xD3C, "Tamriel", GridCell(0x910, 0, 0, Ref("REFR", 0, 0x01000801, 0x01000900))))})));
    WriteText(f.temp / L"lo.txt", "*Mod.esm\n*Other.esp\n*Test.esp\n*Dep.esp\n*Late.esp\n");
    int rc = -1;
    const std::string t = f.Run(L"check", &rc);
    CHECK(Has(t, "1 big exterior object(s) of the plugin (Test.esp:000801)"));
    CHECK(Has(t, "1 large reference(s) of the masters are moved, replaced or deleted here (Skyrim.esm:000913)"));
    CHECK(Has(t, "Skyrim.esm:000950 NAVM: is a deleted navmesh"));
    CHECK(Has(t, "Test.esp:000802: Late.esp lists 1 temporary reference(s)"));
    CHECK(Has(t, "Test.esp:000801: Mod.esm changes 1 persistent reference(s)"));
    // The game already loads Test.esp early, for Mod.esm: ahead of Other.esp, so nothing is lost.
    CHECK(Has(t, "Load order: no record changes its winner"));
}

// A chain whose master has a world of its own without a persistent cell: its run makes one, and the dependent's reference goes
// under a copy of that cell (read from the same run's staging folder), not under a second one.
void TestChainSharesCell() {
    Fixture f(L"skqeedit_esmify_chaincell");
    WriteBytes(f.data / L"Base.esp", TrueCount(Join({Tes4({"Skyrim.esm"}), Top("WRLD", World(0x01000830, "Own", GridCell(0x01000831, 0, 0, Ref("REFR", 0, 0x01000832, kRock))))})));
    WriteBytes(f.data / L"Test.esp",
               TrueCount(Join({Tes4({"Skyrim.esm", "Base.esp"}), Top("WRLD", World(0x01000830, "Own", GridCell(0x01000831, 0, 0, Ref("REFR", 0, 0x02000801, kRock)))),
                               Top("FLST", Rec("FLST", 0, 0x02000800, Join({Sub("EDID", Str("L")), Sub("LNAM", U32Bytes(0x01000832)), Sub("LNAM", U32Bytes(0x02000801))})))})));
    WriteText(f.temp / L"lo.txt", "*Base.esp\n*Test.esp\n");
    int rc = -1;
    const std::string t = f.Run(L"run", &rc, L"--with-masters");
    CHECK(rc == 0);
    if (rc) printf("%s\n", t.c_str());
    const auto base = Opened(f.out / L"Base.esp"), test = Opened(f.out / L"Test.esp");
    CHECK(base && test);
    if (!base || !test) return;
    auto persistentCells = [](const Document& d) {
        std::vector<uint32_t> ids;
        for (const auto& [id, paths] : d.Index())
            if (SigText(d.At(paths.front())->sig()) == "CELL" && (d.At(paths.front())->flags() & 0x400)) ids.push_back(id);
        return ids;
    };
    CHECK(persistentCells(*base).size() == 1 && persistentCells(*base) == persistentCells(*test));
    CHECK(Where(*base, 0x01000832) == "400:0,1,6,8" && Where(*test, 0x02000801) == "400:0,1,6,8");
}

// The code review's findings (2026-12-17), each on a fixture of its own.
void TestReviewed() {
    int rc = -1;
    const Bytes ref = Ref("REFR", 0, 0x01000801, kRock, {}, 700, 700);
    {
        // A master that is not active holds 000801 persistent: the temporary override is found all the same, and the verifier sees it alone.
        Fixture f(L"skqeedit_esmify_inactive");
        WriteBytes(f.data / L"Base.esm", TrueCount(Join({Tes4({"Skyrim.esm"}, 1), InteriorCells(InteriorCell(0x01000820, {}, Ref("REFR", 0x400, 0x01000801, kRock)))})));
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm", "Base.esm"}), InteriorCells(InteriorCell(0x01000820, ref))})));
        f.Run(L"run", &rc);
        CHECK(rc == 0);
        if (const auto d = Opened(f.out / L"Test.esp")) CHECK(Where(*d, 0x01000801) == "400:0,2,3,6,8");
        const auto flagged = f.temp / L"flagged";
        std::filesystem::create_directories(flagged);
        WriteBytes(flagged / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm", "Base.esm"}, 1, Sub("ONAM", Ids({0x01000801}))), InteriorCells(InteriorCell(0x01000820, ref))})));
        std::string all;
        for (const auto& x : VerifyEsmified((f.data / L"Test.esp").wstring(), (flagged / L"Test.esp").wstring(), {}, EsmifyHeaders({}, f.data.wstring()), g_catalog).problems) all += x;
        CHECK(Has(all, "persistent in Base.esm"));
    }
    {
        // An own cell where a master has another one: refused for the plugin's master, reported for another active one.
        Fixture f(L"skqeedit_esmify_grid");
        const Bytes own = TrueCount(Join({Tes4({"Skyrim.esm"}), Top("WRLD", World(0xD3C, "Tamriel", GridCell(0x01000810, 0, 0, ref)))}));
        WriteBytes(f.data / L"Test.esp", own);
        std::string t = f.Run(L"run", &rc);
        CHECK(rc == 2 && Has(t, "has another cell (Skyrim.esm:000910)"));
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm"}), Top("WRLD", World(0xD3C, "Tamriel", GridCell(0x01000810, 5, 5, ref)))})));
        WriteBytes(f.data / L"More.esm", TrueCount(Join({Tes4({"Skyrim.esm"}, 1), Top("WRLD", World(0xD3C, "Tamriel", GridCell(0x01000810, 5, 5)))})));
        WriteText(f.temp / L"lo.txt", "*More.esm\n*Test.esp\n");
        t = f.Run(L"run", &rc);
        CHECK(rc == 0 && Has(t, "where More.esm has another cell"));
    }
    {
        // A light plugin whose next object ID is past the light range gets its new persistent cell on a free ID.
        Fixture f(L"skqeedit_esmify_lightid");
        Bytes head = Join({Sub("HEDR", Hedr(1.71f, 1, 0x1000)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Rec("TES4", 0x200, 0, head), Top("WRLD", World(0x01000800, "Own", GridCell(0x01000801, 0, 0, Ref("REFR", 0, 0x01000802, kRock)))),
                                                         Top("FLST", Rec("FLST", 0, 0x01000803, Join({Sub("EDID", Str("L")), Sub("LNAM", U32Bytes(0x01000802))})))})));
        const std::string t = f.Run(L"run", &rc);
        CHECK(rc == 0);
        if (rc) printf("%s\n", t.c_str());
        if (const auto d = Opened(f.out / L"Test.esp")) {
            CHECK(Where(*d, 0x01000804) == "400:0,1" && Where(*d, 0x01000802) == "400:0,1,6,8");
            CHECK((U32At(Tes4Sub(ReadBytes(f.out / L"Test.esp"), "HEDR"), 8) & 0xFFFFFF) == 0x805);
        }
    }
    {
        // Other.esp as a Creation Club plugin (Skyrim.ccc) that plugins.txt names after Test.esp: it still loads first.
        Fixture f(L"skqeedit_esmify_ccc");
        std::filesystem::rename(f.data / L"Other.esp", f.data / L"Other.esm");
        WriteText(f.temp / L"Skyrim.ccc", "Other.esm\r\n");
        WriteText(f.temp / L"lo.txt", "*Test.esp\n*Other.esm\n");
        CHECK(Has(f.Run(L"check", &rc), "Load order: no record changes its winner"));
    }
    {
        // Undoing a master's run while a plugin converted after it still needs it: refused, until that one is undone.
        Fixture f(L"skqeedit_esmify_undochain");
        WriteBytes(f.data / L"Base.esp", TrueCount(Join({Tes4({"Skyrim.esm"}), InteriorCells(InteriorCell(0x01000820, ref))})));
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm", "Base.esp"}), Top("STAT", Stat(0x02000800, "S"))})));
        f.Run(L"run", &rc, L"", L"Base.esp");
        CHECK(rc == 0);
        const auto base = E4Project(f.out, false, L"Base.esp");
        f.Run(L"run", &rc);
        CHECK(rc == 0);
        const auto test = E4Project(f.out, false, L"Test.esp");
        const std::string t = E4RunBoth(L"esmify rollback \"" + base.wstring() + L"\"", &rc);
        CHECK(rc == 2 && Has(t, "esmify rollback: Test.esp was converted after Base.esp") && std::filesystem::exists(f.out / L"Base.esp"));
        E4RunBoth(L"esmify rollback \"" + test.wstring() + L"\"", &rc);
        CHECK(rc == 0);
        E4RunBoth(L"esmify rollback \"" + base.wstring() + L"\"", &rc);
        CHECK(rc == 0 && !std::filesystem::exists(f.out / L"Base.esp") && !std::filesystem::exists(f.out / L"Test.esp"));
    }
    {
        // A deleted reference without the flag among the persistent ones; LAND follows ONAM; damage; the counters; a wrong overlay.
        Fixture f(L"skqeedit_esmify_notes");
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm"}), InteriorCells(InteriorCell(0x01000820, {}, Ref("REFR", 0x20, 0x01000802, kRock)))})));
        f.Run(L"run", &rc);
        CHECK(rc == 0);
        if (const auto d = Opened(f.out / L"Test.esp")) CHECK(Where(*d, 0x01000802) == "420:0,2,3,6,8");
        const Bytes land = Rec("LAND", 0, 0x911, Sub("DATA", U32Bytes(1))), otherLand = Rec("LAND", 0, 0x911, Sub("DATA", U32Bytes(2)));
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm"}), Top("WRLD", World(0xD3C, "Tamriel", GridCell(0x910, 0, 0, land)))})));
        WriteBytes(f.data / L"Late.esm", TrueCount(Join({Tes4({"Skyrim.esm"}, 1), Top("WRLD", World(0xD3C, "Tamriel", GridCell(0x910, 0, 0, otherLand)))})));
        WriteText(f.temp / L"lo.txt", "*Test.esp\n*Late.esm\n");
        CHECK(Has(f.Run(L"check", &rc), "Late.esm: 0 different, 2 the same"));  // the cell and the world; no ONAM in Late.esm, so its LAND does not win
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm"}), InteriorCells(InteriorCell(0x01000820, Rec("REFR", 0x40000, 0x01000801, Bytes{40, 0, 0, 0, 1, 2, 3})))})));
        std::string t = f.Run(L"check", &rc);
        CHECK(rc == 2 && Has(t, "damaged compressed data"));
        Bytes flagged = TrueCount(Join({Tes4({"Skyrim.esm"}, 1), Top("STAT", Stat(0x01000950, "A"))}));
        WriteBytes(f.data / L"Test.esp", flagged);
        t = f.Run(L"check", &rc);
        CHECK(rc == 0 && Has(t, "next object ID is not past the plugin's highest one"));
        // An ONAM entry with no record is a fault; one for a persistent override is not. A unique actor alone does not fail the check.
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm"}, 1, Sub("ONAM", Ids({0x921}))), InteriorCells(InteriorCell(0x920, Ref("ACHR", 0, 0x01000802, kUnique), Ref("REFR", 0x400, 0x921, kRock)))})));
        t = f.Run(L"check", &rc);
        CHECK(rc == 0 && !Has(t, "E-08") && Has(t, "E-06") && Has(t, "a recommendation"));
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm"}, 1, Sub("ONAM", Ids({0x913}))), Top("STAT", Stat(0x01000800, "A"))})));
        t = f.Run(L"check", &rc);
        CHECK(rc == 2 && Has(t, "name records the plugin does not have"));
        f.Run(L"check", &rc, L"--overlay \"" + (f.temp / L"nothere").wstring() + L"\"");
        CHECK(rc == 2);
    }
}

// The second review's findings.
void TestReviewed2() {
    int rc = -1;
    const Bytes ref = Ref("REFR", 0, 0x01000801, kRock);
    auto tamriel = [](const Bytes& kids) { return Top("WRLD", World(0xD3C, "Tamriel", kids)); };
    {
        // A master's cell on the grid refuses also when another plugin, earlier by name, has one there; the verifier sees it alone.
        Fixture f(L"skqeedit_esmify_grid2");
        const Bytes own = TrueCount(Join({Tes4({"Skyrim.esm"}), tamriel(GridCell(0x01000810, 0, 0, ref))}));
        WriteBytes(f.data / L"Test.esp", own);
        WriteBytes(f.data / L"AAA.esm", TrueCount(Join({Tes4({"Skyrim.esm"}, 1), tamriel(GridCell(0x910, 0, 0))})));
        WriteText(f.temp / L"lo.txt", "*AAA.esm\n*Test.esp\n");
        const std::string t = f.Run(L"run", &rc);
        CHECK(rc == 2 && Has(t, "where Skyrim.esm has another cell") && !std::filesystem::exists(f.out / L"Test.esp"));
        std::string all;
        for (const auto& x : VerifyEsmified((f.data / L"Test.esp").wstring(), (f.data / L"Test.esp").wstring(), {}, EsmifyHeaders({}, f.data.wstring()), g_catalog).problems) all += x;
        CHECK(Has(all, "a cell where Skyrim.esm has another"));
        // A master's cell put on another grid: reported.
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm"}), tamriel(GridCell(0x910, 5, 5, ref))})));
        CHECK(Has(f.Run(L"run", &rc), "is at grid 5, 5 here and at 0, 0 in") && rc == 0);
    }
    {
        // A flagged plugin: what only another plugin asks for is no fault; damage the rules do not look at is one.
        Fixture f(L"skqeedit_esmify_flagged");
        const Bytes good = TrueCount(Join({Tes4({"Skyrim.esm"}, 1), InteriorCells(InteriorCell(0x01000820, ref)), tamriel(GridCell(0x01000810, 5, 5, Ref("REFR", 0, 0x01000802, kRock)))}));
        WriteBytes(f.data / L"Test.esp", good);
        std::string t = f.Run(L"check", &rc);  // Dep.esp's script names 000801
        CHECK(rc == 0 && Has(t, "E-01") && Has(t, "asked for only by other plugins"));
        std::error_code ec;
        std::filesystem::remove(f.data / L"Dep.esp", ec);
        CHECK(Has(f.Run(L"check", &rc), "Nothing to do") && rc == 0);
        const Bytes cell = Rec("CELL", 0, 0x01000820, Join({Sub("EDID", Str("Inside")), Sub("DATA", Bytes{1, 0})}));
        const auto at = std::search(good.begin(), good.end(), cell.begin(), cell.begin() + 4);
        CHECK(at != good.end());
        if (at != good.end()) {
            Bytes bad = good;
            bad[static_cast<size_t>(at - good.begin()) + 24 + 0] = 0;  // harmless by itself: the editor ID's signature
            bad[static_cast<size_t>(std::search(good.begin() + (at - good.begin()) + 1, good.end(), cell.begin(), cell.begin() + 24) - good.begin()) + 3] = 'M';  // CELL -> CELM
            WriteBytes(f.data / L"Test.esp", bad);
            t = f.Run(L"check", &rc);
            CHECK(rc == 2);
            f.Run(L"run", &rc);
            CHECK(rc == 2);
        }
    }
    {
        // Undo after the converted files went into Data: Test.esp still needs Base.esp. A plugin that always was a master does not stop it.
        Fixture f(L"skqeedit_esmify_undo2");
        WriteBytes(f.data / L"Base.esp", TrueCount(Join({Tes4({"Skyrim.esm"}), InteriorCells(InteriorCell(0x01000820, ref))})));
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm", "Base.esp"}), Top("STAT", Stat(0x02000800, "S"))})));
        f.Run(L"run", &rc, L"", L"Base.esp");
        WriteBytes(f.out / L"Always.esm", TrueCount(Join({Tes4({"Skyrim.esm", "Base.esp"}, 1), Top("STAT", Stat(0x02000800, "S"))})));
        f.Run(L"run", &rc);
        CHECK(rc == 0);
        for (const wchar_t* n : {L"Base.esp", L"Test.esp"}) WriteBytes(f.data / n, ReadBytes(f.out / n));
        const auto base = E4Project(f.out, false, L"Base.esp"), test = E4Project(f.out, false, L"Test.esp");
        E4RunBoth(L"esmify rollback \"" + base.wstring() + L"\"", &rc);
        CHECK(rc == 2 && std::filesystem::exists(f.out / L"Base.esp"));
        E4RunBoth(L"esmify rollback \"" + test.wstring() + L"\"", &rc);
        CHECK(rc == 0);
        E4RunBoth(L"esmify rollback \"" + base.wstring() + L"\"", &rc);
        CHECK(rc == 0 && std::filesystem::exists(f.out / L"Always.esm"));
    }
    {
        // A light plugin's good next object ID stays; with the highest ID at the end of the range the gaps are used.
        Fixture f(L"skqeedit_esmify_lightid2");
        auto light = [&](uint32_t next, uint32_t high) {
            Bytes head = Join({Sub("HEDR", Hedr(1.71f, 1, next)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
            return TrueCount(Join({Rec("TES4", 0x200, 0, head), Top("WRLD", World(0x01000800, "Own", GridCell(0x01000801, 0, 0, Ref("REFR", 0, 0x01000802, kRock)))),
                                   Top("FLST", Join({Rec("FLST", 0, 0x01000803, Join({Sub("EDID", Str("L")), Sub("LNAM", U32Bytes(0x01000802))})), Rec("FLST", 0, 0x01000805, Sub("EDID", Str("M"))),
                                                     Rec("FLST", 0, 0x01000000 | high, Sub("EDID", Str("H")))}))}));
        };
        auto nextOf = [&] { return U32At(Tes4Sub(ReadBytes(f.out / L"Test.esp"), "HEDR"), 8) & 0xFFFFFF; };
        WriteBytes(f.data / L"Test.esp", light(0x900, 0x850));
        f.Run(L"run", &rc);
        CHECK(rc == 0 && nextOf() == 0x901);  // 000900 is the new persistent cell
        if (const auto d = Opened(f.out / L"Test.esp")) {
            CHECK(Where(*d, 0x01000900) == "400:0,1");
            CHECK(SubBytes(ReadBytes(f.out / L"Test.esp"), 0x01000900, "DATA") == (Bytes{2, 0}));
        }
        std::error_code ec;
        std::filesystem::remove_all(f.out, ec);
        WriteBytes(f.data / L"Test.esp", light(0x1000, 0xFFF));
        f.Run(L"run", &rc);
        CHECK(rc == 0 && nextOf() == 0x806);  // 000804 is the cell, 000805 is taken
    }
}

// The third review's findings (2026-12-17). f.Run goes through skqe-w, so each case can be run against an older build too.
void TestReviewed3() {
    int rc = -1;
    auto tamriel = [](const Bytes& kids) { return Top("WRLD", World(0xD3C, "Tamriel", kids)); };
    auto verify = [](const Fixture& f, const std::filesystem::path& staged) {
        std::string all;
        for (const auto& x : VerifyEsmified((f.data / L"Test.esp").wstring(), staged.wstring(), {}, EsmifyHeaders({}, f.data.wstring()), g_catalog).problems) all += x + "\n";
        return all;
    };
    const Bytes ref = Ref("REFR", 0, 0x01000801, kRock), ref2 = Ref("REFR", 0, 0x02000801, kRock), ref3 = Ref("REFR", 0, 0x03000801, kRock);
    {
        // 1: another cell of a master on the grid, whoever owns the plugin's one: an injected cell, a master's cell moved onto another's,
        // and a cell two masters dispute. The analysis and the verifier each see it.
        Fixture f(L"skqeedit_esmify_r3grid");
        const Bytes own5 = GridCell(0x01000810, 5, 5);
        WriteBytes(f.data / L"M.esm", TrueCount(Join({Tes4({"Skyrim.esm"}, 1), tamriel(own5)})));
        WriteBytes(f.data / L"N.esm", TrueCount(Join({Tes4({"Skyrim.esm"}, 1), tamriel(GridCell(0x01000820, 5, 5))})));
        auto refused = [&](const Bytes& plugin, const char* what) {
            WriteBytes(f.data / L"Test.esp", plugin);
            const std::string t = f.Run(L"run", &rc);
            CHECK(rc == 2 && Has(t, "REFUSED") && Has(t, what) && !std::filesystem::exists(f.out / L"Test.esp"));
            CHECK(Has(verify(f, f.data / L"Test.esp"), "has another: the game would read the references of only one of them"));
        };
        refused(TrueCount(Join({Tes4({"Skyrim.esm"}), tamriel(GridCell(0x00555555, 0, 0, ref))})), "has another cell (Skyrim.esm:000910)");
        refused(TrueCount(Join({Tes4({"Skyrim.esm", "M.esm"}), tamriel(GridCell(0x00000910, 5, 5, ref2))})), "where M.esm has another cell");
        refused(TrueCount(Join({Tes4({"Skyrim.esm", "M.esm", "N.esm"}), tamriel(GridCell(0x01000810, 5, 5, ref3))})), "where N.esm has another cell");
        // 7: a master's deleted cell holds its grid like any other.
        WriteBytes(f.data / L"M.esm", TrueCount(Join({Tes4({"Skyrim.esm"}, 1), tamriel(Group(Packed(5, 5, 5), 4, Group(Packed(5, 5, 3), 5, Rec("CELL", 0x20, 0x01000810, Join({Sub("DATA", Bytes{0, 0}), Sub("XCLC", Xclc(5, 5))})))))})));
        refused(TrueCount(Join({Tes4({"Skyrim.esm", "M.esm"}), tamriel(GridCell(0x02000811, 5, 5, ref2))})), "where M.esm has another cell");
    }
    {
        // 2 and 3: a plugin, or a record or field of it, that does not read stops the run; --allow-unreadable goes on and says so.
        Fixture f(L"skqeedit_esmify_r3unread");
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm"}), InteriorCells(InteriorCell(0x01000820, ref))})));
        const Bytes good = ReadBytes(f.data / L"Dep.esp");
        auto stops = [&](const char* what) {
            std::string t = f.Run(L"run", &rc);
            CHECK(rc == 2 && Has(t, "REFUSED") && Has(t, what) && Has(t, "--allow-unreadable") && !std::filesystem::exists(f.out / L"Test.esp"));
            if (!Has(t, what)) printf("expected %s in:\n%s\n", what, t.c_str());
            t = f.Run(L"run", &rc, L"--allow-unreadable --dry-run");
            CHECK(rc == 0 && Has(t, "not read, so what it needs"));
        };
        WriteBytes(f.data / L"Dep.esp", Bytes(good.begin(), good.end() - 20));
        stops("Dep.esp: damaged plugin");
        WriteBytes(f.data / L"Dep.esp", Bytes(good.begin(), good.begin() + 10));
        stops("Dep.esp: it is empty or cut short");
        // The same for a plugin that is not active: it may be switched on.
        WriteText(f.temp / L"lo.txt", "*Other.esp\n*Test.esp\n");
        stops("Dep.esp: it is empty or cut short");
        WriteBytes(f.data / L"Dep.esp", Bytes(good.begin(), good.end() - 20));
        stops("Dep.esp: damaged plugin");
        WriteText(f.temp / L"lo.txt", "*Other.esp\n*Test.esp\n*Dep.esp\n");
        // A compressed record that does not inflate.
        WriteBytes(f.data / L"Dep.esp", TrueCount(Join({Tes4({"Test.esp"}), Top("ACTI", Rec("ACTI", 0x40000, 0x01000800, Bytes{40, 0, 0, 0, 1, 2, 3}))})));
        stops("Dep.esp: 1 damaged record(s), the first ACTI Dep.esp:000800");
        // A script field cut short that still holds the reference's FormID.
        Bytes vmad = Vmad(0x00000801);
        vmad[4] = 2;  // two scripts announced, one there
        WriteBytes(f.data / L"Dep.esp", TrueCount(Join({Tes4({"Test.esp"}), Top("ACTI", Rec("ACTI", 0, 0x01000800, Join({Sub("EDID", Str("L")), Sub("VMAD", vmad)})))})));
        stops("Dep.esp: 1 damaged record(s)");
#ifdef _WIN32
        // Held open by another program: the reason is the real one.
        WriteBytes(f.data / L"Dep.esp", good);
        HANDLE h = CreateFileW((f.data / L"Dep.esp").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        CHECK(h != INVALID_HANDLE_VALUE);
        stops("Dep.esp: it cannot be opened: ");
        CHECK(!Has(f.Run(L"check", &rc), "does not start with a TES4"));
        CloseHandle(h);
#endif
        WriteBytes(f.data / L"Dep.esp", good);
        f.Run(L"run", &rc);
        CHECK(rc == 0);
        if (const auto d = Opened(f.out / L"Test.esp")) CHECK(Where(*d, 0x01000801) == "400:0,2,3,6,8");
    }
    {
        // 4: a plugin that does not have Test.esp as a master names a master's reference that Test.esp changes; so does a script.
        Fixture f(L"skqeedit_esmify_r3any");
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm"}), tamriel(GridCell(0x910, 0, 0, Join({Ref("REFR", 0, 0x913, kRock, {}, 300, 300), Ref("REFR", 0, 0x914, kRock, {}, 300, 300)})))})));
        WriteBytes(f.data / L"Other.esp", TrueCount(Join({Tes4({"Skyrim.esm"}), Top("ACTI", Rec("ACTI", 0, 0x01000800, Join({Sub("EDID", Str("L")), Sub("VMAD", Vmad(0x913))})))})));
        const std::string pex = pexfx::ScriptWith("Finder", {}, {{"OnInit", {pexfx::Call({"Game", "GetFormFromFile", {{'i', "", 0x914}, {'s', "Skyrim.esm"}}})}}});
        WriteBytes(f.data / L"Scripts" / L"finder.pex", Bytes(pex.begin(), pex.end()));
        const std::string t = f.Run(L"run", &rc);
        CHECK(rc == 0 && Has(t, "in Other.esp, names it in VMAD") && Has(t, "finder.pex (OnInit) names it"));
        if (const auto d = Opened(f.out / L"Test.esp")) CHECK(Where(*d, 0x913) == "400:0,1,6,8" && Where(*d, 0x914) == "400:0,1,6,8");
    }
    {
        // 5: undoing a run while another one in the folder stands half way: refused. A file that cannot be replaced: nothing is touched.
        Fixture f(L"skqeedit_esmify_r3undo");
        WriteBytes(f.data / L"Base.esp", TrueCount(Join({Tes4({"Skyrim.esm"}), InteriorCells(InteriorCell(0x01000820, ref))})));
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm", "Base.esp"}), Top("STAT", Stat(0x02000800, "S"))})));
        f.Run(L"run", &rc, L"", L"Base.esp");
        f.Run(L"run", &rc);
        CHECK(rc == 0);
        const auto base = E4Project(f.out, false, L"Base.esp"), test = E4Project(f.out, false, L"Test.esp");
        const Bytes manifest = ReadBytes(test / L"out_manifest.json");
        std::string m(manifest.begin(), manifest.end());
        const size_t at = m.find("\"done\"");
        CHECK(at != std::string::npos);
        if (at != std::string::npos) m.replace(at, 6, "\"committing\"");
        WriteText(test / L"out_manifest.json", m);
        const std::string t = E4RunBoth(L"esmify rollback \"" + base.wstring() + L"\"", &rc);
        CHECK(rc == 2 && Has(t, "stopped half way") && std::filesystem::exists(f.out / L"Base.esp"));
        E4RunBoth(L"esmify rollback \"" + test.wstring() + L"\"", &rc);
        CHECK(rc == 0);
#ifdef _WIN32
        f.Run(L"run", &rc, L"", L"Other.esp");
        std::error_code ec;
        std::filesystem::remove_all(f.out, ec);
        f.Run(L"run", &rc, L"--with-masters");
        CHECK(rc == 0);
        const auto both = E4Project(f.out, false, L"Test.esp");
        const auto before = E4Tree(f.out);
        HANDLE h = CreateFileW((f.out / L"Test.esp").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        const std::string u = E4RunBoth(L"esmify rollback \"" + both.wstring() + L"\"", &rc);
        CloseHandle(h);
        CHECK(rc == 2 && Has(u, "open in another program") && Has(u, "nothing was changed") && E4Tree(f.out) == before);
        E4RunBoth(L"esmify rollback \"" + both.wstring() + L"\"", &rc);
        CHECK(rc == 0 && !std::filesystem::exists(f.out / L"Base.esp") && !std::filesystem::exists(f.out / L"Test.esp"));
#endif
    }
    {
        // 6: a light plugin whose broken link names the first free ID: the new cell and the next object ID step past it.
        Fixture f(L"skqeedit_esmify_r3light");
        Bytes head = Join({Sub("HEDR", Hedr(1.71f, 1, 0x1000)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
        WriteBytes(f.data / L"Test.esp",
                   TrueCount(Join({Rec("TES4", 0x200, 0, head), Top("WRLD", World(0x01000800, "Own", GridCell(0x01000801, 0, 0, Ref("REFR", 0, 0x01000802, kRock)))),
                                   Top("FLST", Join({Rec("FLST", 0, 0x01000803, Join({Sub("EDID", Str("L")), Sub("LNAM", U32Bytes(0x01000802)), Sub("LNAM", U32Bytes(0x01000804)), Sub("LNAM", U32Bytes(0x01000806))})),
                                                     Rec("FLST", 0, 0x01000FFF, Sub("EDID", Str("H")))}))})));
        const std::string t = f.Run(L"run", &rc);
        CHECK(rc == 0);
        if (rc) printf("%s\n", t.c_str());
        if (const auto d = Opened(f.out / L"Test.esp")) CHECK(Where(*d, 0x01000805) == "400:0,1");
        CHECK((U32At(Tes4Sub(ReadBytes(f.out / L"Test.esp"), "HEDR"), 8) & 0xFFFFFF) == 0x807);
    }
    {
        // 8: a flagged plugin whose cell record is damaged is not excused because another plugin names the reference in it.
        Fixture f(L"skqeedit_esmify_r3hide");
        Bytes b = TrueCount(Join({Tes4({"Skyrim.esm"}, 1), InteriorCells(InteriorCell(0x01000820, ref))}));
        const char cell[] = {'C', 'E', 'L', 'L'};
        auto at = std::find_end(b.begin(), b.end(), cell, cell + 4);
        CHECK(at != b.end());
        if (at != b.end()) at[3] = 'M';
        WriteBytes(f.data / L"Test.esp", b);
        f.Run(L"check", &rc);
        CHECK(rc == 2);
        f.Run(L"run", &rc);
        CHECK(rc == 2);
        // The same for a fault the rules do not look at: the reader's word counts beside a fix for the same reference.
        Bytes c = TrueCount(Join({Tes4({"Skyrim.esm"}, 1), tamriel(GridCell(0x01000810, 5, 5, ref))}));
        WriteBytes(f.data / L"Test.esp", c);
        f.Run(L"check", &rc);
        CHECK(rc == 0);
    }
    {
        // A second persistent cell in a world: the game drops it with its references.
        Fixture f(L"skqeedit_esmify_r3world");
        auto cell = [](uint32_t id, const Bytes& kids) {
            return Join({Rec("CELL", 0x400, id, Join({Sub("DATA", Bytes{2, 0}), Sub("XCLC", Xclc(0, 0))})), Group(id, 6, Group(id, 8, kids))});
        };
        const Bytes two = TrueCount(Join({Tes4({"Skyrim.esm"}), tamriel(cell(0x01000830, Ref("REFR", 0x400, 0x01000801, kRock)))}));
        WriteBytes(f.data / L"Test.esp", two);
        std::string t = f.Run(L"run", &rc);
        CHECK(rc == 2 && Has(t, "has the persistent cell Test.esp:000830 here and Skyrim.esm's (Skyrim.esm:000A00), which is read first"));
        CHECK(Has(verify(f, f.data / L"Test.esp"), "a persistent cell where Skyrim.esm has another"));
        // Test.esp's own world has none, and a plugin on top of it made one: a second would take its place.
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm"}), Top("WRLD", World(0x01000840, "Own", GridCell(0x01000841, 0, 0, ref)))})));
        WriteBytes(f.data / L"Dep.esp", TrueCount(Join({Tes4({"Test.esp"}), Top("WRLD", World(0x840, "Own", cell(0x01000830, Join({Ref("REFR", 0x400, 0x01000802, 0x900), Ref("REFR", 0x400, 0x01000803, 0x900, Sub("XLKR", Ids({0, 0x801})))}))))})));
        t = f.Run(L"run", &rc);
        CHECK(rc == 2 && Has(t, "Dep.esp has one of its own"));
        // The same when nothing has to go into it: only said when the plugin has its own, else nothing to say.
        WriteBytes(f.data / L"Dep.esp", TrueCount(Join({Tes4({"Test.esp"}), Top("WRLD", World(0x840, "Own", cell(0x01000830, Ref("REFR", 0x400, 0x01000802, 0x900))))})));
        f.Run(L"run", &rc);
        CHECK(rc == 0);
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm"}), Top("WRLD", World(0x01000840, "Own", Join({cell(0x01000850, Ref("REFR", 0x400, 0x01000804, kRock)), GridCell(0x01000841, 0, 0, ref)})))})));
        std::error_code ec;
        std::filesystem::remove_all(f.out, ec);
        t = f.Run(L"run", &rc);
        CHECK(rc == 0 && Has(t, "has another persistent cell in Dep.esp, besides Test.esp:000850"));
    }
}

// The fourth review's findings (2026-12-17).
void TestReviewed4() {
    int rc = -1;
    auto tamriel = [](const Bytes& kids) { return Top("WRLD", World(0xD3C, "Tamriel", kids)); };
    auto verify = [](const Fixture& f, const std::vector<std::string>& order) {
        std::string all;
        for (const auto& x : VerifyEsmified((f.data / L"Test.esp").wstring(), (f.data / L"Test.esp").wstring(), {}, EsmifyHeaders({}, f.data.wstring()), g_catalog, order).problems) all += x + "\n";
        return all;
    };
    const Bytes ref = Ref("REFR", 0, 0x01000801, kRock), ref2 = Ref("REFR", 0, 0x02000801, kRock);
    {
        // 1: another active plugin's own cell on the grid. Plain ones always load after a master, so Test.esp's references there would be lost;
        // the same for a master that comes after it. One that comes before loses its own, today as after: reported. So is an inactive one.
        Fixture f(L"skqeedit_esmify_r4grid");
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm"}), tamriel(GridCell(0x01000820, 40, -3, ref))})));
        WriteBytes(f.data / L"P.esp", TrueCount(Join({Tes4({"Skyrim.esm"}), tamriel(GridCell(0x01000830, 40, -3))})));
        for (const char* order : {"*P.esp\n*Test.esp\n", "*Test.esp\n*P.esp\n"}) {
            WriteText(f.temp / L"lo.txt", order);
            const std::string t = f.Run(L"run", &rc);
            CHECK(rc == 2 && Has(t, "REFUSED") && Has(t, "Test.esp:000820 CELL") && Has(t, "P.esp has another cell (P.esp:000830)") && Has(t, "P.esp loads after Test.esp"));
        }
        WriteText(f.temp / L"lo.txt", "*Test.esp\n");
        std::string t = f.Run(L"run", &rc, L"--dry-run");
        CHECK(rc == 0 && Has(t, "P.esp has another cell (P.esp:000830). It is not active"));
        WriteBytes(f.data / L"M.esm", TrueCount(Join({Tes4({"Skyrim.esm"}, 1), tamriel(GridCell(0x01000840, 40, -3))})));
        WriteText(f.temp / L"lo.txt", "*Test.esp\n*M.esm\n");
        t = f.Run(L"run", &rc);
        CHECK(rc == 2 && Has(t, "M.esm has another cell (M.esm:000840)") && Has(t, "M.esm loads after Test.esp"));
        WriteText(f.temp / L"lo.txt", "*M.esm\n*Test.esp\n");
        t = f.Run(L"run", &rc);
        CHECK(rc == 0 && Has(t, "those in M.esm's cell are lost, as they are today"));
        // A plain plugin that only changes the same cell is no clash.
        std::error_code ec;
        std::filesystem::remove_all(f.out, ec);
        std::filesystem::remove(f.data / L"M.esm", ec);
        std::filesystem::remove(f.data / L"P.esp", ec);
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm"}), tamriel(GridCell(0x910, 0, 0, Ref("REFR", 0, 0x914, kRock, {}, 9, 9)))})));
        WriteText(f.temp / L"lo.txt", "*Test.esp\n*Other.esp\n");
        t = f.Run(L"run", &rc);
        CHECK(rc == 0 && !Has(t, "E-21"));
    }
    {
        // 2: the plugin uses the world's first persistent cell; that another of its masters has a second one is only said.
        Fixture f(L"skqeedit_esmify_r4first");
        auto cell = [](uint32_t id, const Bytes& kids) {
            return Join({Rec("CELL", 0x400, id, Join({Sub("DATA", Bytes{2, 0}), Sub("XCLC", Xclc(0, 0))})), Group(id, 6, Group(id, 8, kids))});
        };
        WriteBytes(f.data / L"M2.esm", TrueCount(Join({Tes4({"Skyrim.esm"}, 1), tamriel(cell(0x01000830, Ref("REFR", 0x400, 0x01000831, kRock)))})));
        WriteText(f.temp / L"lo.txt", "*M2.esm\n*Test.esp\n");
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm", "M2.esm"}), tamriel(cell(0xA00, Ref("REFR", 0x400, 0x02000801, kRock)))})));
        const std::string t = f.Run(L"run", &rc);
        CHECK(rc == 0 && Has(t, "another persistent cell in the plugin's master M2.esm"));
        CHECK(!Has(verify(f, {"Skyrim.esm", "M2.esm", "Test.esp"}), "a persistent cell where"));
        // The second one's cell is refused, with what to do about it.
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm", "M2.esm"}), tamriel(cell(0x01000830, Ref("REFR", 0x400, 0x02000801, kRock)))})));
        std::error_code ec;
        std::filesystem::remove_all(f.out, ec);
        const std::string u = f.Run(L"run", &rc);
        CHECK(rc == 2 && Has(u, "which is read first") && Has(u, "may be missing") && Has(u, "then delete the emptied cell"));
        CHECK(Has(verify(f, {"Skyrim.esm", "M2.esm", "Test.esp"}), "a persistent cell where Skyrim.esm has another"));
    }
    {
        // 3: a healthy flagged plugin is not failed for another one that does not read; a run still stops.
        Fixture f(L"skqeedit_esmify_r4check");
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm"}, 1), InteriorCells(InteriorCell(0x01000820, ref))})));
        WriteBytes(f.data / L"Dep.esp", Bytes{'T', 'E', 'S', '4', 0});
        const std::string t = f.Run(L"check", &rc);
        CHECK(rc == 0 && Has(t, "not read, so what it needs from the plugin is not known: Dep.esp"));
        f.Run(L"run", &rc);
        CHECK(rc == 2);
        // Damage of its own is its fault: a script field cut short that holds one of its references.
        Bytes vmad = Vmad(0x01000801);
        vmad[4] = 2;
        std::error_code ec;
        std::filesystem::remove(f.data / L"Dep.esp", ec);
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm"}, 1), InteriorCells(InteriorCell(0x01000820, ref)),
                                                         Top("ACTI", Rec("ACTI", 0, 0x01000850, Join({Sub("EDID", Str("L")), Sub("VMAD", vmad)})))})));
        const std::string u = f.Run(L"check", &rc);
        CHECK(rc == 2 && Has(u, "Test.esp: 1 damaged record(s), the first ACTI Test.esp:000850"));
    }
    {
        // 4: a master's empty deleted cell without grid data, in another grid's block, is not at 0, 0.
        Fixture f(L"skqeedit_esmify_r4label");
        WriteBytes(f.data / L"M.esm", TrueCount(Join({Tes4({"Skyrim.esm"}, 1), tamriel(Group(Packed(40, -3, 5), 4, Group(Packed(40, -3, 3), 5, Rec("CELL", 0x20, 0x01000810, {}))))})));
        WriteText(f.temp / L"lo.txt", "*M.esm\n*Test.esp\n");
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm", "M.esm"}), tamriel(GridCell(0x910, 0, 0, ref2))})));
        const std::string t = f.Run(L"run", &rc);
        CHECK(rc == 0 && !Has(t, "E-21"));
        CHECK(!Has(verify(f, {}), "a cell where"));
    }
}

// The fifth review's findings (2026-12-17): the plugin is converted before it is switched on.
void TestReviewed5() {
    int rc = -1;
    auto tamriel = [](const Bytes& kids) { return Top("WRLD", World(0xD3C, "Tamriel", kids)); };
    auto persistentCell = [](uint32_t id, const Bytes& kids) {
        return Join({Rec("CELL", 0x400, id, Join({Sub("DATA", Bytes{2, 0}), Sub("XCLC", Xclc(0, 0))})), Group(id, 6, Group(id, 8, kids))});
    };
    auto order = [](const Fixture& f, const char* text) { WriteText(f.temp / L"lo.txt", text); };
    auto fresh = [](const Fixture& f) {
        std::error_code ec;
        std::filesystem::remove_all(f.out, ec);
    };
    auto verify = [](const Fixture& f, const EsmifyAnalysis& plan, const std::vector<std::string>& late, const std::vector<std::string>& early = {}) {
        std::string all;
        for (const auto& x : VerifyEsmified((f.data / L"Test.esp").wstring(), (f.data / L"Test.esp").wstring(), plan, EsmifyHeaders({}, f.data.wstring()), g_catalog, late, early).problems) all += x + "\n";
        return all;
    };
    const Bytes ref = Ref("REFR", 0, 0x01000801, kRock), ref2 = Ref("REFR", 0, 0x02000801, kRock);
    {
        // The grid rule. Plain plugins load after it wherever it goes.
        Fixture f(L"skqeedit_esmify_r5grid");
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm"}), tamriel(GridCell(0x01000820, 40, -3, ref))})));
        WriteBytes(f.data / L"P.esp", TrueCount(Join({Tes4({"Skyrim.esm"}), tamriel(GridCell(0x01000830, 40, -3, Ref("REFR", 0, 0x01000831, kRock)))})));
        for (const char* o : {"*P.esp\n", "*P.esp\nTest.esp\n", "Test.esp\n*P.esp\n"}) {
            order(f, o);
            const std::string t = f.Run(L"run", &rc);
            CHECK(rc == 2 && Has(t, "P.esp loads after Test.esp, whose references there would be lost") && Has(t, "judged as if it were switched on"));
        }
        // One that is not active itself.
        order(f, "*Test.esp\n");
        std::string t = f.Run(L"plan", &rc, L"--out-plan \"" + (f.temp / L"plan").wstring() + L"\"");
        CHECK(rc == 0 && Has(t, "if it is switched on, it loads after Test.esp, whose references there are then lost"));
        // Neither of the two says which one comes first: a master, and no line for the plugin.
        std::error_code ec;
        std::filesystem::remove(f.data / L"P.esp", ec);
        WriteBytes(f.data / L"M.esm", TrueCount(Join({Tes4({"Skyrim.esm"}, 1), tamriel(GridCell(0x01000840, 40, -3, Ref("REFR", 0, 0x01000841, kRock)))})));
        order(f, "*M.esm\n");
        t = f.Run(L"run", &rc);
        CHECK(rc == 0 && Has(t, "whether it will load before or after M.esm is not known: the one of the two that loads first loses its references there"));
        fresh(f);
        // With a line its place is known.
        order(f, "Test.esp\n*M.esm\n");
        t = f.Run(L"run", &rc);
        CHECK(rc == 2 && Has(t, "M.esm loads after Test.esp") && Has(t, "at its line in plugins.txt"));
        order(f, "*M.esm\nTest.esp\n");
        t = f.Run(L"run", &rc);
        CHECK(rc == 0 && Has(t, "those in M.esm's cell are lost once Test.esp is switched on"));
        fresh(f);
        // A master that has the plugin as a master loads after it in any case.
        WriteBytes(f.data / L"M.esm", TrueCount(Join({Tes4({"Skyrim.esm", "Test.esp"}, 1), tamriel(GridCell(0x02000840, 40, -3, Ref("REFR", 0, 0x02000841, kRock)))})));
        order(f, "*M.esm\n");
        t = f.Run(L"run", &rc);
        CHECK(rc == 2 && Has(t, "M.esm loads after Test.esp"));
        // The plugin's own master: whose references are lost.
        WriteBytes(f.data / L"M.esm", TrueCount(Join({Tes4({"Skyrim.esm"}, 1), tamriel(GridCell(0x01000840, 40, -3, Ref("REFR", 0, 0x01000841, kRock)))})));
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm", "M.esm"}), tamriel(GridCell(0x02000820, 40, -3, ref2))})));
        order(f, "*M.esm\n*Test.esp\n");
        t = f.Run(L"run", &rc);
        CHECK(rc == 2 && Has(t, "the references lost are those of its master M.esm"));
    }
    {
        // A plain plugin's own references do not depend on the cell: R.esp, the last, has Test.esp's cell.
        Fixture f(L"skqeedit_esmify_r5plain");
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm"}), tamriel(GridCell(0x01000820, 40, -3, ref))})));
        WriteBytes(f.data / L"P.esp", TrueCount(Join({Tes4({"Skyrim.esm"}), tamriel(GridCell(0x01000830, 40, -3))})));
        WriteBytes(f.data / L"R.esp", TrueCount(Join({Tes4({"Skyrim.esm", "Test.esp"}), tamriel(GridCell(0x01000820, 40, -3))})));
        order(f, "*Test.esp\n*P.esp\n*R.esp\n");
        const std::string t = f.Run(L"run", &rc);
        CHECK(rc == 0 && Has(t, "P.esp is a plain plugin: its own references are made when the game starts") && !Has(t, "are lost"));
        // The verifier finds the last one for itself: with R.esp nothing is lost, without it everything there is.
        CHECK(!Has(verify(f, {}, {"Skyrim.esm", "Test.esp", "P.esp", "R.esp"}), "a cell where"));
        CHECK(Has(verify(f, {}, {"Skyrim.esm", "Test.esp", "P.esp"}), "Test.esp:000820: a cell where P.esp, which loads after it, has another"));
        CHECK(!Has(verify(f, {}, {"Skyrim.esm", "P.esp", "Test.esp"}), "a cell where"));
        // Lost only when the plugin comes early: the plan has to say so.
        const std::vector<std::string> late = {"Skyrim.esm", "P.esp", "Test.esp"}, early = {"Skyrim.esm", "Test.esp", "P.esp"};
        CHECK(Has(verify(f, {}, late, early), "a cell where P.esp"));
        EsmifyAnalysis plan;
        plan.items.push_back({"E-21", "report", "", "Test.esp:000820", "CELL", "", "P.esp", false});
        CHECK(!Has(verify(f, plan, late, early), "a cell where"));
        CHECK(Has(verify(f, plan, early), "a cell where P.esp"));  // what is certain is never only told
        CHECK(Has(verify(f, plan, {"Skyrim.esm", "P.esp"}), "no place in the load order"));
        // check: a clash of the two is no fault that run could repair.
        std::error_code ec;
        std::filesystem::remove(f.data / L"R.esp", ec);
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm"}, 1), tamriel(GridCell(0x01000820, 40, -3, ref))})));
        order(f, "*P.esp\n*Test.esp\n");
        const std::string u = f.Run(L"check", &rc);
        CHECK(rc == 0 && Has(u, "whose references there are lost; esmify does not repair that") && Has(u, "a clash of the two, not a fault of Test.esp") && !Has(u, "esmify run repairs"));
        CHECK(Has(verify(f, {}, {"Skyrim.esm", "Test.esp", "P.esp"}), "a cell where P.esp"));  // (and it has to be told)
        CHECK(!Has(verify(f, plan, {"Skyrim.esm", "Test.esp", "P.esp"}), "a cell where P.esp"));
        // Without a load order nobody knows what is active: said all the same.
        {
            const auto d = Opened(f.data / L"Test.esp");
            Editor ed(d.get(), &g_data);
            ed.SetDataFolder(f.data.wstring());
            EsmifyContext ctx;
            ctx.headers = EsmifyHeaders({}, f.data.wstring());
            EsmifyAnalysis a;
            AnalyseEsmify(ed, ctx, &a);
            CHECK(std::any_of(a.items.begin(), a.items.end(), [](const EsmifyItem& i) { return i.rule == "E-21" && Has(i.what, "No load order is known; if both are active, it loads after Test.esp"); }));
        }
        // What run refuses, check does not promise to have repaired.
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm"}, 1), tamriel(Join({GridCell(0x01000820, 40, -3, ref), GridCell(0x01000822, 40, -3)}))})));
        const std::string w = f.Run(L"check", &rc);
        CHECK(rc == 2 && Has(w, "something wrong that esmify run does not repair") && !Has(w, "esmify run repairs"));
        // M.esm brings its plain master P.esp up with it: of the two that come before, M.esm is the one that loses something.
        fresh(f);
        WriteBytes(f.data / L"M.esm", TrueCount(Join({Tes4({"Skyrim.esm", "P.esp"}, 1), tamriel(GridCell(0x02000840, 40, -3))})));
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm"}), tamriel(GridCell(0x01000820, 40, -3, ref))})));
        order(f, "*M.esm\n*P.esp\n*Test.esp\n");
        const std::string y = f.Run(L"run", &rc);
        CHECK(rc == 0 && Has(y, "those in M.esm's cell are lost, as they are today"));
    }
    {
        // The records it stops winning, for a plugin that is not active: Other.esp has the rock and 000913.
        Fixture f(L"skqeedit_esmify_r5lost");
        order(f, "*Other.esp\n");
        std::string t = f.Run(L"run", &rc);
        CHECK(rc == 0 && Has(t, "Test.esp is not active: judged as if it were switched on, the last in plugins.txt") && Has(t, "    Other.esp: ") && !Has(t, "not judged"));
        // A patch for it comes after it, switched on already or not: it wins today and does after.
        fresh(f);
        WriteBytes(f.data / L"Patch.esp", TrueCount(Join({Tes4({"Skyrim.esm", "Test.esp"}), Top("STAT", Stat(kRock, "Rock", 50))})));
        order(f, "*Other.esp\n*Patch.esp\n");
        t = f.Run(L"run", &rc);
        CHECK(rc == 0 && Has(t, "but for the plugins that have it as a master") && Has(t, "    Other.esp: 1 ") && !Has(t, "    Patch.esp: "));
        // A master's place against it is open, so is who wins.
        fresh(f);
        WriteBytes(f.data / L"M.esm", TrueCount(Join({Tes4({"Skyrim.esm"}, 1), Top("STAT", Stat(kRock, "Rock", 40))})));
        order(f, "*M.esm\n");
        t = f.Run(L"run", &rc);
        CHECK(rc == 0 && Has(t, "M.esm has 1 of the plugin's record(s) too") && Has(t, "the one of the two that loads last wins them") && Has(t, "no record changes its winner"));
        // Its line decides: before M.esm it loses the rock.
        fresh(f);
        order(f, "Test.esp\n*M.esm\n");
        t = f.Run(L"run", &rc);
        CHECK(rc == 0 && !Has(t, "of the plugin's record(s) too") && Has(t, "    M.esm: 1 different"));
        // A list of overrides without the records.
        fresh(f);
        WriteBytes(f.data / L"M.esm", TrueCount(Tes4({"Skyrim.esm", "Test.esp"}, 1, Sub("ONAM", Ids({0x01000827})))));
        order(f, "*M.esm\n");
        t = f.Run(L"run", &rc);
        CHECK(rc == 0 && Has(t, "Run rebuild-onam on M.esm"));
        // The copy of the world's persistent cell hides no change of a plain plugin: that one loads later.
        fresh(f);
        WriteBytes(f.data / L"P.esp", TrueCount(Join({Tes4({"Skyrim.esm"}), tamriel(Rec("CELL", 0x400, 0xA00, Join({Sub("DATA", Bytes{0, 0}), Sub("XCLC", Xclc(0, 0))})))})));
        order(f, "*P.esp\n");
        t = f.Run(L"run", &rc);
        CHECK(rc == 0 && !Has(t, "the copy wins over"));
    }
    {
        // The first persistent cell. W.esm's world has none; Test.esp has one and references that go into it, M.esm has another.
        Fixture f(L"skqeedit_esmify_r5first");
        auto own = [](const Bytes& kids) { return Top("WRLD", World(0x01000840, "Own", kids)); };
        const Bytes grid = GridCell(0x02000841, 0, 0, Join({Ref("REFR", 0, 0x02000801, kRock), Ref("REFR", 0, 0x02000802, kRock, Sub("XLKR", Ids({0, 0x02000801})))}));
        WriteBytes(f.data / L"W.esm", TrueCount(Join({Tes4({"Skyrim.esm"}, 1), own({})})));
        WriteBytes(f.data / L"M.esm", TrueCount(Join({Tes4({"Skyrim.esm", "W.esm"}, 1), own(persistentCell(0x02000830, Ref("REFR", 0x400, 0x02000831, kRock)))})));
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm", "W.esm"}), own(Join({persistentCell(0x02000850, Ref("REFR", 0x400, 0x02000851, kRock)), grid}))})));
        order(f, "*W.esm\n*M.esm\nTest.esp\n");
        std::string t = f.Run(L"run", &rc);
        CHECK(rc == 2 && Has(t, "has a persistent cell in M.esm, which loads before the plugin's own"));
        order(f, "*W.esm\n*M.esm\n");
        t = f.Run(L"run", &rc);
        CHECK(rc == 0 && Has(t, "this run puts references into the latter") && Has(t, "before or after M.esm is not known"));
        // The verifier, on the finished file: M.esm's is first in one order and not in the other.
        EsmifyAnalysis plan;
        plan.persist = {0x02000801};
        auto judged = [&](const std::vector<std::string>& late) {
            std::string all;
            for (const auto& x : VerifyEsmified((f.data / L"Test.esp").wstring(), (f.out / L"Test.esp").wstring(), plan, EsmifyHeaders({}, f.data.wstring()), g_catalog, late).problems) all += x + "\n";
            return all;
        };
        CHECK(Has(judged({"Skyrim.esm", "W.esm", "M.esm", "Test.esp"}), "a persistent cell where M.esm, which loads before it, has another"));
        CHECK(!Has(judged({"Skyrim.esm", "W.esm", "Test.esp", "M.esm"}), "a persistent cell where"));
        // The plugin uses the cell of a master of its own, and another plugin's is read before that one's.
        fresh(f);
        WriteBytes(f.data / L"W2.esm", TrueCount(Join({Tes4({"Skyrim.esm", "W.esm"}, 1), own(persistentCell(0x02000860, Ref("REFR", 0x400, 0x02000861, kRock)))})));
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm", "W.esm", "W2.esm"}), own(GridCell(0x03000841, 0, 0, Join({Ref("REFR", 0, 0x03000801, kRock), Ref("REFR", 0, 0x03000802, kRock, Sub("XLKR", Ids({0, 0x03000801})))})))})));
        order(f, "*W.esm\n*M.esm\n*W2.esm\n*Test.esp\n");
        t = f.Run(L"run", &rc);
        CHECK(rc == 2 && Has(t, "has a persistent cell in M.esm, which loads before the plugin's own"));
        order(f, "*W.esm\n*W2.esm\n*M.esm\n*Test.esp\n");
        t = f.Run(L"run", &rc);
        CHECK(rc == 0 && Has(t, "has another persistent cell in M.esm"));
        // The only other one is that of a master that is not active.
        fresh(f);
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm", "W.esm", "W2.esm"}), own(persistentCell(0x03000850, Ref("REFR", 0x400, 0x03000851, kRock)))})));
        order(f, "*W.esm\n*Test.esp\n");
        t = f.Run(L"run", &rc);
        CHECK(rc == 0 && Has(t, "W2.esm is not active; once it is, its cell may be the first"));
    }
    {
        // A master that is not active is not read first; with the plugin itself switched off, both are judged as switched on.
        Fixture f(L"skqeedit_esmify_r5inactive");
        WriteBytes(f.data / L"M2.esm", TrueCount(Join({Tes4({"Skyrim.esm"}, 1), tamriel(persistentCell(0x01000830, Ref("REFR", 0x400, 0x01000831, kRock)))})));
        std::filesystem::rename(f.data / L"M2.esm", f.data / L"A.esm");
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"A.esm", "Skyrim.esm"}), Top("WRLD", World(0x01000D3C, "Tamriel", persistentCell(0x01000A00, Ref("REFR", 0x400, 0x02000801, 0x01000A01))))})));
        order(f, "*Test.esp\n");
        std::string t = f.Run(L"run", &rc);
        CHECK(rc == 0 && Has(t, "A.esm is not active; once it is, its cell may be the first"));
        fresh(f);
        // (Skyrim.esm is always the first)
        order(f, "*Other.esp\n");
        t = f.Run(L"run", &rc);
        CHECK(rc == 0 && Has(t, "has another persistent cell in the plugin's master A.esm") && !Has(t, "A.esm is not active"));
    }
    {
        // Many plugins with the same referrer: the one named does not change from run to run.
        Fixture f(L"skqeedit_esmify_r5same");
        for (char c = 'A'; c <= 'L'; ++c) {
            const std::wstring name = std::wstring(1, static_cast<wchar_t>(c)) + L"x.esp";
            WriteBytes(f.data / name, TrueCount(Join({Tes4({"Test.esp", "Dep.esp"}), Top("ACTI", Rec("ACTI", 0, 0x01000800, Join({Sub("EDID", Str("Lever")), Sub("VMAD", Vmad(0x00000801))})))})));
        }
        bool same = true;
        for (int i = 0; i < 6; ++i) same = same && Has(f.Run(L"run", &rc, L"--dry-run"), "ACTI Dep.esp:000800 Lever, in Ax.esp, names it");
        CHECK(same);
    }
}

// The sixth review's findings (2026-12-17).
void TestReviewed6() {
    int rc = -1;
    auto tamriel = [](const Bytes& kids) { return Top("WRLD", World(0xD3C, "Tamriel", kids)); };
    auto own = [](const Bytes& kids) { return Top("WRLD", World(0x01000840, "Own", kids)); };
    auto directCell = [](uint32_t flags, uint32_t id, const Bytes& kids) {
        return Join({Rec("CELL", flags, id, Join({Sub("DATA", Bytes{2, 0}), Sub("XCLC", Xclc(0, 0))})), Group(id, 6, Group(id, 8, kids))});
    };
    auto order = [](const Fixture& f, const char* text) { WriteText(f.temp / L"lo.txt", text); };
    {
        // A: no line in plugins.txt. The plugin comes after its masters, which keep their lines: M.esm is before W2.esm in any case, and its
        // persistent cell is the first. Only what is behind the last of them has an open place.
        Fixture f(L"skqeedit_esmify_r6place");
        WriteBytes(f.data / L"W.esm", TrueCount(Join({Tes4({"Skyrim.esm"}, 1), own({})})));
        WriteBytes(f.data / L"M.esm", TrueCount(Join({Tes4({"Skyrim.esm", "W.esm"}, 1), own(directCell(0x400, 0x02000830, Ref("REFR", 0x400, 0x02000831, kRock)))})));
        WriteBytes(f.data / L"W2.esm", TrueCount(Join({Tes4({"Skyrim.esm", "W.esm"}, 1), own(directCell(0x400, 0x02000860, Ref("REFR", 0x400, 0x02000861, kRock)))})));
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm", "W.esm", "W2.esm"}), own(GridCell(0x03000841, 0, 0, Join({Ref("REFR", 0, 0x03000801, kRock), Ref("REFR", 0, 0x03000802, kRock, Sub("XLKR", Ids({0, 0x03000801})))})))})));
        order(f, "*W.esm\n*M.esm\n*W2.esm\n");
        std::string t = f.Run(L"run", &rc);
        CHECK(rc == 2 && Has(t, "has a persistent cell in M.esm, which loads before the plugin's own") && !Has(t, "is not known"));
        std::error_code ec;
        std::filesystem::remove_all(f.out, ec);
        // The same for a grid and through a master that is switched off too: M.esm, before W2.esm, loses its references for certain.
        WriteBytes(f.data / L"M.esm", TrueCount(Join({Tes4({"Skyrim.esm"}, 1), tamriel(GridCell(0x01000840, 40, -3, Ref("REFR", 0, 0x01000841, kRock)))})));
        WriteBytes(f.data / L"N.esm", TrueCount(Tes4({"Skyrim.esm", "W2.esm"}, 1)));
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm", "N.esm"}), tamriel(GridCell(0x02000820, 40, -3, Ref("REFR", 0, 0x02000801, kRock)))})));
        order(f, "*W.esm\n*M.esm\n*W2.esm\n");
        t = f.Run(L"run", &rc, L"--dry-run");
        CHECK(rc == 0 && Has(t, "those in M.esm's cell are lost once Test.esp is switched on") && !Has(t, "is not known"));
        order(f, "*W.esm\n*W2.esm\n*M.esm\n");
        t = f.Run(L"run", &rc, L"--dry-run");
        CHECK(rc == 0 && Has(t, "whether it will load before or after M.esm is not known"));
    }
    {
        // B: the later P.esp holds the world's persistent cell without the mark: to the game it is the cell at 0, 0.
        Fixture f(L"skqeedit_esmify_r6mark");
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm"}), tamriel(GridCell(0x910, 0, 0, Ref("REFR", 0, 0x01000801, kRock)))})));
        WriteBytes(f.data / L"P.esp", TrueCount(Join({Tes4({"Skyrim.esm"}), tamriel(directCell(0, 0xA00, Ref("REFR", 0x400, 0x01000811, kRock)))})));
        order(f, "*Test.esp\n*P.esp\n");
        std::string t = f.Run(L"run", &rc);
        CHECK(rc == 2 && Has(t, "REFUSED") && Has(t, "P.esp has another cell (Skyrim.esm:000A00), stored as the world's persistent cell but not marked persistent") && !Has(t, "did not pass its check"));
        // Marked as it should be, it is none.
        WriteBytes(f.data / L"P.esp", TrueCount(Join({Tes4({"Skyrim.esm"}), tamriel(directCell(0x400, 0xA00, Ref("REFR", 0x400, 0x01000811, kRock)))})));
        t = f.Run(L"run", &rc);
        CHECK(rc == 0 && !Has(t, "E-21"));
    }
    {
        // C: check with something to repair and something that stays.
        Fixture f(L"skqeedit_esmify_r6check");
        const Bytes refs = Join({Ref("REFR", 0, 0x01000821, kRock), Ref("REFR", 0, 0x01000822, kRock, Sub("XLKR", Ids({0, 0x01000821})))});
        WriteBytes(f.data / L"Test.esp", TrueCount(Join({Tes4({"Skyrim.esm"}, 1), tamriel(GridCell(0x01000820, 40, -3, refs))})));
        WriteBytes(f.data / L"P.esp", TrueCount(Join({Tes4({"Skyrim.esm"}), tamriel(GridCell(0x01000830, 40, -3))})));
        order(f, "*Test.esp\n*P.esp\n");
        const std::string t = f.Run(L"check", &rc);
        CHECK(rc == 2 && Has(t, "  To fix:") && Has(t, "esmify run repairs what is listed under \"To fix\"") && Has(t, "a run leaves as they are: 1 cell(s) above"));
    }
}

// A plugin that got the flag and nothing else: check says what is missing, run repairs it.
void TestRepair() {
    Fixture f(L"skqeedit_esmify_repair");
    WriteBytes(f.data / L"Test.esp", TestPlugin(1));
    int rc = -1;
    const std::string t = f.Run(L"check", &rc);
    CHECK(rc == 2 && Has(t, "has the ESM flag without everything it needs") && Has(t, "E-03") && Has(t, "E-04") && Has(t, "E-07") && Has(t, "E-08"));
    f.Run(L"run", &rc);
    CHECK(rc == 0);
    f.Run(L"check", &rc, L"--overlay \"" + f.out.wstring() + L"\"");
    CHECK(rc == 0);
    // A flagged plugin whose OFST fits the file, as Bethesda's do, is fine; one that points elsewhere is not.
    auto own = [&](uint32_t entry) {
        const Bytes extra = Join({Sub("NAM0", Floats({0, 0})), Sub("NAM9", Floats({4096, 4096})), Sub("OFST", Ids({0, 0, 0, entry}))});
        return TrueCount(Join({Tes4({"Skyrim.esm"}, 1), Top("WRLD", World(0x01000800, "Own", GridCell(0x01000801, 1, 1), extra))}));
    };
    uint32_t right = 0;
    {
        const Bytes b = own(0);
        std::string err;
        const auto d = Document::FromMemory(b.data(), b.size(), "Test.esp", &err);
        right = static_cast<uint32_t>(d->At(d->Find(0x01000801)->front())->span - d->At(d->Find(0x01000800)->front())->span);
    }
    WriteBytes(f.data / L"Test.esp", own(right));
    CHECK(Has(f.Run(L"check", &rc), "is right for the file as it is") && rc == 0);
    WriteBytes(f.data / L"Test.esp", own(right + 24));
    CHECK(Has(f.Run(L"check", &rc), "does not fit the changed file") && rc == 2);
    // The ESL flag stays beside the ESM flag.
    WriteBytes(f.data / L"Light.esp", TrueCount(Join({Tes4({"Skyrim.esm"}, 0x200), Top("STAT", Stat(0x01000800, "A"))})));
    f.Run(L"run", &rc, L"", L"Light.esp");
    CHECK(rc == 0);
    if (const auto d = Opened(f.out / L"Light.esp")) CHECK(d->tes4()->flags() == 0x201);
}

void TestRollback() {
    Fixture f(L"skqeedit_esmify_rollback");
    std::filesystem::create_directories(f.out / L"ESLification");
    const Bytes old = TestPlugin();  // an earlier run's copy in the out folder: what is read, and what comes back
    WriteBytes(f.out / L"Test.esp", old);
    int rc = -1;
    const std::string t = f.Run(L"run", &rc);
    CHECK(rc == 0);
    const auto project = E4ProjectOfRun(t);
    std::filesystem::path where = project;
    if (where.empty())
        for (const auto& e : std::filesystem::directory_iterator(f.out / L"ESLification" / L"projects")) where = e.path();
    const Bytes made = ReadBytes(f.out / L"Test.esp");
    CHECK(made != old);
    // Changed since: refused, nothing touched.
    Bytes other = made;
    other.back() ^= 1;
    WriteBytes(f.out / L"Test.esp", other);
    std::string r = E4RunBoth(L"esmify rollback \"" + where.wstring() + L"\"", &rc);
    CHECK(rc == 2 && Has(r, "no longer the file the run wrote") && ReadBytes(f.out / L"Test.esp") == other);
    WriteBytes(f.out / L"Test.esp", made);
    E4RunBoth(L"esmify rollback \"" + where.wstring() + L"\"", &rc);
    CHECK(rc == 0 && ReadBytes(f.out / L"Test.esp") == old);
    r = E4RunBoth(L"esmify rollback \"" + where.wstring() + L"\"", &rc);
    CHECK(rc == 2 && Has(r, "nothing to do"));
}

void TestOrder() {
    std::vector<EsmifyHeader> h(6);
    auto set = [&](size_t i, const char* name, bool master, std::vector<std::string> masters) {
        h[i].name = name;
        h[i].readable = true;
        h[i].master = master;
        h[i].masters = std::move(masters);
    };
    set(0, "Skyrim.esm", true, {});
    set(1, "A.esp", false, {"Skyrim.esm"});
    set(2, "B.esm", true, {"Skyrim.esm"});
    set(3, "C.esp", false, {"Skyrim.esm"});
    set(4, "D.esm", true, {"Skyrim.esm", "C.esp"});
    set(5, "E.esp", false, {"Skyrim.esm"});
    std::map<std::string, const EsmifyHeader*> names;
    for (const auto& x : h) names[E4Narrow(E4Widen(x.name))] = &x;
    std::map<std::string, const EsmifyHeader*> lower;
    for (auto& [k, v] : names) {
        std::string l = k;
        for (char& c : l) c = static_cast<char>(tolower(c));
        lower[l] = v;
    }
    const std::map<std::string, int> rank = {{"a.esp", 0}, {"b.esm", 1}, {"c.esp", 2}, {"d.esm", 3}, {"e.esp", 4}};
    const std::vector<std::string> order = {"Skyrim.esm", "B.esm", "D.esm", "A.esp", "C.esp", "E.esp"};
    using List = std::vector<std::string>;
    // D.esm's plain master C.esp goes before it.
    CHECK((EsmifyGameOrder(order, rank, lower, {}) == List{"Skyrim.esm", "B.esm", "C.esp", "D.esm", "A.esp", "E.esp"}));
    // A.esp as a master takes its place in plugins.txt's order among the masters: before B.esm.
    CHECK((EsmifyGameOrder(order, rank, lower, {"a.esp"}) == List{"Skyrim.esm", "A.esp", "B.esm", "C.esp", "D.esm", "E.esp"}));
    CHECK((EsmifyGameOrder(order, rank, lower, {"e.esp"}) == List{"Skyrim.esm", "B.esm", "C.esp", "D.esm", "E.esp", "A.esp"}));
    // Masters of each other: it ends.
    h[2].masters = {"D.esm"};
    h[4].masters = {"B.esm"};
    CHECK(EsmifyGameOrder(order, rank, lower, {}).size() == 6);
}

// The verifier on a good file, then on the same file broken one way at a time.
void TestVerifier() {
    Fixture f(L"skqeedit_esmify_verify");
    int rc = -1;
    f.Run(L"run", &rc);
    CHECK(rc == 0);
    const std::vector<EsmifyHeader> headers = EsmifyHeaders({}, f.data.wstring());
    EsmifyAnalysis plan;
    {
        const auto d = Opened(f.data / L"Test.esp");
        Editor ed(d.get(), &g_data);
        ed.SetDataFolder(f.data.wstring());
        EsmifyContext ctx;
        ctx.headers = headers;
        ctx.literals = {{"test.esp", 0x825, "x"}, {"test.esp", 0x826, "x"}};
        AnalyseEsmify(ed, ctx, &plan);
    }
    const auto good = f.out / L"Test.esp", bad = f.temp / L"Bad" / L"Test.esp";
    std::filesystem::create_directories(bad.parent_path());
    auto problems = [&](const std::filesystem::path& p) {
        std::string all;
        for (const auto& x : VerifyEsmified((f.data / L"Test.esp").wstring(), p.wstring(), plan, headers, g_catalog).problems) all += x + "\n";
        return all;
    };
    CHECK(problems(good).empty());
    if (!problems(good).empty()) printf("%s", problems(good).c_str());
    auto broken = [&](std::initializer_list<const char*> ops, const char* what) {
        const auto d = Opened(good);
        Editor ed(d.get(), &g_data);
        ed.SetDataFolder(f.data.wstring());
        for (const char* o : ops) {
            const OpResult r = ed.Apply(Op(o));
            CHECK(r.ok);
            if (!r.ok) printf("%s: %s\n", o, r.message.c_str());
        }
        Bytes b;
        CHECK(d->Serialize(&b));
        WriteBytes(bad, b);
        const std::string p = problems(bad);
        CHECK(Has(p, what));
        if (!Has(p, what)) printf("expected %s, got:\n%s", what, p.c_str());
    };
    broken({R"({"op":"set-header","esm":false})"}, "flags are not the old ones");
    broken({R"({"op":"set-flags","form":"Test.esp:000821","clear":"0x400","confirm":["persistence_needed"]})"}, "flags are not the planned ones");
    broken({R"({"op":"remove-override","form":"Skyrim.esm:000913"})"}, "the record is gone");
    broken({R"({"op":"set","form":"Skyrim.esm:000913","field":"DATA.pos_x","value":1})"}, "data changed");
    broken({R"({"op":"persist-refs","forms":["Test.esp:000827"]})"}, "flags are not the planned ones");
    broken({R"({"op":"move-ref","form":"Test.esp:000827","cell":"Skyrim.esm:000920"})"}, "sits in another place");
    broken({R"({"op":"add-sub","form":"Skyrim.esm:000D3C","sig":"OFST","raw":"00000000","after":"EDID"})"}, "still has an OFST");
    broken({R"({"op":"add-record","type":"GLOB","edid":"New"})"}, "was not there before");
    // ONAM without an entry, with one too many: the bytes themselves.
    const Bytes file = ReadBytes(good);
    const Bytes onam = Sub("ONAM", Ids({0x913, 0x914}));
    const auto at = std::search(file.begin(), file.end(), onam.begin(), onam.end());
    CHECK(at != file.end());
    if (at != file.end()) {
        Bytes b = file;
        b[static_cast<size_t>(at - file.begin()) + 6] = 0x77;  // 000913 -> 000977
        WriteBytes(bad, b);
        CHECK(Has(problems(bad), "ONAM does not list") && Has(problems(bad), "the plugin does not change it"));
    }
}

void RunEsmifyTests() {
    TestOrder();
    TestRun();
    TestPlanAndDryRun();
    TestRefusals();
    TestWithMasters();
    TestChainSharesCell();
    TestReports();
    TestReviewed();
    TestReviewed2();
    TestReviewed3();
    TestReviewed4();
    TestReviewed5();
    TestReviewed6();
    TestRepair();
    TestRollback();
    TestVerifier();
}

}  // namespace esmify_tests
