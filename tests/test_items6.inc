// Tests of the items of SCEN, PACK and RACE, of what removing an item does to the data that names it (VMAD fragments,
// a perk's EPF3 indexes, a scene's phases, a package's data inputs and procedure tree), and of move-sub. Included by
// test_edit.cpp.

const uint32_t kItemId = 0x01000800;  // Test.esp:000800, the record of OneRecord

vmad::Vmad VmadOf(const Bytes& file, const char* rt) {
    vmad::Vmad v;
    std::string why;
    Bytes b = BytesOf(file, kItemId, "VMAD");
    if (b.empty() || !vmad::Parse(rt, b.data(), b.size(), &v, &why)) v.rt = "(unreadable)";
    return v;
}

Bytes U16Bytes(uint16_t v) { return Bytes{static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8)}; }

Bytes QuestVmad() {
    vmad::Vmad v;
    v.rt = "QUST";
    v.frag.present = true;
    v.frag.unknown = 2;
    v.frag.file = "QF_Test";
    auto entry = [&](uint32_t stage, uint32_t log, const char* frag) {
        vmad::QuestEntry q;
        q.stageWord = stage;
        q.log = log;
        q.script = "QF_Test";
        q.fragment = frag;
        v.frag.quest.push_back(q);
    };
    entry(0, 0, "Fragment_0");
    entry(10, 0, "Fragment_1");
    entry(10, 1, "Fragment_2");
    entry(20, 0, "Fragment_3");
    for (uint16_t a : {uint16_t{0}, uint16_t{5}}) {
        vmad::Alias al;
        al.object = vmad::ObjectBytes(kItemId, a, 0, 2);
        vmad::Script s;
        s.name = a == 0 ? "AliasZero" : "AliasFive";
        s.hasFlags = true;
        al.scripts.push_back(s);
        v.frag.aliases.push_back(al);
    }
    return vmad::Write(v);
}

Bytes QuestBody(const Bytes& vmadBytes, bool duplicateStage = false) {
    return Join({Sub("EDID", Str("Quest")), Sub("VMAD", vmadBytes), Sub("DNAM", Bytes(12, 0)), Sub("INDX", Bytes{0, 0, 0, 0}), Sub("QSDT", Bytes{0}),
                 Sub("CNAM", Str("log 0")), Sub("INDX", Bytes{10, 0, 0, 0}), Sub("QSDT", Bytes{0}), Sub("CNAM", Str("log 10a")), Sub("QSDT", Bytes{1}),
                 Sub("CTDA", Bytes(32, 7)), Sub("CNAM", Str("log 10b")), Sub("INDX", Bytes{static_cast<uint8_t>(duplicateStage ? 10 : 20), 0, 0, 0}),
                 Sub("QSDT", Bytes{0}), Sub("ANAM", U32Bytes(6)), Sub("ALST", U32Bytes(0)), Sub("ALID", Str("A0")), Sub("ALED", Bytes{}),
                 Sub("ALST", U32Bytes(5)), Sub("ALID", Str("A5")), Sub("ALED", Bytes{})});
}

std::string QuestFragments(const vmad::Vmad& v) {
    std::string s;
    for (const auto& q : v.frag.quest) s += (s.empty() ? "" : " ") + std::to_string(q.stageWord & 0xFFFF) + "/" + std::to_string(q.log) + "=" + q.fragment;
    return s;
}

