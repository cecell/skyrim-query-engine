// Persistence: every reason the Creation Kit keeps a placed reference persistent (persistence.h), found for one
// reference (skqeedit why, text and JSON), in the scopes plugin + masters, load order and build-db database; the
// check rules (temporary with a reason, P-090 persistent with no land, P-091 persistent with no reason); and the
// questions persistence_needed and make_persistent.

namespace persist {

const wchar_t* kName = L"Test.esp";

// A placed reference: NAME, extra subrecords, DATA at (x, y).
Bytes Ref(const char* type, uint32_t flags, uint32_t id, uint32_t base, const Bytes& extra = {}, float x = 100, float y = 100) {
    return Rec(type, flags, id, Join({Sub("NAME", U32Bytes(base)), extra, Sub("DATA", Floats({x, y, 0, 0, 0, 0}))}));
}

Bytes Top(const char* type, const Bytes& records) { return Group(Label(type), 0, records); }


// An interior cell (block 0, sub-block 0) with temporary and persistent children.
Bytes Interior(uint32_t id, const Bytes& temporary, const Bytes& persistent = {}) {
    Bytes kids;
    if (!persistent.empty()) kids = Join({kids, Group(id, 8, persistent)});
    if (!temporary.empty()) kids = Join({kids, Group(id, 9, temporary)});
    Bytes cell = Rec("CELL", 0, id, Join({Sub("EDID", Str("PersistCell")), Sub("DATA", Bytes{1, 0})}));
    return Top("CELL", Group(0, 2, Group(0, 3, Join({cell, Group(id, 6, kids)}))));
}

// A script property holding `target` (VMAD version 5, object format 2).
Bytes Vmad(uint32_t target) {
    Bytes b = {5, 0, 2, 0, 1, 0};
    b.insert(b.end(), {1, 0, 'S', 0, 1, 0});   // script "S", status 0, 1 property
    b.insert(b.end(), {1, 0, 'P', 1, 1});      // property "P", type object, status set
    b.insert(b.end(), {0, 0, 0xFF, 0xFF});     // unused, no alias
    U32(&b, target);
    return b;
}

// A condition: GetDistance (1) of param1, run on a reference.
Bytes Ctda(uint32_t runOnRef, uint32_t param1, uint16_t function = 1) {
    Bytes b = {0, 0, 0, 0};
    Bytes f = Floats({0});
    b.insert(b.end(), f.begin(), f.end());
    U16(&b, function);
    b.insert(b.end(), {0, 0});
    U32(&b, param1);
    U32(&b, function == 577 ? param1 : 0);
    U32(&b, runOnRef ? 2 : 0);  // run on: Reference, else Subject
    U32(&b, runOnRef);
    U32(&b, 0xFFFFFFFF);
    return b;
}

Bytes Typed12(uint8_t type, uint32_t target) {
    Bytes b = {type, 0, 0, 0};
    U32(&b, target);
    U32(&b, 0);
    return b;
}

// The reason fixture. Test.esp (master Skyrim.esm) holds base objects, a quest, a package, a faction, a location, a
// form list and an interior cell 000810 whose temporary references each have one kind of reason, or none.
// Targets of links: STAT references 000840 and up. Referrers: 000850 and up.
struct Case {
    const char* reason;  // expected reason id on the target, "" for none
    uint32_t target;
};

const Case kSelfCases[] = {
    {"P-006", 0x01000820}, {"P-007", 0x01000821}, {"P-008", 0x01000822}, {"P-001", 0x01000823}, {"P-009", 0x01000824},
    {"P-005", 0x01000825}, {"P-004", 0x01000826}, {"P-002", 0x01000827}, {"P-003", 0x01000828}, {"P-013", 0x01000829},
    {"P-013", 0x0100082A}, {"P-010", 0x01000830}, {"P-011", 0x01000831}, {"P-012", 0x01000832}, {"P-020", 0x01000833},
    {"P-021", 0x01000835}, {"P-022", 0x01000836}, {"", 0x01000837}, {"", 0x01000838}, {"P-021", 0x01000839},
};

// Links made by records built here (B) or by skqeedit ops (O, see LinkOps).
const Case kLinkCases[] = {
    {"P-030", 0x01000840}, {"P-031", 0x01000841}, {"P-032", 0x01000842}, {"P-033", 0x01000834}, {"P-034", 0x01000843},
    {"P-035", 0x01000844}, {"P-036", 0x01000845}, {"P-037", 0x01000846}, {"P-038", 0x01000847}, {"P-039", 0x01000848},
    {"P-040", 0x01000849}, {"P-041", 0x0100084A}, {"P-042", 0x0100084B}, {"P-043", 0x0100084C}, {"P-044", 0x0100084D},
    {"P-045", 0x0100084E}, {"P-050", 0x0100084F}, {"P-051", 0x01000870}, {"P-052", 0x01000871}, {"P-053", 0x01000872},
    {"P-054", 0x01000873}, {"P-055", 0x01000874}, {"P-056", 0x01000875}, {"P-052", 0x01000876}, {"P-057", 0x01000877},
    {"P-058", 0x01000878}, {"P-059", 0x01000879}, {"P-061", 0x0100087A}, {"P-062", 0x0100087D},
    // Links that need no persistence: a location's persist reference list (LCPR), its RCPR list, a self link.
    {"", 0x0100087B}, {"", 0x0100087C}, {"", 0x0100085E},
};

Bytes ReasonPluginBase() {
    const uint32_t stat = 0x01000904;
    Bytes temp;
    const uint32_t fixed[] = {0x04, 0x05, 0x06, 0x10, 0x12, 0x15, 0x1F, 0x34, 0x3B, 0x0138C0, 0x03DF55};
    for (size_t i = 0; i < 11; ++i) temp = Join({temp, Ref("REFR", 0, 0x01000820 + static_cast<uint32_t>(i), fixed[i])});
    temp = Join({temp, Ref("REFR", 0, 0x01000830, 0x01000900), Ref("REFR", 0, 0x01000831, 0x01000901), Ref("REFR", 0, 0x01000832, 0x01000902),
                 Ref("REFR", 0, 0x01000833, 0x01000903, Sub("XTEL", Join({U32Bytes(0x01000834), Bytes(28, 0)}))),
                 Ref("REFR", 0, 0x01000834, 0x01000903), Ref("REFR", 0, 0x01000835, stat, Sub("XLCN", U32Bytes(0x000216A7))),
                 Ref("REFR", 0x10000, 0x01000836, stat), Ref("REFR", 0x10000, 0x01000837, 0x01000905),
                 Ref("ACHR", 0, 0x01000838, 0x0000003B), Ref("ACHR", 0, 0x01000839, 0x00000007, Sub("XLCN", U32Bytes(0x000216A7)))});
    for (uint32_t t = 0x01000840; t <= 0x0100084F; ++t) temp = Join({temp, Ref("REFR", 0, t, stat)});
    for (uint32_t t = 0x01000870; t <= 0x0100087D; ++t) temp = Join({temp, Ref("REFR", 0, t, stat)});
    // Referrers made here (the X* links are added by ops in LinkOps).
    temp = Join({temp, Ref("REFR", 0, 0x01000850, stat), Ref("REFR", 0, 0x01000851, stat), Ref("REFR", 0, 0x01000852, stat),
                 Ref("REFR", 0, 0x01000853, stat), Ref("REFR", 0, 0x01000854, stat), Ref("REFR", 0, 0x01000855, stat),
                 Ref("REFR", 0, 0x01000856, stat), Ref("REFR", 0, 0x01000857, stat), Ref("REFR", 0, 0x01000858, stat),
                 Ref("ACHR", 0, 0x01000859, 0x00000007), Ref("REFR", 0, 0x0100085A, stat), Ref("REFR", 0, 0x0100085B, stat),
                 Ref("REFR", 0, 0x0100085C, stat), Ref("REFR", 0, 0x0100085D, stat),
                 Ref("REFR", 0, 0x0100085F, stat, Sub("VMAD", Vmad(0x0100084F))),
                 Ref("REFR", 0, 0x0100085E, stat, Sub("VMAD", Vmad(0x0100085E))),
                 Ref("ACHR", 0, 0x01000867, 0x00000007), Ref("REFR", 0, 0x01000868, stat)});
    // Persistent references: an XMarker (a reason) and a plain STAT (none).
    Bytes pers = Join({Ref("REFR", 0x400, 0x0100082C, 0x0000003B), Ref("REFR", 0x400, 0x0100082D, stat)});
    Bytes quest = Rec("QUST", 0, 0x01000860,
                      Join({Sub("EDID", Str("PersistQuest")), Sub("CTDA", Ctda(0x01000873, 0x01000874)), Sub("ALST", U32Bytes(0)),
                            Sub("ALID", Str("Forced")), Sub("FNAM", U32Bytes(0)), Sub("ALFR", U32Bytes(0x01000870)), Sub("ALED", {})}));
    Bytes pack = Rec("PACK", 0, 0x01000861,
                     Join({Sub("EDID", Str("PersistPackage")), Sub("PLDT", Typed12(0, 0x01000871)), Sub("PTDA", Typed12(0, 0x01000872)),
                           Sub("CTDA", Ctda(0, 0x0100087D, 577))}));
    Bytes fact = Rec("FACT", 0, 0x01000862,
                     Join({Sub("EDID", Str("PersistFaction")), Sub("JAIL", U32Bytes(0x01000875)), Sub("PLVD", Typed12(0, 0x01000876))}));
    Bytes lctn = Rec("LCTN", 0, 0x01000863,
                     Join({Sub("EDID", Str("PersistLocation")), Sub("LCPR", Join({Ids({0x0100087B, 0x01000810}), Bytes(4, 0)})),
                           Sub("RCPR", U32Bytes(0x0100087C)), Sub("MNAM", U32Bytes(0x01000877)), Sub("NAM0", U32Bytes(0x01000878))}));
    Bytes flst = Rec("FLST", 0, 0x01000864, Join({Sub("EDID", Str("PersistList")), Sub("LNAM", U32Bytes(0x01000879))}));
    Bytes bases = Join({Top("TXST", Rec("TXST", 0, 0x01000900, Sub("EDID", Str("Decal")))),
                        Top("ACTI", Rec("ACTI", 0, 0x01000901, Join({Sub("EDID", Str("Water")), Sub("WNAM", U32Bytes(0x00000018))}))),
                        Top("DOOR", Join({Rec("DOOR", 0, 0x01000902, Join({Sub("EDID", Str("RandomDoor")), Sub("TNAM", U32Bytes(0x00000020))})),
                                          Rec("DOOR", 0, 0x01000903, Sub("EDID", Str("PlainDoor")))})),
                        Top("LIGH", Rec("LIGH", 0, 0x01000905, Sub("EDID", Str("Lamp")))),
                        Top("STAT", Rec("STAT", 0, 0x01000904, Sub("EDID", Str("Rock")))),
                        Top("FACT", fact), Top("FLST", flst), Top("LCTN", lctn), Top("PACK", pack), Top("QUST", quest)});
    Bytes tes4 = Rec("TES4", 0, 0, Join({Sub("HEDR", Hedr(1.71f, 100, 0x900)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))}));
    return Join({tes4, bases, Interior(0x01000810, temp, pers)});
}

