// Cycles: leveled lists (LVLI, LVLN, LVSP), NPC_ templates (TPLT), worlds (WNAM + PNAM use-parent bits), locations (PNAM)
// and perks (NNAM) that lead back to themselves. `check` reports each cycle once as a structural error (exit 1 without
// --strict); the edit ops refuse to create one (code "cycle"; force writes it with a warning).

struct CycEntry {
    uint32_t ref;
    uint16_t count;
};

Bytes CycLvlo(uint32_t ref, uint16_t count) {
    Bytes b;
    U16(&b, 1);
    U16(&b, 0);
    U32(&b, ref);
    U16(&b, count);
    U16(&b, 0);
    return Sub("LVLO", b);
}

// A leveled list: chance none (LVLD), flags (LVLF) and entries.
Bytes CycList(const char* edid, std::vector<CycEntry> entries, int chanceNone = 0, int lvlf = 0) {
    Bytes b = Join({Sub("EDID", Str(edid)), Sub("LVLD", Bytes{static_cast<uint8_t>(chanceNone)}), Sub("LVLF", Bytes{static_cast<uint8_t>(lvlf)}),
                    Sub("LLCT", Bytes{static_cast<uint8_t>(entries.size())})});
    for (const CycEntry& e : entries) {
        Bytes l = CycLvlo(e.ref, e.count);
        b.insert(b.end(), l.begin(), l.end());
    }
    return b;
}

Bytes CycNpc(const char* edid, uint32_t tplt) {
    Bytes b = Sub("EDID", Str(edid));
    if (tplt) b = Join({b, Sub("TPLT", Ids({tplt}))});
    return b;
}

Bytes CycWorld(const char* edid, uint32_t parent, uint16_t bits) {
    Bytes b = Sub("EDID", Str(edid));
    if (parent) b = Join({b, Sub("WNAM", Ids({parent}))});
    return Join({b, Sub("PNAM", Bytes{static_cast<uint8_t>(bits), static_cast<uint8_t>(bits >> 8)})});
}

Bytes CycOne(const char* edid, const char* sig, uint32_t target) {
    Bytes b = Sub("EDID", Str(edid));
    if (target) b = Join({b, Sub(sig, Ids({target}))});
    return b;
}

Bytes TopOf(const char* type, std::initializer_list<std::pair<uint32_t, Bytes>> recs) {
    Bytes r;
    for (const auto& [id, body] : recs) {
        Bytes one = Rec(type, 0, id, body);
        r.insert(r.end(), one.begin(), one.end());
    }
    return Group(Label(type), 0, r);
}

// The findings of a report with one code.
std::vector<const Finding*> CyclesOf(const CheckReport& r, const char* code) {
    std::vector<const Finding*> out;
    for (const auto& f : r.findings)
        if (f.code == code) out.push_back(&f);
    return out;
}

bool Mentions(const std::string& s, const char* what) { return s.find(what) != std::string::npos; }

// Self-loop, 2-cycle, a long cycle and an acyclic diamond; each cycle once. The rule id rides along.
void TestCycleShapes() {
    Bytes lvli = Join({Rec("LVLI", 0, 0x01000800, CycList("Self", {{0x01000800, 1}})),
                       Rec("LVLI", 0, 0x01000801, CycList("TwoA", {{0x01000802, 1}})), Rec("LVLI", 0, 0x01000802, CycList("TwoB", {{0x01000801, 1}})),
                       Rec("LVLI", 0, 0x01000810, CycList("DiaA", {{0x01000811, 1}, {0x01000812, 1}})),
                       Rec("LVLI", 0, 0x01000811, CycList("DiaB", {{0x01000813, 1}})), Rec("LVLI", 0, 0x01000812, CycList("DiaC", {{0x01000813, 1}})),
                       Rec("LVLI", 0, 0x01000813, CycList("DiaD", {}))});
    Bytes ring;
    for (uint32_t i = 0; i < 30; ++i) {
        Bytes one = Rec("LVLI", 0, 0x01000900 + i, CycList(("Ring" + std::to_string(i)).c_str(), {{0x01000900 + (i + 1) % 30, 1}}));
        ring.insert(ring.end(), one.begin(), one.end());
    }
    CheckReport r = CheckOf(PluginWith(0, 0x930, Group(Label("LVLI"), 0, Join({lvli, ring}))));
    auto found = CyclesOf(r, "LEVELED_CYCLE");
    CHECK(found.size() == 3);  // Self, TwoA-TwoB, the ring; the diamond is none
    bool self = false, two = false, rng = false;
    for (const Finding* f : found) {
        CHECK(f->severity == "error");
        self = self || Mentions(f->what, "Self [LVLI:Test.esp:000800]");
        two = two || (Mentions(f->what, "TwoA") && Mentions(f->what, "TwoB"));
        rng = rng || (Mentions(f->what, "Ring0") && Mentions(f->what, "Ring29"));
        CHECK(!Mentions(f->what, "Dia"));
    }
    CHECK(self && two && rng);
    // The finding names its rule (JSON), so --rule and the rule list can pick it.
    CHECK(Mentions(CheckJson(r), "\"rule\":\"X-LVLI-CYCLE\""));
}