void TestRemoveQuestItemsKeepsFragments() {
    // A quest's stage fragments name the stage by its number and the log entry by its place in the stage; alias
    // entries name the alias by its ID (every QUST of the 80 Bethesda plugins).
    Fixture f(OneRecord("QUST", QuestBody(QuestVmad())));
    OpResult r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"INDX","occurrence":1})"));
    CHECK(r.ok);
    vmad::Vmad v = VmadOf(f.Out(), "QUST");
    CHECK(QuestFragments(v) == "0/0=Fragment_0 20/0=Fragment_3");
    CHECK(v.frag.aliases.size() == 2);
    CHECK(SigsOf(f.Out(), kItemId) == "EDID VMAD DNAM INDX QSDT CNAM INDX QSDT ANAM ALST ALID ALED ALST ALID ALED");
    // A log entry: its fragment goes, the later ones of its stage move up.
    Fixture g(OneRecord("QUST", QuestBody(QuestVmad())));
    r = g.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"QSDT","occurrence":1})"));
    CHECK(r.ok);
    v = VmadOf(g.Out(), "QUST");
    CHECK(QuestFragments(v) == "0/0=Fragment_0 10/0=Fragment_2 20/0=Fragment_3");
    CHECK(SigsOf(g.Out(), kItemId) == "EDID VMAD DNAM INDX QSDT CNAM INDX QSDT CTDA CNAM INDX QSDT ANAM ALST ALID ALED ALST ALID ALED");
    CHECK(BytesOf(g.Out(), kItemId, "CNAM", 1) == Str("log 10b"));
    // An alias: its VMAD entry goes with it.
    Fixture h(OneRecord("QUST", QuestBody(QuestVmad())));
    r = h.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"ALST","occurrence":1})"));
    CHECK(r.ok);
    v = VmadOf(h.Out(), "QUST");
    CHECK(v.frag.aliases.size() == 1 && v.frag.aliases.size() == 1 && v.frag.aliases[0].scripts[0].name == "AliasZero");
    CHECK(QuestFragments(v) == "0/0=Fragment_0 10/0=Fragment_1 10/1=Fragment_2 20/0=Fragment_3");
    // Two stages with the same number: which one the fragments mean can't be told: refused, nothing changed.
    Bytes dup = OneRecord("QUST", QuestBody(QuestVmad(), true));
    Fixture d(dup);
    r = d.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"INDX","occurrence":1})"));
    CHECK(!r.ok && r.code == "linked_subrecord");
    CHECK(Same(d.Out(), dup));
    // A VMAD that doesn't read: refused, force removes the stage and says the fragments were not looked at.
    Bytes bad = OneRecord("QUST", QuestBody(Bytes{5, 0, 2, 0, 9}));
    Fixture b(bad);
    r = b.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"INDX","occurrence":1})"));
    CHECK(!r.ok && r.code == "vmad_opaque");
    CHECK(Same(b.Out(), bad));
    r = b.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"INDX","occurrence":1,"force":true})"));
    CHECK(r.ok && HasWarning(r, "VMAD"));
    // No VMAD, or one without fragments: nothing else to change.
    Fixture n(OneRecord("QUST", QuestBody(Bytes{5, 0, 2, 0, 0, 0})));
    r = n.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"INDX","occurrence":1})"));
    CHECK(r.ok && r.warnings.empty());
    CHECK(BytesOf(n.Out(), kItemId, "VMAD") == (Bytes{5, 0, 2, 0, 0, 0}));
}

Bytes PerkVmad(std::initializer_list<uint32_t> indexes) {
    vmad::Vmad v;
    v.rt = "PERK";
    v.frag.present = true;
    v.frag.file = "PRKF_Test";
    for (uint32_t i : indexes) {
        vmad::PerkEntry p;
        p.index = i;
        p.script = "PRKF_Test";
        p.fragment = "Fragment_" + std::to_string(i);
        v.frag.perk.push_back(p);
    }
    return vmad::Write(v);
}

Bytes PerkEntry(int epf3) {
    Bytes e = Join({Sub("PRKE", Bytes{2, 0, 0}), Sub("DATA", Bytes{14, 9, 2}), Sub("EPFT", Bytes{4})});
    if (epf3 >= 0) e = Join({e, Sub("EPF2", U32Bytes(0)), Sub("EPF3", Join({U16Bytes(0), U16Bytes(static_cast<uint16_t>(epf3))}))});
    return Join({e, Sub("PRKF", Bytes{})});
}

std::string PerkFragments(const vmad::Vmad& v) {
    std::string s;
    for (const auto& p : v.frag.perk) s += (s.empty() ? "" : " ") + std::to_string(p.index) + "=" + p.fragment;
    return s;
}