// The X* links, written by skqeedit's own ops (add-sub, raw bytes).
const char* const kLinkOps[] = {
    R"({"op":"add-sub","form":"Test.esp:000850","sig":"XLKR","raw":"0000000040080001","force":true})",
    R"({"op":"add-sub","form":"Test.esp:000851","sig":"XESP","raw":"4108000100000000","force":true})",
    R"({"op":"add-sub","form":"Test.esp:000852","sig":"XAPR","raw":"4208000100000000","force":true})",
    R"({"op":"add-sub","form":"Test.esp:000853","sig":"XMBR","raw":"43080001","force":true})",
    R"({"op":"add-sub","form":"Test.esp:000854","sig":"XPOD","raw":"4408000100000000","force":true})",
    R"({"op":"add-sub","form":"Test.esp:000855","sig":"XLRM","raw":"45080001","force":true})",
    R"({"op":"add-sub","form":"Test.esp:000856","sig":"XORD","raw":"46080001000000000000000000000000","force":true})",
    R"({"op":"add-sub","form":"Test.esp:000857","sig":"XRTM","raw":"47080001","force":true})",
    R"({"op":"add-sub","form":"Test.esp:000858","sig":"XATR","raw":"48080001","force":true})",
    R"({"op":"add-sub","form":"Test.esp:000859","sig":"XHOR","raw":"49080001","force":true})",
    R"({"op":"add-sub","form":"Test.esp:00085A","sig":"XCZR","raw":"4A080001","force":true})",
    R"({"op":"add-sub","form":"Test.esp:00085B","sig":"XPWR","raw":"4B08000101000000","force":true})",
    R"({"op":"add-sub","form":"Test.esp:00085C","sig":"XLTW","raw":"4C080001","force":true})",
    R"({"op":"add-sub","form":"Test.esp:00085D","sig":"XSPC","raw":"4D080001","force":true})",
    R"({"op":"add-sub","form":"Test.esp:000867","sig":"XMRC","raw":"4E080001","after":"NAME","force":true})",
    R"({"op":"add-sub","form":"Test.esp:000868","sig":"XEMI","raw":"7A080001","force":true})",
};