// A cycle the game can't avoid is a crash; any other is still an error, with a softer message.
void TestCycleLeveledCrashOrSoft() {
    auto gameOf = [](const Bytes& lvli, const char* type = "LVLI") {
        Bytes file = PluginWith(0, 0x900, Group(Label(type), 0, lvli));
        CheckReport r = CheckOf(file);
        auto f = CyclesOf(r, "LEVELED_CYCLE");
        return f.size() == 1 ? f[0]->game : std::string("<") + std::to_string(f.size()) + " findings>";
    };
    const uint32_t other = 0x01000850;  // a form that is no list: an entry that ends the walk
    // Chance none 0, the looping entry the only one: crash.
    CHECK(Mentions(gameOf(Rec("LVLI", 0, 0x01000800, CycList("A", {{0x01000800, 1}}))), "crashes"));
    // Use all (LVLF 4), the looping entry one of two: crash.
    CHECK(Mentions(gameOf(Rec("LVLI", 0, 0x01000800, CycList("A", {{0x01000800, 1}, {other, 1}}, 0, 4))), "crashes"));
    // Not use all, another entry to pick: not certain.
    CHECK(Mentions(gameOf(Rec("LVLI", 0, 0x01000800, CycList("A", {{0x01000800, 1}, {other, 1}}, 0, 0))), "not a certain crash"));
    // Chance none above 0: not certain, even when it is the only entry.
    CHECK(Mentions(gameOf(Rec("LVLI", 0, 0x01000800, CycList("A", {{0x01000800, 1}}, 25, 0))), "not a certain crash"));
    CHECK(Mentions(gameOf(Rec("LVLI", 0, 0x01000800, CycList("A", {{0x01000800, 1}, {other, 1}}, 25, 4))), "not a certain crash"));
    // An entry with count 0 is no edge: the game stops there.
    CHECK(Mentions(gameOf(Rec("LVLI", 0, 0x01000800, CycList("A", {{0x01000800, 0}}))), "<0 findings>"));
    CHECK(Mentions(gameOf(Rec("LVLI", 0, 0x01000800, CycList("A", {{0x01000800, 0}, {other, 1}}, 0, 4))), "<0 findings>"));
    // Two lists: both must be unavoidable.
    Bytes two = Join({Rec("LVLN", 0, 0x01000800, CycList("A", {{0x01000801, 1}})), Rec("LVLN", 0, 0x01000801, CycList("B", {{0x01000800, 1}}))});
    CHECK(Mentions(gameOf(two, "LVLN"), "crashes"));
    Bytes twoSoft = Join({Rec("LVLN", 0, 0x01000800, CycList("A", {{0x01000801, 1}})), Rec("LVLN", 0, 0x01000801, CycList("B", {{0x01000800, 1}}, 10))});
    CHECK(Mentions(gameOf(twoSoft, "LVLN"), "not a certain crash"));
    // Rules per kind.
    for (const char* t : {"LVLI", "LVLN", "LVSP"}) {
        Bytes file = PluginWith(0, 0x900, Group(Label(t), 0, Rec(t, 0, 0x01000800, CycList("A", {{0x01000800, 1}}))));
        CheckReport r = CheckOf(file);
        CHECK(Mentions(CheckJson(r), (std::string("\"rule\":\"X-") + t + "-CYCLE\"").c_str()));
    }
    // The game's evaluator of a leveled list recurses into an entry of any leveled type: LVLI -> LVLN -> LVLI is one cycle,
    // reported under the rule of its first list that is not a spell list.
    Bytes mixed = Join({Group(Label("LVLI"), 0, Rec("LVLI", 0, 0x01000800, CycList("I", {{0x01000801, 1}}))),
                        Group(Label("LVLN"), 0, Rec("LVLN", 0, 0x01000801, CycList("N", {{0x01000800, 1}})))});
    CheckReport mixedRep = CheckOf(PluginWith(0, 0x900, mixed));
    CHECK(CyclesOf(mixedRep, "LEVELED_CYCLE").size() == 1);
    CHECK(Mentions(CheckJson(mixedRep), "\"rule\":\"X-LVLI-CYCLE\""));
    Bytes viaSpells = Join({Group(Label("LVLI"), 0, Rec("LVLI", 0, 0x01000800, CycList("I", {{0x01000801, 1}}))),
                            Group(Label("LVSP"), 0, Rec("LVSP", 0, 0x01000801, CycList("S", {{0x01000800, 1}})))});
    CHECK(CyclesOf(CheckOf(PluginWith(0, 0x900, viaSpells)), "LEVELED_CYCLE").size() == 1);
}

// NPC_ templates, worlds, locations, perks: one code and rule per kind; what each does in game.
void TestCycleOtherKinds() {
    // NPC_ templates: self, a chain that returns; a template chain through an LVLN ends there.
    Bytes npcs = TopOf("NPC_", {{0x01000800, CycNpc("Self", 0x01000800)},
                                {0x01000801, CycNpc("A", 0x01000802)},
                                {0x01000802, CycNpc("B", 0x01000803)},
                                {0x01000803, CycNpc("C", 0x01000801)},
                                {0x01000804, CycNpc("Leads", 0x01000801)},  // leads into the loop, not part of it
                                {0x01000805, CycNpc("ViaList", 0x01000806)}});
    Bytes lists = TopOf("LVLN", {{0x01000806, CycList("ActorList", {{0x01000805, 1}})}});
    CheckReport r = CheckOf(PluginWith(0, 0x900, Join({npcs, lists})));
    auto t = CyclesOf(r, "TEMPLATE_CYCLE");
    CHECK(t.size() == 2);
    for (const Finding* f : t) {
        CHECK(f->severity == "error" && f->type == "NPC_");
        CHECK(Mentions(f->game, "startup") || Mentions(f->game, "loading"));
        CHECK(!Mentions(f->what, "Leads") && !Mentions(f->what, "ViaList"));
    }
    CHECK(CyclesOf(r, "LEVELED_CYCLE").empty());
    CHECK(Mentions(CheckJson(r), "\"rule\":\"X-NPC_-TPLT-CYCLE\""));

    // Worlds: the cycle counts only where every world in it uses its parent's land (1), LOD (2) or climate (0x10).
    Bytes worlds = TopOf("WRLD", {{0x01000800, CycWorld("SelfLod", 0x01000800, 0x02)},
                                  {0x01000801, CycWorld("SelfMap", 0x01000801, 0x04)},  // map data only: never walked
                                  {0x01000802, CycWorld("TwoA", 0x01000803, 0x01)},
                                  {0x01000803, CycWorld("TwoB", 0x01000802, 0x11)},
                                  {0x01000804, CycWorld("MixA", 0x01000805, 0x02)},  // LOD here, climate there: no loop
                                  {0x01000805, CycWorld("MixB", 0x01000804, 0x10)},
                                  {0x01000806, CycWorld("NoBits", 0x01000806, 0x00)}});
    r = CheckOf(PluginWith(0, 0x900, worlds));
    auto w = CyclesOf(r, "WORLD_PARENT_CYCLE");
    CHECK(w.size() == 2);
    bool selfLod = false, two = false;
    for (const Finding* f : w) {
        CHECK(f->severity == "error" && f->type == "WRLD");
        selfLod = selfLod || Mentions(f->what, "SelfLod");
        two = two || (Mentions(f->what, "TwoA") && Mentions(f->what, "TwoB"));
        CHECK(!Mentions(f->what, "SelfMap") && !Mentions(f->what, "Mix") && !Mentions(f->what, "NoBits"));
    }
    CHECK(selfLod && two);
    CHECK(Mentions(CheckJson(r), "\"rule\":\"X-WRLD-WNAM-CYCLE\""));

    // Locations (PNAM) and perks (NNAM).
    Bytes lctn = TopOf("LCTN", {{0x01000800, CycOne("Self", "PNAM", 0x01000800)},
                                {0x01000801, CycOne("A", "PNAM", 0x01000802)},
                                {0x01000802, CycOne("B", "PNAM", 0x01000801)},
                                {0x01000803, CycOne("Root", "PNAM", 0)},
                                {0x01000804, CycOne("Child", "PNAM", 0x01000803)}});
    r = CheckOf(PluginWith(0, 0x900, lctn));
    CHECK(CyclesOf(r, "LOCATION_PARENT_CYCLE").size() == 2);
    CHECK(Mentions(CheckJson(r), "\"rule\":\"X-LCTN-PNAM-CYCLE\""));
    Bytes perk = TopOf("PERK", {{0x01000800, CycOne("Self", "NNAM", 0x01000800)},
                                {0x01000801, CycOne("A", "NNAM", 0x01000802)},
                                {0x01000802, CycOne("B", "NNAM", 0x01000803)},
                                {0x01000803, CycOne("C", "NNAM", 0x01000801)},
                                {0x01000804, CycOne("Tail", "NNAM", 0)}});
    r = CheckOf(PluginWith(0, 0x900, perk));
    auto p = CyclesOf(r, "PERK_CHAIN_CYCLE");
    CHECK(p.size() == 2);
    for (const Finding* f : p) CHECK(f->severity == "error" && f->type == "PERK");
    CHECK(Mentions(CheckJson(r), "\"rule\":\"X-PERK-NNAM-CYCLE\""));
    // No cycle: the walk of a plain chain.
    Bytes plain = TopOf("PERK", {{0x01000800, CycOne("A", "NNAM", 0x01000801)}, {0x01000801, CycOne("B", "NNAM", 0)}});
    CHECK(CyclesOf(CheckOf(PluginWith(0, 0x900, plain)), "PERK_CHAIN_CYCLE").empty());
}