void TestRemovePerkEntryKeepsFragments() {
    // A perk entry names its fragment by EPF3.fragment_index (25 of 25 fragments of the Bethesda perks; 12 of them are
    // not the entry's place), and those indexes run 0..n-1 (18 of 18 perks).
    Bytes body = Join({Sub("EDID", Str("Perk")), Sub("VMAD", PerkVmad({0, 1, 2})), Sub("DATA", Bytes(5, 0)), PerkEntry(2), PerkEntry(-1), PerkEntry(0),
                       PerkEntry(1)});
    Fixture f(OneRecord("PERK", body));
    // The first entry (fragment 2): fragment 2 goes; nothing above it to renumber.
    OpResult r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"PRKE","occurrence":0})"));
    CHECK(r.ok);
    CHECK(PerkFragments(VmadOf(f.Out(), "PERK")) == "0=Fragment_0 1=Fragment_1");
    // An entry without a fragment: the VMAD stays as it is.
    Bytes vm = BytesOf(f.Out(), kItemId, "VMAD");
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"PRKE","occurrence":0})"));
    CHECK(r.ok);
    CHECK(BytesOf(f.Out(), kItemId, "VMAD") == vm);
    // The entry with fragment 0: it goes, fragment 1 and the EPF3 that names it become 0.
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"PRKE","occurrence":0})"));
    CHECK(r.ok);
    CHECK(PerkFragments(VmadOf(f.Out(), "PERK")) == "0=Fragment_1");
    CHECK(BytesOf(f.Out(), kItemId, "EPF3") == Join({U16Bytes(0), U16Bytes(0)}));
    CHECK(SigsOf(f.Out(), kItemId) == "EDID VMAD DATA PRKE DATA EPFT EPF2 EPF3 PRKF");
    // Two entries naming the same fragment: refused.
    Bytes twice = OneRecord("PERK", Join({Sub("EDID", Str("Perk")), Sub("VMAD", PerkVmad({0})), Sub("DATA", Bytes(5, 0)), PerkEntry(0), PerkEntry(0)}));
    Fixture t(twice);
    r = t.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"PRKE","occurrence":1})"));
    CHECK(!r.ok && r.code == "linked_subrecord");
    CHECK(Same(t.Out(), twice));
}

Bytes SceneVmad() {
    vmad::Vmad v;
    v.rt = "SCEN";
    v.frag.present = true;
    v.frag.file = "SF_Test";
    auto phase = [&](uint8_t kind, uint32_t index, const char* frag) {
        vmad::PhaseEntry p;
        p.kind = kind;
        p.index = index;
        p.script = "SF_Test";
        p.fragment = frag;
        v.frag.phases.push_back(p);
    };
    phase(1, 0, "Fragment_0");  // OnStart of phase 0
    phase(2, 1, "Fragment_1");  // OnCompletion of phase 1
    phase(2, 2, "Fragment_2");
    phase(0, 2, "Fragment_3");  // the action with INAM 2
    return vmad::Write(v);
}

Bytes ScenePhase(const char* name) { return Join({Sub("HNAM", Bytes{}), Sub("NAM0", Str(name)), Sub("NEXT", Bytes{}), Sub("NEXT", Bytes{}), Sub("WNAM", U32Bytes(350)), Sub("HNAM", Bytes{})}); }

Bytes SceneAction(uint32_t actor, uint32_t index, uint32_t start, uint32_t end, bool timer = false) {
    Bytes a = Join({Sub("ANAM", U16Bytes(timer ? 2 : 1)), Sub("NAM0", Str("")), Sub("ALID", U32Bytes(actor)), Sub("INAM", U32Bytes(index)),
                    Sub("SNAM", U32Bytes(start)), Sub("ENAM", U32Bytes(end))});
    float secs = 5.0f;
    Bytes f(4);
    std::memcpy(f.data(), &secs, 4);
    a = Join({a, timer ? Sub("SNAM", f) : Sub("PNAM", U32Bytes(0x00012345))});
    return Join({a, Sub("ANAM", Bytes{})});
}

Bytes SceneBody() {
    return Join({Sub("EDID", Str("Scene")), Sub("VMAD", SceneVmad()), Sub("FNAM", U32Bytes(0)), ScenePhase("P0"), ScenePhase("P1"), ScenePhase("P2"),
                 Sub("ALID", U32Bytes(0)), Sub("LNAM", U32Bytes(0)), Sub("DNAM", U32Bytes(0)), Sub("ALID", U32Bytes(3)), Sub("LNAM", U32Bytes(0)),
                 Sub("DNAM", U32Bytes(0)), Sub("ALID", U32Bytes(4)), Sub("DNAM", U32Bytes(0)), SceneAction(0, 1, 0, 0), SceneAction(3, 2, 1, 2),
                 SceneAction(3, 5, 2, 2, true), Sub("PNAM", U32Bytes(0x00012345)), Sub("INAM", U32Bytes(6))});
}

std::string PhaseFragments(const vmad::Vmad& v) {
    std::string s;
    for (const auto& p : v.frag.phases) s += (s.empty() ? "" : " ") + std::to_string(p.kind) + ":" + std::to_string(p.index) + "=" + p.fragment;
    return s;
}