// The fixture with its links: built, then the ops applied. *opsOk: every op succeeded.
Bytes ReasonPlugin(bool* opsOk = nullptr) {
    Fixture f(ReasonPluginBase());
    bool ok = f.ed != nullptr;
    for (const char* op : kLinkOps) {
        if (!ok) break;
        OpResult r = f.ed->Apply(Op(op));
        if (!r.ok) printf("  link op failed: %s: %s\n", op, ResultJson(r).c_str());
        ok = ok && r.ok;
    }
    if (opsOk) *opsOk = ok;
    return ok ? f.Out() : Bytes{};
}

// A Skyrim.esm stand-in: Tamriel (D3C) with a LAND at (0,0) only (cell 000912 at (1,0) has none); WhiterunWorld (D40)
// uses Tamriel's land (PNAM bit 0, WNAM D3C); MarkarthWorld (D41) has Tamriel as parent but not its land, and a LAND
// of its own at (5,5) only. MazeWorld (D42) has a cell but no LAND anywhere; MazeCity (D43) uses MazeWorld's land
// (none). An interior
// cell 000920: a persistent reference 000921 linked from 000922 (XLKR), a temporary one 000923.
Bytes LandMaster() {
    Bytes tamriel = World(0x00000D3C, "Tamriel",
                          Join({GridCell(0x00000910, 0, 0, Join({Rec("LAND", 0, 0x00000911, Sub("DATA", U32Bytes(0))), Ref("REFR", 0, 0x00000913, 0x00000A01)})),
                                GridCell(0x00000912, 1, 0)}));
    Bytes whiterun = World(0x00000D40, "WhiterunWorld", {}, Join({Sub("WNAM", U32Bytes(0x00000D3C)), Sub("PNAM", Bytes{1, 0})}));
    Bytes markarth = World(0x00000D41, "MarkarthWorld", GridCell(0x00000930, 5, 5, Rec("LAND", 0, 0x00000931, Sub("DATA", U32Bytes(0)))),
                           Join({Sub("WNAM", U32Bytes(0x00000D3C)), Sub("PNAM", Bytes{0, 0})}));
    Bytes maze = World(0x00000D42, "MazeWorld", GridCell(0x00000940, 0, 0));
    Bytes mazeCity = World(0x00000D43, "MazeCity", {}, Join({Sub("WNAM", U32Bytes(0x00000D42)), Sub("PNAM", Bytes{1, 0})}));
    Bytes cell = Rec("CELL", 0, 0x00000920, Join({Sub("EDID", Str("Inside")), Sub("DATA", Bytes{1, 0})}));
    Bytes kids = Join({Group(0x00000920, 8, Ref("REFR", 0x400, 0x00000921, 0x00000A01)),
                       Group(0x00000920, 9, Join({Ref("REFR", 0, 0x00000922, 0x00000A01, Sub("XLKR", Ids({0, 0x00000921}))),
                                                   Ref("REFR", 0, 0x00000923, 0x00000A01)}))});
    Bytes interior = Top("CELL", Group(0, 2, Group(0, 3, Join({cell, Group(0x00000920, 6, kids)}))));
    Bytes tes4 = Rec("TES4", 1, 0, Sub("HEDR", Hedr(1.71f, 20, 0x1000)));
    return Join({tes4, Top("STAT", Rec("STAT", 0, 0x00000A01, Sub("EDID", Str("Rock")))), interior,
                 Top("WRLD", Join({tamriel, whiterun, markarth, maze, mazeCity}))});
}

// A world's persistent cell (own CELL `cell`) holding `refs` in its persistent children group.
Bytes PersistentCellOf(uint32_t world, const char* edid, const Bytes& wrldExtra, uint32_t cell, const Bytes& persistent, const Bytes& temporary = {}) {
    Bytes kids = Group(cell, 8, persistent);
    if (!temporary.empty()) kids = Join({kids, Group(cell, 9, temporary)});
    Bytes c = Join({Rec("CELL", 0x400, cell, Sub("DATA", Bytes{2, 0})), Group(cell, 6, kids)});
    return World(world, edid, c, wrldExtra);
}