// A cycle that closes through a master, with each form's winning copy; without the masters' files it says so.
void TestCycleThroughMasters() {
    auto temp = TestTemp() / L"skqeedit_cycles_masters";
    std::filesystem::create_directories(temp);
    WriteStub(temp / L"Skyrim.esm", 1, {},
              Join({TopOf("NPC_", {{0x00000801, CycNpc("MasterNpcA", 0x00000802)}, {0x00000802, CycNpc("MasterNpcB", 0)}}),
                    TopOf("LVLI", {{0x00000810, CycList("BaseA", {{0x00000811, 1}})}, {0x00000811, CycList("BaseB", {{0x00000810, 1}})}})}));
    WriteStub(temp / L"Update.esm", 1, {"Skyrim.esm"}, TopOf("LVLI", {{0x00000811, CycList("BaseB", {})}}));  // the winner of BaseB has no entries
    // NPC_: this plugin points the master's B at A: A -> B -> A through the master.
    Bytes npc = PluginWith(0, 0x801, TopOf("NPC_", {{0x00000802, CycNpc("MasterNpcB", 0x00000801)}}), {"Skyrim.esm"});
    CheckReport r = CheckOf(npc, "Test.esp", temp.wstring());
    auto t = CyclesOf(r, "TEMPLATE_CYCLE");
    CHECK(t.size() == 1);
    if (!t.empty()) CHECK(Mentions(t[0]->what, "Skyrim.esm:000801") && Mentions(t[0]->what, "Skyrim.esm:000802"));
    // Without the masters' files: not followed, and the report says so.
    r = CheckOf(npc);
    CHECK(CyclesOf(r, "TEMPLATE_CYCLE").empty());
    bool said = false;
    for (const auto& k : r.skipped) said = said || (Mentions(k, "template") && Mentions(k, "not checked"));
    CHECK(said);
    // The winning copy counts: Skyrim.esm's loop BaseA <-> BaseB is gone where Update.esm's BaseB wins.
    Bytes over = PluginWith(0, 0x801, TopOf("LVLI", {{0x00000810, CycList("BaseA", {{0x00000811, 1}})}}), {"Skyrim.esm", "Update.esm"});
    CHECK(CyclesOf(CheckOf(over, "Test.esp", temp.wstring()), "LEVELED_CYCLE").empty());
    // ... and a plugin that overrides BaseB with an entry back to BaseA brings it back.
    Bytes back = PluginWith(0, 0x801, TopOf("LVLI", {{0x00000811, CycList("BaseB", {{0x00000810, 1}})}}), {"Skyrim.esm", "Update.esm"});
    CHECK(CyclesOf(CheckOf(back, "Test.esp", temp.wstring()), "LEVELED_CYCLE").size() == 1);
    // A world through a master.
    WriteStub(temp / L"Worlds.esm", 1, {}, TopOf("WRLD", {{0x00000801, CycWorld("Parent", 0, 0)}, {0x00000802, CycWorld("Child", 0x00000801, 0x02)}}));
    Bytes world = PluginWith(0, 0x801, TopOf("WRLD", {{0x00000801, CycWorld("Parent", 0x00000802, 0x02)}}), {"Worlds.esm"});
    CHECK(CyclesOf(CheckOf(world, "Test.esp", temp.wstring()), "WORLD_PARENT_CYCLE").size() == 1);
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
}

// n lists in a chain, each holding the next; `close`: the last holds the first.
Bytes CycChain(uint32_t n, bool close) {
    Bytes recs;
    recs.reserve(size_t(n) * 110);
    for (uint32_t i = 0; i < n; ++i) {
        const bool last = i + 1 == n;
        std::vector<CycEntry> entries;
        if (!last || close) entries.push_back({0x01001000 + (i + 1) % n, 1});
        Bytes one = Rec("LVLI", 0, 0x01001000 + i, CycList("L", entries));
        recs.insert(recs.end(), one.begin(), one.end());
    }
    return PluginWith(0, 0x1000 + n + 1, Group(Label("LVLI"), 0, recs));
}

// A 100,000-entry chain: no recursion that can overflow, linear time, a message that stays short.
void TestCycleBigChain() {
    const uint32_t n = 100000;
    auto start = std::chrono::steady_clock::now();
    Bytes chain = CycChain(n, false);
    CheckReport r = CheckOf(chain);
    CHECK(CyclesOf(r, "LEVELED_CYCLE").empty());
    r = CheckOf(CycChain(n, true));
    auto found = CyclesOf(r, "LEVELED_CYCLE");
    CHECK(found.size() == 1);
    if (!found.empty()) {
        CHECK(found[0]->what.size() < 20000);
        CHECK(Mentions(found[0]->what, "100000"));
        CHECK(Mentions(found[0]->game, "crashes"));
    }
    CHECK(std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() < 60.0);
    // An op that closes the open chain: refused, and not slowly.
    Fixture f(chain);
    auto t0 = std::chrono::steady_clock::now();
    OpResult op = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:01969F","sig":"LVLO","value":{"level":1,"reference":"Test.esp:001000","count":1}})"));
    CHECK(!op.ok && op.code == "cycle");
    CHECK(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < 30.0);
}

// The edit ops refuse to create a cycle: code "cycle", the cycle named, the document untouched; force writes it with a
// warning.
void TestCycleOpsLists() {
    Bytes groups = Join({TopOf("LVLI", {{0x01000800, CycList("A", {{0x01000801, 1}})}, {0x01000801, CycList("B", {{0x01000804, 1}})}, {0x01000802, CycList("C", {})}}),
                         TopOf("WEAP", {{0x01000804, Sub("EDID", Str("W"))}})});
    Bytes in = PluginWith(0, 0x905, groups);
    Fixture f(in);
    const Bytes before = f.Out();
    // set of an entry's reference: B -> A closes A -> B -> A.
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000801","field":"LVLO[0].reference","value":"Test.esp:000800"})"));
    CHECK(!r.ok && r.code == "cycle");
    CHECK(Mentions(r.message, "Test.esp:000800") && Mentions(r.message, "Test.esp:000801"));
    CHECK(Same(f.Out(), before));
    // force: written, with a warning that names the cycle.
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000801","field":"LVLO[0].reference","value":"Test.esp:000800","force":true})"));
    CHECK(r.ok);
    bool warned = false;
    for (const auto& w : r.warnings) warned = warned || (Mentions(w, "cycle") && Mentions(w, "Test.esp:000800"));
    CHECK(warned);
    // An edit that adds no edge is no cycle, though the list is in one: its name, its chance none.
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000801","field":"EDID","value":"BRenamed"})"));
    CHECK(r.ok);
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000801","field":"LVLD","value":5})"));
    CHECK(r.ok);
    CHECK(f.ed->Undo() && f.ed->Undo() && f.ed->Undo() && Same(f.Out(), before));
    // add-sub of an entry: a self-loop, and a loop through a chain.
    r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000802","sig":"LVLO","value":{"level":1,"reference":"Test.esp:000802","count":1}})"));
    CHECK(!r.ok && r.code == "cycle");
    CHECK(Same(f.Out(), before));
    r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000802","sig":"LVLO","value":{"level":1,"reference":"Test.esp:000800","count":1}})"));
    CHECK(r.ok);  // C -> A -> B -> W: no cycle
    r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000801","sig":"LVLO","value":{"level":1,"reference":"Test.esp:000802","count":1}})"));
    CHECK(!r.ok && r.code == "cycle");  // B -> C -> A -> B
    CHECK(Mentions(r.message, "Test.esp:000802"));
}