void TestSceneItems() {
    // Phases are HNAM .. HNAM, actions ANAM .. ANAM, actors ALID LNAM DNAM (every SCEN of the 80 Bethesda plugins).
    Bytes in = OneRecord("SCEN", SceneBody());
    Fixture f(in);
    // The closing marker of a phase is no item of its own.
    OpResult r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"HNAM","occurrence":1})"));
    CHECK(!r.ok && r.code == "bad_op");
    // Phase 0 holds an action: refused.
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"HNAM","occurrence":0})"));
    CHECK(!r.ok && r.code == "linked_subrecord");
    // An actor an action names: refused; one no action names: its whole entry goes.
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"ALID","occurrence":1})"));
    CHECK(!r.ok && r.code == "linked_subrecord");
    CHECK(Same(f.Out(), in));
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"ALID","occurrence":2})"));
    CHECK(r.ok);
    // The first action: its whole run.
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"ANAM","occurrence":0})"));
    CHECK(r.ok);
    CHECK(NumOf(f.Out(), kItemId, "ANAM", 0) == 1 && NumOf(f.Out(), kItemId, "INAM", 0) == 2);
    CHECK(PhaseFragments(VmadOf(f.Out(), "SCEN")) == "1:0=Fragment_0 2:1=Fragment_1 2:2=Fragment_2 0:2=Fragment_3");
    // Now phase 0 is free: its fragment goes, later phases move down in the actions and in the fragments.
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"HNAM","occurrence":0})"));
    CHECK(r.ok);
    CHECK(PhaseFragments(VmadOf(f.Out(), "SCEN")) == "2:0=Fragment_1 2:1=Fragment_2 0:2=Fragment_3");
    CHECK(NumOf(f.Out(), kItemId, "SNAM", 0) == 0 && NumOf(f.Out(), kItemId, "ENAM", 0) == 1);
    CHECK(NumOf(f.Out(), kItemId, "SNAM", 1) == 1 && NumOf(f.Out(), kItemId, "ENAM", 1) == 1);
    CHECK(BytesOf(f.Out(), kItemId, "SNAM", 2) == (Bytes{0, 0, 0xA0, 0x40}));  // the timer's seconds stay
    CHECK(BytesOf(f.Out(), kItemId, "NAM0", 0) == Str("P1"));
    // The action with INAM 2: its Action fragment goes.
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"ANAM","occurrence":0})"));
    CHECK(r.ok);
    CHECK(PhaseFragments(VmadOf(f.Out(), "SCEN")) == "2:0=Fragment_1 2:1=Fragment_2");
    CHECK(SigsOf(f.Out(), kItemId) ==
          "EDID VMAD FNAM HNAM NAM0 NEXT NEXT WNAM HNAM HNAM NAM0 NEXT NEXT WNAM HNAM ALID LNAM DNAM ALID LNAM DNAM ANAM NAM0 ALID INAM SNAM ENAM SNAM ANAM PNAM INAM");
    // A new phase after phase 0 goes past its closing marker, not past the next phase.
    Fixture g(in);
    r = g.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"HNAM","after":"HNAM","occurrence":1})"));
    CHECK(r.ok);
    CHECK(SigsOf(g.Out(), kItemId).rfind("EDID VMAD FNAM HNAM NAM0 NEXT NEXT WNAM HNAM HNAM HNAM NAM0", 0) == 0);
}