// Test.esp over LandMaster: persistent references in the three worlds' persistent cells.
Bytes LandPlugin() {
    const uint32_t rock = 0x00000A01;
    Bytes t = PersistentCellOf(0x00000D3C, "Tamriel", {}, 0x01000A00,
                               Join({Ref("REFR", 0x400, 0x01000A10, rock, {}, 100, 100), Ref("REFR", 0x400, 0x01000A11, rock, {}, 4200, 100),
                                     Ref("REFR", 0x400, 0x01000A12, rock, {}, 50000, 50000), Ref("REFR", 0, 0x01000A13, rock, {}, 100, 100)}));
    Bytes w = PersistentCellOf(0x00000D40, "WhiterunWorld", Join({Sub("WNAM", U32Bytes(0x00000D3C)), Sub("PNAM", Bytes{1, 0})}), 0x01000A01,
                               Ref("REFR", 0x400, 0x01000A20, rock, {}, 100, 100));
    Bytes m = PersistentCellOf(0x00000D41, "MarkarthWorld", Join({Sub("WNAM", U32Bytes(0x00000D3C)), Sub("PNAM", Bytes{0, 0})}), 0x01000A02,
                               Ref("REFR", 0x400, 0x01000A30, rock, {}, 100, 100));
    Bytes z = PersistentCellOf(0x00000D42, "MazeWorld", {}, 0x01000A03, Ref("REFR", 0x400, 0x01000A40, rock, {}, 100, 100));
    Bytes zc = PersistentCellOf(0x00000D43, "MazeCity", Join({Sub("WNAM", U32Bytes(0x00000D42)), Sub("PNAM", Bytes{1, 0})}), 0x01000A04,
                                Ref("REFR", 0x400, 0x01000A50, rock, {}, 9000, 9000));
    return Join({Tes4WithSkyrim(), Top("WRLD", Join({t, w, m, z, zc}))});
}

// Test.esp overriding the master's references: 000921 made temporary (its master copy is persistent and 000922 links
// to it); when `overrideReferrer`, 000922 overridden without its link. Own REFR 000800 links to the master's
// temporary 000923.
Bytes OverridePlugin(bool overrideReferrer) {
    Bytes temp = Join({Ref("REFR", 0, 0x00000921, 0x00000A01), Ref("REFR", 0, 0x01000800, 0x00000A01, Sub("XLKR", Ids({0, 0x00000923})))});
    if (overrideReferrer) temp = Join({temp, Ref("REFR", 0, 0x00000922, 0x00000A01)});
    Bytes cell = Rec("CELL", 0, 0x00000920, Join({Sub("EDID", Str("Inside")), Sub("DATA", Bytes{1, 0})}));
    Bytes interior = Top("CELL", Group(0, 2, Group(0, 3, Join({cell, Group(0x00000920, 6, Group(0x00000920, 9, temp))}))));
    return Join({Tes4WithSkyrim(), interior});
}

std::filesystem::path WriteLandData(const wchar_t* name) {
    auto dir = MenuTemp(name);
    WriteBytes(dir / L"Skyrim.esm", LandMaster());
    return dir;
}

std::set<std::string> ReasonIds(const PersistenceResult& r) {
    std::set<std::string> s;
    for (const auto& x : r.reasons) s.insert(x.id);
    return s;
}

std::string Key(uint32_t stored) {
    char b[32];
    snprintf(b, sizeof(b), "Test.esp:%06X", stored & 0xFFFFFF);
    return b;
}

bool HasCode(const CheckReport& r, const std::string& code, const std::string& form = "") {
    for (const auto& f : r.findings)
        if (f.code == code && (form.empty() || f.form == form)) return true;
    return false;
}

size_t CountCode(const CheckReport& r, const std::string& code) {
    size_t n = 0;
    for (const auto& f : r.findings) n += f.code == code;
    return n;
}

CheckOptions PersistOptions(const std::filesystem::path& data, int lowest) {
    CheckOptions o;
    o.data = data.wstring();
    o.validation.rules = &validation_tests::ShippedRules();
    o.validation.lowest = lowest;
    o.validation.only = {"P-*"};
    return o;
}

}  // namespace persist

void TestPersistenceTexts() {
    using namespace persist;
    // The shipped texts: one row per reason id of the check, every one with its short reason, steps and fix, ASCII,
    // no placeholder the engine does not fill, and no internal names.
    CHECK(g_data.persistence != nullptr);
    if (!g_data.persistence) return;
    CHECK(g_data.persistence->rows().size() == 58);
    for (const auto& id : PersistenceRuleIds()) {
        if (id == "P-090" || id == "P-091") continue;
        const PersistenceText* t = g_data.persistence->Find(id);
        CHECK(t && !t->whyShort.empty() && !t->whySteps.empty() && !t->fixHint.empty());
        CHECK(t && (t->severity == "error" || t->severity == "warning"));
    }
    for (const auto& t : g_data.persistence->rows()) {
        for (const std::string* s : {&t.whyShort, &t.fixHint, &t.consequenceEsm}) {
            for (unsigned char c : *s) CHECK(c < 0x80);
            CHECK(s->find("(code") == std::string::npos && s->find("CK") == std::string::npos);
        }
        std::string all = t.whyShort + t.fixHint;
        for (const auto& st : t.whySteps) all += st;
        for (size_t p = all.find('{'); p != std::string::npos; p = all.find('{', p + 1)) {
            const std::string key = all.substr(p, all.find('}', p) - p + 1);
            CHECK(key == "{ref}" || key == "{referrer}" || key == "{referrer_type}" || key == "{field}" || key == "{base}");
        }
    }
    // Every check rule id is a code row of the validation rules.
    for (const auto& id : PersistenceRuleIds()) {
        const ValidationRule* r = validation_tests::ShippedRules().Find(id);
        CHECK(r && r->status == "code");
    }
    CHECK(validation_tests::ShippedRules().Find("P-090") && validation_tests::ShippedRules().Find("P-090")->severity == "warning");
    CHECK(validation_tests::ShippedRules().Find("P-091") && validation_tests::ShippedRules().Find("P-091")->severity == "info");
    // Links that are no reason.
    CHECK(LinkReason("LCTN", "LCPR", "[0].ref", 1, nullptr).empty());
    CHECK(LinkReason("LCTN", "RCPR", "[0]", 1, nullptr).empty());
    CHECK(LinkReason("LCTN", "RCSR", "[0]", 1, nullptr).empty());
    CHECK(LinkReason("LCTN", "RCUN", "[0]", 1, nullptr).empty());
    CHECK(LinkReason("WRLD", "RNAM", "large_references[3].ref", 1, nullptr).empty());
    CHECK(LinkReason("NAVM", "ONAM", "[0]", 1, nullptr).empty());
    CHECK(LinkReason("REFR", "XLRT", "[0]", 1, nullptr).empty());
    CHECK(LinkReason("NAVM", "NVNM", "door_links[2].door_ref", 1, nullptr) == "P-060");
    CHECK(LinkReason("NAVI", "NVMI", "door_links.door_ref", 1, nullptr) == "P-060");
    CHECK(LinkReason("LCTN", "LCEP", "[0].enable_parent", 1, nullptr) == "P-061");
}