// add-record, duplicate and copy-as-new make a list that a dangling entry already pointed at (an entry naming a form
// that did not exist yet): the loop closes when the form appears.
void TestCycleOpsNewForms() {
    auto temp = TestTemp() / L"skqeedit_cycles_newforms";
    std::filesystem::create_directories(temp);
    // A -> 000900 (no such record), B -> A.
    Bytes groups = TopOf("LVLI", {{0x01000800, CycList("A", {{0x01000900, 1}})}, {0x01000801, CycList("B", {{0x01000800, 1}})}});
    Bytes in = PluginWith(0, 0x901, groups);
    WriteBytes(temp / L"Test.esp", in);
    const std::string self = JsonPath(temp / L"Test.esp");
    {
        Fixture f(in);
        const Bytes before = f.Out();
        OpResult r = f.ed->Apply(Op(R"({"op":"add-record","type":"LVLI","edid":"N","objectId":"000900","subs":[{"sig":"LVLO","raw":"010000000008000101000000"}]})"));
        CHECK(!r.ok && r.code == "cycle");
        CHECK(Same(f.Out(), before));
        r = f.ed->Apply(Op(R"({"op":"add-record","type":"LVLI","edid":"N","objectId":"000900","force":true,"subs":[{"sig":"LVLO","raw":"010000000008000101000000"}]})"));
        CHECK(r.ok);
        // The same record without the entry is no cycle.
        Fixture g(in);
        CHECK(g.ed->Apply(Op(R"({"op":"add-record","type":"LVLI","edid":"N","objectId":"000900"})")).ok);
    }
    {
        Fixture f(in);
        const Bytes before = f.Out();
        OpResult r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000801","objectId":"000900"})"));
        CHECK(!r.ok && r.code == "cycle");
        CHECK(Same(f.Out(), before));
        r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000801","objectId":"000900","force":true})"));
        CHECK(r.ok);
    }
    {
        std::string err;
        auto d = Document::Open((temp / L"Test.esp").wstring(), &err);
        CHECK(d != nullptr);
        if (d) {
            Editor ed(d.get(), &g_data);
            Value op = Op(R"({"op":"copy-as-new","form":"Test.esp:000801","objectId":"000900"})");
            op.Set("from", Value::Str(self));
            OpResult r = ed.Apply(op);
            CHECK(!r.ok && r.code == "cycle");
            op.Set("force", Value::Bool(true));
            r = ed.Apply(op);
            CHECK(r.ok);
        }
    }
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
}

// copy-as-override brings a source's copy of a master's list: a loop through the master's other list.
void TestCycleOpsCopyOverride() {
    auto temp = TestTemp() / L"skqeedit_cycles_copyover";
    std::filesystem::create_directories(temp);
    WriteStub(temp / L"Lists.esm", 1, {}, TopOf("LVLI", {{0x00000801, CycList("ListA", {{0x00000802, 1}})}, {0x00000802, CycList("ListB", {})}}));
    // Src.esp overrides ListB with an entry back to ListA.
    WriteBytes(temp / L"Src.esp", PluginWith(0, 0x800, TopOf("LVLI", {{0x00000802, CycList("ListB", {{0x00000801, 1}})}}), {"Lists.esm"}));
    Fixture f(PluginWith(0, 0x800, {}, {"Lists.esm"}));
    f.ed->SetDataFolder(temp.wstring());
    const Bytes before = f.Out();
    Value op = Op(R"({"op":"copy-as-override","form":"Lists.esm:000802"})");
    op.Set("from", Value::Str(JsonPath(temp / L"Src.esp")));
    OpResult r = f.ed->Apply(op);
    CHECK(!r.ok && r.code == "cycle");
    CHECK(Mentions(r.message, "Lists.esm:000801") && Mentions(r.message, "Lists.esm:000802"));
    CHECK(Same(f.Out(), before));
    op.Set("force", Value::Bool(true));
    CHECK(f.ed->Apply(op).ok);
    // The master's own copy, brought as an override, closes nothing.
    Fixture g(PluginWith(0, 0x800, {}, {"Lists.esm"}));
    g.ed->SetDataFolder(temp.wstring());
    Value own = Op(R"({"op":"copy-as-override","form":"Lists.esm:000802"})");
    own.Set("from", Value::Str(JsonPath(temp / L"Lists.esm")));
    CHECK(g.ed->Apply(own).ok);
    // ... and an entry then added to it that leads back is refused through the master's list.
    OpResult add = g.ed->Apply(Op(R"({"op":"add-sub","form":"Lists.esm:000802","sig":"LVLO","value":{"level":1,"reference":"Lists.esm:000801","count":1}})"));
    CHECK(!add.ok && add.code == "cycle");
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
}