Bytes PackBody(uint32_t templ = 0) {
    Bytes pkcu = Join({U32Bytes(3), U32Bytes(templ), U32Bytes(0)});
    return Join({Sub("EDID", Str("Pack")), Sub("PKDT", Bytes(12, 0)), Sub("PSDT", Bytes(12, 0)), Sub("PKCU", pkcu), Sub("ANAM", Str("Bool")),
                 Sub("CNAM", Bytes{1, 0, 0, 0}), Sub("ANAM", Str("Location")), Sub("PLDT", Bytes(12, 0)), Sub("ANAM", Str("Int")),
                 Sub("CNAM", U32Bytes(4)), Sub("UNAM", Bytes{0}), Sub("UNAM", Bytes{3}), Sub("UNAM", Bytes{7}), Sub("XNAM", Bytes{0}),
                 Sub("ANAM", Str("Sequence")), Sub("CITC", U32Bytes(0)), Sub("PRCB", Join({U32Bytes(2), U32Bytes(0)})), Sub("ANAM", Str("Procedure")),
                 Sub("CITC", U32Bytes(0)), Sub("PNAM", Str("Travel")), Sub("FNAM", U32Bytes(0)), Sub("PKC2", Bytes{3}), Sub("ANAM", Str("Procedure")),
                 Sub("CITC", U32Bytes(0)), Sub("PNAM", Str("Wait")), Sub("FNAM", U32Bytes(0)), Sub("PKC2", Bytes{7}), Sub("UNAM", Bytes{0}),
                 Sub("BNAM", Str("Flag")), Sub("PNAM", U32Bytes(0)), Sub("UNAM", Bytes{3}), Sub("BNAM", Str("Place")), Sub("PNAM", U32Bytes(0)),
                 Sub("POBA", Bytes{}), Sub("INAM", U32Bytes(0)), Sub("PDTO", Bytes(8, 0)), Sub("POEA", Bytes{}), Sub("INAM", U32Bytes(0)),
                 Sub("PDTO", Bytes(8, 0)), Sub("POCA", Bytes{}), Sub("INAM", U32Bytes(0)), Sub("PDTO", Bytes(8, 0))});
}

void TestPackageItems() {
    // A data input is ANAM and its value; its ID is the UNAM at its place after the inputs; PKCU counts them; a
    // procedure names inputs by ID (PKC2); the tree is in pre-order, a branch's PRCB counting its children (every PACK
    // of the 80 Bethesda plugins).
    Bytes in = OneRecord("PACK", PackBody());
    Fixture f(in);
    // The input with ID 3 is used by the Travel procedure: refused.
    OpResult r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"ANAM","occurrence":1})"));
    CHECK(!r.ok && r.code == "linked_subrecord");
    // A UNAM ID alone is the input's: refused.
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"UNAM","occurrence":0})"));
    CHECK(!r.ok && r.code == "linked_subrecord");
    CHECK(Same(f.Out(), in));
    // The input with ID 0: its value, its ID, its name entry and one off the count.
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"ANAM","occurrence":0})"));
    CHECK(r.ok);
    CHECK(SigsOf(f.Out(), kItemId) ==
          "EDID PKDT PSDT PKCU ANAM PLDT ANAM CNAM UNAM UNAM XNAM ANAM CITC PRCB ANAM CITC PNAM FNAM PKC2 ANAM CITC PNAM FNAM PKC2 UNAM BNAM PNAM POBA INAM PDTO POEA INAM PDTO POCA INAM PDTO");
    CHECK(NumOf(f.Out(), kItemId, "PKCU") == 2);
    CHECK(NumOf(f.Out(), kItemId, "UNAM", 0) == 3 && NumOf(f.Out(), kItemId, "UNAM", 1) == 7 && NumOf(f.Out(), kItemId, "UNAM", 2) == 3);
    // A procedure: its run goes, the sequence's PRCB counts one child less.
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"ANAM","occurrence":4})"));
    CHECK(r.ok);
    CHECK(NumOf(f.Out(), kItemId, "PRCB") == 1);
    CHECK(SigsOf(f.Out(), kItemId) ==
          "EDID PKDT PSDT PKCU ANAM PLDT ANAM CNAM UNAM UNAM XNAM ANAM CITC PRCB ANAM CITC PNAM FNAM PKC2 UNAM BNAM PNAM POBA INAM PDTO POEA INAM PDTO POCA INAM PDTO");
    // The root takes the whole tree: refused (force does it).
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"ANAM","occurrence":2})"));
    CHECK(!r.ok && r.code == "linked_subrecord");
    // An event block goes whole.
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"POEA"})"));
    CHECK(r.ok);
    CHECK(SigsOf(f.Out(), kItemId).find("POBA INAM PDTO POCA INAM PDTO") != std::string::npos);
    // A package that fills a template's inputs: an input can't go.
    Bytes t = OneRecord("PACK", PackBody(0x00012345));
    Fixture g(t);
    r = g.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"ANAM","occurrence":0})"));
    CHECK(!r.ok && r.code == "linked_subrecord");
    CHECK(Same(g.Out(), t));
    r = g.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"ANAM","occurrence":0,"force":true})"));
    CHECK(r.ok && !r.warnings.empty());
}

