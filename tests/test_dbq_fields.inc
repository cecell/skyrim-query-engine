// skqe dbq field words ("teach inventory = field:CNTO") and leveled lists, on hand-built plugins.
// Included by tests/test_skqe.cpp inside its anonymous namespace (uses Bytes, Sub, Rec, Group, Header, Zstring).
//
// The lists (Skyrim.esm). By default every entry of every list is reached and each path says the player level
// it first appears at (the highest LVLO level along it) and its chance there; "at level N" works the chances at
// that player level. The chances of one item are ADDED. The math is in dbq.cpp ("Leveled lists"); the numbers
// below are worked by hand from it:
//   LTOP  none 20%, flags 0:   level 1 -> LMID, level 1 -> TestArrow, level 99 -> Sword
//         at level 1 two entries are kept: w = 1/2, p = 0.8 * 0.5 = 0.4 (LMID, arrow); the level 99 entry alone at 99: p = 0.8
//   LMID  none 0, flags 4 (use all): LLOW (p = 1), Axe (p = 1)
//   LLOW  none 50%, flags 1 (all levels): level 1 Mace, level 1 Axe, level 30 Bow, level 60 Sword
//         at level 1 kept = 2: p = 0.25; at 30 kept = 3: p = 1/6; at 60 kept = 4: p = 0.125
//   default (every level): Axe = 0.4 (via LMID) + 0.4 * 0.25 = 0.1 (via LLOW) = 50%; Mace 10% (from level 1);
//       Bow 0.4 / 6 = 6.7% from level 30; Sword 80% from level 99 (LTOP) + 5% from level 60 (LLOW) = 85%
//   at level 10: LTOP keeps LMID and the arrow (Sword out), LLOW keeps Mace, Axe: Axe 0.4 + 0.1 = 50%, Mace 10%
//   at level 50: LLOW keeps Mace, Axe, Bow: p = 1/6, Axe 0.4 + 0.0667 = 46.7%, Mace 6.7%, Bow 6.7%, Sword out
//   LA    none 0, flags 0: level 1 Sword, level 1 Dagger: p = 0.5 each; CNTO count 2 = 2 rolls: 1 - 0.5^2 = 75%
//   LOUT  none 0, flags 2 (each in count): LA with count 3 -> 3 rolls of LA: 1 - 0.5^3 = 87.5%
//   F7 holds LA three times: Sword 3 x 50% = 150% (not capped)
//   LCYC / LCYC2 hold each other (and a dagger / sword): the walk must end.
namespace dbqfields {

using skqe::dbq::Answer;
namespace dbq = skqe::dbq;

inline Bytes Lvlo(uint16_t level, uint32_t ref, uint16_t count) {
    Bytes b;
    b.u16(level).u16(0).u32(ref).u16(count).u16(0);
    return Sub("LVLO", b);
}
inline Bytes Lvli(uint32_t id, const char* edid, uint8_t none, uint8_t flags, const std::vector<Bytes>& entries) {
    Bytes body = Sub("EDID", Zstring(edid));
    body.add(Sub("LVLD", Bytes().u8(none))).add(Sub("LVLF", Bytes().u8(flags))).add(Sub("LLCT", Bytes().u8(static_cast<uint8_t>(entries.size()))));
    for (const auto& e : entries) body.add(e);
    return Rec("LVLI", id, body);
}
inline Bytes Cnto(uint32_t item, uint32_t count) { return Sub("CNTO", Bytes().u32(item).u32(count)); }
inline Bytes Npc(uint32_t id, const char* edid, bool female, const std::vector<Bytes>& inv) {
    Bytes acbs;
    acbs.u32(female ? 1 : 0).u16(0).u16(0).u16(1).u16(1).u16(1).u16(100).u16(0).u16(0).u16(0).u16(0);
    Bytes body = Sub("EDID", Zstring(edid));
    body.add(Sub("ACBS", acbs)).add(Sub("COCT", Bytes().u32(static_cast<uint32_t>(inv.size()))));
    for (const auto& i : inv) body.add(i);
    return Rec("NPC_", id, body);
}
// An NPC_ with DNAM skill values (every skill 15 except the overrides), ACBS flags and template flags, optional TPLT.
inline Bytes NpcSkills(uint32_t id, const char* edid, uint32_t flags, uint16_t tflags, uint32_t tplt, const std::vector<std::pair<int, int>>& sk) {
    Bytes acbs;
    acbs.u32(flags).u16(0).u16(0).u16(1).u16(1).u16(1).u16(100).u16(0).u16(tflags).u16(0).u16(0);
    uint8_t vals[18];
    for (auto& v : vals) v = 15;
    for (const auto& [i, v] : sk) vals[i] = static_cast<uint8_t>(v);
    Bytes dnam;
    for (uint8_t v : vals) dnam.u8(v);
    for (int i = 0; i < 18; ++i) dnam.u8(0);
    dnam.u16(100).u16(50).u16(50).u16(0).f32(0.0f).u8(0).u8(0).u8(0).u8(0);
    Bytes body = Sub("EDID", Zstring(edid));
    body.add(Sub("ACBS", acbs));
    if (tplt) body.add(Sub("TPLT", Bytes().u32(tplt)));
    body.add(Sub("DNAM", dnam));
    return Rec("NPC_", id, body);
}
inline Bytes Book(uint32_t id, const char* edid, uint8_t flags, uint32_t teaches) {
    Bytes data;
    data.u8(flags).u8(0).u16(0).u32(teaches).u32(10).f32(1.0f);
    return Rec("BOOK", id, Sub("EDID", Zstring(edid)).add(Sub("DATA", data)));
}
inline Bytes Mgef(uint32_t id, const char* edid, int32_t magicSkill, uint32_t minLevel = 0) {
    Bytes d;
    d.u32(0).f32(10.0f).u32(0).u32(static_cast<uint32_t>(magicSkill)).u32(0).u16(0).u16(0).u32(0).f32(0.0f).u32(0).u32(0).u32(minLevel);
    while (d.size() < 152) d.u8(0);
    return Rec("MGEF", id, Sub("EDID", Zstring(edid)).add(Sub("DATA", d)));
}
inline Bytes Race(uint32_t id, const char* edid, const std::vector<std::pair<int, int>>& boosts) {
    Bytes d;
    for (int i = 0; i < 7; ++i) {
        if (i < static_cast<int>(boosts.size())) d.u8(static_cast<uint8_t>(boosts[static_cast<size_t>(i)].first)).u8(static_cast<uint8_t>(boosts[static_cast<size_t>(i)].second));
        else d.u8(255).u8(0);
    }
    while (d.size() < 164) d.u8(0);
    return Rec("RACE", id, Sub("EDID", Zstring(edid)).add(Sub("DATA", d)));
}
// A SPEL with SPIT (type, half-cost perk) and one effect.
inline Bytes Spel(uint32_t id, const char* edid, uint32_t type, uint32_t perk, uint32_t mgef) {
    Bytes spit;
    spit.u32(10).u32(0).u32(type).f32(0.0f).u32(1).u32(0).f32(0.0f).f32(0.0f).u32(perk);
    return Rec("SPEL", id, Sub("EDID", Zstring(edid)).add(Sub("SPIT", spit)).add(Sub("EFID", Bytes().u32(mgef))).add(Sub("EFIT", Bytes().f32(10.0f).u32(0).u32(0))));
}
// Places: LCTN (parent), CELL (interior flag, location), DOOR refs with XTEL load doors, in cell child groups.
inline Bytes Lctn(uint32_t id, const char* edid, uint32_t parent) {
    Bytes body = Sub("EDID", Zstring(edid));
    if (parent) body.add(Sub("PNAM", Bytes().u32(parent)));
    return Rec("LCTN", id, body);
}
inline Bytes CellRec(uint32_t id, const char* edid, bool interior, uint32_t loc) {
    Bytes body = Sub("EDID", Zstring(edid));
    body.add(Sub("DATA", Bytes().u16(interior ? 1 : 0)));
    if (loc) body.add(Sub("XLCN", Bytes().u32(loc)));
    return Rec("CELL", id, body);
}
inline Bytes DoorRef(uint32_t id, uint32_t baseDoor, uint32_t destDoor) {
    Bytes body = Sub("NAME", Bytes().u32(baseDoor));
    Bytes xtel;
    xtel.u32(destDoor).f32(0).f32(0).f32(0).f32(0).f32(0).f32(0).u32(0);
    body.add(Sub("XTEL", xtel));
    return Rec("REFR", id, body);
}
// a cell with its child group (type 6, labelled with the cell's form id) holding the refs
inline Bytes CellWithRefs(uint32_t id, const char* edid, bool interior, uint32_t loc, const Bytes& refs) {
    char label[4];
    memcpy(label, &id, 4);
    Bytes out = CellRec(id, edid, interior, loc);
    if (refs.size()) out.add(Group(label, 6, Group(label, 9, refs)));
    return out;
}
// A worldspace with its children group (type 1), one exterior block (4) and sub-block (5) holding the cells.
inline Bytes Wrld(uint32_t id, const char* edid, const Bytes& cells) {
    char label[4];
    memcpy(label, &id, 4);
    Bytes out = Rec("WRLD", id, Sub("EDID", Zstring(edid)));
    out.add(Group(label, 1, Group("\0\0\0\0", 4, Group("\0\0\0\0", 5, cells))));
    return out;
}
inline Bytes Astp(uint32_t id, const char* edid, const char* mprt, const char* fprt, const char* mcht, const char* fcht, uint32_t flags) {
    Bytes b = Sub("EDID", Zstring(edid));
    b.add(Sub("MPRT", Zstring(mprt))).add(Sub("FPRT", Zstring(fprt))).add(Sub("MCHT", Zstring(mcht))).add(Sub("FCHT", Zstring(fcht))).add(Sub("DATA", Bytes().u32(flags)));
    return Rec("ASTP", id, b);
}
inline Bytes Rela(uint32_t id, uint32_t parent, uint32_t child, uint32_t rank, bool secret, uint32_t assoc) {
    return Rec("RELA", id, Sub("DATA", Bytes().u32(parent).u32(child).u32(rank | (secret ? 0x80000000u : 0)).u32(assoc)));
}
inline Bytes Snam(uint32_t faction) { return Sub("SNAM", Bytes().u32(faction).u8(0).u8(0).u8(0).u8(0)); }
inline Bytes Furn(uint32_t id, const char* edid, uint32_t markers) { return Rec("FURN", id, Sub("EDID", Zstring(edid)).add(Sub("MNAM", Bytes().u32(markers)))); }
inline Bytes BedRef(uint32_t id, uint32_t base, uint32_t owner, int rank) {
    Bytes b = Sub("NAME", Bytes().u32(base));
    if (owner) b.add(Sub("XOWN", Bytes().u32(owner)));
    if (rank >= 0) b.add(Sub("XRNK", Bytes().u32(static_cast<uint32_t>(rank))));
    return Rec("REFR", id, b);
}
inline Bytes CellOwned(uint32_t id, const char* edid, uint32_t loc, uint32_t owner, const Bytes& refs) {
    char label[4];
    memcpy(label, &id, 4);
    Bytes body = Sub("EDID", Zstring(edid));
    body.add(Sub("DATA", Bytes().u16(1))).add(Sub("XLCN", Bytes().u32(loc)));
    if (owner) body.add(Sub("XOWN", Bytes().u32(owner)));
    Bytes out = Rec("CELL", id, body);
    if (refs.size()) out.add(Group(label, 6, Group(label, 9, refs)));
    return out;
}
inline Bytes Flst(uint32_t id, const char* edid, const std::vector<uint32_t>& entries) {
    Bytes b = Sub("EDID", Zstring(edid));
    for (uint32_t e : entries) b.add(Sub("LNAM", Bytes().u32(e)));
    return Rec("FLST", id, b);
}
inline Bytes Lvsp(uint32_t id, const char* edid, uint32_t spell) {
    Bytes b = Sub("EDID", Zstring(edid));
    b.add(Sub("LVLD", Bytes().u8(0))).add(Sub("LVLF", Bytes().u8(0))).add(Sub("LLCT", Bytes().u8(1))).add(Lvlo(1, spell, 1));
    return Rec("LVSP", id, b);
}
inline Bytes Ammo(uint32_t id, const char* edid) { return Rec("AMMO", id, Sub("EDID", Zstring(edid))); }

// A cell of the row for (record, item) whose via text contains viaPart. Columns: record, item, count, from level, chance, via.
inline std::string Cell(const Answer& a, const char* recordPart, const char* itemPart, const char* viaPart, size_t col) {
    for (const auto& r : a.table.rows)
        if (r[0].find(recordPart) != std::string::npos && r[1].find(itemPart) != std::string::npos && r[5].find(viaPart) != std::string::npos) return r[col];
    return "<none>";
}

inline std::string Cell5(const Answer& a, const char* recordPart, size_t col) {
    for (const auto& r : a.table.rows)
        if (r[0].find(recordPart) != std::string::npos) return r[col];
    return "<none>";
}

inline std::string Cell1(const Answer& a, const char* otherPart, size_t col) {
    for (const auto& r : a.table.rows)
        if (r.size() > 1 && r[1].find(otherPart) != std::string::npos) return r[col];
    return "<none>";
}

// Drops the schema-19 compatibility views (the natural names of the type and child tables, and form_refs) from a
// plugin database, so a question that still reads one fails instead of answering. The physical t_<name> tables and
// the derived views stay. Returns how many it dropped.
inline int DropCompatViews(const std::wstring& path) {
    sqlite3* h = nullptr;
    int dropped = 0;
    CHECK(sqlite3_open16(path.c_str(), &h) == SQLITE_OK);
    std::vector<std::string> names = {"form_refs"};
    sqlite3_stmt* st = nullptr;
    sqlite3_prepare_v2(h, "SELECT table_name FROM st_tables WHERE kind IN ('type','child') AND data_table <> table_name", -1, &st, nullptr);
    while (st && sqlite3_step(st) == SQLITE_ROW) names.push_back(reinterpret_cast<const char*>(sqlite3_column_text(st, 0)));
    sqlite3_finalize(st);
    for (const auto& n : names) {
        const std::string sql = "DROP VIEW IF EXISTS \"" + n + "\"";
        CHECK(sqlite3_exec(h, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK);
        ++dropped;
    }
    // none is left (a table of that name would be a layout change)
    sqlite3_prepare_v2(h, "SELECT count(*) FROM sqlite_master WHERE name IN ('form_refs','weap','npc_','tes4','weap_kwda')", -1, &st, nullptr);
    CHECK(st && sqlite3_step(st) == SQLITE_ROW && sqlite3_column_int(st, 0) == 0);
    sqlite3_finalize(st);
    sqlite3_close(h);
    return dropped;
}

inline void Run() {
    auto dir = std::filesystem::temp_directory_path() / ("skqe_tests_dbqf_" + std::to_string(GetCurrentProcessId()));
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir / "Data");
    std::filesystem::create_directories(dir / "state");
    auto write = [&](const char* name, const Bytes& b) {
        std::ofstream f(dir / "Data" / name, std::ios::binary);
        f.write(reinterpret_cast<const char*>(b.b.data()), static_cast<std::streamsize>(b.size()));
    };
    // Skyrim.esm ids: weapons 0x800.., ammo 0x810, lists 0x900.., NPCs 0xA00..
    const uint32_t kSword = 0x800, kDagger = 0x801, kMace = 0x802, kAxe = 0x803, kBow = 0x804, kArrow = 0x810;
    const uint32_t kLTop = 0x900, kLMid = 0x901, kLLow = 0x902, kLA = 0x903, kLOut = 0x904, kLCyc = 0x905, kLCyc2 = 0x906;
    Bytes skyrim = Header({});
    skyrim.b[8] = 1;  // ESM
    Bytes weaps = Weapon(kSword, "W1Sword", 7).add(Weapon(kDagger, "W2Dagger", 4)).add(Weapon(kMace, "W3Mace", 9)).add(Weapon(kAxe, "W4Axe", 8)).add(Weapon(kBow, "W5Bow", 6));
    skyrim.add(Group("WEAP", 0, weaps));
    skyrim.add(Group("AMMO", 0, Ammo(kArrow, "TestArrow")));
    Bytes lists;
    lists.add(Lvli(kLTop, "LTop", 20, 0, {Lvlo(1, kLMid, 1), Lvlo(1, kArrow, 1), Lvlo(99, kSword, 1)}));
    lists.add(Lvli(kLMid, "LMid", 0, 4, {Lvlo(1, kLLow, 1), Lvlo(1, kAxe, 1)}));
    lists.add(Lvli(kLLow, "LLow", 50, 1, {Lvlo(1, kMace, 1), Lvlo(1, kAxe, 1), Lvlo(30, kBow, 1), Lvlo(60, kSword, 1)}));
    lists.add(Lvli(kLA, "LA", 0, 0, {Lvlo(1, kSword, 1), Lvlo(1, kDagger, 1)}));
    lists.add(Lvli(kLOut, "LOut", 0, 2, {Lvlo(1, kLA, 3)}));
    lists.add(Lvli(kLCyc, "LCyc", 0, 4, {Lvlo(1, kLCyc2, 1), Lvlo(1, kDagger, 1)}));
    lists.add(Lvli(kLCyc2, "LCyc2", 0, 4, {Lvlo(1, kLCyc, 1), Lvlo(1, kSword, 1)}));
    skyrim.add(Group("LVLI", 0, lists));
    skyrim.add(Group("ALCH", 0, Rec("ALCH", 0x830, Sub("EDID", Zstring("TestPotion")).add(Sub("DATA", Bytes().f32(0.5f)))
                                                       .add(Sub("EFID", Bytes().u32(kAxe))).add(Sub("EFIT", Bytes().f32(25.0f).u32(0).u32(10))))));
    skyrim.add(Group("BOOK", 0, Book(0x840, "SkillBookSmith", 1, 10).add(Book(0x841, "SkillBookSneak", 1, 15)).add(Book(0x842, "SpellTomeFire", 4, 0x850))
                                    .add(Book(0x843, "PlainBook", 0, 0))));
    skyrim.add(Group("SPEL", 0, Rec("SPEL", 0x850, Sub("EDID", Zstring("TestFireSpell")).add(Sub("EFID", Bytes().u32(0x860))).add(Sub("EFIT", Bytes().f32(10.0f).u32(0).u32(0))))));
    skyrim.add(Group("MGEF", 0, Mgef(0x860, "TestFireMgef", 20).add(Mgef(0x861, "MgefLvl25", 20, 25)).add(Mgef(0x862, "MgefLvl75", 20, 75)).add(Mgef(0x863, "MgefLvl10", 20, 10))
                                      .add(Mgef(0x864, "MgefLvl0", 20, 0))));
    skyrim.add(Group("PERK", 0, Rec("PERK", 0x880, Sub("EDID", Zstring("MAG_TestElementalist50")))));
    skyrim.add(Group("SPEL", 0, Spel(0x851, "TierPerkAdept", 0, 0x880, 0x861).add(Spel(0x852, "TierMgefExpert", 0, 0, 0x862)).add(Spel(0x853, "TierNone", 0, 0, 0x863))
                                    .add(Spel(0x854, "TierAbility", 4, 0, 0x864))));
    skyrim.add(Group("BOOK", 0, Book(0x844, "TomeExpert", 4, 0x852)));
    skyrim.add(Group("RACE", 0, Race(0x870, "TestRaceSmith", {{10, 10}, {15, 5}})));
    skyrim.add(Group("LCTN", 0, Lctn(0xD00, "TestTownLocation", 0).add(Lctn(0xD01, "TestInnLocation", 0xD00)).add(Lctn(0xD02, "TestOtherLocation", 0))
                                     .add(Lctn(0xD03, "TestHavenNorth", 0)).add(Lctn(0xD04, "TestHavenSouth", 0)).add(Lctn(0xD05, "TestMareLocation", 0))));
    skyrim.add(Group("FLST", 0, Flst(0xF30, "TestListA", {kSword, kDagger, 0xF31}).add(Flst(0xF31, "TestListB", {kAxe}))));
    skyrim.add(Group("LVLI", 0, Lvli(0xF33, "TestDup", 0, 0, {Lvlo(1, kDagger, 1), Lvlo(1, kDagger, 1), Lvlo(1, kDagger, 1), Lvlo(1, kSword, 1)})));
    skyrim.add(Group("LVSP", 0, Lvsp(0xF32, "TestSpellList", 0x850)));
    skyrim.add(Group("FURN", 0, Furn(0xF20, "TestBed", 0x80000000u).add(Furn(0xF21, "TestChair", 0x40000000u))));
    skyrim.add(Group("DOOR", 0, Rec("DOOR", 0xC00, Sub("EDID", Zstring("TestDoor")))));
    {
        Bytes cells;
        cells.add(CellWithRefs(0xB00, "ExtTown", false, 0xD00, DoorRef(0xC01, 0xC00, 0xC02).add(DoorRef(0xC05, 0xC00, 0xC0A)).add(Rec("ACHR", 0xC20, Sub("NAME", Bytes().u32(0xE01))))));
        cells.add(CellWithRefs(0xB01, "InnCell", true, 0xD01, Bytes()));
        cells.add(CellWithRefs(0xB02, "HouseA", true, 0, DoorRef(0xC02, 0xC00, 0xC01).add(DoorRef(0xC03, 0xC00, 0xC04))));
        cells.add(CellWithRefs(0xB03, "CaveL1", true, 0, DoorRef(0xC04, 0xC00, 0xC03).add(DoorRef(0xC06, 0xC00, 0xC07)).add(DoorRef(0xC09, 0xC00, 0xC08))));
        cells.add(CellWithRefs(0xB04, "CaveL2", true, 0, DoorRef(0xC07, 0xC00, 0xC06).add(DoorRef(0xC08, 0xC00, 0xC09))));  // C08 leads back: a cycle
        cells.add(CellWithRefs(0xB05, "OtherHouse", true, 0xD02, DoorRef(0xC0A, 0xC00, 0xC05)));  // has a location of its own: not placed by a door
        cells.add(CellWithRefs(0xB06, "HouseFromOther", true, 0, DoorRef(0xC0C, 0xC00, 0xC0B)));
        cells.add(CellWithRefs(0xB07, "ExtOther", false, 0xD02, DoorRef(0xC0B, 0xC00, 0xC0C)));
        cells.add(CellOwned(0xF00, "MareCell", 0xD05, 0, BedRef(0xF10, 0xF20, 0xE00, -1).add(BedRef(0xF11, 0xF20, 0xE40, 0)).add(BedRef(0xF12, 0xF20, 0xE41, 1)).add(BedRef(0xF13, 0xF20, 0, -1))
                                                          .add(BedRef(0xF14, 0xF21, 0xE00, -1))
                                                          .add(Rec("ACHR", 0xF40, Sub("NAME", Bytes().u32(0xE00)))).add(Rec("ACHR", 0xF41, Sub("NAME", Bytes().u32(0xE01))))));
        cells.add(CellOwned(0xF01, "MareCell2", 0xD05, 0xE02, BedRef(0xF15, 0xF20, 0, -1).add(BedRef(0xF16, 0xF20, 0xE42, -1))));  // the cell's owner owns the bed
        skyrim.add(Group("CELL", 0, cells));
    }
    {
        const uint32_t kPc = 0xE20, kSp = 0xE21, kCo = 0xE22;
        skyrim.add(Group("ASTP", 0, Astp(kPc, "ParentChild", "Father", "Mother", "Son", "Daughter", 1).add(Astp(kSp, "Spouse", "Husband", "Wife", "Husband", "Wife", 1))
                                        .add(Astp(kCo, "Courting", "Boyfriend", "Girlfriend", "", "", 0))));
        skyrim.add(Group("NPC_", 0, Npc(0xE00, "RelDad", false, {Snam(0xE40)}).add(Npc(0xE01, "RelMom", true, {Snam(0xE40)})).add(Npc(0xE02, "RelSon", false, {Snam(0xE41)}))
                                        .add(Npc(0xE03, "RelDaughter", true, {})).add(Npc(0xE04, "RelFriend", false, {Snam(0xE42), Sub("TPLT", Bytes().u32(0xE50))}))));
        skyrim.add(Group("LVLN", 0, Rec("LVLN", 0xE50, Sub("EDID", Zstring("TestLeveledNpc")))));
        skyrim.add(Group("FACT", 0, Rec("FACT", 0xE40, Sub("EDID", Zstring("PotentialMarriageFaction"))).add(Rec("FACT", 0xE41, Sub("EDID", Zstring("PotentialFollowerFaction"))))
                                        .add(Rec("FACT", 0xE42, Sub("EDID", Zstring("BanditFaction"))))));
        skyrim.add(Group("RELA", 0, Rela(0xE10, 0xE00, 0xE02, 1, false, kPc).add(Rela(0xE11, 0xE01, 0xE02, 1, false, kPc)).add(Rela(0xE12, 0xE00, 0xE03, 1, false, kPc))
                                        .add(Rela(0xE13, 0xE00, 0xE01, 0, false, kSp)).add(Rela(0xE14, 0xE02, 0xE04, 3, false, 0)).add(Rela(0xE15, 0xE03, 0xE04, 0, true, kCo))));
    }
    skyrim.add(Group("FACT", 0, Rec("FACT", 0x820, Sub("EDID", Zstring("TestGuildFaction")))));
    // Worlds (dbq_families.json "worlds"): Windhelm = Skyrim.esm:01691D, Solitude = 037EDF (its EditorID renamed here:
    // the FormID is the key), Giant's Grove = 0204C7. Windhelm's cells: a REFR (a door, RelDad's bed) and RelDad's ACHR;
    // an empty cell; a NAVM only; an ACHR only (RelMom: no REFR or NAVM, so not searched for things). WindhelmLocation
    // (also "Windhelm") has an interior: "cells in Windhelm" takes the world, "interior cells of Windhelm" the location.
    {
        Bytes wh;
        wh.add(CellWithRefs(0x1A000, "TwRefCell", false, 0, Rec("REFR", 0x1A100, Sub("NAME", Bytes().u32(0xC00))).add(BedRef(0x1A102, 0xF20, 0xE00, -1))
                                                              .add(Rec("ACHR", 0x1A101, Sub("NAME", Bytes().u32(0xE00))))));
        wh.add(CellWithRefs(0x1A001, "TwEmptyCell", false, 0, Bytes()));
        wh.add(CellWithRefs(0x1A002, "TwNavmCell", false, 0, Rec("NAVM", 0x1A103, Bytes())));
        wh.add(CellWithRefs(0x1A003, "TwAchrOnly", false, 0, Rec("ACHR", 0x1A104, Sub("NAME", Bytes().u32(0xE01)))));
        Bytes so;
        so.add(CellWithRefs(0x1A010, "TsRefCell", false, 0, Rec("REFR", 0x1A110, Sub("NAME", Bytes().u32(0xC00)))));
        so.add(CellWithRefs(0x1A011, "TsEmptyCell", false, 0, Bytes()));
        Bytes gg = CellWithRefs(0x1A020, "TgRefCell", false, 0, Rec("REFR", 0x1A120, Sub("NAME", Bytes().u32(0xC00))).add(BedRef(0x1A121, 0xF20, 0xE00, -1)));
        skyrim.add(Group("WRLD", 0, Wrld(0x01691D, "WindhelmWorld", wh).add(Wrld(0x037EDF, "RenamedSolitudeWorld", so)).add(Wrld(0x0204C7, "FallowstoneCaveWorldEnd", gg))));
        skyrim.add(Group("LCTN", 0, Lctn(0xD10, "WindhelmLocation", 0)));
        // the location's home: RelSon's bed and RelMom (a potential spouse) are indoors, where no worldspace reaches
        skyrim.add(Group("CELL", 0, CellWithRefs(0x1A030, "TwInnInterior", true, 0xD10, BedRef(0x1A130, 0xF20, 0xE02, -1).add(Rec("ACHR", 0x1A131, Sub("NAME", Bytes().u32(0xE01)))))));
    }
    // a female Skyrim.esm NPC with a sword: Mod.esp overrides it
    // its DEST differs from the override's only in the bytes named unknown, which "conflicts of" leaves out
    skyrim.add(Group("NPC_", 0, Npc(0xA00, "SkFemaleSword", true, {Cnto(kSword, 1), Sub("DEST", Bytes().u32(50).u8(1).u8(1).u8(0).u8(0))})));
    write("Skyrim.esm", skyrim);

    // Mod.esp (index 1): its own NPCs 0x01000800.., and the override of 0xA00
    Bytes mod = Header({"Skyrim.esm"});
    Bytes npcs;
    npcs.add(Npc(0x01000800, "F1Direct", true, {Cnto(kDagger, 1), Cnto(kArrow, 3)}));
    npcs.add(Npc(0x01000801, "F2Tower", true, {Cnto(kLTop, 1), Cnto(kArrow, 5)}));
    npcs.add(Npc(0x01000802, "F3NoWeapon", true, {Cnto(kArrow, 7)}));
    npcs.add(Npc(0x01000803, "F4TwoRolls", true, {Cnto(kLA, 2)}));
    npcs.add(Npc(0x01000804, "F5Each", true, {Cnto(kLOut, 1)}));
    npcs.add(Npc(0x01000805, "M1Male", false, {Cnto(kSword, 1)}));
    npcs.add(Npc(0x01000806, "F6Cycle", true, {Cnto(kLCyc, 1)}));
    npcs.add(Npc(0x01000807, "F7Sum", true, {Cnto(kLA, 1), Cnto(kLA, 1), Cnto(kLA, 1)}));
    // skills: A female, B female, C male with auto-calc stats (flag 0x10), D female with a template that supplies stats
    npcs.add(NpcSkills(0x01000810, "SkillA", 1, 0, 0, {{0, 60}, {4, 100}, {2, 30}, {9, 10}}));
    npcs.add(NpcSkills(0x01000811, "SkillB", 1, 0, 0, {{0, 40}, {4, 100}, {14, 80}}));
    npcs.add(NpcSkills(0x01000812, "SkillC", 0x10, 0, 0, {{0, 75}, {4, 20}}));
    npcs.add(NpcSkills(0x01000813, "SkillD", 1, 2, 0x01000800, {{0, 55}}));
    npcs.add(Npc(0x01000820, "GuildMember", false, {Sub("SNAM", Bytes().u32(0x820).u8(2).u8(0).u8(0).u8(0))}));
    npcs.add(NpcSkills(0x01000814, "SkillE", 2, 0, 0, {{0, 20}}));  // male, essential (flag 2)
    npcs.add(Npc(0x00000A00, "SkFemaleSword", true, {Cnto(kSword, 1), Cnto(kArrow, 1), Sub("DEST", Bytes().u32(50).u8(1).u8(1).u8(7).u8(9))}));
    mod.add(Group("NPC_", 0, npcs));
    write("Mod.esp", mod);

    BuildOptions o;
    o.out = (dir / "x.db").wstring();
    o.data = (dir / "Data").wstring();
    o.plugins = {"Skyrim.esm", "Mod.esp"};
    o.quiet = true;
    std::string err;
    CHECK(BuildDb(o, &err) == 0);
    // dbq's own state (taught words, history) goes to the temp folder, never the user's
    SetEnvironmentVariableW(L"SKQE_DBQ_STATE", (dir / "state").c_str());
    SetEnvironmentVariableW(L"LOCALAPPDATA", (dir / "state").c_str());

    // A plugin database of another schema is refused with a pointer to build-db.
    {
        const std::wstring old = (dir / "old.db").wstring();
        std::filesystem::copy_file(o.out, old, std::filesystem::copy_options::overwrite_existing, ec);
        sqlite3* h = nullptr;
        CHECK(sqlite3_open16(old.c_str(), &h) == SQLITE_OK);
        CHECK(sqlite3_exec(h, "UPDATE skqe_meta SET value = '18' WHERE key = 'schema_version'", nullptr, nullptr, nullptr) == SQLITE_OK);
        sqlite3_close(h);
        dbq::Engine oe;
        std::string oerr;
        CHECK(oe.LoadFamilies(&oerr));
        CHECK(!oe.Open({old}, &oerr));
        CHECK(oerr.find("was built by an older skqe (schema 18); rebuild it with skqe build-db") != std::string::npos);
    }
    // Every question below reads the physical tables: the compatibility views are gone from this copy.
    {
        const std::wstring noViews = (dir / "noviews.db").wstring();
        std::filesystem::copy_file(o.out, noViews, std::filesystem::copy_options::overwrite_existing, ec);
        CHECK(DropCompatViews(noViews) > 600);
        o.out = noViews;
    }

    dbq::Engine e;
    CHECK(e.LoadFamilies(&err));
    CHECK(e.Open({o.out}, &err));
    auto ask = [&](const std::string& q) { return e.Ask(q, nullptr, 0, 0); };

    // default vocabulary: inventory = field:CNTO
    bool saw = false;
    for (const auto& l : e.What("inventory"))
        if (l.find("field:CNTO") != std::string::npos) saw = true;
    CHECK(saw);

    // records that Mod.esp adds: 6 of the 10 female NPCs have a weapon (F1 direct; F2, F4, F5, F6, F7 via lists); F3 has none
    Answer a = ask("how many female npcs from Mod.esp have a weapon in their inventory");
    CHECK(a.kind == Answer::Kind::Rows);
    CHECK(a.countValue == 6);
    CHECK(a.resolved.find("6 of 10 ") != std::string::npos);
    CHECK(a.resolved.find("1 directly, 5 only through leveled lists") != std::string::npos);
    CHECK(a.resolved.find(" have a weapon in their inventory") != std::string::npos);
    {
        // the item as the question spells it, with "an" before a vowel
        Answer b = ask("how many female npcs from Mod.esp have an Axe in their inventory");
        CHECK(b.resolved.find(" have an Axe in their inventory") != std::string::npos);
    }
    CHECK(a.resolved.find("player level") == std::string::npos);  // no player level unless the question says so
    // many records: one row per record that qualifies (record, items, how, example), not every leveled-list path
    CHECK(a.unit == "records" && a.total == 6 && a.table.columns.size() == 4 && a.table.columns[2] == "how");
    {
        auto row = [&](const char* rec) -> const std::vector<std::string>* {
            for (const auto& r : a.table.rows)
                if (r[0].find(rec) != std::string::npos) return &r;
            return nullptr;
        };
        CHECK(row("F1Direct") && (*row("F1Direct"))[2] == "directly" && (*row("F1Direct"))[3].find("W2Dagger") != std::string::npos);
        CHECK(row("F2Tower") && (*row("F2Tower"))[2] == "only through leveled lists" && (*row("F2Tower"))[1] == "4");
        CHECK(!row("F3NoWeapon") && !row("M1Male"));
    }
    const std::string kL0 = "Skyrim.esm:000900", kL1 = "Skyrim.esm:000901", kL2 = "Skyrim.esm:000902";
    // one record: every path with its own level and chance
    a = ask("what's in F2Tower's inventory");
    CHECK(a.unit == "entries");
    CHECK(Cell(a, "F2Tower", "W4Axe", ("40% chance via LVL " + kL0 + " -> " + kL1).c_str(), 4) == "40%");
    CHECK(Cell(a, "F2Tower", "W4Axe", (kL1 + " -> " + kL2).c_str(), 4) == "10%");
    CHECK(Cell(a, "F2Tower", "W4Axe", (kL1 + " -> " + kL2).c_str(), 3) == "1");
    CHECK(Cell(a, "F2Tower", "W4Axe", "total of 2", 4) == "50%");  // the chances add
    CHECK(Cell(a, "F2Tower", "W3Mace", kL2.c_str(), 4) == "10%");
    CHECK(Cell(a, "F2Tower", "W5Bow", kL2.c_str(), 3) == "30");
    CHECK(Cell(a, "F2Tower", "W5Bow", kL2.c_str(), 4) == "6.7%");
    CHECK(Cell(a, "F2Tower", "W1Sword", ("80% chance via LVL " + kL0).c_str(), 3) == "99");  // level 99 entry of LTOP
    CHECK(Cell(a, "F2Tower", "W1Sword", kL2.c_str(), 3) == "60");
    CHECK(Cell(a, "F2Tower", "W1Sword", kL2.c_str(), 4) == "5%");
    CHECK(Cell(a, "F2Tower", "W1Sword", "total of 2", 4) == "85%");
    a = ask("what's in F4TwoRolls's inventory");
    CHECK(Cell(a, "F4TwoRolls", "W1Sword", "chance via", 4) == "75%");  // N = 2 rolls
    a = ask("what's in F5Each's inventory");
    CHECK(Cell(a, "F5Each", "W1Sword", "chance via", 4) == "87.5%");    // 3 rolls of LA
    a = ask("what's in F7Sum's inventory");
    CHECK(Cell(a, "F7Sum", "W1Sword", "total of 3", 4) == "150%");      // not capped
    a = ask("what's in F1Direct's inventory");
    CHECK(Cell(a, "F1Direct", "W2Dagger", "directly", 4) == "100%");
    a = ask("what's in F6Cycle's inventory");
    CHECK(Cell(a, "F6Cycle", "W2Dagger", "Skyrim.esm:000905", 4) == "100%");  // use all, cycle cut

    // "in Mod.esp" also counts the override of a Skyrim.esm NPC
    a = ask("how many female npcs in Mod.esp have a weapon in their inventory");
    CHECK(a.countValue == 7);

    // at level 10: chances at that player level; Bow and the level 99 / 60 sword drop out, Axe 0.4 + 0.1 = 50%
    a = ask("how many female npcs from Mod.esp have a weapon in their inventory at level 10");
    CHECK(a.countValue == 6);
    CHECK(a.resolved.find("player level 10") != std::string::npos);
    a = ask("what's in F2Tower's inventory at level 10");
    CHECK(Cell(a, "F2Tower", "W4Axe", "total of 2", 4) == "50%");
    CHECK(Cell(a, "F2Tower", "W3Mace", kL2.c_str(), 4) == "10%");
    CHECK(Cell(a, "F2Tower", "W5Bow", "", 4) == "<none>");
    CHECK(Cell(a, "F2Tower", "W1Sword", "", 4) == "<none>");
    // at level 50: Axe 0.4 + 1/15 = 46.7%
    a = ask("what's in F2Tower's inventory at level 50");
    CHECK(Cell(a, "F2Tower", "W4Axe", "total of 2", 4) == "46.7%");
    CHECK(Cell(a, "F2Tower", "W5Bow", kL2.c_str(), 4) == "6.7%");
    CHECK(Cell(a, "F2Tower", "W1Sword", "", 4) == "<none>");

    // sums: arrows direct 5, plus the 40% chance of one through LTOP
    a = ask("how many arrows are in F2Tower's inventory");
    CHECK(a.kind == Answer::Kind::Rows);
    CHECK(a.countValue == 5);
    CHECK(a.resolved.find("5 ") != std::string::npos && a.resolved.find("leveled lists") != std::string::npos);
    a = ask("how many arrows are in F3NoWeapon's inventory");
    CHECK(a.countValue == 7);

    // the entries
    a = ask("what's in F1Direct's inventory");
    CHECK(a.kind == Answer::Kind::Rows);
    CHECK(a.table.rows.size() == 2);

    // a field word of my own: teach, then ask with it
    std::string msg;
    CHECK(e.Teach("teach carried stuff = field:CNTO", &msg));
    CHECK(msg.find("field:CNTO") != std::string::npos);
    a = ask("how many female npcs from Mod.esp have a weapon in their carried stuff");
    CHECK(a.countValue == 6);
    CHECK(e.Teach("teach bogus = field:ZZZZ", &msg));
    CHECK(msg.find("No field ZZZZ") != std::string::npos);
    CHECK(e.Teach("teach nonsense = field:CNTO type:WEAP", &msg));
    CHECK(msg.find("stands alone") != std::string::npos);

    // ---- array field words: skills (DNAM.skill_values)
    a = ask("npcs from Mod.esp with one handed above 50");
    CHECK(a.kind == Answer::Kind::Rows && a.table.rows.size() == 3);  // A 60, C 75, D 55
    CHECK(a.resolved.find("2 of 3 use auto-calc stats or template stats") != std::string::npos);  // C auto-calc, D template
    CHECK(Cell5(a, "SkillC", 3).find("auto-calc stats") != std::string::npos);
    CHECK(Cell5(a, "SkillD", 3).find("template") != std::string::npos);
    CHECK(Cell5(a, "SkillA", 3).empty() && Cell5(a, "SkillA", 2) == "60");
    a = ask("npcs from Mod.esp with one-handed above 50");  // the hyphen spelling
    CHECK(a.table.rows.size() == 3);
    a = ask("which npcs from Mod.esp have smithing 100");  // a bare number = equal
    CHECK(a.table.rows.size() == 2);
    a = ask("female npcs with destruction magic over 75");
    CHECK(a.table.rows.size() == 1 && Cell5(a, "SkillB", 2) == "80");
    a = ask("npcs from Mod.esp with one handed at least 60");
    CHECK(a.table.rows.size() == 2);
    a = ask("npcs from Mod.esp with one handed below 50");
    CHECK(a.table.rows.size() == 2 && Cell5(a, "SkillB", 2) == "40");  // B 40, E 20
    a = ask("highest smithing npc");
    CHECK(a.table.rows.size() >= 3 && a.table.rows[0][2] == "100");
    a = ask("bottom 2 npcs by one handed");
    CHECK(a.table.rows.size() == 2 && Cell5(a, "SkillB", 2) == "40");
    a = ask("SkillA's skills");
    CHECK(a.table.rows.size() == 18 && a.table.rows[0][1] == "One handed" && a.table.rows[6][1] == "Light armor" && a.table.rows[11][1] == "Speech");
    CHECK(a.table.rows[4][2] == "100");
    a = ask("SkillA's smithing");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][2] == "100");
    // a word of my own for one slot, and a refused one
    CHECK(e.Teach("teach bowmanship = field:DNAM.skill_values[2]", &msg));
    CHECK(msg.find("field:DNAM.skill_values[2]") != std::string::npos);
    a = ask("npcs from Mod.esp with bowmanship 30");
    CHECK(a.table.rows.size() == 1 && Cell5(a, "SkillA", 2) == "30");
    CHECK(e.Teach("teach foo = field:DNAM.nope", &msg));
    CHECK(msg.find("No field") != std::string::npos);

    // ---- column words: plain columns (DNAM.health ...), flags, form values
    a = ask("SkillA's health");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][2] == "100" && a.table.rows[0][3].empty());
    a = ask("SkillC's health");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][3] == "auto-calc stats");
    CHECK(a.note.find("base values") != std::string::npos && a.note.find("not the in-game totals") != std::string::npos);
    a = ask("SkillA's mana");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][2] == "50" && a.table.rows[0][1] == "Magicka");
    a = ask("hit points of SkillA");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][2] == "100");
    a = ask("npcs from Mod.esp with health over 60");
    CHECK(a.table.rows.size() == 5);  // A, B, C, D, E; the others have no DNAM
    a = ask("npcs from Mod.esp with stamina below 60");
    CHECK(a.table.rows.size() == 5);
    a = ask("SkillA's level");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][2] == "1");
    a = ask("SkillA's flags");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][2].find("Female") != std::string::npos);
    a = ask("npcs from Mod.esp with auto-calc stats");  // a flag word: yes
    CHECK(a.table.rows.size() == 1 && Cell5(a, "SkillC", 2) == "yes");
    a = ask("npcs from Mod.esp without auto calc stats");
    CHECK(a.table.rows.size() >= 10 && Cell5(a, "SkillC", 2) == "<none>");
    a = ask("npcs from Mod.esp whose template is F1Direct");  // a form value, by editor ID
    CHECK(a.table.rows.size() == 1 && Cell5(a, "SkillD", 2).find("F1Direct") != std::string::npos);
    // a word of my own over a plain column, limited to a type
    CHECK(e.Teach("teach vitality = field:NPC_:DNAM.health", &msg));
    a = ask("npcs from Mod.esp with vitality above 60");
    CHECK(a.table.rows.size() == 5);
    // "level" as a column word does not take over the leveled-list question
    a = ask("how many female npcs from Mod.esp have a weapon in their inventory at level 10");
    CHECK(a.countValue == 6);

    // ---- factions: a child table with a rank, and membership by the faction's name
    a = ask("GuildMember's factions");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][5] == "directly (rank 2)");
    a = ask("npcs in the TestGuildFaction");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][2] == "rank 2");
    a = ask("male npcs in the Guild faction");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][0].find("GuildMember") != std::string::npos);
    a = ask("female npcs in the Guild faction");
    CHECK(a.kind != Answer::Kind::Rows || a.table.rows.empty() || a.resolved.find("0 ") == 0);

    // ---- shared column words resolved by the record type: damage, weight, value (WEAP, ALCH...)
    a = ask("weapons with damage over 7");
    CHECK(a.table.rows.size() == 2);  // Mace 9, Axe 8
    a = ask("top 2 weapons by damage");
    CHECK(a.table.rows.size() == 2 && a.table.rows[0][0].find("W3Mace") != std::string::npos && a.table.rows[0][2] == "9");
    a = ask("W3Mace's damage");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][2] == "9");
    a = ask("weapons with weight under 10");
    CHECK(a.table.rows.size() == 5);
    a = ask("weapons that weigh more than 8.5");  // decimals; "weigh" is a synonym
    CHECK(a.table.rows.size() == 5);
    a = ask("weapons with weight above 9.5");
    CHECK(a.table.rows.size() == 0);
    a = ask("weapons with value 25");  // a bare number = equal
    CHECK(a.table.rows.size() == 5);
    a = ask("alch with weight under 0.6");  // the ALCH weight is its own column (DATA)
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][2] == "0.5");
    // effects: the entries with their magnitude, area, duration; and a name filter
    a = ask("TestPotion's effects");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][5] == "directly (magnitude 25, area 0, duration 10)");
    a = ask("alch with a w4axe effect");
    CHECK(a.countValue == 1);
    // the word of a taught column in a type where it has no meaning is refused, not guessed
    a = ask("npcs with damage over 5");
    CHECK(a.kind != Answer::Kind::Rows || a.table.rows.empty());

    // flag words by name: essential npcs
    a = ask("essential npcs from Mod.esp");
    CHECK(a.table.rows.size() == 1 && Cell5(a, "SkillE", 2) == "yes");
    a = ask("npcs from Mod.esp that are not essential and with health over 60");
    CHECK(a.kind != Answer::Kind::Rows || a.table.rows.size() != 1 || Cell5(a, "SkillE", 2) == "<none>");  // two conditions are not understood: never half-answered
    a = ask("npcs from Mod.esp without essential");
    CHECK(a.table.rows.size() >= 10 && Cell5(a, "SkillE", 2) == "<none>");

    // ---- books that teach, race skill bonuses
    a = ask("books that teach smithing");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][1] == "Smithing" && a.table.rows[0][2] == "skill");
    a = ask("how many skill books for each skill");
    CHECK(a.table.rows.size() == 2 && a.table.rows[0][0] == "Smithing" && a.table.rows[0][1] == "1");
    a = ask("spell tomes that teach a destruction spell");
    CHECK(a.table.rows.size() == 2 && a.table.rows[0][3] == "Destruction" && a.table.rows[0][1].find("TestFireSpell") != std::string::npos);
    a = ask("spell tomes that teach an illusion spell");
    CHECK(a.table.rows.empty());
    a = ask("which book teaches TestFireSpell");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][0].find("SpellTomeFire") != std::string::npos);
    a = ask("what does SkillBookSneak teach");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][1] == "Sneak");
    a = ask("what does PlainBook teach");
    CHECK(a.kind == Answer::Kind::Info);
    a = ask("TestRaceSmith's skill bonuses");
    CHECK(a.table.rows.size() == 2 && a.table.rows[0][1] == "Smithing" && a.table.rows[0][2] == "+10");
    a = ask("races with a smithing bonus");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][0].find("TestRaceSmith") != std::string::npos);

    // ---- spell tiers: the half-cost perk first, else the MGEF level of the costliest effect (type Spell only)
    a = ask("adept spells");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][0].find("TierPerkAdept") != std::string::npos && a.table.rows[0][3].find("half-cost perk MAG_TestElementalist50") != std::string::npos);
    a = ask("expert spells");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][0].find("TierMgefExpert") != std::string::npos && a.table.rows[0][3].find("MGEF minimum skill level 75") != std::string::npos);
    a = ask("expert destruction spells");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][2] == "Destruction");
    a = ask("master destruction spells");
    CHECK(a.table.rows.empty());
    a = ask("novice spells");  // TierAbility has MGEF level 0 but is an ability: not tiered
    CHECK(a.table.rows.empty());
    a = ask("which tier is TierMgefExpert");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][1] == "Expert");
    a = ask("which tier is TierNone");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][1] == "unknown");  // level 10 names no tier
    a = ask("spell tier conflicts");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][1].find("Adept") != std::string::npos && a.table.rows[0][2].find("Apprentice") != std::string::npos);
    a = ask("how many spells for each tier");
    CHECK(a.table.rows.size() == 6 && a.table.rows[2][1] == "1" && a.table.rows[3][1] == "1");
    a = ask("spell tomes for expert spells");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][0].find("TomeExpert") != std::string::npos);
    a = ask("spell tomes that teach a destruction spell");  // the tier code does not take this one
    CHECK(a.table.rows.size() >= 1 && a.table.columns[3] == "school");

    // ---- places: the cells of a location tree, and interiors placed through load doors
    a = ask("what are the cells of TestTown");
    CHECK(a.resolved.find("4 interiors, 1 exteriors") != std::string::npos && a.resolved.find("3 more interiors placed only through load doors") != std::string::npos);
    CHECK(Cell5(a, "HouseA", 3).find("via load door from") != std::string::npos && Cell5(a, "HouseA", 3).find("ExtTown") != std::string::npos);
    CHECK(Cell5(a, "CaveL2", 3).find("CaveL1") != std::string::npos);  // a door chain, level 3
    CHECK(Cell5(a, "InnCell", 3).empty());                              // by location: no "via"
    CHECK(Cell5(a, "OtherHouse", 0) == "<none>" && Cell5(a, "HouseFromOther", 0) == "<none>");
    a = ask("what are the interior cells of TestTown");
    CHECK(a.table.rows.size() == 4);
    a = ask("exterior cells of TestTown");
    CHECK(a.table.rows.size() == 1 && Cell5(a, "ExtTown", 1) == "exterior");
    a = ask("interiors in TestTown");
    CHECK(a.table.rows.size() == 4);
    a = ask("which place is HouseA in");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][1].find("TestTownLocation") != std::string::npos && a.table.rows[0][3].find("ExtTown") != std::string::npos);
    a = ask("which place is InnCell in");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][1].find("TestInnLocation") != std::string::npos && a.table.rows[0][2].find("TestTownLocation") != std::string::npos);
    a = ask("what are the cells of TestOther");
    CHECK(a.table.rows.size() == 3 && Cell5(a, "HouseFromOther", 3).find("ExtOther") != std::string::npos);  // ExtOther, OtherHouse by location; HouseFromOther by door (the door into the town is not an interior)
    a = ask("cells of TestHaven");  // two unrelated locations match: ask
    CHECK(a.kind == Answer::Kind::Ask && a.choices.size() == 2 && a.choiceInterps.size() == 2);
    Answer chosen = e.Run(a.choiceInterps[1], 0, 0);
    CHECK(chosen.kind == Answer::Kind::Rows && chosen.table.rows.empty());

    // ---- worlds: a world name means its worldspace's cells; the cells themselves = all, things in it = cells with a REFR or NAVM
    a = ask("cells in Windhelm");
    CHECK(a.kind == Answer::Kind::Rows && a.table.rows.size() == 4);  // empty ones included
    CHECK(a.interpreted.find("WindhelmWorld") != std::string::npos && a.interpreted.find("not the location") != std::string::npos &&
          a.interpreted.find("WindhelmLocation") != std::string::npos);
    CHECK(a.resolved.find("2 of them hold no placed REFR or NAVM") != std::string::npos && a.note.find("Interior cells have no worldspace") != std::string::npos);
    CHECK(Cell5(a, "TwEmptyCell", 3) == "0" && Cell5(a, "TwAchrOnly", 3) == "0" && Cell5(a, "TwRefCell", 3) == "2" && Cell5(a, "TwInnInterior", 0) == "<none>");
    a = ask("list the CELL records in the city of Windhelm");
    CHECK(a.table.rows.size() == 4);
    a = ask("how many cells are in the city of Windhelm");
    CHECK(a.countValue == 4);
    a = ask("cells inside windhelm city");
    CHECK(a.table.rows.size() == 4);
    a = ask("interior cells of Windhelm");  // a worldspace has no interiors: the location of that name
    CHECK(a.table.rows.size() == 1 && Cell5(a, "TwInnInterior", 1) == "interior" && a.interpreted.find("has no interior cells") != std::string::npos);
    a = ask("npcs in Windhelm");  // RelMom's cell holds no REFR or NAVM
    CHECK(a.kind == Answer::Kind::Rows && a.table.rows.size() == 1 && a.table.rows[0][0].find("RelDad") != std::string::npos);
    CHECK(a.note.find("2 of its 4 cells") != std::string::npos && a.note.find("Interior cells have no worldspace") != std::string::npos);
    a = ask("doors inside the city of Windhelm");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][1].find("01A100") != std::string::npos);
    a = ask("what is placed in the city of Windhelm");
    CHECK(a.resolved.find("4 placed records") != std::string::npos && a.table.rows.size() == 4);  // a door, a bed, an NPC, a navmesh
    a = ask("navmeshes in Windhelm");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][1].find("TwNavmCell") != std::string::npos);
    // homes are interiors: "who lives in" and the faction shortcuts keep the location of the name, every phrasing
    for (const char* q : {"who lives in Windhelm", "who lives in Windhelm city", "who lives in the city of Windhelm"}) {
        a = ask(q);
        CHECK(a.resolved.find("beds owned by an NPC 1") != std::string::npos && Cell5(a, "TwInnInterior", 3).find("RelSon") != std::string::npos);
        CHECK(a.interpreted.find("WindhelmLocation") != std::string::npos && a.interpreted.find("not the worldspace") != std::string::npos);
        CHECK(Cell5(a, "TwRefCell", 0) == "<none>");  // RelDad's bed in the world is not the location's
    }
    a = ask("who lives in Giant's Grove");  // no location of that name: the world's occupied cells
    CHECK(a.resolved.find("beds owned by an NPC 1") != std::string::npos && a.interpreted.find("FallowstoneCaveWorldEnd") != std::string::npos);
    a = ask("potential spouses in Windhelm city");  // RelMom stands in the location's interior
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][0].find("RelMom") != std::string::npos && a.interpreted.find("not the worldspace") != std::string::npos);
    a = ask("beds in Windhelm");  // a compound type word (CONT, FURN, STAT named bed): not the world handler
    CHECK(a.resolved.find("worldspace") == std::string::npos);
    // the FormID is the key: Solitude's EditorID is renamed in this plugin; the table's EditorID and the current one work too
    a = ask("cells of the city of solitude");
    CHECK(a.table.rows.size() == 2 && a.resolved.find("RenamedSolitudeWorld") != std::string::npos);
    a = ask("what is in Solitude");
    CHECK(a.resolved.find("1 placed records") != std::string::npos);
    a = ask("cells in SolitudeWorld");
    CHECK(a.table.rows.size() == 2);
    a = ask("cells in RenamedSolitudeWorld");
    CHECK(a.table.rows.size() == 2);
    // apostrophes and "the"
    a = ask("cells in Giant's Grove");
    CHECK(a.table.rows.size() == 1 && a.resolved.find("FallowstoneCaveWorldEnd") != std::string::npos);
    a = ask("what is in the giants grove");
    CHECK(a.resolved.find("2 placed records") != std::string::npos);
    a = ask("doors in the Giant\u2019s Grove");
    CHECK(a.table.rows.size() == 1);
    a = ask("cells in giants grove city");  // not a city: no world reading
    CHECK(a.resolved.find("worldspace") == std::string::npos);

    // ---- relationships (RELA / ASTP) and faction shortcuts
    a = ask("RelSon's parents");
    CHECK(a.table.rows.size() == 2 && Cell1(a, "RelDad", 2) == "Father" && Cell1(a, "RelMom", 2) == "Mother" && Cell1(a, "RelDad", 3) == "Son");
    a = ask("RelDad's children");
    CHECK(a.table.rows.size() == 2 && Cell1(a, "RelSon", 2) == "Son" && Cell1(a, "RelDaughter", 2) == "Daughter" && Cell1(a, "RelSon", 3) == "Father");
    a = ask("who is RelDad's wife");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][1].find("RelMom") != std::string::npos && a.table.rows[0][2] == "Wife" && a.table.rows[0][3] == "Husband" && a.table.rows[0][4] == "Lover");
    a = ask("RelMom's husband");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][2] == "Husband");
    a = ask("RelDad's wives");  // no title "wives" and no association word: not a relation question
    CHECK(a.kind != Answer::Kind::Rows || a.table.columns.size() != 6);
    a = ask("RelSon's mother");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][1].find("RelMom") != std::string::npos);
    a = ask("who are RelSon's friends");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][1].find("RelFriend") != std::string::npos && a.table.rows[0][4] == "Friend");
    a = ask("who is courting RelFriend");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][1].find("RelDaughter") != std::string::npos);
    a = ask("npcs with a secret relationship");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][5] == "secret" && a.table.rows[0][0].find("RelDaughter") != std::string::npos);
    a = ask("RelDad's relationships");
    CHECK(a.table.rows.size() == 3);
    a = ask("potential spouses");
    CHECK(a.table.rows.size() == 2);
    a = ask("female potential spouses");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][1] == "female");
    a = ask("how many potential followers");
    CHECK(a.table.rows.size() == 1);
    a = ask("bandits");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][2].find("leveled NPC") != std::string::npos && a.note.find("1 of those a leveled NPC") != std::string::npos);
    a = ask("bandits from Mod.esp");
    CHECK(a.table.rows.empty());
    a = ask("potential spouses in TestTown");  // RelMom is placed (ACHR) in ExtTown, a cell of the town
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][0].find("RelMom") != std::string::npos);
    a = ask("male potential spouses in TestTown");
    CHECK(a.table.rows.empty());

    // ---- who lives in / with; form lists; leveled list contents
    a = ask("who lives in TestMare");
    CHECK(a.table.rows.size() == 7);  // Dad (bed), Dad + Mom (faction bed, both placed in the cell), no members (rank 1), Son (cell owner), unowned (1), bandit faction bed: its member is not placed here
    CHECK(a.resolved.find("beds owned by an NPC 2, by a faction 3 (2 member rows), unowned 1") != std::string::npos);
    CHECK(Cell5(a, "MareCell2", 3).find("RelSon") != std::string::npos);
    bool sawNoMembers = false, sawUnowned = false, sawChair = false;
    for (const auto& r : a.table.rows) {
        sawNoMembers = sawNoMembers || r[3] == "(no members)";
        sawUnowned = sawUnowned || r[1].find("unowned (1)") == 0;
        sawChair = sawChair || r[1].find("TestChair") != std::string::npos;
    }
    CHECK(sawNoMembers && sawUnowned && !sawChair);
    CHECK(Cell5(a, "MareCell2", 3) != "<none>");
    bool sawNotPlaced = false;
    for (const auto& r : a.table.rows) sawNotPlaced = sawNotPlaced || r[3] == "1 members, none placed here";
    CHECK(sawNotPlaced);  // RelFriend is in the bandit faction but has no ACHR in these cells
    CHECK(a.note.find("none placed here") != std::string::npos);  // a chair has no sleep marker
    a = ask("who lives with RelDad");
    CHECK(a.table.rows.size() == 3);  // Mom (faction bed; Dad himself is left out), "(no members)", unowned (1)
    a = ask("what's in formlist TestListA");
    CHECK(a.table.rows.size() == 3 && a.resolved.find("2 forms, 1 nested form lists") != std::string::npos && a.table.rows[2][2].find("nested") != std::string::npos);
    a = ask("what's in formlist TestListB");
    CHECK(a.table.rows.size() == 1 && a.countValue == 1);
    a = ask("how many forms are in formlist TestList");  // two lists match: ask
    CHECK(a.kind == Answer::Kind::Ask && a.choices.size() == 2);
    a = ask("what items would be returned by leveled list LTop");
    {
        std::string axe;
        for (const auto& r : a.table.rows)
            if (r[0].find("W4Axe") != std::string::npos && r[4].find("total of 2") != std::string::npos) axe = r[3];
        CHECK(axe == "50%");
    }
    a = ask("what items would be returned by leveled list LTop at level 10");
    CHECK(a.resolved.find("player level 10") != std::string::npos);
    a = ask("what does the lvsp TestSpellList give");
    CHECK(a.table.rows.size() == 1 && a.table.rows[0][3] == "100%" && a.table.rows[0][0].find("TestFireSpell") != std::string::npos);

    // identical leveled-list paths collapse into one row (LA holds the same entry twice here: see TestDup)
    a = ask("what items would be returned by leveled list TestDup");
    {
        int rows = 0;
        std::string via, total;
        for (const auto& r : a.table.rows)
            if (r[0].find("W2Dagger") != std::string::npos) {
                ++rows;
                if (r[4].find("entries of") != std::string::npos) via = r[3] + " " + r[4];
                if (r[4].find("total of") != std::string::npos) total = r[3];
            }
        CHECK(rows == 2);                       // one collapsed row + the total row
        CHECK(via == "75% 3 entries of 25%" || via.find("3 entries of 25%") != std::string::npos);
        CHECK(total == "75%");                  // the total did not change
    }

    // CSV export: record cells split into <col>_formid / _edid / _name; other columns stay
    {
        dbq::Table t;
        t.columns = {"record", "note", "item"};
        t.rows = {{"Skyrim.esm:013475 Alvor \"Alvor\"", "a, b", "Open World Loot.esp:000810 aaa_Edid"},
                  {"Skyrim.esm:013BBF Nazeem", "", "Open World Loot.esp:000B14 \"Only a name\""},
                  {"Skyrim.esm:01CB8C", "x", ""},
                  {"My Mod.esp:0A26FD edid2 \"Name, with comma\"", "y", "Open World Loot.esp:000821"}};
        const dbq::Table c = dbq::SplitRecordColumns(t);
        CHECK(c.columns.size() == 7);
        CHECK(c.columns[0] == "record_formid" && c.columns[1] == "record_edid" && c.columns[2] == "record_name" && c.columns[3] == "note" && c.columns[4] == "item_formid");
        CHECK(c.rows[0][0] == "Skyrim.esm:013475" && c.rows[0][1] == "Alvor" && c.rows[0][2] == "Alvor" && c.rows[0][3] == "a, b");
        CHECK(c.rows[1][0] == "Skyrim.esm:013BBF" && c.rows[1][1] == "Nazeem" && c.rows[1][2].empty());     // no name: empty field
        CHECK(c.rows[2][0] == "Skyrim.esm:01CB8C" && c.rows[2][1].empty() && c.rows[2][2].empty() && c.rows[2][4].empty());  // id only, and an empty cell
        CHECK(c.rows[1][4] == "Open World Loot.esp:000B14" && c.rows[1][5].empty() && c.rows[1][6] == "Only a name");     // a name but no EditorID
        CHECK(c.rows[3][0] == "My Mod.esp:0A26FD" && c.rows[3][1] == "edid2" && c.rows[3][2] == "Name, with comma");      // plugin names may hold spaces
        dbq::Table plain;
        plain.columns = {"a", "b"};
        plain.rows = {{"Skyrim.esm:013475 Alvor", "text"}, {"not a record", "text"}};  // one non-record cell: the column is not split
        const dbq::Table p2 = dbq::SplitRecordColumns(plain);
        CHECK(p2.columns.size() == 2 && p2.rows[0][0] == "Skyrim.esm:013475 Alvor");
    }

    // "load order": the plugins only (not the game's own forms at -1), and the records each holds
    a = ask("load order");
    CHECK(a.kind == Answer::Kind::Rows && a.total == 2);
    {
        size_t plugin = 99, records = 99;
        for (size_t i = 0; i < a.table.columns.size(); ++i) {
            if (a.table.columns[i] == "plugin") plugin = i;
            if (a.table.columns[i] == "records") records = i;
        }
        CHECK(plugin != 99 && records != 99);
        bool mod = false;
        for (const auto& r : a.table.rows) {
            CHECK(r[plugin] != "SkyrimSE.exe");
            if (r[plugin] == "Mod.esp") mod = r[records] == "15";
        }
        CHECK(mod);
    }

    // build times: local time, with the offset from UTC
    CHECK(dbq::LocalTimeText("not a time") == "not a time");
    {
        const std::string t = dbq::LocalTimeText("2026-07-01T12:00:00Z");
        CHECK(t.size() >= 20 && t.find(" UTC") == 16);
        SYSTEMTIME u{}, l{};
        u.wYear = 2026, u.wMonth = 7, u.wDay = 1, u.wHour = 12;
        CHECK(SystemTimeToTzSpecificLocalTime(nullptr, &u, &l));
        char want[8];
        snprintf(want, sizeof(want), "%02u:%02u", l.wHour, l.wMinute);
        CHECK(t.substr(11, 5) == want);
    }

    // "conflicts of" compares what export --conflicts compares: the CNTO differs, DEST.unknown is left out
    a = ask("conflicts of Skyrim.esm:000A00");
    CHECK(a.kind == Answer::Kind::Rows && a.total >= 1);
    {
        bool cnto = false, unknown = false;
        for (const auto& r : a.table.rows) {
            cnto = cnto || r[0].rfind("CNTO", 0) == 0;
            unknown = unknown || r[0].find("unknown") != std::string::npos || r[0].find("DEST") != std::string::npos;
        }
        CHECK(cnto && !unknown);
        if (!cnto || unknown)
            for (const auto& r : a.table.rows) fprintf(stderr, "  conflicts of row: %s | %s\n", r[0].c_str(), r.size() > 1 ? r[1].c_str() : "");
    }
    // two plugins with no records in common: no "both have a copy" note
    a = ask("do Skyrim.esm and Mod.esp conflict");
    CHECK(a.kind == Answer::Kind::Rows && a.total >= 1 && a.note.find("Both plugins") != std::string::npos);
    {
        Bytes lone = Header({"Skyrim.esm"});
        lone.add(Group("FACT", 0, Rec("FACT", 0x01000900, Sub("EDID", Zstring("LoneFaction")))));
        write("Lone.esp", lone);
        BuildOptions lo = o;
        lo.out = (dir / "lone.db").wstring();
        lo.plugins = {"Skyrim.esm", "Mod.esp", "Lone.esp"};
        CHECK(BuildDb(lo, &err) == 0);
        dbq::Engine le;
        CHECK(le.LoadFamilies(&err) && le.Open({lo.out}, &err));
        Answer n = le.Ask("do Mod.esp and Lone.esp conflict", nullptr, 0, 0);
        CHECK(n.kind == Answer::Kind::Rows && n.total == 0 && n.note.find("share no records") != std::string::npos &&
              n.note.find("Both plugins") == std::string::npos);
    }

    // paging an x_field answer through Run
    a = ask("how many female npcs from Mod.esp have a weapon in their inventory");
    Answer p2 = e.Run(a.interp, 1, 2);
    CHECK(p2.kind == Answer::Kind::Rows && p2.table.rows.size() == 2 && p2.total == a.total);

    if (!GetEnvironmentVariableW(L"SKQE_TEST_KEEP", nullptr, 0)) std::filesystem::remove_all(dir, ec);
}

}  // namespace dbqfields