// set / add-sub of TPLT, PNAM (world use-parent bits), a location's PNAM and a perk's NNAM.
void TestCycleOpsOtherKinds() {
    {  // NPC_ TPLT
        Fixture f(PluginWith(0, 0x905, Join({TopOf("NPC_", {{0x01000800, CycNpc("A", 0x01000801)}, {0x01000801, CycNpc("B", 0x01000803)}, {0x01000802, CycNpc("C", 0)}}),
                                              TopOf("LVLN", {{0x01000803, CycList("Actors", {})}})})));
        const Bytes before = f.Out();
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000801","field":"TPLT","value":"Test.esp:000800"})"));
        CHECK(!r.ok && r.code == "cycle");
        CHECK(Same(f.Out(), before));
        r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"TPLT","value":"Test.esp:000800"})"));
        CHECK(!r.ok && r.code == "cycle");
        r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000802","sig":"TPLT","value":"Test.esp:000802"})"));
        CHECK(!r.ok && r.code == "cycle");
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000801","field":"TPLT","value":"Test.esp:000802"})")).ok);  // A -> B -> C
        r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000802","sig":"TPLT","value":"Test.esp:000800"})"));
        CHECK(!r.ok && r.code == "cycle");  // C -> A -> B -> C
        CHECK(Mentions(r.message, "Test.esp:000802"));
        r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"TPLT","value":"Test.esp:000800","force":true})"));
        CHECK(r.ok && !r.warnings.empty());
    }
    {  // WRLD: the use-parent bits close the loop
        Fixture f(PluginWith(0, 0x905, TopOf("WRLD", {{0x01000800, CycWorld("W1", 0x01000801, 0)}, {0x01000801, CycWorld("W2", 0x01000800, 0)}})));
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"PNAM","value":{"add":["Use LOD Data"]}})")).ok);  // W2 has no bit: no loop
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000801","field":"PNAM","value":{"add":["Use LOD Data"]}})"));
        CHECK(!r.ok && r.code == "cycle");
        CHECK(Mentions(r.message, "Test.esp:000800") && Mentions(r.message, "Test.esp:000801"));
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000801","field":"PNAM","value":{"add":["Use Map Data"]}})")).ok);
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000801","field":"PNAM","value":{"add":["Use Climate Data"]}})")).ok);  // LOD here, climate there
        r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"PNAM","value":{"add":["Use Climate Data"]}})"));
        CHECK(!r.ok && r.code == "cycle");
        // WNAM keeps the older rule (a world is never its own parent, a loop of parents is refused): circular_parent.
        r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"WNAM","value":"Test.esp:000800"})"));
        CHECK(!r.ok && (r.code == "circular_parent" || r.code == "cycle"));
    }
    {  // LCTN PNAM
        Fixture f(PluginWith(0, 0x905, TopOf("LCTN", {{0x01000800, CycOne("A", "PNAM", 0x01000801)}, {0x01000801, CycOne("B", "PNAM", 0)}})));
        OpResult r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000801","sig":"PNAM","value":"Test.esp:000800"})"));
        CHECK(!r.ok && r.code == "cycle");
        r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000801","sig":"PNAM","value":"Test.esp:000801"})"));
        CHECK(!r.ok && r.code == "cycle");
        r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"PNAM","value":"Test.esp:000800"})"));
        CHECK(!r.ok && r.code == "cycle");
    }
    {  // PERK NNAM
        Fixture f(PluginWith(0, 0x905, TopOf("PERK", {{0x01000800, CycOne("A", "NNAM", 0x01000801)}, {0x01000801, CycOne("B", "NNAM", 0)}})));
        OpResult r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000801","sig":"NNAM","value":"Test.esp:000800"})"));
        CHECK(!r.ok && r.code == "cycle");
        r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000801","sig":"NNAM","value":"Test.esp:000800","force":true})"));
        CHECK(r.ok && !r.warnings.empty());
    }
}

// check's exit code: a cycle is a structural error (exit 1 without --strict), --rule picks the cycle rules, the rule list
// has them.
void TestCycleExitCodes() {
    auto temp = TestTemp() / L"skqeedit_cycles_exit";
    std::filesystem::create_directories(temp);
    WriteStub(temp / L"Skyrim.esm", 1, {});
    WriteBytes(temp / L"Loop.esp", PluginWith(0, 0x900, TopOf("LVLI", {{0x01000800, CycList("Self", {{0x01000800, 1}})}})));
    WriteBytes(temp / L"Fine.esp", PluginWith(0, 0x900, TopOf("LVLI", {{0x01000800, CycList("A", {{0x01000801, 1}})}, {0x01000801, CycList("B", {})}})));
    auto q = [](const std::filesystem::path& p) { return L"\"" + p.wstring() + L"\""; };
    const std::wstring data = L" --data " + q(temp);
    MenuRun loop = RunMenu(L"check " + q(temp / L"Loop.esp") + data, "");
    CHECK(loop.code == 1);
    CHECK(Mentions(loop.out, "LEVELED_CYCLE"));
    CHECK(RunMenu(L"check " + q(temp / L"Loop.esp") + data + L" --validation off", "").code == 1);
    CHECK(RunMenu(L"check " + q(temp / L"Loop.esp") + data + L" --rule X-LVLI-CYCLE", "").code == 1);
    CHECK(RunMenu(L"check " + q(temp / L"Loop.esp") + data + L" --rule X-LVLI-CYCLE --strict", "").code == 1);
    // --rule names the cycle rules that run: another cycle rule leaves a list cycle unchecked.
    CHECK(RunMenu(L"check " + q(temp / L"Loop.esp") + data + L" --rule X-NPC_-TPLT-CYCLE", "").code == 0);
    MenuRun fine = RunMenu(L"check " + q(temp / L"Fine.esp") + data, "");
    CHECK(fine.code == 0);
    CHECK(!Mentions(fine.out, "_CYCLE"));
    // JSON: the rule rides along.
    MenuRun json = RunMenu(L"check " + q(temp / L"Loop.esp") + data + L" --json", "");
    CHECK(Mentions(json.out, "X-LVLI-CYCLE"));
    // A folder: one plugin with a cycle makes the run exit 1.
    CHECK(RunMenu(L"check " + q(temp) + data, "").code == 1);
    // The rule list has them.
    MenuRun rules = RunMenu(L"rules", "");
    CHECK(rules.code == 0);
    for (const char* id : {"X-LVLI-CYCLE", "X-LVLN-CYCLE", "X-LVSP-CYCLE", "X-NPC_-TPLT-CYCLE", "X-WRLD-WNAM-CYCLE", "X-LCTN-PNAM-CYCLE", "X-PERK-NNAM-CYCLE"})
        CHECK(Mentions(rules.out, id));
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
}

// The generic checker on plain graphs: shapes, and a chain of a million nodes (iterative, linear).
void TestCycleGenericGraph() {
    using Graph = std::map<uint32_t, std::vector<uint32_t>>;
    auto edges = [](const Graph& g) {
        return [&g](uint32_t n, std::vector<uint32_t>* out) {
            auto it = g.find(n);
            if (it != g.end()) *out = it->second;
        };
    };
    Graph g{{1, {1}}, {2, {3}}, {3, {2}}, {4, {5, 6}}, {5, {7}}, {6, {7}}, {7, {}}, {8, {9}}, {9, {10}}, {10, {8, 11}}, {11, {}}};
    auto groups = CyclicComponents({1, 2, 4, 8}, edges(g));
    CHECK(groups.size() == 3);  // 1; 2-3; 8-9-10; the diamond 4-5-6-7 is none
    CHECK(groups.size() == 3 && groups[0] == std::vector<uint32_t>({1}) && groups[1] == std::vector<uint32_t>({2, 3}) && groups[2].size() == 3);
    // Reached from a start that leads into a cycle: the group is found, the start is not a member.
    Graph lead{{1, {2}}, {2, {3}}, {3, {2}}};
    auto found = CyclicComponents({1}, edges(lead));
    CHECK(found.size() == 1 && found[0] == std::vector<uint32_t>({2, 3}));
    // A cross edge into a finished node does not hide a group (R -> Y -> R, R -> X, X -> Y).
    Graph cross{{1, {2, 3}}, {2, {1}}, {3, {2}}};
    auto crossed = CyclicComponents({3, 1}, edges(cross));
    CHECK(crossed.size() == 1 && crossed[0].size() == 3);
    // A shortest cycle through a node.
    CHECK(ShortestCycle(8, edges(g)) == std::vector<uint32_t>({8, 9, 10}));
    CHECK(ShortestCycle(1, edges(g)) == std::vector<uint32_t>({1}));
    CHECK(ShortestCycle(4, edges(g)).empty());
    // Cyclic nodes: the members of strongly connected groups and self-loops, by group.
    auto cyc = CyclicNodes({1, 2, 4, 8}, edges(g));
    CHECK(cyc.size() == 6 && cyc.count(1) && cyc.count(2) && cyc.count(3) && cyc.count(8) && cyc.count(9) && cyc.count(10));
    CHECK(cyc[2] == cyc[3] && cyc[8] == cyc[9] && cyc[8] == cyc[10] && cyc[1] != cyc[2] && cyc[2] != cyc[8]);
    CHECK(!cyc.count(11) && !cyc.count(7));
    // Shortest path.
    auto path = ShortestPath(8, 11, edges(g));
    CHECK(path.size() == 4 && path.front() == 8 && path.back() == 11);
    CHECK(ShortestPath(4, 4, edges(g)) == std::vector<uint32_t>({4}));
    CHECK(ShortestPath(7, 4, edges(g)).empty());
    // A million-node chain: open (no cycle), then closed (one cycle of a million), no stack to overflow.
    const uint32_t n = 1000000;
    auto chain = [n](bool close) {
        return [n, close](uint32_t node, std::vector<uint32_t>* out) {
            if (node + 1 < n) out->push_back(node + 1);
            else if (close) out->push_back(0);
        };
    };
    auto t0 = std::chrono::steady_clock::now();
    CHECK(CyclicComponents({0}, chain(false)).empty());
    CHECK(CyclicNodes({0}, chain(false)).empty());
    auto ring = CyclicComponents({0}, chain(true));
    CHECK(ring.size() == 1 && ring[0].size() == n);
    CHECK(ShortestCycle(0, chain(true)).size() == n);
    CHECK(CyclicNodes({0}, chain(true)).size() == n);
    CHECK(ShortestPath(5, 4, chain(true)).size() == n);
    CHECK(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < 30.0);
}