void TestRaceItems() {
    // Attack data ATKD + ATKE, a head part INDX + HEAD (a body part INDX + MODL), a tint TINI .. and its presets
    // TINC TINV TIRS, a morph MPAI + MPAV (every RACE of the 80 Bethesda plugins).
    Bytes body = Join({Sub("EDID", Str("Race")), Sub("DATA", Bytes(128, 0)), Sub("ATKD", Bytes(44, 1)), Sub("ATKE", Str("attackA")), Sub("ATKD", Bytes(44, 2)),
                       Sub("ATKE", Str("attackB")), Sub("NAM1", Bytes{}), Sub("MNAM", Bytes{}), Sub("INDX", U32Bytes(0)), Sub("MODL", Str("a.nif")),
                       Sub("MODT", Bytes(12, 0)), Sub("NAM0", Bytes{}), Sub("MNAM", Bytes{}), Sub("INDX", U32Bytes(0)), Sub("HEAD", U32Bytes(0x00012345)),
                       Sub("INDX", U32Bytes(1)), Sub("HEAD", U32Bytes(0x00012346)), Sub("MPAI", U32Bytes(0)), Sub("MPAV", Bytes(32, 0)),
                       Sub("TINI", U16Bytes(1)), Sub("TINT", Str("a.dds")), Sub("TINP", U16Bytes(0)), Sub("TIND", U32Bytes(0)), Sub("TINC", U32Bytes(1)),
                       Sub("TINV", U32Bytes(0)), Sub("TIRS", U16Bytes(0)), Sub("TINC", U32Bytes(2)), Sub("TINV", U32Bytes(0)), Sub("TIRS", U16Bytes(1)),
                       Sub("TINI", U16Bytes(2)), Sub("TINT", Str("b.dds")), Sub("TINP", U16Bytes(0)), Sub("NAM8", U32Bytes(0))});
    Fixture f(OneRecord("RACE", body));
    OpResult r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"TINC","occurrence":0})"));
    CHECK(r.ok);
    CHECK(NumOf(f.Out(), kItemId, "TINC") == 2 && NumOf(f.Out(), kItemId, "TIRS") == 1);
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"TINI","occurrence":0})"));
    CHECK(r.ok);
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"INDX","occurrence":1})"));
    CHECK(r.ok);
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"INDX","occurrence":0})"));
    CHECK(r.ok);
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"MPAI"})"));
    CHECK(r.ok);
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"ATKD","occurrence":0})"));
    CHECK(r.ok);
    CHECK(SigsOf(f.Out(), kItemId) == "EDID DATA ATKD ATKE NAM1 MNAM NAM0 MNAM INDX HEAD TINI TINT TINP NAM8");
    CHECK(NumOf(f.Out(), kItemId, "HEAD") == 0x00012346);
    // A new tint after the first goes past its presets.
    r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"TINI","raw":"0300","after":"TINI"})"));
    CHECK(r.ok);
    CHECK(SigsOf(f.Out(), kItemId) == "EDID DATA ATKD ATKE NAM1 MNAM NAM0 MNAM INDX HEAD TINI TINT TINP TINI NAM8");
}