void TestPersistenceEachReason() {
    using namespace persist;
    bool opsOk = false;
    const Bytes file = ReasonPlugin(&opsOk);
    CHECK(opsOk);
    if (!opsOk) return;
    Fixture f(file);
    for (const Case* list : {kSelfCases, kLinkCases}) {
        const size_t n = list == kSelfCases ? sizeof(kSelfCases) / sizeof(Case) : sizeof(kLinkCases) / sizeof(Case);
        for (size_t i = 0; i < n; ++i) {
            PersistenceResult r = PersistenceReasons(*f.ed, Key(list[i].target), PersistenceScope{});
            CHECK(r.ok);
            const std::set<std::string> ids = ReasonIds(r);
            const bool good = list[i].reason[0] ? ids.count(list[i].reason) == 1 : ids.empty();
            if (!good) {
                std::string got;
                for (const auto& x : ids) got += x + " ";
                printf("  %s: expected %s, got %s\n", Key(list[i].target).c_str(), list[i].reason[0] ? list[i].reason : "none", got.c_str());
            }
            CHECK(good);
        }
    }
    // The referrer and its field are named; the text has no placeholder left.
    PersistenceResult r = PersistenceReasons(*f.ed, "Test.esp:000870", PersistenceScope{});
    CHECK(r.ok && r.reasons.size() == 1);
    if (r.reasons.size() == 1) {
        const PersistenceReason& x = r.reasons[0];
        CHECK(x.referrer == "Test.esp:000860" && x.referrerType == "QUST" && x.referrerEdid == "PersistQuest" && x.field == "ALFR");
        CHECK(Has(x.whyShort, "PersistQuest (Test.esp:000860)") && Has(x.whyShort, "Test.esp:000870"));
        CHECK(x.severity == "error" && x.kind == "referenced_by" && x.whySteps.size() >= 2);
        for (const auto& s : x.whySteps) CHECK(s.find('{') == std::string::npos);
    }
    // A teleport door: P-020 on the door, P-033 on its destination, from the door.
    r = PersistenceReasons(*f.ed, "Test.esp:000834", PersistenceScope{});
    CHECK(r.ok && r.reasons.size() == 1 && r.reasons[0].referrer == "Test.esp:000833" && r.reasons[0].field == "XTEL.door");
    // The condition: run on a reference (P-054) and its parameter (P-055), each its own target.
    r = PersistenceReasons(*f.ed, "Test.esp:000873", PersistenceScope{});
    CHECK(r.ok && r.reasons.size() == 1 && r.reasons[0].field == "CTDA.reference");
    // A base object rule names the base.
    r = PersistenceReasons(*f.ed, "Test.esp:000830", PersistenceScope{});
    CHECK(r.ok && r.baseType == "TXST" && r.baseEdid == "Decal" && r.base == "Test.esp:000900");
    // Not a reference; no such form; a master not given.
    r = PersistenceReasons(*f.ed, "Test.esp:000860", PersistenceScope{});
    CHECK(!r.ok && r.code == "not_a_reference");
    r = PersistenceReasons(*f.ed, "Test.esp:000FFF", PersistenceScope{});
    CHECK(!r.ok && r.code == "not_found");
    r = PersistenceReasons(*f.ed, "Other.esm:000800", PersistenceScope{});
    CHECK(!r.ok && r.code == "bad_form");
    // Without the masters' files: searched says so.
    r = PersistenceReasons(*f.ed, "Test.esp:000840", PersistenceScope{});
    CHECK(r.scope == "plugin_and_masters" && r.notSearched.size() == 1 && Has(r.notSearched[0], "Skyrim.esm"));
}

void TestPersistenceMasters() {
    using namespace persist;
    // A reference the plugin made temporary while a master's record links to it: the master's referrer counts.
    const auto dir = WriteLandData(L"persist_masters");
    {
        Fixture f(OverridePlugin(false));
        f.ed->SetDataFolder(dir.wstring());
        PersistenceResult r = PersistenceReasons(*f.ed, "Skyrim.esm:000921", PersistenceScope{});
        CHECK(r.ok && !r.persistent && r.reasons.size() == 1 && r.reasons[0].referrer == "Skyrim.esm:000922" && r.reasons[0].referrerPlugin == "Skyrim.esm");
        CHECK(r.searched.size() == 2 && r.notSearched.empty());
        const Bytes bytes = OverridePlugin(false);
        CheckReport rep = CheckBytes(bytes.data(), bytes.size(), "Test.esp", g_data, PersistOptions(dir, 1));
        CHECK(HasCode(rep, "P-030", "Skyrim.esm:000921"));
        // The plugin's own link to the master's temporary 000923.
        CHECK(HasCode(rep, "P-030", "Skyrim.esm:000923"));
    }
    {
        // The plugin overrides the referrer without the link: its copy wins, no reason.
        Fixture f(OverridePlugin(true));
        f.ed->SetDataFolder(dir.wstring());
        PersistenceResult r = PersistenceReasons(*f.ed, "Skyrim.esm:000921", PersistenceScope{});
        CHECK(r.ok && r.reasons.empty());
        const Bytes bytes = OverridePlugin(true);
        CheckReport rep = CheckBytes(bytes.data(), bytes.size(), "Test.esp", g_data, PersistOptions(dir, 1));
        CHECK(!HasCode(rep, "P-030", "Skyrim.esm:000921"));
    }
}