// remove-override uncovers the master's copy: its edges are judged like a written entry.
void TestCycleRemoveOverride() {
    auto temp = TestTemp() / L"skqeedit_cycles_removeover";
    std::filesystem::create_directories(temp);
    // M.esm: A -> [], B -> [A]. The plugin overrides A -> [B] and B -> []: no cycle. Removing B's override brings B -> [A]
    // back, and A -> [B] closes it. Removing A's override brings A -> [] back: nothing closes.
    WriteStub(temp / L"M.esm", 1, {}, TopOf("LVLI", {{0x00000801, CycList("A", {})}, {0x00000802, CycList("B", {{0x00000801, 1}})}}));
    Bytes in = PluginWith(0, 0x800, TopOf("LVLI", {{0x00000801, CycList("A", {{0x00000802, 1}})}, {0x00000802, CycList("B", {})}}), {"M.esm"});
    Fixture f(in);
    f.ed->SetDataFolder(temp.wstring());
    const Bytes before = f.Out();
    OpResult r = f.ed->Apply(Op(R"({"op":"remove-override","form":"M.esm:000802"})"));
    CHECK(!r.ok && r.code == "cycle");
    CHECK(Mentions(r.message, "M.esm:000801") && Mentions(r.message, "M.esm:000802"));
    CHECK(Same(f.Out(), before));
    r = f.ed->Apply(Op(R"({"op":"remove-override","form":"M.esm:000802","force":true})"));
    CHECK(r.ok);
    bool warned = false;
    for (const auto& w : r.warnings) warned = warned || Mentions(w, "cycle");
    CHECK(warned);
    Fixture g(in);
    g.ed->SetDataFolder(temp.wstring());
    CHECK(g.ed->Apply(Op(R"({"op":"remove-override","form":"M.esm:000801"})")).ok);
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
}

// One finding per strongly connected group, whatever the record order; a 3,000-list tangle is one finding, fast.
void TestCycleGroups() {
    // A -> [B, C], B -> [A], C -> [A]: one group, and every pick loops, so it is certain.
    Bytes lists = TopOf("LVLI", {{0x01000800, CycList("A", {{0x01000801, 1}, {0x01000802, 1}})}, {0x01000801, CycList("B", {{0x01000800, 1}})}, {0x01000802, CycList("C", {{0x01000800, 1}})}});
    CheckReport r = CheckOf(PluginWith(0, 0x900, lists));
    auto found = CyclesOf(r, "LEVELED_CYCLE");
    CHECK(found.size() == 1);
    if (!found.empty()) CHECK(Mentions(found[0]->game, "crashes") && Mentions(found[0]->what, "group of 3"));
    // A hub: list i -> [i + 1, list 0], chance none 50.
    const uint32_t n = 3000;
    Bytes hub;
    for (uint32_t i = 0; i < n; ++i) {
        std::vector<CycEntry> e = {{0x01000800 + (i + 1) % n, 1}};
        if (i) e.push_back({0x01000800, 1});
        Bytes one = Rec("LVLI", 0, 0x01000800 + i, CycList("H", e, 50));
        hub.insert(hub.end(), one.begin(), one.end());
    }
    auto t0 = std::chrono::steady_clock::now();
    r = CheckOf(PluginWith(0, 0x800 + n, Group(Label("LVLI"), 0, hub)));
    found = CyclesOf(r, "LEVELED_CYCLE");
    CHECK(found.size() == 1);
    if (!found.empty()) CHECK(found[0]->what.size() < 30000 && Mentions(found[0]->what, "group of 3000") && Mentions(found[0]->game, "not a certain crash"));
    CHECK(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < 20.0);
    // A cycle already in a master, and this plugin's records in either order: found both times.
    auto temp = TestTemp() / L"skqeedit_cycles_order";
    std::filesystem::create_directories(temp);
    WriteStub(temp / L"M.esm", 1, {}, TopOf("LVLI", {{0x00000801, CycList("R", {{0x00000802, 1}, {0x00000803, 1}})}, {0x00000802, CycList("Y", {{0x00000801, 1}})}, {0x00000803, CycList("X", {})}}));
    Bytes oa = Rec("LVLI", 0, 0x01000800, CycList("Oa", {{0x00000801, 1}}));
    Bytes x = Rec("LVLI", 0, 0x00000803, CycList("X", {{0x00000802, 1}}));
    CHECK(CyclesOf(CheckOf(PluginWith(0, 0x801, Group(Label("LVLI"), 0, Join({oa, x})), {"M.esm"}), "Test.esp", temp.wstring()), "LEVELED_CYCLE").size() == 1);
    CHECK(CyclesOf(CheckOf(PluginWith(0, 0x801, Group(Label("LVLI"), 0, Join({x, oa})), {"M.esm"}), "Test.esp", temp.wstring()), "LEVELED_CYCLE").size() == 1);
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
}