void TestMoveSub() {
    // move-sub: the n-th item of a run of repeated subrecords to another place in that run, with its followers.
    Bytes npc = Join({Sub("EDID", Str("Npc")), Sub("SPLO", U32Bytes(0x00012001)), Sub("SPLO", U32Bytes(0x00012002)), Sub("SPLO", U32Bytes(0x00012003)),
                      Sub("AIDT", Bytes(20, 0)), Sub("CNTO", Join({U32Bytes(0x00012010), U32Bytes(1)})), Sub("COED", Bytes(12, 1)),
                      Sub("CNTO", Join({U32Bytes(0x00012011), U32Bytes(2)})), Sub("SPLO", U32Bytes(0x00012004))});
    Bytes in = OneRecord("NPC_", npc);
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"move-sub","form":"Test.esp:000800","sig":"SPLO","occurrence":0,"to":2})"));
    CHECK(r.ok);
    CHECK(NumOf(f.Out(), kItemId, "SPLO", 0) == 0x00012002 && NumOf(f.Out(), kItemId, "SPLO", 1) == 0x00012003 &&
          NumOf(f.Out(), kItemId, "SPLO", 2) == 0x00012001);
    r = f.ed->Apply(Op(R"({"op":"move-sub","form":"Test.esp:000800","sig":"SPLO","occurrence":2,"to":0})"));
    CHECK(r.ok);
    CHECK(Same(f.Out(), in));
    // An item moves with its followers.
    r = f.ed->Apply(Op(R"({"op":"move-sub","form":"Test.esp:000800","sig":"CNTO","occurrence":0,"to":1})"));
    CHECK(r.ok);
    CHECK(SigsOf(f.Out(), kItemId) == "EDID SPLO SPLO SPLO AIDT CNTO CNTO COED SPLO");
    CHECK(BytesOf(f.Out(), kItemId, "CNTO", 1) == Join({U32Bytes(0x00012010), U32Bytes(1)}));
    // The same place: unchanged; past the run's end or into another run: refused, nothing changed.
    Bytes now = f.Out();
    r = f.ed->Apply(Op(R"({"op":"move-sub","form":"Test.esp:000800","sig":"SPLO","occurrence":1,"to":1})"));
    CHECK(r.ok && !r.changes.empty() && r.changes[0].what == "unchanged");
    r = f.ed->Apply(Op(R"({"op":"move-sub","form":"Test.esp:000800","sig":"SPLO","occurrence":0,"to":3})"));
    CHECK(!r.ok && r.code == "bad_op");
    r = f.ed->Apply(Op(R"({"op":"move-sub","form":"Test.esp:000800","sig":"SPLO","occurrence":5,"to":0})"));
    CHECK(!r.ok && r.code == "not_found");
    r = f.ed->Apply(Op(R"({"op":"move-sub","form":"Test.esp:000800","sig":"SPLO","occurrence":0})"));
    CHECK(!r.ok && r.code == "bad_op");
    CHECK(Same(f.Out(), now));
    // A list whose order means something (a form list's entries are read by index): refused; force moves it.
    Bytes flst = OneRecord("FLST", Join({Sub("EDID", Str("List")), Sub("LNAM", U32Bytes(0x00012001)), Sub("LNAM", U32Bytes(0x00012002))}));
    Fixture g(flst);
    r = g.ed->Apply(Op(R"({"op":"move-sub","form":"Test.esp:000800","sig":"LNAM","occurrence":1,"to":0})"));
    CHECK(!r.ok && r.code == "order_semantic");
    CHECK(Same(g.Out(), flst));
    r = g.ed->Apply(Op(R"({"op":"move-sub","form":"Test.esp:000800","sig":"LNAM","occurrence":1,"to":0,"force":true})"));
    CHECK(r.ok && !r.warnings.empty());
    CHECK(NumOf(g.Out(), kItemId, "LNAM", 0) == 0x00012002);
    // Items other data names by their place: refused even with force. Conditions: move-condition.
    Bytes q = OneRecord("QUST", QuestBody(QuestVmad()));
    Fixture h(q);
    r = h.ed->Apply(Op(R"({"op":"move-sub","form":"Test.esp:000800","sig":"QSDT","occurrence":2,"to":1,"force":true})"));
    CHECK(!r.ok && r.code == "order_semantic");
    r = h.ed->Apply(Op(R"({"op":"move-sub","form":"Test.esp:000800","sig":"CTDA","occurrence":0,"to":0,"force":true})"));
    CHECK(!r.ok && r.code == "bad_op");
    CHECK(Same(h.Out(), q));
    // A leveled list's entries move freely within their level, with their COED; the count stays. (integration-7:
    // this test used to move a level 2 entry before a level 1 one with no warning; every Bethesda leveled list is
    // sorted by level, so that move is now refused.)
    Bytes lvli = OneRecord("LVLI", Join({Sub("EDID", Str("LL")), Sub("LVLD", Bytes{0}), Sub("LVLF", Bytes{1}), Sub("LLCT", Bytes{3}),
                                         Sub("LVLO", Join({U32Bytes(1), U32Bytes(0x00012001), U32Bytes(1)})), Sub("COED", Bytes(12, 0)),
                                         Sub("LVLO", Join({U32Bytes(1), U32Bytes(0x00012003), U32Bytes(1)})),
                                         Sub("LVLO", Join({U32Bytes(2), U32Bytes(0x00012002), U32Bytes(1)}))}));
    Fixture l(lvli);
    r = l.ed->Apply(Op(R"({"op":"move-sub","form":"Test.esp:000800","sig":"LVLO","occurrence":1,"to":0})"));
    CHECK(r.ok && r.warnings.empty());
    CHECK(SigsOf(l.Out(), kItemId) == "EDID LVLD LVLF LLCT LVLO LVLO COED LVLO");
    CHECK(NumOf(l.Out(), kItemId, "LLCT") == 3);
    // Across a level boundary: refused, nothing changed; force moves it with a warning.
    Bytes sorted = l.Out();
    r = l.ed->Apply(Op(R"({"op":"move-sub","form":"Test.esp:000800","sig":"LVLO","occurrence":2,"to":0})"));
    CHECK(!r.ok && r.code == "order_semantic");
    CHECK(Same(l.Out(), sorted));
    r = l.ed->Apply(Op(R"({"op":"move-sub","form":"Test.esp:000800","sig":"LVLO","occurrence":2,"to":0,"force":true})"));
    CHECK(r.ok && HasWarning(r, "sorted by level"));
    CHECK(NumOf(l.Out(), kItemId, "LVLO", 0) == 2);
}