void TestPersistenceCheckRules() {
    using namespace persist;
    bool opsOk = false;
    const Bytes file = ReasonPlugin(&opsOk);
    if (!opsOk) return;
    const auto dir = WriteLandData(L"persist_check");
    // Default (errors and warnings): one finding per temporary reference and reason; none for the links that need no
    // persistence, the light with Is Full LOD, the actor on a marker base; P-091 is info, so not shown.
    CheckReport rep = CheckBytes(file.data(), file.size(), "Test.esp", g_data, PersistOptions(dir, 1));
    for (const Case* list : {kSelfCases, kLinkCases}) {
        const size_t n = list == kSelfCases ? sizeof(kSelfCases) / sizeof(Case) : sizeof(kLinkCases) / sizeof(Case);
        for (size_t i = 0; i < n; ++i) {
            const bool found = list[i].reason[0] ? HasCode(rep, list[i].reason, Key(list[i].target)) : false;
            bool any = false;
            for (const auto& fd : rep.findings) any = any || (fd.form == Key(list[i].target) && fd.code.rfind("P-", 0) == 0);
            CHECK(list[i].reason[0] ? found : !any);
            if (list[i].reason[0] && !found) printf("  check: no %s on %s\n", list[i].reason, Key(list[i].target).c_str());
        }
    }
    CHECK(CountCode(rep, "P-091") == 0);
    // The message is the short reason; the severity the CSV's; the field names the referrer's field.
    for (const auto& fd : rep.findings) {
        if (fd.code == "P-051") {
            CHECK(fd.severity == "error" && Has(fd.what, "forced reference of a quest alias") && fd.field == "QUST.ALFR" && fd.value == "Test.esp:000860");
        }
        if (fd.code == "P-030") CHECK(fd.severity == "warning");
    }
    // Info: the persistent STAT 00082D has no reason (P-091); the persistent XMarker 00082C has one.
    rep = CheckBytes(file.data(), file.size(), "Test.esp", g_data, PersistOptions(dir, 2));
    CHECK(HasCode(rep, "P-091", "Test.esp:00082D") && !HasCode(rep, "P-091", "Test.esp:00082C"));
    // Off: no persistence finding.
    CheckOptions off = PersistOptions(dir, 1);
    off.validation.only = {"A-CAMS-001"};
    rep = CheckBytes(file.data(), file.size(), "Test.esp", g_data, off);
    bool none = true;
    for (const auto& fd : rep.findings) none = none && fd.code.rfind("P-", 0) != 0;
    CHECK(none);
}

void TestPersistenceNoLand() {
    using namespace persist;
    const auto dir = WriteLandData(L"persist_land");
    const Bytes file = LandPlugin();
    CheckReport rep = CheckBytes(file.data(), file.size(), "Test.esp", g_data, PersistOptions(dir, 1));
    // Tamriel (0,0) has land; (1,0) is a cell without LAND; (12,12) has no cell.
    CHECK(!HasCode(rep, "P-090", "Test.esp:000A10"));
    CHECK(HasCode(rep, "P-090", "Test.esp:000A11"));
    CHECK(HasCode(rep, "P-090", "Test.esp:000A12"));
    // The city worlds: WhiterunWorld uses Tamriel's land (PNAM Use Land Data); MarkarthWorld does not, and has some
    // land of its own (at (5,5)), so its landless (0,0) is flagged.
    CHECK(!HasCode(rep, "P-090", "Test.esp:000A20"));
    CHECK(HasCode(rep, "P-090", "Test.esp:000A30"));
    for (const auto& fd : rep.findings)
        if (fd.code == "P-090" && fd.form == "Test.esp:000A30") CHECK(Has(fd.what, "MarkarthWorld") && Has(fd.what, "(0, 0)"));
    // A world with no LAND at all is skipped (MazeWorld), and so is a child world that uses such a world's land.
    CHECK(!HasCode(rep, "P-090", "Test.esp:000A40"));
    CHECK(!HasCode(rep, "P-090", "Test.esp:000A50"));
    // A temporary reference stored with the world's persistent references: P-080.
    CHECK(HasCode(rep, "P-080", "Test.esp:000A13"));
    CHECK(CountCode(rep, "P-090") == 3);
    // Without the masters' files: not judged, and said.
    rep = CheckBytes(file.data(), file.size(), "Test.esp", g_data, PersistOptions(MenuTemp(L"persist_land_empty"), 1));
    CHECK(CountCode(rep, "P-090") == 0);
    bool said = false;
    for (const auto& s : rep.skipped) said = said || Has(s, "not judged for land");
    CHECK(said);
}

