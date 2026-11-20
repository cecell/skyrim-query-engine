// skqe dbq field words ("teach inventory = field:CNTO") and leveled lists, on hand-built plugins.
// Included by tests/test_skqe.cpp inside its anonymous namespace (uses Bytes, Sub, Rec, Group, Header, Zstring).
//
// The lists (Skyrim.esm, player level 50 unless a question says otherwise). The math is in dbq.cpp
// ("Leveled lists"); the expected numbers below are worked by hand from it:
//   LTOP  none 20%, flags 0:   level 1 -> LMID, level 1 -> TestArrow, level 99 -> Sword (too high: out)
//         kept = 2 entries (top level 1), w = 1/2, p = 0.8 * 0.5 = 0.4 for LMID and for the arrow
//   LMID  none 0, flags 4 (use all): LLOW (p = 1), Axe (p = 1)
//   LLOW  none 50%, flags 1 (all levels): level 1 Mace, level 1 Axe, level 30 Bow, level 60 Sword
//         at level 50 kept = 3, w = 1/3, p = 0.5 / 3 = 1/6; at level 10 kept = 2, p = 0.25
//   so  Axe: path LTOP>LMID = 0.4, path LTOP>LMID>LLOW = 0.4 / 6 = 0.0667; combined 1 - 0.6 * 0.9333 = 0.44
//       Mace: 0.4 / 6 = 0.0667 (7%); at level 10: Mace 0.1, Axe 0.4 and 0.1 -> 0.46
//   LA    none 0, flags 0: level 1 Sword, level 1 Dagger: p = 0.5 each; CNTO count 2 = 2 rolls: 1 - 0.5^2 = 0.75
//   LOUT  none 0, flags 2 (each in count): LA with count 3 -> 3 rolls of LA: 1 - 0.5^3 = 0.875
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
inline Bytes Ammo(uint32_t id, const char* edid) { return Rec("AMMO", id, Sub("EDID", Zstring(edid))); }

inline std::string Row(const Answer& a, const char* recordPart, const char* itemPart, size_t col) {
    for (const auto& r : a.table.rows)
        if (r[0].find(recordPart) != std::string::npos && r[1].find(itemPart) != std::string::npos) return r[col];
    return "<none>";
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
    // a female Skyrim.esm NPC with a sword: Mod.esp overrides it
    skyrim.add(Group("NPC_", 0, Npc(0xA00, "SkFemaleSword", true, {Cnto(kSword, 1)})));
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
    npcs.add(Npc(0x00000A00, "SkFemaleSword", true, {Cnto(kSword, 1), Cnto(kArrow, 1)}));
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

    dbq::Engine e;
    CHECK(e.LoadFamilies(&err));
    CHECK(e.Open({o.out}, &err));
    auto ask = [&](const std::string& q) { return e.Ask(q, nullptr, 0, 0); };

    // default vocabulary: inventory = field:CNTO
    bool saw = false;
    for (const auto& l : e.What("inventory"))
        if (l.find("field:CNTO") != std::string::npos) saw = true;
    CHECK(saw);

    // records that Mod.esp adds: 5 female NPCs have a weapon (F1 direct; F2, F4, F5, F6 via lists); F3 has none
    Answer a = ask("how many female npcs from Mod.esp have a weapon in their inventory");
    CHECK(a.kind == Answer::Kind::Rows);
    CHECK(a.countValue == 5);
    CHECK(a.resolved.find("5 of 6 ") != std::string::npos);  // F1..F4, F5, F6 are female: 6 records
    CHECK(a.resolved.find("1 directly, 4 only through leveled lists") != std::string::npos);
    CHECK(a.resolved.find("player level 50") != std::string::npos);
    // chances: Axe via two paths 0.4 and 0.4/6, combined 44%; Mace 6.7% (hand-worked above)
    CHECK(Row(a, "F2Tower", "W4Axe", 3) == "44%");
    CHECK(Row(a, "F2Tower", "W4Axe", 4).find("40% chance via LVL Skyrim.esm:000900 -> Skyrim.esm:000901") != std::string::npos);
    CHECK(Row(a, "F2Tower", "W4Axe", 4).find("6.7% chance via LVL Skyrim.esm:000900 -> Skyrim.esm:000901 -> Skyrim.esm:000902") != std::string::npos);
    CHECK(Row(a, "F2Tower", "W3Mace", 3) == "6.7%");
    CHECK(Row(a, "F2Tower", "W5Bow", 3) == "6.7%");    // level 30 <= 50
    CHECK(Row(a, "F2Tower", "W1Sword", 3) == "<none>");  // level 99 and level 60 entries stay out
    CHECK(Row(a, "F4TwoRolls", "W1Sword", 3) == "75%");  // N = 2 rolls
    CHECK(Row(a, "F5Each", "W1Sword", 3) == "87.5%");    // 3 rolls of LA
    CHECK(Row(a, "F1Direct", "W2Dagger", 4) == "directly");
    CHECK(Row(a, "F6Cycle", "W2Dagger", 3) == "100%");   // use all, cycle cut
    CHECK(Row(a, "F3NoWeapon", "", 0) == "<none>");
    CHECK(Row(a, "M1Male", "", 0) == "<none>");

    // "in Mod.esp" also counts the override of a Skyrim.esm NPC
    a = ask("how many female npcs in Mod.esp have a weapon in their inventory");
    CHECK(a.countValue == 6);

    // at level 10: Bow (level 30) drops out, Axe 0.4 and 0.1 -> 46%, Mace 10%
    a = ask("how many female npcs from Mod.esp have a weapon in their inventory at level 10");
    CHECK(a.countValue == 5);
    CHECK(a.resolved.find("player level 10") != std::string::npos);
    CHECK(Row(a, "F2Tower", "W4Axe", 3) == "46%");
    CHECK(Row(a, "F2Tower", "W3Mace", 3) == "10%");
    CHECK(Row(a, "F2Tower", "W5Bow", 3) == "<none>");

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
    CHECK(a.countValue == 5);
    CHECK(e.Teach("teach bogus = field:ZZZZ", &msg));
    CHECK(msg.find("No repeating field") != std::string::npos);
    CHECK(e.Teach("teach nonsense = field:CNTO type:WEAP", &msg));
    CHECK(msg.find("stands alone") != std::string::npos);

    // paging an x_field answer through Run
    a = ask("how many female npcs from Mod.esp have a weapon in their inventory");
    Answer p2 = e.Run(a.interp, 1, 2);
    CHECK(p2.kind == Answer::Kind::Rows && p2.table.rows.size() == 2 && p2.total == a.total);

    std::filesystem::remove_all(dir, ec);
}

}  // namespace dbqfields