void TestRoundThreeFindings() {
    // R3-B2: remove-sub TRDT of an INFO takes its response (NAM1 NAM2 NAM3), as on the real INFO of the finding.
    Bytes info = Join({Sub("VMAD", Bytes{5, 0, 2, 0, 0, 0}), Sub("ENAM", Bytes(4, 0)), Sub("PNAM", U32Bytes(0)), Sub("CNAM", Bytes{0}), Sub("TCLT", U32Bytes(0x01000801)),
                       Sub("TCLT", U32Bytes(0x01000802)), Sub("TRDT", Bytes(24, 0)), Sub("NAM1", Str("Help me, help me!")), Sub("NAM2", Str("")), Sub("NAM3", Str("")),
                       Sub("CTDA", Bytes(32, 0))});
    Fixture i(OneRecord("INFO", info));
    OpResult r = i.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"TRDT"})"));
    CHECK(r.ok);
    CHECK(SigsOf(i.Out(), kItemId) == "VMAD ENAM PNAM CNAM TCLT TCLT CTDA");
    // R3-B3: add-sub of a text field with no value writes the empty text, one NUL, as the Creation Kit does.
    Fixture t(OneRecord("TXST", Join({Sub("EDID", Str("Tx")), Sub("OBND", Bytes(12, 0)), Sub("TX00", Str("a.dds")), Sub("DNAM", Bytes{0, 0})})));
    r = t.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"TX03"})"));
    CHECK(r.ok);
    CHECK(BytesOf(t.Out(), kItemId, "TX03") == Bytes{0});
    Fixture u(OneRecord("TREE", Join({Sub("EDID", Str("Tree")), Sub("OBND", Bytes(12, 0)), Sub("MODL", Str("t.nif"))})));
    r = u.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"FULL"})"));
    CHECK(r.ok);
    CHECK(BytesOf(u.Out(), kItemId, "FULL") == Bytes{0});
    // R3-RI1: a value the lookup tables call flags or an enumeration (ARMA BOD2's slot flags) is no FormID candidate
    // for the audit of add-master / change-formid; a plain number still is.
    Bytes arma = Join({Sub("EDID", Str("Arma")), Sub("BOD2", Join({U32Bytes(0x01000800), U32Bytes(0)}))});
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 1, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
    Bytes in = Join({Rec("TES4", 0, 0, tes4), Group(Label("ARMA"), 0, Rec("ARMA", 0, 0x01000800, arma))});
    Fixture a(in);
    r = a.ed->Apply(Op(R"({"op":"add-master","name":"Update.esm","at":"end"})"));
    CHECK(r.ok && r.possibleMisses.empty());
    CHECK(BytesOf(a.Out(), 0x02000800, "BOD2") == Join({U32Bytes(0x01000800), U32Bytes(0)}));
    Fixture c(in);
    r = c.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000800","objectId":"000900"})"));
    CHECK(r.ok && r.possibleMisses.empty());
    Bytes weap = Join({Sub("EDID", Str("W")), Sub("DATA", Bytes{0x00, 0x08, 0x00, 0x01, 0, 0, 0x40, 0x40, 7, 0})});
    Fixture w(Join({Rec("TES4", 0, 0, tes4), Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x01000800, weap))}));
    r = w.ed->Apply(Op(R"({"op":"add-master","name":"Update.esm","at":"end"})"));
    CHECK(!r.ok && r.code == "possible_formids");
}

void RunItems6Tests() {
    TestRoundThreeFindings();
    TestRemoveQuestItemsKeepsFragments();
    TestRemovePerkEntryKeepsFragments();
    TestSceneItems();
    TestPackageItems();
    TestRaceItems();
    TestMoveSub();
}