void TestPersistenceScopes() {
    using namespace persist;
    // Data: Skyrim.esm (stand-in), Test.esp (its temporary reference 000840, nothing in it links there) and Dep.esp,
    // which links to Test.esp:000840 (XLKR). Only the load order or the database finds Dep.esp.
    auto dir = MenuTemp(L"persist_scope");
    const auto data = dir / L"Data";
    std::filesystem::create_directories(data);
    WriteBytes(data / L"Skyrim.esm", LandMaster());
    const Bytes test = Join({Tes4WithSkyrim(), persist::Interior(0x01000810, Ref("REFR", 0, 0x01000840, 0x00000A01))});
    WriteBytes(data / L"Test.esp", test);
    Bytes depTes4 = Rec("TES4", 0, 0, Join({Sub("HEDR", Hedr(1.71f, 2, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)),
                                            Sub("MAST", Str("Test.esp")), Sub("DATA", Bytes(8, 0))}));
    const Bytes dep = Join({depTes4, Top("CELL", Group(0, 2, Group(0, 3, Join({Rec("CELL", 0, 0x02000800, Sub("DATA", Bytes{1, 0})),
                                                                               Group(0x02000800, 6, Group(0x02000800, 9,
                                                                                   Ref("REFR", 0, 0x02000801, 0x00000A01, Sub("XLKR", Ids({0, 0x01000840})))))}))))});
    WriteBytes(data / L"Dep.esp", dep);
    const std::string txt = "*Test.esp\r\n*Dep.esp\r\n";
    WriteBytes(dir / L"plugins.txt", Bytes(txt.begin(), txt.end()));
    const std::wstring base = L"why " + Q(data / L"Test.esp") + L" --form Test.esp:000840 --json";
    Value v = RunJson(base);
    CHECK(OkOf(v) && StrAt(*v.Find("scope"), "kind") == "plugin_and_masters");
    CHECK(v.Find("reasons") && v.Find("reasons")->Items().empty());
    v = RunJson(base + L" --load-order " + Q(dir / L"plugins.txt"));
    CHECK(OkOf(v) && v.Find("scope") && StrAt(*v.Find("scope"), "kind") == "load_order");
    const Value* reasons = v.Find("reasons");
    CHECK(reasons && reasons->Items().size() == 1);
    if (reasons && reasons->Items().size() == 1) {
        const Value& x = reasons->Items()[0];
        CHECK(StrAt(x, "id") == "P-030" && x.Find("referrer") && StrAt(*x.Find("referrer"), "plugin") == "Dep.esp" &&
              StrAt(*x.Find("referrer"), "form") == "Dep.esp:000801");
    }
    // The database: built by skqe build-db (skqe.exe next to this test exe).
    const auto skqe = EditExe().parent_path() / L"skqe.exe";
    const auto db = dir / L"x.db";
    MenuRun b = RunMenuWith(skqe, L"build-db --out " + Q(db) + L" --data " + Q(data) + L" --load-order " + Q(dir / L"plugins.txt"), "");
    CHECK(b.code == 0 && std::filesystem::exists(db));
    v = RunJson(base + L" --db " + Q(db));
    CHECK(OkOf(v) && v.Find("scope") && StrAt(*v.Find("scope"), "kind") == "db");
    reasons = v.Find("reasons");
    CHECK(reasons && reasons->Items().size() == 1);
    if (reasons && reasons->Items().size() == 1) {
        const Value& x = reasons->Items()[0];
        CHECK(StrAt(x, "id") == "P-030" && StrAt(x, "field") == "XLKR.ref" && StrAt(*x.Find("referrer"), "plugin") == "Dep.esp");
    }
    // Both at once: refused.
    CHECK(RunTool(base + L" --db " + Q(db) + L" --load-order " + Q(dir / L"plugins.txt")) == 2);
}

void TestPersistenceWhyCli() {
    using namespace persist;
    bool opsOk = false;
    const Bytes file = ReasonPlugin(&opsOk);
    if (!opsOk) return;
    auto dir = MenuTemp(L"persist_why");
    WriteBytes(dir / L"Skyrim.esm", LandMaster());
    WriteBytes(dir / L"Test.esp", file);
    // Text: the short reason, the steps numbered, the fix.
    MenuRun r = RunMenu(L"why " + Q(dir / L"Test.esp") + L" --form Test.esp:000870", "");
    CHECK(r.code == 0);
    CHECK(Has(r.out, "This reference should be persistent."));
    CHECK(Has(r.out, "1. Forced") || Has(r.out, "is the forced reference of a quest alias in PersistQuest (Test.esp:000860)"));
    CHECK(Has(r.out, "   Why?") && Has(r.out, "     1. ") && Has(r.out, "     2. "));
    CHECK(Has(r.out, "   Fix: Set the Persistent Reference flag"));
    CHECK(Has(r.out, "Searched (the plugin and its masters): Skyrim.esm, Test.esp"));
    for (unsigned char c : r.out) CHECK(c < 0x80);
    // No reason: said, with what was searched.
    r = RunMenu(L"why " + Q(dir / L"Test.esp") + L" --form Test.esp:00087B", "");
    CHECK(r.code == 0 && Has(r.out, "No reason found") && Has(r.out, "Searched"));
    r = RunMenu(L"why " + Q(dir / L"Test.esp") + L" --form Test.esp:00082D", "");
    CHECK(r.code == 0 && Has(r.out, "No reason found") && Has(r.out, "set by hand"));
    // JSON: the stable keys.
    Value v = RunJson(L"why " + Q(dir / L"Test.esp") + L" --form Test.esp:000828 --json");
    CHECK(OkOf(v));
    for (const char* k : {"ref", "type", "edid", "plugin", "base", "persistent", "should_be_persistent", "master_group", "scope", "reasons", "summary"})
        CHECK(v.Find(k) != nullptr);
    CHECK(StrAt(v, "ref") == "Test.esp:000828" && StrAt(v, "type") == "REFR" && StrAt(v, "plugin") == "Test.esp");
    CHECK(v.Find("persistent") && !v.Find("persistent")->AsBool() && v.Find("should_be_persistent")->AsBool());
    CHECK(v.Find("base") && StrAt(*v.Find("base"), "form") == "Skyrim.esm:00003B");
    const Value* reasons = v.Find("reasons");
    CHECK(reasons && reasons->Items().size() == 1);
    if (reasons && reasons->Items().size() == 1) {
        const Value& x = reasons->Items()[0];
        for (const char* k : {"id", "kind", "severity", "confidence", "referrer", "field", "why_short", "why_steps", "fix_hint", "consequence"})
            CHECK(x.Find(k) != nullptr);
        CHECK(StrAt(x, "id") == "P-003" && StrAt(x, "kind") == "base_object" && x.Find("referrer")->IsNull() && StrAt(x, "field") == "NAME");
        CHECK(x.Find("why_steps")->Items().size() == 3);
    }
    // Errors: usage 2, unknown form 1 (JSON with ok false).
    CHECK(RunTool(L"why " + Q(dir / L"Test.esp")) == 2);
    v = RunJson(L"why " + Q(dir / L"Test.esp") + L" --form Test.esp:000FFF --json");
    CHECK(!OkOf(v) && StrAt(v, "code") == "not_found");
    CHECK(RunTool(L"why " + Q(dir / L"Test.esp") + L" --form Test.esp:000FFF") == 1);
}