// A chance none that comes from a global (LVLG); use-all is LVLF exactly 0x04; spell lists get their own wording.
void TestCycleLvlgAndFlags() {
    auto lvlg = [](uint32_t glob) {
        return Join({Sub("EDID", Str("G")), Sub("LVLD", Bytes{0}), Sub("LVLF", Bytes{0}), Sub("LVLG", Ids({glob})), Sub("LLCT", Bytes{1}), CycLvlo(0x01000800, 1)});
    };
    auto glob = [](float v) {
        Bytes f(4);
        std::memcpy(f.data(), &v, 4);
        return Join({Sub("EDID", Str("Chance")), Sub("FNAM", Bytes{'f'}), Sub("FLTV", f)});
    };
    auto gameOf = [&](float v) {
        Bytes file = PluginWith(0, 0x900, Join({TopOf("GLOB", {{0x01000801, glob(v)}}), Group(Label("LVLI"), 0, Rec("LVLI", 0, 0x01000800, lvlg(0x01000801)))}));
        CheckReport rep = CheckOf(file);
        auto f = CyclesOf(rep, "LEVELED_CYCLE");
        return f.size() == 1 ? f[0]->game : std::string("<") + std::to_string(f.size()) + " findings>";
    };
    CHECK(Mentions(gameOf(50.0f), "not a certain crash"));  // the global says 50 percent
    CHECK(Mentions(gameOf(0.0f), "crashes"));               // readable and 0
    // A global in a master that can't be read: not certain.
    Bytes unread = PluginWith(0, 0x900, Group(Label("LVLI"), 0, Rec("LVLI", 0, 0x01000800, lvlg(0x00000801))));
    CheckReport unreadRep = CheckOf(unread);
    auto f = CyclesOf(unreadRep, "LEVELED_CYCLE");
    CHECK(f.size() == 1 && Mentions(f[0]->game, "not a certain crash"));
    // Use-all is LVLF exactly 0x04: 0x05 (with "calculate from all levels") is not taken as certain.
    const uint32_t other = 0x01000850;
    auto flags = [&](int lvlf) {
        Bytes file = PluginWith(0, 0x900, Group(Label("LVLI"), 0, Rec("LVLI", 0, 0x01000800, CycList("A", {{0x01000800, 1}, {other, 1}}, 0, lvlf))));
        CheckReport rep = CheckOf(file);
        auto g = CyclesOf(rep, "LEVELED_CYCLE");
        return g.size() == 1 ? g[0]->game : std::string("?");
    };
    CHECK(Mentions(flags(0x04), "crashes"));
    CHECK(Mentions(flags(0x05), "not a certain crash"));
    CHECK(Mentions(flags(0x0C), "not a certain crash"));
    // LVSP: an error, worded as the game code shows it.
    Bytes sp = PluginWith(0, 0x900, Group(Label("LVSP"), 0, Rec("LVSP", 0, 0x01000800, CycList("S", {{0x01000800, 1}}))));
    CheckReport spRep = CheckOf(sp);
    auto sf = CyclesOf(spRep, "LEVELED_CYCLE");
    CHECK(sf.size() == 1 && sf[0]->severity == "error" && Mentions(sf[0]->game, "no crash found in the game code") && Mentions(sf[0]->game, "can never resolve"));
}

// change-formid onto an ID that entries already name writes a cycle: a warning says so.
void TestCycleChangeFormid() {
    Bytes groups = TopOf("LVLI", {{0x01000800, CycList("A", {{0x01000900, 1}})}, {0x01000801, CycList("B", {{0x01000800, 1}})}});
    Fixture f(PluginWith(0, 0x901, groups));
    OpResult r = f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000801","objectId":"000900","force":true})"));
    CHECK(r.ok);
    bool warned = false;
    for (const auto& w : r.warnings) warned = warned || (Mentions(w, "cycle") && Mentions(w, "Test.esp:000900"));
    CHECK(warned);
}

// check --load-order: a loop that closes through plugins that are not masters of one another.
void TestCycleLoadOrder() {
    auto temp = TestTemp() / L"skqeedit_cycles_order_cli";
    std::filesystem::create_directories(temp);
    WriteStub(temp / L"M.esm", 1, {}, TopOf("LVLI", {{0x00000801, CycList("A", {})}, {0x00000802, CycList("B", {})}}));
    WriteBytes(temp / L"P1.esp", PluginWith(0, 0x800, TopOf("LVLI", {{0x00000801, CycList("A", {{0x00000802, 1}})}}), {"M.esm"}));
    WriteBytes(temp / L"P2.esp", PluginWith(0, 0x800, TopOf("LVLI", {{0x00000802, CycList("B", {{0x00000801, 1}})}}), {"M.esm"}));
    WriteBytes(temp / L"P3.esp", PluginWith(0, 0x800, TopOf("LVLI", {{0x01000800, CycList("C", {})}}), {"M.esm"}));
    WriteText(temp / L"plugins.txt", "# plugins\n*M.esm\n*P1.esp\n*P2.esp\n*P3.esp\n");
    WriteText(temp / L"plugins_p2_off.txt", "*M.esm\n*P1.esp\nP2.esp\n*P3.esp\n");
    auto q = [](const std::filesystem::path& p) { return L"\"" + p.wstring() + L"\""; };
    const std::wstring data = L" --data " + q(temp);
    // Alone, each plugin is fine.
    CHECK(RunMenu(L"check " + q(temp / L"P1.esp") + data, "").code == 0);
    CHECK(RunMenu(L"check " + q(temp / L"P2.esp") + data, "").code == 0);
    // With the load order, both see the loop, and name the plugins that make it.
    for (const wchar_t* p : {L"P1.esp", L"P2.esp"}) {
        MenuRun r = RunMenu(L"check " + q(temp / p) + data + L" --load-order " + q(temp / L"plugins.txt"), "");
        CHECK(r.code == 1);
        CHECK(Mentions(r.out, "LEVELED_CYCLE") && Mentions(r.out, "P1.esp") && Mentions(r.out, "P2.esp"));
    }
    // A plugin whose copies are not in the loop is not blamed; an inactive plugin (no star) is not in the order.
    CHECK(RunMenu(L"check " + q(temp / L"P3.esp") + data + L" --load-order " + q(temp / L"plugins.txt"), "").code == 0);
    CHECK(RunMenu(L"check " + q(temp / L"P1.esp") + data + L" --load-order " + q(temp / L"plugins_p2_off.txt"), "").code == 0);
    // No star on any line: no plugin is active (the SSE format), whatever the lines list: P1 is judged alone.
    WriteText(temp / L"plugins_nostar.txt", "M.esm\nP1.esp\nP2.esp\n");
    MenuRun nostar = RunMenu(L"check " + q(temp / L"P1.esp") + data + L" --load-order " + q(temp / L"plugins_nostar.txt"), "");
    CHECK(nostar.code == 0 && !Mentions(nostar.out, "LEVELED_CYCLE"));
    // No plugin named: every plugin of the order is checked.
    MenuRun all = RunMenu(L"check" + data + L" --load-order " + q(temp / L"plugins.txt"), "");
    CHECK(all.code == 1 && Mentions(all.out, "LEVELED_CYCLE") && Mentions(all.out, "P3.esp"));
    // --load-order needs --data.
    CHECK(RunMenu(L"check " + q(temp / L"P1.esp") + L" --load-order " + q(temp / L"plugins.txt"), "").code == 2);
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
}