void TestPersistenceNeededQuestion() {
    using namespace persist;
    bool opsOk = false;
    const Bytes file = ReasonPlugin(&opsOk);
    if (!opsOk) return;
    {
        // 00082C is a persistent XMarker: clearing the flag asks.
        Fixture f(file);
        OpResult r = f.ed->Apply(Op(R"({"op":"set-flags","form":"Test.esp:00082C","clear":"0x400"})"));
        CHECK(!r.ok && r.code == "persistence_needed" && r.confirm == "persistence_needed" && Has(r.message, "XMarker"));
        const std::string j = ResultJson(r);
        Value v;
        std::string err;
        CHECK(ParseJson(j, &v, &err));
        const Value* p = v.Find("persistence");
        CHECK(p && StrAt(*p, "kind") == "persistence_needed" && Has(StrAt(*p, "question"), "Clear the Persistent flag anyway?"));
        if (p) {
            const Value* opts = p->Find("options");
            CHECK(opts && opts->Items().size() == 4);
            if (opts && opts->Items().size() == 4) {
                CHECK(StrAt(opts->Items()[0], "answer") == "yes" && StrAt(opts->Items()[1], "answer") == "yes_always" &&
                      StrAt(opts->Items()[2], "answer") == "no" && StrAt(opts->Items()[3], "answer") == "no_always");
                CHECK(opts->Items()[1].Find("remember")->AsBool() && !opts->Items()[0].Find("remember")->AsBool());
                CHECK(StrAt(opts->Items()[1], "label") == "Yes, and don't show this again");
            }
            const Value* refs = p->Find("refs");
            CHECK(refs && refs->Items().size() == 1 && StrAt(refs->Items()[0], "ref") == "Test.esp:00082C" &&
                  StrAt(refs->Items()[0].Find("reasons")->Items()[0], "id") == "P-003");
        }
        CHECK(Same(f.Out(), file));
        r = f.ed->Apply(Op(R"({"op":"set-flags","form":"Test.esp:00082C","clear":"0x400","confirm":["persistence_needed"]})"));
        CHECK(r.ok && HasWarning(r, "confirmed"));
        CHECK(GroupsOf(f.Out(), 0x0100082C).size() && GroupsOf(f.Out(), 0x0100082C)[0].first == 9);
    }
    {
        // A persistent reference with no reason: cleared, nothing asked.
        Fixture f(file);
        OpResult r = f.ed->Apply(Op(R"({"op":"set-flags","form":"Test.esp:00082D","clear":"0x400"})"));
        CHECK(r.ok && r.persistence.empty());
    }
}

void TestMakePersistentQuestion() {
    using namespace persist;
    bool opsOk = false;
    const Bytes file = ReasonPlugin(&opsOk);
    if (!opsOk) return;
    const char* link = R"({"op":"set","form":"Test.esp:000850","field":"XLKR.ref","value":"Test.esp:00087B")";
    {
        // A linked reference set to a temporary reference: written, with a warning and the question.
        Fixture f(file);
        OpResult r = f.ed->Apply(Op((std::string(link) + "}").c_str()));
        CHECK(r.ok && HasWarning(r, "make_persistent"));
        Value v;
        std::string err;
        CHECK(ParseJson(ResultJson(r), &v, &err));
        const Value* p = v.Find("persistence");
        CHECK(p && StrAt(*p, "kind") == "make_persistent" && p->Find("options") && p->Find("options")->Items().size() == 4);
        if (p && p->Find("refs") && p->Find("refs")->Items().size() == 1) {
            const Value& ref = p->Find("refs")->Items()[0];
            CHECK(StrAt(ref, "ref") == "Test.esp:00087B" && StrAt(ref.Find("reasons")->Items()[0], "id") == "P-030");
        } else {
            CHECK(false);
        }
        CHECK(GroupsOf(f.Out(), 0x0100087B)[0].first == 9);
    }
    {
        // Confirmed: the target is made persistent (moved to the cell's persistent group).
        Fixture f(file);
        OpResult r = f.ed->Apply(Op((std::string(link) + R"(,"confirm":["make_persistent"]})").c_str()));
        CHECK(r.ok && !r.notes.empty() && Has(r.notes.back(), "Test.esp:00087B is now persistent"));
        const Bytes out = f.Out();
        CHECK(GroupsOf(out, 0x0100087B)[0].first == 8);
        Fixture g(out);
        PersistenceResult pr = PersistenceReasons(*g.ed, "Test.esp:00087B", PersistenceScope{});
        CHECK(pr.ok && pr.persistent && ReasonIds(pr).count("P-030"));
    }
    {
        // A quest alias forced to a temporary reference, and an enable parent: the same question; a location list does
        // not ask.
        Fixture f(file);
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000860","field":"ALFR","value":"Test.esp:00087C"})"));
        CHECK(r.ok && HasWarning(r, "make_persistent") && Has(r.persistence, "P-051"));
        r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000851","field":"XESP.parent_ref","value":"Test.esp:000840"})"));
        CHECK(r.ok && HasWarning(r, "make_persistent") && Has(r.persistence, "P-031"));
        r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000863","field":"RCPR[0]","value":"Test.esp:000841"})"));
        if (!r.ok) printf("  RCPR set: %s\n", ResultJson(r).c_str());
        CHECK(r.ok && r.persistence.empty() && !HasWarning(r, "make_persistent"));
        // A link to a persistent reference asks nothing.
        r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000852","field":"XAPR.ref","value":"Test.esp:00082D"})"));
        CHECK(r.ok && r.persistence.empty());
    }
    {
        // A master's temporary reference: confirmed, it is copied here as an override and made persistent.
        const auto dir = WriteLandData(L"persist_make_master");
        Fixture f(file);
        f.ed->SetDataFolder(dir.wstring());
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000850","field":"XLKR.ref","value":"Skyrim.esm:000923","confirm":["make_persistent"]})"));
        CHECK(r.ok);
        const Bytes out = f.Out();
        CHECK(!GroupsOf(out, 0x00000923).empty() && GroupsOf(out, 0x00000923)[0].first == 8);
        CHECK((NumOf(out, 0x00000923, "NAME") == 0x00000A01));
    }
}

void RunPersistenceTests() {
    TestPersistenceTexts();
    TestPersistenceEachReason();
    TestPersistenceMasters();
    TestPersistenceCheckRules();
    TestPersistenceNoLand();
    TestPersistenceScopes();
    TestPersistenceWhyCli();
    TestPersistenceNeededQuestion();
    TestMakePersistentQuestion();
}