// The example cycle of a finding passes through the plugin's own forms when it has any in the group.
void TestCycleExampleOwn() {
    auto temp = TestTemp() / L"skqeedit_cycles_example";
    std::filesystem::create_directories(temp);
    WriteStub(temp / L"M.esm", 1, {}, TopOf("LVLI", {{0x00000801, CycList("R", {{0x00000802, 1}, {0x00000803, 1}})}, {0x00000802, CycList("Y", {{0x00000801, 1}})}, {0x00000803, CycList("X", {})}}));
    // P overrides X -> [Y]: R -> Y -> R is the shortest cycle of the group, but it holds none of P's forms.
    Bytes p = PluginWith(0, 0x800, TopOf("LVLI", {{0x00000803, CycList("X", {{0x00000802, 1}})}}), {"M.esm"});
    CheckReport r = CheckOf(p, "P.esp", temp.wstring());
    auto found = CyclesOf(r, "LEVELED_CYCLE");
    CHECK(found.size() == 1);
    if (!found.empty()) {
        const std::string chain = found[0]->what.substr(0, found[0]->what.find(" ("));
        CHECK(Mentions(chain.c_str(), "X [LVLI:M.esm:000803]"));
        CHECK(found[0]->form == "M.esm:000803");
    }
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
}

// The cross-kind loop through an op: LVLI -> LVLN -> LVLI.
void TestCycleCrossKindOp() {
    Bytes groups = Join({TopOf("LVLI", {{0x01000800, CycList("I", {{0x01000801, 1}})}}), TopOf("LVLN", {{0x01000801, CycList("N", {})}})});
    Fixture f(PluginWith(0, 0x905, groups));
    // An LVLN entry naming an LVLI (the types table refuses it by name; raw bytes put it there).
    OpResult r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000801","sig":"LVLO","raw":"010000000008000101000000"})"));
    CHECK(!r.ok && r.code == "cycle");
}

// The load order is the game's: every master (ESM flag, .esm, .esl) before the other plugins, whatever plugins.txt says;
// only starred lines are active.
void TestCycleLoadOrderMastersFirst() {
    auto temp = TestTemp() / L"skqeedit_cycles_mastersfirst";
    std::filesystem::create_directories(temp);
    WriteStub(temp / L"M.esm", 1, {}, TopOf("LVLI", {{0x00000801, CycList("A", {})}, {0x00000802, CycList("B", {})}}));
    // P.esp makes A <-> B. A later line breaks A: it wins in the listed order, but the game loads masters first, so P wins.
    WriteBytes(temp / L"P.esp", PluginWith(0, 0x800, TopOf("LVLI", {{0x00000801, CycList("A", {{0x00000802, 1}})}, {0x00000802, CycList("B", {{0x00000801, 1}})}}), {"M.esm"}));
    Bytes breaker = TopOf("LVLI", {{0x00000801, CycList("A", {})}});
    WriteBytes(temp / L"X.esp", Join({PluginWith(0x1, 0x800, breaker, {"M.esm"})}));  // an ESM-flagged .esp
    WriteBytes(temp / L"Y.esm", PluginWith(0, 0x800, breaker, {"M.esm"}));          // a .esm without the flag
    WriteBytes(temp / L"L.esl", PluginWith(0x200, 0x800, breaker, {"M.esm"}));       // an .esl
    auto q = [](const std::filesystem::path& p) { return L"\"" + p.wstring() + L"\""; };
    const std::wstring data = L" --data " + q(temp);
    for (const wchar_t* late : {L"X.esp", L"Y.esm", L"L.esl"}) {
        std::string txt = "*M.esm\n*P.esp\n*";
        for (const wchar_t* c = late; *c; ++c) txt.push_back(static_cast<char>(*c));
        txt += "\n";
        WriteText(temp / L"plugins.txt", txt);
        MenuRun r = RunMenu(L"check " + q(temp / L"P.esp") + data + L" --load-order " + q(temp / L"plugins.txt"), "");
        CHECK(r.code == 1 && Mentions(r.out, "LEVELED_CYCLE"));
        // ... and the breaker, a master, is not blamed: its copy of A is not the winner.
        MenuRun b = RunMenu(L"check " + q(temp / late) + data + L" --load-order " + q(temp / L"plugins.txt"), "");
        CHECK(!Mentions(b.out, "LEVELED_CYCLE"));
    }
    // list-dependents lists the plugins in that order: the masters first.
    WriteText(temp / L"plugins.txt", "*M.esm\n*P.esp\n*X.esp\n");
    MenuRun d = RunMenu(L"list-dependents " + q(temp / L"M.esm") + L" --load-order " + q(temp / L"plugins.txt") + data, "");
    CHECK(d.code == 0);
    const size_t px = d.out.find("X.esp"), pp = d.out.find("P.esp");
    CHECK(px != std::string::npos && pp != std::string::npos && px < pp);
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
}

// check --cycles-only: the graph is built once for the order; no per-plugin check runs.
void TestCycleCyclesOnly() {
    auto temp = TestTemp() / L"skqeedit_cycles_only";
    std::filesystem::create_directories(temp);
    WriteStub(temp / L"M.esm", 1, {}, TopOf("LVLI", {{0x00000801, CycList("A", {})}, {0x00000802, CycList("B", {})}}));
    WriteBytes(temp / L"P1.esp", PluginWith(0, 0x800, TopOf("LVLI", {{0x00000801, CycList("A", {{0x00000802, 1}})}}), {"M.esm"}));
    WriteBytes(temp / L"P2.esp", PluginWith(0, 0x800, TopOf("LVLI", {{0x00000802, CycList("B", {{0x00000801, 1}})}}), {"M.esm"}));
    WriteBytes(temp / L"G.esp", Bytes(200, 0x41));  // not a plugin: a normal check says so, cycles-only never reads it
    WriteText(temp / L"plugins.txt", "*M.esm\n*P1.esp\n*P2.esp\n*G.esp\n");
    auto q = [](const std::filesystem::path& p) { return L"\"" + p.wstring() + L"\""; };
    const std::wstring data = L" --data " + q(temp) + L" --load-order " + q(temp / L"plugins.txt");
    MenuRun r = RunMenu(L"check --cycles-only" + data, "");
    CHECK(r.code == 1 && Mentions(r.out, "LEVELED_CYCLE") && Mentions(r.out, "P1.esp") && Mentions(r.out, "P2.esp"));
    CHECK(!Mentions(r.out, "NOT_A_PLUGIN"));
    CHECK(RunMenu(L"check " + q(temp / L"G.esp") + data, "").code == 1);  // the ordinary check reports the damaged file
    CHECK(RunMenu(L"check --cycles-only " + q(temp / L"G.esp") + data, "").code == 0);
    CHECK(RunMenu(L"check --cycles-only " + q(temp / L"P1.esp") + data, "").code == 1);
    // It needs a load order.
    CHECK(RunMenu(L"check --cycles-only " + q(temp / L"P1.esp") + L" --data " + q(temp), "").code == 2);
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
}

void RunCycleTests() {
    TestCycleGenericGraph();
    TestCycleShapes();
    TestCycleLeveledCrashOrSoft();
    TestCycleOtherKinds();
    TestCycleThroughMasters();
    TestCycleBigChain();
    TestCycleOpsLists();
    TestCycleOpsNewForms();
    TestCycleOpsCopyOverride();
    TestCycleOpsOtherKinds();
    TestCycleExitCodes();
    TestCycleRemoveOverride();
    TestCycleGroups();
    TestCycleLvlgAndFlags();
    TestCycleChangeFormid();
    TestCycleLoadOrder();
    TestCycleExampleOwn();
    TestCycleCrossKindOp();
    TestCycleLoadOrderMastersFirst();
    TestCycleCyclesOnly();
}
